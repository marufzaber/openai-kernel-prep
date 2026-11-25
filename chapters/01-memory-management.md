# Chapter 1: Memory management

> **Why it matters:** Memory is P0 for both roles. Expect "what happens when a process touches a new page?" and "how does a phone survive low memory?". On a device, memory is the scarcest resource, and memory stalls are what users notice as jank.

## At a glance

**The concepts (any OS):**

- **Virtual memory** gives every process its own private address space. The **MMU** (memory management unit, the CPU hardware that translates addresses) turns each virtual address into a physical one on every access, using **page tables** the OS builds per process.
- Memory is managed in **pages**: 4 KB chunks of virtual space. A **frame** is a 4 KB chunk of physical RAM. Mapping is per page, so the low 12 bits (the offset) pass through translation unchanged.
- **A 48-bit address = 4 × 9-bit indices + a 12-bit offset.** A 4 KB table holds 512 eight-byte entries, so each level eats 9 bits. x86-64 and arm64 with 4 KB pages use the same split.
- **The page-table walk** reads up to 4 entries in memory (one per level). Multi-level tables exist because most of the address space is empty, and empty regions need no tables.
- **The TLB** caches recent translations, so most accesses skip the walk. **ASIDs/PCIDs** tag entries with an address-space ID, so a context switch needn't flush the TLB. Changing a mapping other CPUs may cache needs a **TLB shootdown**.
- **A page fault** is how the OS fills mappings lazily (**demand paging**), not an error. Four ways to fix one: zero-fill, copy-on-write, read from the file cache or file, swap in. An address outside any region, or a forbidden access, is a **segfault**.
- **Minor fault** = fixed without I/O (microseconds). **Major fault** = waits for storage (milliseconds). A major fault on a UI thread is a dropped frame.
- **Page replacement:** when RAM runs low, the OS evicts the pages least likely to be used again (approximate LRU from the hardware "accessed" bit). Clean file pages are just dropped; anonymous pages need swap, which on phones is **compressed RAM**. When nothing more can be freed, something gets killed.
- **Measure stall time, not free memory.** Phones watch memory pressure and kill background apps by priority from user space (Android's lmkd, iOS's Jetsam) long before the last-resort kernel killer.
- **Bigger mapping units** cut TLB misses and faults: 2 MB huge pages (but compaction stalls and bloat), and on phones the middle ground: 16 KB base pages (Android 15+) and 64 KB chunks. **Pinned pages** (for DMA) can never move or be reclaimed.
- **User-space paging:** an OS can let a user thread supply pages on fault. That's how lazy loading (VM snapshot restore) and Android's compacting garbage collector work.

**In Linux:** a region is a **VMA**; every fault goes through `handle_mm_fault()`; reclaim is driven by watermarks (kswapd in the background, direct reclaim when it falls behind); eviction uses MGLRU; swap is **zram**; pressure is **PSI**; groups are limited with cgroup `memory.high`/`memory.max`; user-space paging is **userfaultfd**.

![Figure 1.1: virtual pages of two processes mapped to physical frames](../figures/fig-1-1-virtual-to-physical.svg)

*Figure 1.1. The whole chapter in one picture. Each process's pages map to arbitrary frames; a library frame is shared; an untouched page has no frame until it faults; a swapped-out page lives in compressed RAM or flash.*

## 1.1 Virtual memory and physical memory

### The concept

**Physical memory** is the RAM chips, addressed by **physical addresses** from 0 up to the RAM size. **Virtual memory** is the address space a program sees: every pointer in your C code is a **virtual address**. The CPU translates each virtual address to a physical one, on every load, store and instruction fetch.

Why have both:

- **Isolation.** Each process gets its own translation, so process A can't even name process B's memory. The kernel's memory is marked kernel-only.
- **A simple, large view.** Every process sees the same tidy layout (code at the bottom, stack at the top), regardless of where its frames actually sit in RAM.
- **Laziness.** Reserving 1 GB costs nothing until pages are touched. Frames are assigned on first use (Section 1.6), which is what makes **overcommit** (promising more memory than exists) possible.
- **Sharing.** Two processes can map the same frame: shared libraries, shared memory, cached file data.
- **Moving memory behind a program's back.** The OS can swap a page out, compress it, or move it to another frame, then fix the mapping. The program never notices.

**Translation is per page.** RAM is split into 4 KB **frames**, and the virtual space into 4 KB **pages**. A page maps to one frame, or to nothing. The low 12 bits of an address (the offset inside the page) are copied unchanged; only the page number is translated.

Every mainstream OS (Linux, Windows, macOS/iOS, Android) works this way. Small microcontroller RTOSes often have no MMU at all: one flat physical address space, with at most an **MPU** (memory protection unit) fencing off a few regions.

### In Linux

- Linux overcommits by default: `vm.overcommit_memory=0` refuses only obviously impossible requests, so `malloc()` rarely fails and the pain shows up later as reclaim or an OOM kill (Section 1.8). Mode 2 enforces strict accounting.
- **The VMM bridge.** You've done this yourself: guest RAM is a big `mmap()` in your VMM, so a guest-physical address is just an offset into that region. The kernel builds the same kind of map for every process, one page at a time.

## 1.2 A process's address space

### The concept

A process's address space is mostly empty. It contains a handful of **regions** (code, heap, stack, libraries, memory-mapped files), each with its own permissions and its own **backing**: where the data comes from when a page is first touched.

- **Anonymous** memory (heap, stack) has no file behind it; its first touch gets a zeroed page.
- **File-backed** memory is filled from a file, through the OS's **page cache** (its in-RAM cache of file contents).

