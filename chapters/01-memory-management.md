# Chapter 1: Memory management

> **Why it matters:** Memory is P0 for both roles. Expect "what happens when a process touches a new page?", "how does a phone survive low memory?" and follow-ups from your migration work (dirty tracking, postcopy). On a device, memory is the scarcest resource, and memory stalls are what users notice as jank.

## At a glance

- **Virtual memory** gives every process its own private address space. The **MMU** (memory management unit, the CPU hardware that translates addresses) turns each virtual address into a physical one on every access, using per-process **page tables**.
- Memory is managed in **pages**: 4 KB chunks of virtual space. A **frame** is a 4 KB chunk of physical RAM. Mapping is per page, so the low 12 bits (the offset) pass through translation unchanged.
- **A 48-bit address = 4 × 9-bit indices + a 12-bit offset.** A 4 KB table holds 512 eight-byte entries, so each level eats 9 bits. x86-64 and arm64 with 4 KB pages use the same split.
- **The page-table walk** reads up to 4 entries in memory (one per level). Multi-level tables exist because most of the address space is empty, and empty regions need no tables.
- **The TLB** caches recent translations, so most accesses skip the walk. **ASIDs/PCIDs** tag entries with a process ID, so a context switch needn't flush the TLB. Changing a mapping other CPUs may cache needs a **TLB shootdown**.
- **A page fault** is how the kernel fills mappings lazily, not an error. Four ways to fix one: zero-fill (anonymous), copy-on-write, read from the page cache or file, swap in. No valid VMA or wrong permissions means **SIGSEGV**.
- **Minor fault** = fixed without I/O (microseconds). **Major fault** = waits for storage (milliseconds). A major fault on a UI thread is a dropped frame.
- **Watermarks drive reclaim:** below *low*, kswapd reclaims in the background; below *min*, the allocating task reclaims itself and stalls (direct reclaim); when reclaim fails, the **OOM killer** kills something.
- **PSI** measures time lost to memory stalls. Phones act on PSI in user space (Android's lmkd kills by app priority) before the kernel's OOM killer has to. Anonymous memory is swapped to **zram**, compressed RAM.
- **cgroup v2** sets per-group memory limits and protections: `memory.max` (hard limit, OOM inside the group), `memory.high` (throttle), `memory.low`/`memory.min` (protection).
- **Huge pages** (2 MB) cut TLB misses but cost compaction and waste memory. Live migration splits them for dirty tracking. **Pinned pages** (for DMA) can never move or be reclaimed.
- **userfaultfd** hands page faults to a user-space thread, which is how postcopy live migration fetches guest pages on demand.

![Figure 1.1: virtual pages of two processes mapped to physical frames](../figures/fig-1-1-virtual-to-physical.svg)

*Figure 1.1. The whole chapter in one picture. Each process's pages map to arbitrary frames; a library frame is shared; an untouched page has no frame until it faults; a swapped-out page lives on zram or flash.*

## 1.1 Virtual memory and physical memory

**Physical memory** is the RAM chips, addressed by **physical addresses** from 0 up to the RAM size. **Virtual memory** is the address space a program sees: every pointer in your C code is a **virtual address**. The CPU translates each virtual address to a physical one, on every load, store and instruction fetch.

Why have both:

- **Isolation.** Each process gets its own translation, so process A can't even name process B's memory. The kernel's memory is marked kernel-only.
- **A simple, large view.** Every process sees the same tidy layout (code at the bottom, stack at the top), regardless of where its frames actually sit in RAM.
- **Laziness.** `mmap()` of 1 GB costs nothing until pages are touched. Frames are assigned on first use (Section 1.6), which is what makes overcommit possible.
- **Sharing.** Two processes can map the same frame: shared libraries, shared memory, the page cache of a file.
- **Moving memory behind a program's back.** The kernel can swap a page out, compress it, or migrate it to another frame, then fix the mapping. The program never notices.

**Translation is per page.** RAM is split into 4 KB **frames**, and the virtual space into 4 KB **pages**. A page maps to one frame, or to nothing. The low 12 bits of an address (the offset inside the page) are copied unchanged; only the page number is translated.

**The VMM bridge.** You've done this yourself: guest RAM is a big `mmap()` in your VMM, so a guest-physical address is just an offset into that region. The kernel builds the same kind of map for every process, one page at a time.

## 1.2 A process's address space

A process's address space is mostly empty. It contains a handful of **regions** (code, heap, stack, libraries, mmaps), each with its own permissions.

![Figure 1.2: x86-64 user and kernel address space layout](../figures/fig-1-2-address-space.svg)

*Figure 1.2. The user half differs per process; the kernel half is the same in every process and is usable only in kernel mode. The stack and mmap area grow down, the heap grows up.*

- The **kernel half** is mapped into every process, so a system call doesn't switch page tables. (Since Meltdown, x86 may unmap most of it while in user mode: this is **PTI**, page-table isolation. Nice to know.)
- The kernel's **direct map** maps all physical RAM at a fixed offset. That's how kernel code reads any frame through a plain pointer.
- `cat /proc/self/maps` lists the regions of a process. Each line is one VMA.

The kernel structures:

- `struct mm_struct` (one per process: the address space; holds the root page table pointer and the list of VMAs).
- `struct vm_area_struct` (a **VMA**: one contiguous range of the address space with uniform permissions and backing, e.g. "this 8 MB is the stack, read-write, anonymous").
- `mmap_lock` (the per-process reader/writer lock protecting the VMA list; `mmap()`/`munmap()` take it for writing).

`mmap()` only creates a VMA. It allocates no frames and writes no page-table entries. Frames arrive on first touch, through page faults.

**Anonymous** memory (heap, stack, `MAP_ANONYMOUS`) has no file behind it; its first touch gets a zeroed page. **File-backed** memory is filled from the file through the **page cache** (the kernel's in-RAM cache of file contents).

## 1.3 How a virtual address is split

The arithmetic, for x86-64 or arm64 with 4 KB pages:

1. A page is 4 KB = 2¹², so the low **12 bits** are the offset in the page.
2. A page-table entry is 8 bytes. One table is itself a 4 KB page, so it holds 4096 / 8 = **512 entries**, which takes **9 bits** to index.
3. Four levels × 9 bits + 12 = **48 bits** of virtual address = 256 TB. Half (128 TB) is user space, half kernel.
4. Bits 63–48 must all copy bit 47 (**canonical** addresses). Anything else faults. This is the "hole" in Figure 1.2.

![Figure 1.3: 48-bit virtual address split into four 9-bit indices and a 12-bit offset](../figures/fig-1-3-va-bit-split.svg)

*Figure 1.3. Memorise the 9-9-9-9-12 split. Linux, x86 and arm64 name the four levels differently; the bits are the same.*

Variations, briefly:

- **5-level paging (x86 LA57):** a fifth 9-bit level gives 57-bit addresses (128 PB). Linux calls the extra level the **P4D**; with 4 levels it is "folded" away at build time.
- **arm64 granules:** the page size is a build-time choice of 4 KB, 16 KB or 64 KB. Bigger pages mean fewer TLB misses and faults, but more memory wasted in partly used pages. Apple silicon uses 16 KB pages, and Android added 16 KB support in Android 15.

## 1.4 The page-table walk

**Why multi-level.** A flat table for 48 bits needs 2³⁶ entries × 8 bytes = 512 GB per process. A tree needs tables only for the parts of the address space in use: a small process needs a handful of 4 KB tables.

**The walk.** On a TLB miss, hardware does this (the kernel only writes the tables):

1. Read the root: **CR3** on x86 (one register for both halves), **TTBR0_EL1** on arm64 for user addresses (**TTBR1_EL1** for kernel addresses).
2. Index the top table with bits 47–39; the entry gives the physical address of the next table.
3. Repeat with bits 38–30, then 29–21, then 20–12.
4. The last entry (the **PTE**, page-table entry) gives the frame. Add the 12-bit offset.

If any entry along the way is "not present", the walk stops and the CPU raises a page fault.

![Figure 1.4: four-level page-table walk from CR3/TTBR0 to the 4 KB frame](../figures/fig-1-4-page-table-walk.svg)

*Figure 1.4. Four dependent memory reads per miss. A huge-page entry at PMD level (2 MB) or PUD level (1 GB) ends the walk early.*

**What's in an entry.** The next table's physical address, plus flags: present, writable, user-accessible, accessed, dirty, no-execute. The CPU sets **accessed** when the page is used and **dirty** when it's written. Reclaim reads the accessed bits to find cold pages; dirty-page tracking for migration ultimately rests on the dirty bit or on write-protection faults.

| | x86-64 | arm64 |
| --- | --- | --- |
| Root register | One `CR3`; kernel in the upper half | `TTBR0_EL1` (user), `TTBR1_EL1` (kernel), picked by the top address bits |
| Base page sizes | 4 KB; huge 2 MB and 1 GB | 4, 16 or 64 KB, fixed at build time |
| TLB tag | PCID (12 bits) | ASID (8 or 16 bits) |
| TLB shootdown | IPI to the other CPUs | Broadcast `TLBI ... IS` instructions; no IPI |

**The VMM bridge: two-dimensional walks.** In a VM, a guest virtual address goes through the guest's page tables to a guest-physical address, then through **EPT** (x86) or **stage-2** tables (arm64) to a host-physical one. Every guest table read itself needs a host walk, so a TLB miss can cost up to 24 memory reads: (4 + 1) × (4 + 1) − 1. That's why huge pages matter so much for guest RAM.

## 1.5 The TLB, ASIDs and shootdowns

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

**Context switches.** A TLB entry is valid only for one address space. Without tags, switching processes means flushing the whole TLB. **PCIDs** (x86) and **ASIDs** (arm64) tag each entry with an address-space ID, so entries from several processes coexist and a switch needs no flush. (Nice to know: Linux keeps only a few PCIDs live per CPU and recycles them; arm64 uses generation-based ASID rollover.)

**Shootdowns.** When the kernel removes or downgrades a mapping (`munmap()`, `mprotect()`, page migration, reclaim, copy-on-write), other CPUs running the same process may still cache the old translation. The kernel must invalidate it everywhere before the frame is reused:

- **x86:** send an IPI (inter-processor interrupt) to each CPU in the process's CPU mask; each one flushes locally. The initiator waits.
- **arm64:** a broadcast `TLBI` instruction plus a barrier invalidates on all CPUs in hardware.

Interview angle: shootdowns are why `munmap()` on a big multithreaded process is slow, and why batching unmaps matters. In KVM, the host's **MMU notifiers** play the same role for EPT/stage-2: when the host changes a PTE behind guest RAM (reclaim, migration, THP collapse), KVM zaps the matching guest mapping.

## 1.6 Page faults

A **page fault** is the exception the CPU raises when a translation fails: no entry, or an entry that forbids the access (e.g. a write to a read-only page). Most faults are normal: they're how the kernel fills mappings lazily.

The kernel's question for every fault: *is this access allowed by the VMA?* If yes, make the mapping and retry the instruction. If no, signal the process.

```mermaid
flowchart LR
    F["Page fault<br/>at address A"] --> V{"VMA<br/>covers A?"}
    V -- "no" --> SEGV["SIGSEGV<br/>(SEGV_MAPERR)"]
    V -- "yes" --> P{"VMA allows<br/>this access?"}
    P -- "no" --> SEGV2["SIGSEGV<br/>(SEGV_ACCERR)"]
    P -- "yes" --> PTE{"What is<br/>in the PTE?"}
    PTE -- "empty,<br/>anonymous" --> Z["Demand-zero:<br/>zeroed page (minor)"]
    PTE -- "empty,<br/>file-backed" --> FC{"In page<br/>cache?"}
    FC -- "yes" --> MIN["Map it (minor)"]
    FC -- "no" --> IO["Read from flash (major)"]
    PTE -- "swap entry" --> SW["Swap in from zram<br/>or disk"]
    PTE -- "read-only,<br/>write fault" --> COW["Copy-on-write"]
```

*Figure 1.6. Every legal fault ends with a new PTE and the instruction retried. The two SIGSEGV exits are the only "real" errors.*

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

### The cases, one by one

**Demand-zero (anonymous first touch).** The first *read* of an untouched anonymous page maps a single, shared, read-only **zero page**. The first *write* allocates a fresh frame, zeroes it, and maps it writable. No I/O: a minor fault.

**Copy-on-write (CoW).** `fork()` doesn't copy memory. It copies page tables and marks every private writable page read-only in *both* processes. The first write by either one faults; the kernel sees "VMA writable, PTE read-only" and copies.

![Figure 1.7: copy-on-write before and after a write by the child](../figures/fig-1-7-copy-on-write.svg)

*Figure 1.7. fork() is cheap because copying is deferred to the first write, page by page. Private file mappings (`MAP_PRIVATE`) use the same trick.*

**File-backed.** The kernel looks up the file offset in the page cache. If the page is there (because another process or an earlier read loaded it), it's mapped: a minor fault. If not, the kernel starts a read, usually with **readahead** of neighbouring pages, and the task sleeps: a major fault.

**Swap-in.** When reclaim swaps out an anonymous page, it replaces the PTE with a **swap entry** (a not-present PTE whose bits record where the page went). The fault reads it back from zram or disk.

**Bad access.** No VMA, or the access breaks the VMA's permissions: the kernel sends **SIGSEGV**. Touching a file mapping past the end of the file gives **SIGBUS**.

**Minor vs. major.** A **minor fault** needs no I/O (zero-fill, CoW, page already cached): a few microseconds. A **major fault** waits for storage: hundreds of microseconds to milliseconds. `/usr/bin/time -v` and `perf stat -e major-faults` count them. Latency-critical threads avoid faults entirely with `mlock()` / `MAP_POPULATE` (pre-fault and keep resident).

**Faults inside the kernel.** When the kernel itself touches a user address and faults, for example inside `copy_from_user()` (copies data from a user pointer into the kernel, safely), the fault is handled normally. If the address is bad, the **exception table** redirects execution to fix-up code, and the call returns `-EFAULT` instead of crashing. A fault on a bad *kernel* address is an **oops**.

**Locking.** Before Linux 6.4, every fault took `mmap_lock` for reading, so one thread calling `mmap()` stalled faults in all other threads. Per-VMA locks now let most faults lock only their own VMA ([LWN](https://lwn.net/Articles/937943)).

**The VMM bridge.** When a guest touches guest RAM with no EPT/stage-2 entry yet, KVM handles the exit in the kernel: it converts the guest-physical address to your VMM's host virtual address (via the memslot you registered), faults that host page in through `handle_mm_fault()` if needed, and installs the EPT/stage-2 entry. Your VMM never sees it. That's also why userfaultfd works for postcopy (Section 1.12): the host-side fault is an ordinary user-memory fault.

## 1.7 Getting physical memory

- **Buddy allocator:** physical frames come in power-of-two blocks, with one free list per **order** 0 to 10 (4 KB to 4 MB). Freeing merges a block with its "buddy" back into a bigger one. Order-0 requests come from fast per-CPU lists. Chapter 11 has a working model.
- **Fragmentation and CMA:** after a while, free memory is scattered and a 2 MB block is hard to find. **Compaction** migrates movable pages to rebuild large blocks. **CMA** (contiguous memory allocator) reserves a region at boot for big contiguous buffers (camera, display, codecs) and lends it to movable pages until a driver claims it.
- `kmalloc()` (allocates small, physically contiguous kernel objects from the **slab** allocator, which carves pages into fixed-size objects).
- `vmalloc()` (allocates large, virtually contiguous kernel memory built from scattered frames; slower, needs page-table setup).
- `struct folio` (one or more physically contiguous pages managed as a unit; modern mm code passes folios, older code `struct page`, the per-frame descriptor). Nice to know.

**GFP flags** ("get free pages") tell the allocator what it may do to satisfy a request:

- `GFP_KERNEL` (may sleep, so it may reclaim and do I/O; the normal choice in process context).
- `GFP_ATOMIC` (never sleeps and may dip below the min watermark; for interrupt handlers and code holding a spinlock; fails more often).

Interview angle: "why can't you use `GFP_KERNEL` in an interrupt handler?" It may sleep to reclaim, and interrupt context can't sleep.

## 1.8 Reclaim: what happens when memory runs low

Free memory is wasted memory, so Linux fills RAM with page cache and anonymous pages. When free memory runs low, **reclaim** takes frames back. What each kind of page costs:

- **Clean file page** (unmodified file data): just drop it; a later fault re-reads it. Cheapest.
- **Dirty file page:** write it back to the file first.
- **Anonymous page:** no file to fall back on, so it needs swap. On a device that means **zram**.
- **Kernel caches** (dentries, inodes): freed by **shrinker** callbacks.

### Watermarks, kswapd and direct reclaim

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

### Choosing what to evict: LRU and MGLRU

Reclaim wants the pages least likely to be used again. Linux approximates **LRU** (least recently used) with the hardware **accessed bit**:

- **Classic LRU:** two lists per type (anonymous, file): **active** and **inactive**. Pages start inactive; a page seen accessed again is promoted to active. Reclaim evicts from the tail of inactive, giving recently referenced pages a second chance.
- **MGLRU** (multi-gen LRU, Linux 6.1) replaces the two lists with several numbered **generations**. Aging walks page tables in batches to clear accessed bits (cheaper than checking page by page), and eviction takes the oldest generation. `lru_gen/min_ttl_ms` protects the working set of the last N ms; if it can't, it calls the OOM killer, trading a kill for a frozen UI ([docs](https://docs.kernel.org/admin-guide/mm/multigen_lru.html)).

### zram

**zram** is a compressed block device in RAM, used as swap. Swapping out a page compresses it into RAM (the docs assume roughly 2:1), so you trade CPU time for memory, with no flash wear and no slow I/O ([docs](https://docs.kernel.org/admin-guide/blockdev/zram.html)). Every Android phone uses it.

### PSI: measuring the pain

**PSI** (pressure stall information) measures the share of time tasks spent stalled waiting for memory (also CPU and I/O). That is what users feel, unlike "free memory", which is often low on a perfectly healthy system.

- `some`: at least one task was stalled.
- `full`: all non-idle tasks were stalled at once: no useful work happened.

Read `/proc/pressure/memory`, or register a trigger and `poll()` it ([docs](https://docs.kernel.org/accounting/psi.html)). Notice the trigger format: stall threshold and window, both in microseconds.

File: [`code/c/psi_monitor.c`](../code/c/psi_monitor.c)

```c
/* PSI trigger: wake when memory stalls exceed 150 ms in any 1 s window. */
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	const char trig[] = "some 150000 1000000";      /* stall us, window us */
	struct pollfd pfd;

	pfd.fd = open("/proc/pressure/memory", O_RDWR | O_NONBLOCK);
	if (pfd.fd < 0) { perror("open"); return 1; }
	pfd.events = POLLPRI;

	if (write(pfd.fd, trig, strlen(trig) + 1) < 0) { perror("write"); return 1; }

	for (;;) {
		int n = poll(&pfd, 1, 2000);

		if (n < 0) { perror("poll"); return 1; }
		if (n == 0) { puts("no pressure in 2 s"); break; }
		if (pfd.revents & POLLERR) { puts("event source gone"); break; }
		if (pfd.revents & POLLPRI)
			puts("memory pressure: pick a victim or shed load");
	}
	return 0;
}
```

Windows can be 500 ms to 10 s. An unprivileged monitor (without `CAP_SYS_RESOURCE`) must use a window that is a multiple of 2 s; the 1 s window above returns `EINVAL` unprivileged.

**Android's lmkd** is the reference design: a user-space daemon on PSI triggers that kills apps by priority band (cached background apps first, the foreground app last). It replaced an in-kernel low-memory killer, removed in Linux 4.12 ([AOSP](https://source.android.com/docs/core/perf/lmkd)).

### The OOM killer

When reclaim fails, the OOM killer picks the task with the highest **badness**: roughly its resident memory + swap + page tables, shifted by `/proc/<pid>/oom_score_adj` (−1000 to 1000; −1000 exempts the task). It sends SIGKILL and lets the victim's memory free up. On a device, reaching the kernel OOM killer means the user-space killer was too slow.

## 1.9 cgroup memory controls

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

A **huge page** is mapped by a higher-level entry: a PMD entry covering 2 MB (with 4 KB base pages) instead of 512 PTEs. One TLB entry then covers 2 MB, and the walk is one level shorter.

- **THP** (transparent huge pages) uses huge pages for anonymous and shmem memory automatically. Modes are `always`, `madvise` (only regions marked with `madvise(MADV_HUGEPAGE)`) and `never`. `khugepaged` merges small pages into huge ones in the background ([docs](https://docs.kernel.org/admin-guide/mm/transhuge.html)).
- PMD size depends on the base page: 2 MB with 4 KB, 32 MB with 16 KB, 512 MB with 64 KB.
- **mTHP** (multi-size THP, 6.8) allocates in-between sizes like 16–64 KB, still mapped with PTEs. It cuts fault counts; on arm64 the contiguous-PTE hint lets one TLB entry cover the whole run.
- Costs: compaction stalls at fault time, and **bloat** when a mostly empty huge page stays resident.

**The VMM bridge.** Huge pages for guest RAM shorten the 2D walk (Section 1.4). But dirty tracking at 2 MB granularity is useless for migration (one written byte resends 2 MB), so KVM splits huge mappings into 4 KB ones when dirty logging starts.

## 1.11 Pinning pages

Normally the kernel may move, swap or reclaim any user page. A device doing **DMA** (direct memory access: the device reads/writes RAM by physical address) needs the frame to stay put.

- `pin_user_pages()` (takes a user address range, faults pages in if needed, and pins them so they can't be migrated or freed; the "DMA-safe" variant of `get_user_pages()`) ([docs](https://docs.kernel.org/core-api/pin_user_pages.html)).
- `FOLL_LONGTERM`: for pins with no bounded lifetime, such as VFIO device passthrough or RDMA. The kernel first migrates the page out of CMA and movable areas, because a long-term-pinned page can never move.
- A pinned page can't be migrated, compacted, swapped or reclaimed. That's why VFIO passthrough pins all guest RAM and defeats memory overcommit.

## 1.12 userfaultfd

**userfaultfd** lets a user-space thread handle page faults for a registered memory range. The faulting thread sleeps in the kernel; a handler thread reads a message from the `uffd` file descriptor, supplies the page with an ioctl, and the faulting thread wakes ([docs](https://docs.kernel.org/admin-guide/mm/userfaultfd.html)).

| Mode | Fires when | Resolve with | Used for |
| --- | --- | --- | --- |
| Missing | The page has no mapping | `UFFDIO_COPY`, `UFFDIO_ZEROPAGE` | Postcopy migration |
| Minor | Page is in the page cache but not mapped (shmem, hugetlbfs) | `UFFDIO_CONTINUE` | Postcopy over shared memory |
| Write-protect | A write hits a protected page | `UFFDIO_WRITEPROTECT` | Snapshots, user-space dirty tracking |

**Postcopy live migration**, the flow you know from the VMM side:

```mermaid
sequenceDiagram
    participant G as vCPU thread (guest)
    participant K as Host kernel
    participant H as VMM fault thread
    participant S as Source host
    G->>K: touches guest page not yet copied
    K->>K: EPT miss → host fault on guest-RAM VMA<br/>(registered with uffd, missing mode)
    K-->>H: uffd message: fault address
    Note over G,K: vCPU thread sleeps in the kernel
    H->>S: request that page
    S-->>H: page contents
    H->>K: ioctl(UFFDIO_COPY)
    K->>K: install page, wake faulting thread
    K-->>G: guest continues
```

*Figure 1.9. KVM needed no postcopy-specific code: a guest fault becomes an ordinary host fault on guest RAM, and userfaultfd hands it to your VMM.*

The demo: each first touch of a registered page blocks until the handler thread fills it with `UFFDIO_COPY`.

File: [`code/c/uffd_demo.c`](../code/c/uffd_demo.c)

```c
/* userfaultfd demo: resolve missing-page faults from user space. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static long page_size;

static void *fault_handler(void *arg)
{
	int uffd = (int)(long)arg;
	char *src = mmap(NULL, page_size, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int served = 0;

	for (;;) {
		struct pollfd pfd = { .fd = uffd, .events = POLLIN };
		struct uffd_msg msg;

		if (poll(&pfd, 1, -1) < 0)
			break;
		if (read(uffd, &msg, sizeof(msg)) != sizeof(msg))
			continue;
		if (msg.event != UFFD_EVENT_PAGEFAULT)
			continue;

		/* "Fetch" the page. A postcopy destination asks the source here. */
		memset(src, 'A' + served++, page_size);

		struct uffdio_copy copy = {
			.dst = msg.arg.pagefault.address & ~(page_size - 1),
			.src = (unsigned long)src,
			.len = page_size,
		};
		/* Atomically installs the page and wakes the faulting thread. */
		if (ioctl(uffd, UFFDIO_COPY, &copy) < 0)
			perror("UFFDIO_COPY");
	}
	return NULL;
}

int main(void)
{
	const int npages = 4;
	pthread_t thr;

	page_size = sysconf(_SC_PAGESIZE);

	int uffd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK);
	if (uffd < 0) { perror("userfaultfd"); return 1; }

	struct uffdio_api api = { .api = UFFD_API };
	if (ioctl(uffd, UFFDIO_API, &api) < 0) { perror("UFFDIO_API"); return 1; }

	char *area = mmap(NULL, npages * page_size, PROT_READ | PROT_WRITE,
			  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	struct uffdio_register reg = {
		.range = { .start = (unsigned long)area, .len = npages * page_size },
		.mode = UFFDIO_REGISTER_MODE_MISSING,
	};
	if (ioctl(uffd, UFFDIO_REGISTER, &reg) < 0) { perror("REGISTER"); return 1; }

	pthread_create(&thr, NULL, fault_handler, (void *)(long)uffd);

	for (int i = 0; i < npages; i++)        /* each first touch faults */
		printf("page %d starts with '%c'\n", i, area[i * page_size]);
	return 0;
}
```

Output: `page 0 starts with 'A'` through `page 3 starts with 'D'`.

- **Write-protect mode as dirty tracking:** protect a range, and every first write to a page traps to your handler, which records it and unprotects. It's the user-space analogue of KVM write-protecting stage-2/EPT for `KVM_GET_DIRTY_LOG`.
- **Security:** with the default `vm.unprivileged_userfaultfd=0`, an unprivileged process can only catch faults taken in user mode. Catching kernel-mode faults needs `CAP_SYS_PTRACE`, because stalling the kernel mid-`copy_from_user()` widens race windows for exploits.

## 1.13 What changes on a consumer device

- **Swap is zram,** always. There's no disk to swap to, and flash wear rules out flash swap.
- **User space kills first.** A PSI-driven killer like lmkd ends background apps by priority; the kernel OOM killer is the last resort.
- **The goal is latency, not throughput:** no dropped frames, fast app resume, battery life. Direct reclaim and major faults on the UI thread are the enemies.
- **Big contiguous buffers** (camera, display, codecs) come from CMA; mTHP cuts fault and TLB overhead.
- **The biggest tenant is often model weights.** Map them read-only from flash (`mmap()` of the file): clean file pages can be dropped under pressure and re-read later, with no swap needed.

How to talk about this as a VMM engineer: "Guest RAM is just a big anonymous VMA to the host. I've worked the layers on top of this path: EPT faults land in `handle_mm_fault()`, dirty logging write-protects or uses the dirty bit, postcopy rides userfaultfd, passthrough pins pages. On a device the same machinery is tuned for latency: zram, PSI and a user-space killer."

## Self-test

1. Why does a 4 KB-page, 4-level table use exactly 9 bits per level?
   <details><summary>Answer</summary>A table is one 4 KB page of 8-byte entries = 512 entries = 2⁹. Four levels × 9 + 12 offset bits = 48-bit addresses.</details>
2. Why not one flat page table?
   <details><summary>Answer</summary>For 48 bits it would need 2³⁶ entries × 8 B = 512 GB per process. A tree only allocates tables for the regions actually in use.</details>
3. What does an ASID/PCID buy you?
   <details><summary>Answer</summary>TLB entries are tagged with an address-space ID, so switching processes doesn't need a full TLB flush; entries of several processes coexist.</details>
4. What is a TLB shootdown, and how do x86 and arm64 differ?
   <details><summary>Answer</summary>Invalidating a stale translation on every CPU that may cache it, after a mapping is removed or downgraded. x86 sends IPIs and waits; arm64 uses broadcast TLBI instructions in hardware.</details>
5. Walk the first write to freshly `mmap()`ed anonymous memory.
   <details><summary>Answer</summary>TLB miss → walk finds no PTE → page fault → find VMA (per-VMA lock) → permissions OK → handle_mm_fault → do_anonymous_page allocates a zeroed page (may enter reclaim), charges the memcg, sets the PTE → return, the instruction retries. Minor fault: no I/O.</details>
6. After `fork()`, the child writes to a heap page. What happens?
   <details><summary>Answer</summary>The PTE is read-only (fork made both copies read-only) but the VMA is writable, so the kernel treats it as copy-on-write: do_wp_page allocates a new frame, copies, maps it writable in the child, flushes the TLB entry.</details>
7. Minor vs. major fault? Give one of each.
   <details><summary>Answer</summary>Minor: resolved without I/O (demand-zero, CoW, page already in page cache). Major: waits for storage (first read of an uncached file page, swap-in from disk).</details>
8. When do you get SIGSEGV vs. SIGBUS?
   <details><summary>Answer</summary>SIGSEGV: no VMA at the address (MAPERR) or the access violates VMA permissions (ACCERR). SIGBUS: e.g. touching a file mapping beyond the end of the file.</details>
9. kswapd or direct reclaim: which hurts latency, and when does each run?
   <details><summary>Answer</summary>Direct reclaim. kswapd runs in the background, woken below the low watermark and stopping above high. Direct reclaim runs in the allocating task itself when free memory is below min, so that task stalls.</details>
10. PSI `some` vs. `full`?
    <details><summary>Answer</summary>some: at least one task stalled on memory. full: every non-idle task stalled at once, so no productive work happened.</details>
11. Why use `memory.high` rather than `memory.max` for a background app group?
    <details><summary>Answer</summary>memory.high throttles the group with reclaim but never OOM-kills; memory.max is a hard wall that triggers OOM inside the group.</details>
12. Why does KVM split huge pages when dirty logging starts?
    <details><summary>Answer</summary>Dirty tracking works per mapping; at 2 MB granularity one write marks 2 MB dirty and forces resending it. Splitting to 4 KB keeps the dirty set small.</details>
13. Which ioctl resolves a postcopy fault, and why did KVM need no changes?
    <details><summary>Answer</summary>UFFDIO_COPY (UFFDIO_CONTINUE for minor faults on shared memory). A guest access to an uncopied page becomes a normal host fault on the guest-RAM VMA, which userfaultfd intercepts.</details>
14. Why can't a long-term-pinned page stay in CMA?
    <details><summary>Answer</summary>A pin makes the page unmovable, and CMA must be able to evict pages to hand out contiguous ranges. The kernel migrates it out before pinning with FOLL_LONGTERM.</details>