Reserving a region and backing it with RAM are separate steps. Creating a region only records "addresses X to Y are valid, with these permissions". Frames arrive one page at a time, on first touch. Windows makes this split explicit (`VirtualAlloc` with reserve vs. commit); Linux does it implicitly.

![Figure 1.2: x86-64 user and kernel address space layout](../figures/fig-1-2-address-space.svg)

*Figure 1.2. The user half differs per process; the kernel half is the same in every process and is usable only in kernel mode. The stack and mmap area grow down, the heap grows up.*

The **kernel half** is mapped into every process, so a system call doesn't switch page tables. (Since the Meltdown CPU bug, x86 may unmap most of it while in user mode: this is **PTI**, page-table isolation. Nice to know.)

### In Linux

- `struct mm_struct` (one per process: the address space; holds the root page-table pointer and the list of regions).
- `struct vm_area_struct` (a **VMA**: one contiguous region with uniform permissions and backing, e.g. "this 8 MB is the stack, read-write, anonymous").
- `mmap_lock` (the per-process reader/writer lock protecting the VMA list; `mmap()`/`munmap()` take it for writing).
- The kernel's **direct map** maps all physical RAM at a fixed offset in the kernel half. That's how kernel code reads any frame through a plain pointer.

`mmap()` only creates a VMA. It allocates no frames and writes no page-table entries. Anonymous first touch page-faults and gets a zeroed page. `cat /proc/self/maps` lists the VMAs of a process, one per line.

## 1.3 How a virtual address is split

### The concept

A page table is a tree, and each level is indexed by a slice of the address bits. The arithmetic, for x86-64 or arm64 with 4 KB pages:

1. A page is 4 KB = 2¹², so the low **12 bits** are the offset in the page.
2. A page-table entry is 8 bytes. One table is itself a 4 KB page, so it holds 4096 / 8 = **512 entries**, which takes **9 bits** to index.
3. Four levels × 9 bits + 12 = **48 bits** of virtual address = 256 TB. Half (128 TB) is user space, half kernel.
4. Bits 63–48 must all copy bit 47 (**canonical** addresses). Anything else faults. This is the "hole" in Figure 1.2.

![Figure 1.3: 48-bit virtual address split into four 9-bit indices and a 12-bit offset](../figures/fig-1-3-va-bit-split.svg)

*Figure 1.3. Memorise the 9-9-9-9-12 split. Linux, x86 and arm64 name the four levels differently; the bits are the same.*

Variations:

- **5-level paging (x86 LA57):** a fifth 9-bit level gives 57-bit addresses (128 PB).
- **Bigger pages (arm64 granules):** the page size can be 4 KB, 16 KB or 64 KB. Bigger pages mean fewer TLB misses and faults, but more memory wasted in partly used pages. Apple silicon (iOS, macOS) uses 16 KB pages.

### In Linux

- Linux names the levels PGD → P4D → PUD → PMD → PTE. With 4 levels, the **P4D** level is "folded" away at build time.
- On arm64 the page size is a kernel build option, so one kernel binary has one page size.
- **16 KB pages on Android (likely interview topic).** Android 15 made the platform page-size-agnostic, so a device can ship a 16 KB-page arm64 kernel. Since 1 Nov 2025, Google Play requires new apps and updates targeting Android 15+ to support 16 KB pages: native `.so` files must have their ELF segments aligned to 16 KB (`-Wl,-z,max-page-size=16384`), and code must not hard-code 4096. Google reports about 3% faster app launch on average (up to 30%), ~4.5% lower launch power and ~8% faster boot, paid for with somewhat more memory ([Android blog](https://android-developers.googleblog.com/2025/05/prepare-play-apps-for-devices-with-16kb-page-size.html)). Say why: fewer faults, fewer TLB misses, smaller page tables, cheaper per-page bookkeeping.

## 1.4 The page-table walk

### The concept

**Why multi-level.** A flat table for 48 bits needs 2³⁶ entries × 8 bytes = 512 GB per process. A tree needs tables only for the parts of the address space in use: a small process needs a handful of 4 KB tables.

**The walk.** On a TLB miss, hardware does this (the OS only writes the tables):

1. Read the root table's address from a CPU register.
2. Index the top table with bits 47–39; the entry gives the physical address of the next table.
3. Repeat with bits 38–30, then 29–21, then 20–12.
4. The last entry (the **PTE**, page-table entry) gives the frame. Add the 12-bit offset.

If any entry along the way is "not present", the walk stops and the CPU raises a page fault.

![Figure 1.4: four-level page-table walk from CR3/TTBR0 to the 4 KB frame](../figures/fig-1-4-page-table-walk.svg)

*Figure 1.4. Four dependent memory reads per miss. A huge-page entry at PMD level (2 MB) or PUD level (1 GB) ends the walk early.*

**What's in an entry.** The next table's physical address, plus flags: present, writable, user-accessible, accessed, dirty, no-execute. The CPU sets **accessed** when the page is used and **dirty** when it's written. Reclaim reads the accessed bits to find cold pages, and the dirty bit to know which file pages must be written back before they can be dropped.

### In Linux

| | x86-64 | arm64 |
| --- | --- | --- |
| Root register | One `CR3`; kernel in the upper half | `TTBR0_EL1` (user), `TTBR1_EL1` (kernel), picked by the top address bits |
| Base page sizes | 4 KB; huge 2 MB and 1 GB | 4, 16 or 64 KB, fixed at build time |
| TLB tag | PCID (12 bits) | ASID (8 or 16 bits) |
| TLB shootdown | IPI to the other CPUs | Broadcast `TLBI ... IS` instructions; no IPI |

On a context switch, the kernel just loads the new process's root into `CR3` / `TTBR0_EL1`.

**The VMM bridge: two-dimensional walks.** In a VM, a guest virtual address goes through the guest's page tables to a guest-physical address, then through **EPT** (x86) or **stage-2** tables (arm64) to a host-physical one. Every guest table read itself needs a host walk, so a TLB miss can cost up to 24 memory reads: (4 + 1) × (4 + 1) − 1. That's why huge pages matter so much for guest RAM.

## 1.5 The TLB, ASIDs and shootdowns

### The concept

The **TLB** (translation lookaside buffer) is a small per-CPU cache of recent translations: page number → frame + permissions. A hit costs about nothing; a miss costs a walk.

```mermaid
flowchart LR
    A["CPU issues virtual address"] --> B{"TLB hit?"}
    B -- "yes (common)" --> C["Frame + offset → access RAM/cache"]
    B -- "no" --> D["Hardware walks page tables<br/>(up to 4 reads)"]
    D --> E{"Entry present and<br/>permissions OK?"}
    E -- "yes" --> F["Fill TLB"] --> C
    E -- "no" --> G["Page-fault exception<br/>→ kernel (Section 1.6)"]
```

*Figure 1.5. The fast path is a TLB hit. The kernel runs only when the walk fails.*

**Context switches.** A TLB entry is valid only for one address space. Without tags, switching processes means flushing the whole TLB. **PCIDs** (x86) and **ASIDs** (arm64) tag each entry with an address-space ID, so entries from several processes coexist and a switch needs no flush.

**Shootdowns.** The TLB is not kept coherent by hardware. When the OS removes or downgrades a mapping (unmap, change protection, move a page, evict it, copy-on-write), other CPUs running the same process may still cache the old translation. The OS must invalidate it everywhere before the frame is reused:

- **x86:** send an IPI (inter-processor interrupt) to each CPU that may cache it; each one flushes locally. The initiator waits.
- **arm64:** a broadcast `TLBI` instruction plus a barrier invalidates on all CPUs in hardware.

Interview angle: shootdowns are why unmapping memory in a big multithreaded process is slow, and why batching unmaps matters.

### In Linux

- Linux tracks which CPUs have run each address space (`mm_cpumask()`) and only interrupts those.
- **The VMM bridge:** KVM's **MMU notifiers** are a shootdown for EPT/stage-2. When the host changes a page-table entry behind guest RAM (reclaim, moving a page, merging into a huge page), the notifier tells KVM to zap the matching guest mapping, so the guest can't keep using a stale frame.

## 1.6 Page faults

### The concept

A **page fault** is the exception the CPU raises when a translation fails: no entry, or an entry that forbids the access (e.g. a write to a read-only page). Most faults are normal: they're how the OS fills mappings lazily. This is **demand paging**.

The OS's question for every fault: *is this access allowed by the region?* If yes, make the mapping and retry the instruction. If no, signal the process.

```mermaid
flowchart LR
    F["Page fault<br/>at address A"] --> V{"A region<br/>covers A?"}
    V -- "no" --> SEGV["SIGSEGV<br/>(SEGV_MAPERR)"]
    V -- "yes" --> P{"Region allows<br/>this access?"}
    P -- "no" --> SEGV2["SIGSEGV<br/>(SEGV_ACCERR)"]
    P -- "yes" --> PTE{"What is<br/>in the PTE?"}
    PTE -- "empty,<br/>anonymous" --> Z["Demand-zero:<br/>zeroed page (minor)"]
    PTE -- "empty,<br/>file-backed" --> FC{"In page<br/>cache?"}
    FC -- "yes" --> MIN["Map it (minor)"]
    FC -- "no" --> IO["Read from flash (major)"]
    PTE -- "swap entry" --> SW["Swap in from<br/>compressed RAM or disk"]
    PTE -- "read-only,<br/>write fault" --> COW["Copy-on-write"]
```

*Figure 1.6. Every legal fault ends with a new PTE and the instruction retried. The two SIGSEGV exits are the only "real" errors.*

**The cases, one by one:**

- **Demand-zero (anonymous first touch).** The first *read* of an untouched anonymous page can map a single shared, read-only **zero page**. The first *write* allocates a fresh frame, zeroes it (so no data leaks from its previous owner), and maps it writable. No I/O: a minor fault.
- **Copy-on-write (CoW).** `fork()` doesn't copy memory. It copies page tables and marks every private writable page read-only in *both* processes. The first write by either one faults; the OS sees "region writable, PTE read-only" and copies that one page.
- **File-backed.** The OS looks up the file offset in the page cache. If the page is there (another process or an earlier read loaded it), it's mapped: a minor fault. If not, the OS starts a read, usually with **readahead** of neighbouring pages, and the task sleeps: a major fault.
- **Swap-in.** When the OS evicts an anonymous page, it leaves a not-present PTE whose bits record where the page went. The fault reads it back.
- **Bad access.** No region, or the access breaks the region's permissions: **SIGSEGV**. Touching a file mapping past the end of the file gives **SIGBUS**.

![Figure 1.7: copy-on-write before and after a write by the child](../figures/fig-1-7-copy-on-write.svg)

*Figure 1.7. fork() is cheap because copying is deferred to the first write, page by page. Private file mappings (`MAP_PRIVATE`) use the same trick.*

**Minor vs. major.** A **minor fault** needs no I/O (zero-fill, CoW, page already cached): a few microseconds. A **major fault** waits for storage: hundreds of microseconds to milliseconds. Windows calls these soft and hard faults. Latency-critical threads avoid faults entirely by pre-faulting and locking their memory (`mlock()`, `MAP_POPULATE`).

**Faults inside the kernel.** When the kernel touches a user address on a process's behalf (copying a `read()` buffer, say), that access can fault too. It's handled like a user fault; if the address is bad, the system call returns an error instead of crashing the kernel.

### In Linux

The code path, top to bottom:

```text
CPU exception
└─ arch handler: exc_page_fault() → do_user_addr_fault()  (x86) / do_page_fault()  (arm64)
   ├─ find the VMA, under a per-VMA lock (fallback: mmap_lock)
   └─ handle_mm_fault()
      └─ handle_pte_fault()
         ├─ do_anonymous_page()   first touch of anonymous memory
         ├─ do_fault()            file-backed: page cache, readahead, maybe I/O
         ├─ do_swap_page()        PTE holds a swap entry: bring the page back
         └─ do_wp_page()          write to a read-only PTE: copy-on-write
```

The names worth knowing:

- `handle_mm_fault()` (the architecture-independent fault handler; every CPU's fault code calls it, and so does KVM when it needs a host page for the guest).
- `do_anonymous_page()` (handles the first touch of anonymous memory).
- `do_fault()` (handles file-backed faults through the page cache).
- `do_swap_page()` (reads a swapped-out page back in).
- `do_wp_page()` (handles a write to a write-protected page: copy-on-write).
- `copy_from_user()` (copies data from a user pointer into the kernel, safely). If it faults on a bad address, the **exception table** redirects execution to fix-up code and the call returns `-EFAULT`. A fault on a bad *kernel* address is an **oops**.

**Locking.** Before Linux 6.4, every fault took `mmap_lock` for reading, so one thread calling `mmap()` stalled faults in all other threads. Per-VMA locks now let most faults lock only their own VMA ([LWN](https://lwn.net/Articles/937943)).

**Measure it:** `/usr/bin/time -v` and `perf stat -e major-faults` count faults.

**The VMM bridge.** When a guest touches guest RAM with no EPT/stage-2 entry yet, KVM handles the exit in the kernel: it converts the guest-physical address to your VMM's host virtual address (via the memslot you registered), faults that host page in through `handle_mm_fault()` if needed, and installs the EPT/stage-2 entry. Your VMM never sees it. Because the host side is an ordinary user-memory fault, everything in this chapter (swap, huge pages, userfaultfd) applies to guest RAM unchanged.

## 1.7 Getting physical memory

### The concept

The OS needs two kinds of allocator:

- **A frame allocator** hands out physical frames, singly or as contiguous blocks. The classic design is the **buddy allocator**: free blocks come in power-of-two sizes; splitting a block makes two "buddies", and freeing a block merges it with its buddy if that one is free too. Merging is cheap because a block's buddy address is just its own address with one bit flipped.
- **An object allocator** carves pages into small fixed-size objects (a 64-byte struct, a 512-byte buffer). The classic design is the **slab allocator** (from Solaris; Linux, FreeBSD and others use variants): one cache per object size, with per-CPU free lists so most allocations take no lock.

**Fragmentation.** After a while free memory is scattered in small pieces, and a large contiguous block (2 MB, or a 16 MB camera buffer) is hard to find. Two fixes: **compaction** (move movable pages together to rebuild large free blocks) and **reservation** (set a region aside at boot for big buffers).

**Allocation context matters.** An allocation that may sleep can wait for the OS to free memory. One made in an interrupt handler or while holding a spinlock can't sleep, so it must succeed from what's free right now, or fail.

### In Linux

- **Buddy allocator:** one free list per **order** 0 to 10 (4 KB to 4 MB). Order-0 requests come from fast per-CPU lists. Chapter 11 has a working model.
- **CMA** (contiguous memory allocator) reserves a region at boot for big contiguous buffers (camera, display, codecs) and lends it to movable pages until a driver claims it; then those pages are moved out.
- `kmalloc()` (allocates small, physically contiguous kernel objects from the slab allocator).
- `vmalloc()` (allocates large, virtually contiguous kernel memory built from scattered frames; slower, needs page-table setup).
- `struct folio` (one or more physically contiguous pages managed as a unit; modern mm code passes folios, older code `struct page`, the per-frame descriptor). Nice to know.

**GFP flags** ("get free pages") tell the allocator what it may do to satisfy a request:

- `GFP_KERNEL` (may sleep, so it may reclaim and do I/O; the normal choice in process context).
- `GFP_ATOMIC` (never sleeps and may dip into emergency reserves; for interrupt handlers and code holding a spinlock; fails more often).

Interview angle: "why can't you use `GFP_KERNEL` in an interrupt handler?" It may sleep to reclaim, and interrupt context can't sleep.

## 1.8 Reclaim: what happens when memory runs low

### The concept

Free memory is wasted memory, so an OS fills RAM with cached file data and process pages. When free memory runs low, **reclaim** (page replacement) takes frames back. What each kind of page costs to evict:

- **Clean file page** (unmodified file data): just drop it; a later fault re-reads it. Cheapest.
- **Dirty file page:** write it back to the file first.
- **Anonymous page:** no file to fall back on, so it needs **swap**: a place to park it. On a phone that's compressed RAM, because flash is slow and wears out.
- **Kernel caches** (e.g. cached directory lookups): freed by asking each cache to shrink.

**Which page to evict.** The ideal victim is the page used furthest in the future (Belady's optimal, which needs a crystal ball). Real OSes approximate **LRU** (least recently used) with the hardware **accessed bit**. The textbook form is the **clock** (second-chance) algorithm: sweep pages in a circle; if the accessed bit is set, clear it and move on; if it's clear, evict. A page touched since the last sweep survives.

**When to reclaim.** Reclaiming only when an allocation fails would stall that allocation. So the OS keeps a reserve: a background thread starts freeing pages when free memory drops below a threshold, and stops once it's comfortably above it. If the background thread falls behind, the allocating task must reclaim itself, and stalls.

**When reclaim fails.** If the working sets of all running programs exceed RAM, the system **thrashes**: it spends its time evicting pages that are needed again immediately. The only real fix is to kill something. Who chooses matters:

- **Desktop/server Linux:** the kernel's **OOM killer** picks the biggest process.
- **Android:** a user-space daemon (lmkd) kills apps by priority band, cached background apps first, the foreground app last.
- **iOS:** historically no disk swap at all; it compresses memory, and the kernel's Jetsam mechanism kills apps by priority band.

The phone designs act on **pressure** (how much time tasks lose waiting for memory), not on free memory, which is often low on a perfectly healthy system.

### In Linux

#### Watermarks, kswapd and direct reclaim

Each memory zone has three thresholds: **high**, **low** and **min**. **kswapd** is a per-node kernel thread that reclaims in the background.

![Figure 1.8: zone watermarks and the reclaim escalation ladder](../figures/fig-1-8-watermarks.svg)

*Figure 1.8. Stay between low and high: kswapd keeps up and nobody waits. Direct reclaim below min is where users feel stalls.*

1. Free drops below **low**: the allocation succeeds but wakes kswapd.
2. kswapd reclaims until free is back above **high**.
3. If allocations outrun kswapd and free drops below **min**, a normal allocation does **direct reclaim**: the allocating task reclaims (and compacts) itself, and stalls.
4. If repeated reclaim makes no progress, the kernel calls the **OOM killer**.

Knobs ([vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html)):

- `vm.watermark_scale_factor`: the gap between watermarks. Default 10 = 0.1% of memory; maximum 3000. Raising it wakes kswapd earlier, spending free memory to avoid direct-reclaim stalls.
- `vm.swappiness`: 0–200, default 60. It weighs swapping anonymous pages against dropping file pages; at 100 they count as equal cost. With zram, swapping is cheaper than re-reading flash, so values above 100 are reasonable on a device.

#### Choosing what to evict: LRU and MGLRU

- **Classic LRU:** two lists per type (anonymous, file): **active** and **inactive**. Pages start inactive; a page seen accessed again is promoted to active. Reclaim evicts from the tail of inactive. It's the clock idea with two hands.
- **MGLRU** (multi-gen LRU, Linux 6.1) replaces the two lists with several numbered **generations**. Aging walks page tables in batches to clear accessed bits (cheaper than checking page by page), and eviction takes the oldest generation. `lru_gen/min_ttl_ms` protects the working set of the last N ms; if it can't, it calls the OOM killer, trading a kill for a frozen UI ([docs](https://docs.kernel.org/admin-guide/mm/multigen_lru.html)). Android's GKI kernels build it in and switch it on by default (`CONFIG_LRU_GEN_ENABLED=y`).
- **Shrinkers** are the callbacks kernel caches (dentries, inodes) register so reclaim can ask them to free objects.

#### zram

**zram** is a compressed block device in RAM, used as swap. Swapping out a page compresses it into RAM (the docs assume roughly 2:1), so you trade CPU time for memory, with no flash wear and no slow I/O ([docs](https://docs.kernel.org/admin-guide/blockdev/zram.html)). It is Android's standard swap.

#### PSI: measuring the pain

**PSI** (pressure stall information) measures the share of time tasks spent stalled waiting for memory (also CPU and I/O).

- `some`: at least one task was stalled.
- `full`: all non-idle tasks were stalled at once: no useful work happened.

Read `/proc/pressure/memory`, or register a trigger and `poll()` it ([docs](https://docs.kernel.org/accounting/psi.html)). Notice the trigger format: stall threshold and window, both in microseconds.

File: [`code/c/psi_monitor.c`](../code/c/psi_monitor.c)

```c
/* Core of the trigger: register once, then poll() for POLLPRI. */
const char trig[] = "some 150000 1000000";   /* 150 ms stall in any 1 s window */
struct pollfd pfd = { .fd = open("/proc/pressure/memory", O_RDWR | O_NONBLOCK),
                      .events = POLLPRI };
write(pfd.fd, trig, strlen(trig) + 1);
while (poll(&pfd, 1, -1) > 0) {
	if (pfd.revents & POLLERR) break;                /* event source gone */
	if (pfd.revents & POLLPRI) shed_load_or_kill();  /* pressure! */
}
```

Windows can be 500 ms to 10 s. An unprivileged monitor (without `CAP_SYS_RESOURCE`) must use a window that is a multiple of 2 s; the 1 s window above returns `EINVAL` unprivileged.

**Android's lmkd** is the reference design: it sits on PSI triggers and kills by priority band. It replaced an in-kernel low-memory killer, removed in Linux 4.12 ([AOSP](https://source.android.com/docs/core/perf/lmkd)).

#### The OOM killer

When reclaim fails, the OOM killer picks the task with the highest **badness**: roughly its resident memory + swap + page tables, shifted by `/proc/<pid>/oom_score_adj` (−1000 to 1000; −1000 exempts the task). It sends SIGKILL and lets the victim's memory free up. On a device, reaching the kernel OOM killer means the user-space killer was too slow.

## 1.9 cgroup memory controls

### The concept

A machine running many apps needs per-group budgets, not only a global one: cap what background work may use, and protect what the foreground app needs. The general tools are a **hard limit** (exceed it and the group must free memory or be killed), a **soft limit** (exceed it and the group is slowed down by reclaim), and a **protection** (memory below this level is reclaimed from others first).

### In Linux

A **cgroup** (control group) is a set of processes that share resource limits. cgroup v2 memory files ([docs](https://docs.kernel.org/admin-guide/cgroup-v2.html)):

- `memory.max`: hard limit. Above it the group reclaims; if that fails, the OOM killer runs *inside the group*.
- `memory.high`: soft limit. Above it the group's tasks are throttled into heavy reclaim, but never OOM-killed. The preferred control.
- `memory.low`: best-effort protection: the group's memory below this is reclaimed only if nothing else can be.
- `memory.min`: hard protection: never reclaimed below this.
- `memory.reclaim`: write a size to reclaim that much proactively.
- `memory.oom.group`: on OOM, kill the whole group together (e.g. an app and its helpers).
- `memory.pressure`: PSI for this group alone.

Interview angle: "how would you keep the foreground app responsive?" Protect it with `memory.low`, cap background groups with `memory.high`, watch per-group PSI, and kill from user space before the kernel has to.

## 1.10 Huge pages

### The concept

A **huge page** is mapped by a higher-level entry: one entry one level up covers 2 MB (with 4 KB base pages) instead of 512 separate PTEs. One TLB entry then covers 2 MB, and the walk is one level shorter.

The trade-offs:

- **Win:** far fewer TLB misses for large, densely used memory (databases, model weights, guest RAM).
- **Cost: finding 2 MB of contiguous free RAM**, which may mean compaction at fault time (a latency spike).
- **Cost: bloat.** A mostly empty huge page still occupies 2 MB.

Two styles: **explicit** (the program asks for huge pages from a reserved pool) or **transparent** (the OS uses them automatically when it can).

### In Linux

- **hugetlbfs** is the explicit, pre-reserved pool.
- **THP** (transparent huge pages) uses huge pages for anonymous and shmem memory automatically. Modes are `always`, `madvise` (only regions marked with `madvise(MADV_HUGEPAGE)`) and `never`. `khugepaged` merges small pages into huge ones in the background ([docs](https://docs.kernel.org/admin-guide/mm/transhuge.html)).
- PMD size depends on the base page: 2 MB with 4 KB, 32 MB with 16 KB, 512 MB with 64 KB.
- **mTHP** (multi-size THP, anonymous memory since 6.8) allocates in-between sizes from 16 KB up, still mapped with ordinary PTEs. Each size is switched on separately in `/sys/kernel/mm/transparent_hugepage/hugepages-<size>kB/enabled`. A 64 KB folio is far easier to find than 2 MB and wastes less, yet cuts faults on dense memory by 16× ([LWN](https://lwn.net/Articles/954094/)).
- **arm64 contiguous PTEs (6.9):** when 16 aligned 4 KB PTEs map one physically contiguous 64 KB run, the kernel sets the arm64 **contiguous bit** and the TLB can cache the run as one entry ([LWN](https://lwn.net/Articles/955575/)). mTHP + contiguous PTEs is the "huge pages for phones" story: most of the TLB win, at a size compaction can actually deliver.
![Figure 1.10: the same 64 KB mapped with 4 KB pages, 16 KB pages, and a 64 KB mTHP folio with the contiguous bit](../figures/fig-1-10-mapping-sizes.svg)

*Figure 1.10. Bigger mapping units cut faults and TLB entries. The 64 KB mTHP case keeps 4 KB PTEs (so it works with 4 KB-page apps) yet costs one fault and one TLB entry.*

- **Large folios in the page cache:** file systems can cache files in multi-page folios too, so file mappings (e.g. model weights) get the same benefit. Nice to know.

**The VMM bridge.** Backing guest RAM with huge pages shortens the 2D walk (Section 1.4), and it only pays off when both levels use them: a 2 MB guest page on top of 4 KB host pages still needs 4 KB TLB entries.

## 1.11 Pinning pages

### The concept

Normally the OS may move, swap or reclaim any user page, because it can fix the page table afterwards. A device doing **DMA** (direct memory access: the device reads and writes RAM by physical address) holds the physical address itself, and no page table will tell it the page moved. So memory used for DMA must be **pinned**: guaranteed to stay at the same frame and stay resident until unpinned.

The cost: a pinned page can't be moved, compacted, swapped or reclaimed. Pin a lot and you defeat overcommit and fragment memory.

### In Linux

- `pin_user_pages()` (takes a user address range, faults pages in if needed, and pins them so they can't be moved or freed; the DMA-safe variant of `get_user_pages()`) ([docs](https://docs.kernel.org/core-api/pin_user_pages.html)).
- `FOLL_LONGTERM`: for pins with no bounded lifetime, such as VFIO device passthrough or RDMA. The kernel first moves the page out of CMA and movable areas, because a long-term-pinned page can never move.
- That's why VFIO passthrough pins all guest RAM and defeats memory overcommit for that VM.

## 1.12 userfaultfd: page faults handled in user space

### The concept

Normally the kernel decides what goes into a page on a fault: zeroes, file data, or a swapped-out copy. **User-space paging** lets a program make that decision itself. The program registers a range of memory; when a thread touches a missing page there, the faulting thread sleeps, a handler thread in the same program gets a message, produces the page contents from wherever it likes (a file, a network, a decompressor, a garbage collector), and hands the page to the OS, which installs it and wakes the faulting thread.

The idea is old: Mach's **external pagers** let a user-space server supply pages for a memory object. It's useful whenever the data for a page isn't in any file the kernel knows how to read:

- **Lazy loading.** Start a program or VM before its memory is loaded; fetch each page on first touch. Firecracker uses this to restore a microVM from a snapshot in milliseconds, then pages guest RAM in on demand ([docs](https://github.com/firecracker-microvm/firecracker/blob/main/docs/snapshotting/handling-page-faults-on-snapshot-resume.md)).
- **Garbage collection.** Android's ART runtime uses it in its concurrent mark-compact GC (shipped through the updatable ART module since the Android 13 era, on kernels with userfaultfd). While the heap is being compacted, an app thread that touches a page not yet compacted faults; the page is compacted on demand and installed. That replaces a read barrier (an extra check on every object load) with a fault on each page's first touch.
- **Live snapshots.** Write-protect a range; each first write to a page traps, so the handler can copy the page's old contents before letting the write proceed.

```mermaid
sequenceDiagram
    participant T as Faulting thread<br/>(app thread or vCPU)
    participant K as Kernel
    participant H as Handler thread
    participant S as Backing store<br/>(snapshot file, network,<br/>GC from-space)
    T->>K: touches a registered page<br/>that has no contents yet
    K-->>H: fault message: address
    Note over T,K: faulting thread sleeps in the kernel
    H->>S: get the data for that page
    S-->>H: page contents
    H->>K: install page (UFFDIO_COPY)
    K->>K: map page, wake faulting thread
    K-->>T: access retried, succeeds
```

*Figure 1.9. The kernel still owns the page tables; user space only decides what goes into the page. A vCPU touching guest RAM fits the same picture, because the host side is an ordinary fault on the VMM's guest-RAM mapping (Section 1.6).*

### In Linux

**userfaultfd** is a file descriptor (`uffd`) for a registered memory range. The handler `read()`s fault messages from it and resolves them with ioctls ([docs](https://docs.kernel.org/admin-guide/mm/userfaultfd.html)).

| Mode | Fires when | Resolve with | Used for |
| --- | --- | --- | --- |
| Missing | The page has no mapping | `UFFDIO_COPY`, `UFFDIO_ZEROPAGE` | Lazy loading, snapshot restore, ART's GC |
| Minor | Page is in the page cache but not mapped (shmem, hugetlbfs) | `UFFDIO_CONTINUE` | Lazy mapping of shared memory whose contents already exist |
| Write-protect | A write hits a protected page | `UFFDIO_WRITEPROTECT` | Live snapshots, recording which pages a program writes |

The demo: each first touch of a registered page blocks until the handler thread fills it with `UFFDIO_COPY`.

File: [`code/c/uffd_demo.c`](../code/c/uffd_demo.c)

```c
/* Setup (main thread): create the fd, handshake, register a range. */
int uffd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK);
struct uffdio_api api = { .api = UFFD_API };
ioctl(uffd, UFFDIO_API, &api);
char *area = mmap(NULL, n * psz, PROT_READ | PROT_WRITE,
		  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
struct uffdio_register reg = {
	.range = { .start = (unsigned long)area, .len = n * psz },
	.mode  = UFFDIO_REGISTER_MODE_MISSING,
};
ioctl(uffd, UFFDIO_REGISTER, &reg);
/* ...start the handler thread, then touch area[i * psz]: each first touch blocks. */

/* Handler thread: one loop iteration per fault. */
struct uffd_msg msg;
poll(&(struct pollfd){ .fd = uffd, .events = POLLIN }, 1, -1);
read(uffd, &msg, sizeof(msg));                 /* msg.event == UFFD_EVENT_PAGEFAULT */
fill_page_from_snapshot(src, msg.arg.pagefault.address);
struct uffdio_copy copy = {
	.dst = msg.arg.pagefault.address & ~(psz - 1),
	.src = (unsigned long)src,
	.len = psz,
};
ioctl(uffd, UFFDIO_COPY, &copy);               /* install page + wake the faulter */
```

The full program fills page *i* with the letter 'A' + *i* and prints `page 0 starts with 'A'` through `page 3 starts with 'D'`.

- **Who handles the fault.** Usually a separate handler thread, as above. With the `UFFD_FEATURE_SIGBUS` option the faulting thread gets a SIGBUS instead and resolves the fault itself.
- **If the handler dies, the faulting threads hang.** A lazy-loading VMM must treat its fault handler as critical: a crashed handler leaves vCPUs stuck in the kernel.
- **Security:** with the default `vm.unprivileged_userfaultfd=0`, an unprivileged process can only catch faults taken in user mode. Catching kernel-mode faults needs `CAP_SYS_PTRACE`, because stalling the kernel mid-`copy_from_user()` widens race windows for exploits.

## 1.13 What changes on a consumer device

- **Latency, not throughput, is the goal.** Direct reclaim and major faults on the UI thread are dropped frames; the device budget is RAM and battery, not throughput.
- **Bigger mapping units:** 16 KB base pages (Section 1.3) and mTHP with contiguous PTEs (Section 1.10) instead of 2 MB THP.
- **The biggest tenant is often model weights.** Map them read-only from flash (`mmap()` of the file): clean file pages can be dropped under pressure and re-read later, with no swap. Compressed swap (zram), pressure-driven user-space killing and CMA cover the rest (Sections 1.7–1.8).

How to talk about this as a VMM engineer: "Guest RAM is just a big anonymous mapping to the host. EPT/stage-2 faults land in the same `handle_mm_fault()` as any process fault, huge pages shorten the two-level walk, passthrough pins pages, and userfaultfd lets the VMM supply pages lazily, e.g. on snapshot restore. On a device the same machinery is tuned for latency: compressed swap, pressure signals and a user-space killer."

## Self-test

1. Name four things virtual memory buys you over using physical addresses directly.
   <details><summary>Answer</summary>Isolation between processes; a uniform layout regardless of where frames are; lazy allocation (and overcommit); sharing frames between processes; the freedom to swap, compress or move pages without the program noticing.</details>
2. Why does a 4 KB-page, 4-level table use exactly 9 bits per level?
   <details><summary>Answer</summary>A table is one 4 KB page of 8-byte entries = 512 entries = 2⁹. Four levels × 9 + 12 offset bits = 48-bit addresses.</details>
3. Why not one flat page table?
   <details><summary>Answer</summary>For 48 bits it would need 2³⁶ entries × 8 B = 512 GB per process. A tree only allocates tables for the regions actually in use.</details>
4. What does an ASID/PCID buy you?
   <details><summary>Answer</summary>TLB entries are tagged with an address-space ID, so switching processes doesn't need a full TLB flush; entries of several processes coexist.</details>
5. What is a TLB shootdown, and how do x86 and arm64 differ?
   <details><summary>Answer</summary>Invalidating a stale translation on every CPU that may cache it, after a mapping is removed or downgraded. x86 sends IPIs and waits; arm64 uses broadcast TLBI instructions in hardware.</details>
6. Walk the first write to freshly `mmap()`ed anonymous memory in Linux.
   <details><summary>Answer</summary>TLB miss → walk finds no PTE → page fault → find VMA (per-VMA lock) → permissions OK → handle_mm_fault → do_anonymous_page allocates a zeroed page (may enter reclaim), charges the memcg, sets the PTE → return, the instruction retries. Minor fault: no I/O.</details>
7. After `fork()`, the child writes to a heap page. What happens?
   <details><summary>Answer</summary>The PTE is read-only (fork made both copies read-only) but the region is writable, so the kernel treats it as copy-on-write: allocate a new frame, copy, map it writable in the child, flush the stale TLB entry.</details>
8. Minor vs. major fault? Give one of each.
   <details><summary>Answer</summary>Minor: resolved without I/O (demand-zero, CoW, page already in page cache). Major: waits for storage (first read of an uncached file page, swap-in from disk).</details>
9. When do you get SIGSEGV vs. SIGBUS?
   <details><summary>Answer</summary>SIGSEGV: no region at the address (MAPERR) or the access violates its permissions (ACCERR). SIGBUS: e.g. touching a file mapping beyond the end of the file.</details>
10. How does the clock algorithm approximate LRU?
    <details><summary>Answer</summary>Sweep pages in a circle. If a page's accessed bit is set, clear it and skip (second chance); if it's clear, the page hasn't been used since the last sweep, so evict it.</details>
11. Why is a clean file page cheaper to evict than an anonymous page?
    <details><summary>Answer</summary>The clean page can be dropped and re-read from its file later. An anonymous page has no file behind it, so it must be written to swap (compressed RAM on a phone) first.</details>
12. kswapd or direct reclaim: which hurts latency, and when does each run?
    <details><summary>Answer</summary>Direct reclaim. kswapd runs in the background, woken below the low watermark and stopping above high. Direct reclaim runs in the allocating task itself when free memory is below min, so that task stalls.</details>
13. Why do phones decide kills from user space on pressure signals rather than letting the kernel OOM killer run?
    <details><summary>Answer</summary>User space knows app priority (foreground, visible, cached), and pressure (time lost to stalls) shows trouble before memory is truly exhausted. The kernel OOM killer fires only after reclaim has failed, when the UI has already frozen, and it picks by size rather than importance.</details>
14. PSI `some` vs. `full`?
    <details><summary>Answer</summary>some: at least one task stalled on memory. full: every non-idle task stalled at once, so no productive work happened.</details>
15. Why use `memory.high` rather than `memory.max` for a background app group?
    <details><summary>Answer</summary>memory.high throttles the group with reclaim but never OOM-kills; memory.max is a hard wall that triggers OOM inside the group.</details>
16. Name the costs of huge pages.
    <details><summary>Answer</summary>Finding 2 MB of contiguous free memory (compaction stalls at fault time) and bloat: a mostly empty huge page still occupies 2 MB.</details>
17. Why must DMA buffers be pinned, and why can't a long-term-pinned page stay in CMA?
    <details><summary>Answer</summary>The device uses the physical address directly, so the page must not move or be evicted. CMA must be able to move its borrowed pages out to hand out contiguous ranges, so the kernel moves the page out of CMA before a FOLL_LONGTERM pin.</details>
18. Give two non-obvious uses of userfaultfd, and what happens if the handler thread crashes.
    <details><summary>Answer</summary>Lazy loading, e.g. restoring a VM snapshot and paging guest RAM in on first touch (Firecracker); Android ART's concurrent compacting GC, which compacts a page on first touch instead of using a read barrier; live snapshots with write-protect mode. If the handler dies, threads faulting on registered pages hang in the kernel.</details>
19. Why move a phone to 16 KB pages or 64 KB mTHP instead of 2 MB THP, and what breaks with 16 KB pages?
    <details><summary>Answer</summary>Each fault, TLB entry and page-table entry covers 4–16× more memory, so launches and boot get faster, while 16–64 KB runs are still easy to find without heavy compaction and waste far less than 2 MB. What breaks: native code that hard-codes 4096 or ships ELF segments aligned to 4 KB; memory use also rises a little from partly used pages.</details>
