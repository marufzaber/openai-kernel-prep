# Chapter 1: Memory management

> **Why it matters:** Both roles (Operating Systems Engineer and the Linux Kernel role) treat memory as a core topic. Expect "what happens when a program touches memory it has never touched before?" and "how does a phone keep working when RAM runs out?". On a phone, RAM is the scarcest resource: it costs money and battery, and apps compete for it. When the system has to wait for memory, users see stutter: animation frames that arrive late, often called "jank".

## At a glance

Read this as a story. Each bold word is defined in the same sentence, collected in **Key terms** below, and explained in full in the section shown in brackets.

**Every program gets its own pretend memory.** The number stored in a C pointer is a **virtual address**: an address in a private, imaginary memory that belongs to that one running program (a **process**). The RAM chips have their own numbering, called **physical addresses**. A piece of hardware inside the CPU, the **MMU** (memory management unit), translates each virtual address into a physical one on every memory access. It uses a lookup structure the operating system (OS) builds for each process, called the **page table**. So two programs can both use address `0x1000` and still touch different RAM. (1.1)

**Translation works in fixed-size chunks.** The OS doesn't map byte by byte, because one table entry per byte would take more memory than the memory itself. It maps **pages**, which are 4 KB blocks of virtual memory, onto **frames**, which are 4 KB blocks of physical RAM: one table entry per 4,096 bytes. A page can point at any frame, or at nothing yet. (1.1 to 1.3)

**Looking up a translation is slow, so the CPU caches the answers.** The page table is a tree with four levels. Translating one address means reading four entries from memory, one per level; this lookup is the **page-table walk**. The CPU keeps recent answers in a small cache called the **TLB** (translation lookaside buffer), so most accesses skip the walk. When the OS changes a mapping, it has to erase old copies of it from the TLB of every CPU core, because the hardware doesn't do that by itself. That clean-up, called a **TLB shootdown**, is slow, because the other cores have to be interrupted and waited for. (1.3 to 1.5)

**Memory is handed out lazily, and the page fault is the mechanism.** When a program asks for 1 GB, the OS only writes down "this range is yours". It gives no RAM yet, because programs often reserve far more than they ever touch. The first time the program touches a page in that range, the CPU can't translate the address. It stops the program and hands control to the OS. That event is a **page fault**. The OS finds a free frame, maps it, and lets the program carry on as if nothing happened. Handing out memory this way, one page at a time on first touch, is called **demand paging**, and it happens thousands of times a second.

A fault the OS fixes without touching storage takes microseconds; that's a **minor fault**. A fault that must wait for flash or disk takes up to milliseconds, because storage is thousands of times slower than RAM; that's a **major fault**, and it can make a UI miss a frame. A fault at an address the program doesn't own is a real bug. The program then gets a **segmentation fault** and usually dies. (1.6)

**When RAM fills up, the OS takes pages back.** Unused RAM is wasted RAM, so the OS fills it with copies of file data it has read. When a program needs more memory and little is free, the OS **reclaims** memory: it picks pages nobody has used recently and frees their frames. A page that is just a copy of a file can be dropped and read again later. A page of program data, such as heap or stack, exists nowhere else. It has to be saved to **swap** first: a storage area for evicted program data. Phones swap into compressed RAM rather than to flash. (1.8)

**When reclaim can't keep up, something gets killed.** Sometimes the running programs together need more memory than exists. The OS then spends its time evicting pages that are needed again a moment later. This is **thrashing**, and the only real fix is to kill a process. Phones don't wait for that. They measure **memory pressure**, the share of time programs spend stalled waiting for memory. A user-space service then kills background apps first, well before the kernel's last-resort **OOM killer** ("out of memory" killer) has to act. (1.8, 1.9)

**Bigger pages make translation cheaper, at a price.** A **huge page** (2 MB on x86 and arm64 with 4 KB pages) is mapped by a single table entry, so one TLB entry covers 512 times more memory. The price is that the OS must find 2 MB of free RAM in one piece, and any unused part of it is wasted. Phones take a middle path: 16 KB pages, or 64 KB chunks. (1.3, 1.10)

**Some memory must never move.** Normally the OS can move or evict any page, and then quietly fix the page table. Some devices read and write RAM themselves by physical address; this is **DMA** (direct memory access). Nobody can tell such a device that a page moved. So the OS **pins** that memory: it promises the page stays in the same frame until released. (1.11)

**A program can supply its own pages.** With user-space paging, a fault in a registered range wakes up a thread of your own program, and that thread fills in the page. That is how a VM snapshot can start running before its RAM has been loaded. (1.12)

### Key terms

**Concepts (any OS):**

- **Process**: a running program. It has its own private memory (its **address space**) and one or more threads.
- **Virtual address**: the address a program uses. It means something only inside that process.
- **Physical address**: the actual location in the RAM chips. Only the hardware and the OS kernel deal in these.
- **MMU** (memory management unit): the CPU hardware that translates virtual addresses to physical ones on every access, using the page table.
- **Page / frame**: a 4 KB block of virtual memory (page) and a 4 KB block of physical RAM (frame). The OS maps pages to frames.
- **Page table**: a per-process tree of tables, built by the OS and read by the MMU, saying which frame each page maps to.
- **Page-table entry (PTE)**: one slot in the last level of the tree. It holds a frame number plus permission bits (for example "writable").
- **Page-table walk**: the hardware's lookup that reads one entry per level of the tree to translate one address.
- **TLB** (translation lookaside buffer): a small per-core cache of recent translations. It exists so that most accesses don't need a walk.
- **TLB shootdown**: removing a stale translation from the TLBs of all cores after the OS changes a mapping. It's needed because hardware doesn't keep TLBs in sync.
- **Page fault**: the CPU stopping an instruction because it couldn't translate the address, and handing control to the OS to fix the mapping (or kill the program).
- **Demand paging**: giving a program RAM only when it first touches a page, using page faults.
- **Minor / major fault**: a fault fixed without I/O (microseconds) versus one that waits for storage (milliseconds).
- **Segmentation fault** (`SIGSEGV`): the signal a program gets when it touches an address it doesn't own, or accesses memory in a forbidden way.
- **Anonymous memory**: memory with no file behind it (heap, stack). It starts as zeros.
- **File-backed memory**: memory whose contents come from a file, such as program code or an `mmap()`ed file.
- **Page cache**: the OS's in-RAM copy of file contents. Every reader of a file shares it.
- **Copy-on-write**: sharing a page between two processes until one of them writes it, and only then copying it.
- **Reclaim**: freeing frames that are in use, by dropping or saving the pages in them, when free memory runs low.
- **Swap**: a place to park evicted anonymous pages so their frames can be reused. On phones it is compressed RAM.
- **Thrashing**: the system spending most of its time evicting pages and faulting them straight back in.
- **Memory pressure**: how much time tasks lose waiting for memory. It's a better health signal than "free memory".
- **OOM killer**: the kernel's last resort when memory is exhausted. It picks a process and kills it.
- **Huge page**: a mapping larger than 4 KB (typically 2 MB) made with one table entry, to cut TLB misses.
- **DMA** (direct memory access): a device reading or writing RAM itself, by physical address, without the CPU copying the data.
- **Pinning**: promising that a page stays in the same frame and in RAM, because a device or the kernel holds its physical address.
- **User-space paging**: letting a thread of the program, rather than the kernel, decide what goes into a page on a fault.

**Linux names** (each gets a full explanation in its section):

- **VMA** (virtual memory area): Linux's record of one region of a process's address space, such as "this 8 MB is the stack". (1.2)
- **`handle_mm_fault()`**: the kernel function every page fault on every CPU type goes through. (1.6)
- **kswapd**: a kernel thread that frees memory in the background so allocations don't have to wait. (1.8)
- **zram**: a RAM disk that compresses what's written to it. Phones use it as swap. (1.8)
- **PSI** (pressure stall information): Linux's measurement of memory pressure, readable from a file. (1.8)
- **lmkd** (low memory killer daemon): Android's user-space service that kills apps when pressure rises. (1.8)
- **cgroup** (control group): a group of processes that share resource limits, such as a memory cap. (1.9)
- **userfaultfd**: the Linux interface for user-space paging. (1.12)

![Figure 1.1: virtual pages of two processes mapped to physical frames](../figures/fig-1-1-virtual-to-physical.svg)

*Figure 1.1. The whole chapter in one picture. Each process's pages map to any frame; a library frame is shared by both processes; an untouched page has no frame until it faults; a swapped-out page lives in compressed RAM or flash.*

## 1.1 Virtual memory and physical memory

### The concept

**What it is.** **Physical memory** is the RAM itself, numbered by **physical address** from 0 up to the size of RAM. **Virtual memory** is the private address space each process sees. Every pointer in your program holds a **virtual address**, and the CPU translates it into a physical address on every load, store and instruction fetch.

**Why it exists.** Imagine programs used physical addresses directly. Then a stray pointer in one app could overwrite another app or the kernel. Every program would have to be built for wherever it happened to be loaded in RAM. And the OS could never hand out memory lazily or move it around. Virtual memory fixes all of that:

- **Isolation.** Every address process A uses goes through A's own page table, and that table lists only A's frames. So A has no way even to name process B's memory. The kernel's own memory is mapped too, but marked "kernel only", so the MMU refuses user-mode access to it.
- **A simple, identical layout.** Every process sees the same tidy layout (code near the bottom, stack near the top), wherever its frames actually sit in RAM, because the table can point any page at any frame. A program can therefore be linked to run at a fixed address.
- **Laziness.** Reserving 1 GB costs nothing until pages are touched, because frames are assigned on first use (section 1.6). This makes **overcommit** possible: promising programs more memory, in total, than the machine has, on the bet that they won't all use it.
- **Sharing.** Two processes can map the same frame. That's how one copy of a shared library, or of a cached file, serves every process.
- **Moving memory behind a program's back.** The OS can save a page elsewhere, compress it, or move it to another frame, and then fix the mapping. The program never notices, because it only ever holds the virtual address, and that stays the same.

**How it works, following one example.** Processes A and B run the same program. Both have a global variable `counter` at virtual address `0x404abc`.

1. **Split the address.** RAM is cut into 4 KB **frames**, and each virtual address space into 4 KB **pages**. The OS maps a whole page onto a whole frame, byte for byte: byte 100 of the page is byte 100 of the frame. A page is 4096 bytes and 4096 = 2¹², so the low 12 bits of an address (here `0xabc`) say which byte inside the page, from 0 to 4095. That is the **offset**. Because a page lands on its frame byte for byte, the offset is the same on both sides and is copied straight across. Only the upper bits (`0x404`), the **page number**, need a lookup to find which frame.
2. **A runs `counter++`.** The MMU looks up page `0x404` in A's page table and finds frame `0x1a2b3`. The frame starts at `0x1a2b3` × 4096 = `0x1a2b3000`, so adding the offset gives physical address `0x1a2b3abc`.
3. **The OS switches to B.** The MMU finds the current page table through one CPU register that holds the table's physical address. So pointing the MMU at B's table is a single register write.
4. **B runs the same instruction with the same address.** B's page table maps page `0x404` to frame `0x0c771`. That's different RAM, so A's `counter` is untouched.

**Why pages, and why 4 KB.** Mapping each byte separately would need one table entry per byte, and an 8-byte entry per byte is more memory than the memory being mapped. Mapping 4 KB chunks needs one entry per 4096 bytes. Bigger chunks would mean even fewer entries, but more waste: a program that needs 100 bytes still gets a whole page. 4 KB is the size x86 chose decades ago and most systems kept; section 1.3 covers bigger ones.

**What it costs.** Every access needs a translation, and the page table lives in RAM, so done naively each access would need several extra memory reads (section 1.4). The TLB (section 1.5) makes it nearly free in the common case. The page tables also take RAM. 1 GB ÷ 4 KB = 262,144 pages, each needing one 8-byte entry: 262,144 × 8 bytes = 2 MB of last-level tables per GB mapped, about 0.2%.

**Other OSes.** Linux, Windows, macOS, iOS and Android all work this way. Small microcontroller real-time OSes often have no MMU at all. They run in one flat physical address space, with at most an **MPU** (memory protection unit) that can fence off a few regions but can't translate addresses.

### In Linux

**Overcommit.**

- **What it is.** Linux lets processes reserve more memory than RAM plus swap, by default.
- **Why.** Programs reserve far more than they touch. Each thread's stack reserves 8 MB on a typical glibc system, because the library can't know how deep a thread will recurse, but most threads use a few KB. A process with 100 threads has reserved 800 MB of stack while touching maybe 1 MB. Refusing every reservation the machine couldn't fully back would turn away programs that would in fact fit.
- **How it's controlled.** The `vm.overcommit_memory` setting has three modes ([docs](https://docs.kernel.org/mm/overcommit-accounting.html)):
  - `0`, the default heuristic mode, refuses only requests that obviously can't fit.
  - `1` never refuses.
  - `2` does strict accounting, against a limit based on swap plus a share of RAM.
- **Example.** On a machine with 8 GB of RAM and no swap, in mode 0, four separate `malloc(4 GB)` calls can all succeed. Mode 0 judges each request on its own, and 4 GB alone could fit in 8 GB. The trouble arrives only when the program writes to all 16 GB, because only writes make the kernel assign frames (section 1.6).
- **What it costs.** The failure shows up late, at the moment of first touch, not at the `malloc()` call. A page fault has no way to return "no memory" to the program, so the kernel must find memory somehow. It reclaims hard, and if that fails the OOM killer ends a process (section 1.8).
- **How you'd notice.** `grep Commit /proc/meminfo` shows `Committed_AS` (how much has been promised in total) next to `CommitLimit` (the limit that mode 2 would enforce).

**The VMM bridge.** You've built this yourself. Guest RAM is one big `mmap()` in your VMM, so a guest-physical address is just an offset into that region: guest-physical address X lives at your mapping's start + X. The kernel builds the same kind of virtual-to-physical map for every process, one page at a time.

## 1.2 A process's address space

### The concept

**What it is.** A process's **address space** is the set of virtual address ranges it is allowed to use. Each range is a **region** with its own permissions (read, write, execute) and its own **backing**: where a page's data comes from the first time it is touched.

**Why it exists.** When a page fault arrives, the OS needs two answers fast. Is this address legal? And if it is, what belongs in the page? The list of regions answers both. Without it, the OS couldn't tell a lazily allocated page from a wild pointer.

The address space is mostly empty. There are 128 TB of possible user addresses (section 1.3 shows where that number comes from), and a typical app uses a few hundred MB of them. The regions you'll find:

- **Text**: the program's machine code, read-only and executable, read from the program file.
- **Data and bss**: global variables. Data holds the ones with initial values, from the file. Bss holds the ones that start at zero, so nothing needs to be stored for them.
- **Heap**: memory from `malloc()`, grown upward as the program needs it.
- **Stack**: function call frames and local variables, one stack per thread.
- **Shared libraries and memory-mapped files**: files placed into memory with `mmap()`.

**Two kinds of backing.**

- **Anonymous** memory (heap, stack, `MAP_ANONYMOUS` mappings) has no file behind it. The first touch of a page gets a page full of zeros: there is no data to load, and zeros guarantee the program can't read whatever the frame's previous owner left there.
- **File-backed** memory is filled from a file, through the OS's **page cache**. The page cache is the OS's in-RAM copy of file contents. It is indexed by file and position in the file, not by process, so everyone who reads the file finds the same cached pages, whether through `read()` or through a mapping. So when ten processes map `libc.so`, its code sits in RAM once.

**Reserving is separate from backing.** Creating a region only records "addresses X to Y are valid, with these permissions, backed by this". Frames arrive one page at a time, on first touch. Follow one call:

1. Your program calls `mmap(NULL, 1 << 30, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)` to get 1 GB of anonymous memory. (`MAP_ANONYMOUS` means no file behind it; `MAP_PRIVATE` means this process's changes are its own and are never shared.)
2. The OS finds an unused 1 GB gap in the address space and records a new region: start, end, read-write, anonymous.
3. It returns the start address. No RAM has been used and no page-table entry written.
4. Each time the program first touches a new 4 KB page, a page fault adds one frame (section 1.6).

**How you'd notice.** `ps -o vsz,rss -p <pid>` shows both sides. **VSZ** (virtual size) is the total size of all regions: it jumps by 1 GB at step 3. **RSS** (resident set size) is how much is actually in RAM: it grows 4 KB per touched page, because each first touch is one fault that adds one 4 KB frame. Windows makes the same split explicit: `VirtualAlloc` has separate "reserve" and "commit" steps.

**The kernel half.** The kernel's own code and data are mapped into the top of *every* process's address space, marked "kernel only". User code that touches them faults, because their page-table entries have the "user may access" flag clear (section 1.4). Why map the kernel into every process at all? A system call or interrupt can arrive while any process is running, and the kernel's code must be reachable the instant it does. If the kernel lived in its own address space, every system call would have to switch page tables twice, which costs time and empties translation caches (section 1.5).

A nice-to-know footnote: in 2018 the **Meltdown** CPU bug let user code read kernel-only memory through speculative execution. On affected x86 CPUs the kernel now unmaps most of its half while user code runs, because memory that isn't mapped can't be read even speculatively. This is **PTI** (page-table isolation). It brings back exactly the cost described above: a page-table switch on every kernel entry and exit.

### In Linux

Three structures describe an address space. These are the names to know:

- **`struct mm_struct`** is the kernel's object for one whole address space; a process has exactly one, shared by all its threads (that sharing is what makes them threads rather than separate processes). It holds the physical address of the root page table and the list of regions. When an interviewer says "the mm", they mean this.
- **`struct vm_area_struct`**, a **VMA** (virtual memory area), is Linux's record of one region: a start and end address, permissions, and what backs it (a file and offset, or anonymous). Every `mmap()` creates or extends a VMA. Every page fault starts by finding the VMA that contains the faulting address. No VMA means the address is invalid.
- **`mmap_lock`** is a per-process reader-writer lock protecting the list of VMAs. A page fault only reads the list, so many faults can hold it for reading at once. `mmap()` and `munmap()` take it for writing because they change the list, and a writer must wait for all readers and block new ones. You care because it used to serialise page faults against `mmap()` in multithreaded programs (section 1.6).

**See the VMAs of any process** with `cat /proc/<pid>/maps`, one VMA per line. Here are some lines from `cat /proc/self/maps` on an x86-64 machine:

```text
5960285ca000-5960285cf000 r-xp 00002000 08:01 1712   /usr/bin/cat
596034b43000-596034b64000 rw-p 00000000 00:00 0      [heap]
71708d228000-71708d3b1000 r-xp 00028000 08:01 3991   /usr/lib/x86_64-linux-gnu/libc.so.6
71708d406000-71708d413000 rw-p 00000000 00:00 0
7fff3b4f9000-7fff3b51a000 rw-p 00000000 00:00 0      [stack]
```

Read each line left to right:

1. The address range.
2. The permissions: `r`, `w` and `x` for read, write and execute, then `p` for private (copy-on-write, section 1.6) or `s` for shared.
3. The offset in the file.
4. The device and inode number of the file.
5. The path.

Line 1 is `cat`'s code, read from the file. Line 3 is libc's code; every process that maps libc gets the same page-cache pages, so this code is in RAM once. Lines 2, 4 and 5 are anonymous: no file, so they start as zeros.

**The direct map.** In its own half, the kernel maps all of physical RAM at a fixed offset. It can afford to, because the kernel half is 128 TB and RAM is far smaller. Kernel code can then read any frame through an ordinary pointer: physical address + constant. Without it, the kernel would have to create a temporary mapping every time it wanted to touch a frame. You'll hear "direct map" whenever someone explains how the kernel zeroes or copies a page.

Before reading Figure 1.2, four labels in it:

- **brk** is the old system call that moves the top of the heap. glibc's `malloc()` carves small allocations out of the heap. For large ones (128 KB and up by default) it calls `mmap()` instead. The heap can only shrink from its top, so a freed block in the middle can't be returned to the OS, whereas a large block with its own mapping can be handed straight back with `munmap()`.
- The **vmalloc area** is where the kernel maps memory it stitches together from scattered frames (section 1.7).
- The **non-canonical hole** is a range of addresses the CPU refuses outright (section 1.3).
- **TTBR0_EL1 and TTBR1_EL1** are arm64's two page-table root registers: one for the user half, one for the kernel half (section 1.4).

![Figure 1.2: x86-64 user and kernel address space layout](../figures/fig-1-2-address-space.svg)

*Figure 1.2. The layout on x86-64. The user half differs per process; the kernel half is the same in every process and usable only in kernel mode. The stack and the mmap area grow down; the heap grows up.*

## 1.3 How a virtual address is split

### The concept

**What it is.** A page table is a tree, and the bits of a virtual address say which way to go at each level. The address is cut into fields. Each field is an index into one level's table, and the last 12 bits are the offset inside the page.

**Why it's split this way.** For x86-64, and for arm64 with 4 KB pages, the arithmetic is:

1. A page is 4 KB = 2¹² bytes, so the low **12 bits** are the offset (section 1.1 explains why they pass through unchanged).
2. One page-table entry is 8 bytes, because it must hold a 64-bit physical address. Each table is itself exactly one 4 KB page. That's deliberate: the OS can then allocate tables from the same pool of free frames as everything else, and because every table starts on a 4 KB boundary, the low 12 bits of its address are always zero, so an entry can reuse those bits for flags (section 1.4). So a table holds 4096 / 8 = **512 entries**, and 512 = 2⁹, so indexing it takes **9 bits**.
3. How many levels? Three levels would give 3 × 9 + 12 = 39 bits, which is 2³⁹ bytes = 512 GB of address space: too small for big machines. Four levels give 4 × 9 + 12 = **48 bits**, and 2⁴⁸ bytes = 256 TB. Each extra level costs one more memory read per walk (section 1.4), so CPUs use only as many as they need.
4. The top bit of those 48 (bit 47) splits the range into two halves of 128 TB. User space gets the half where it is 0, and the kernel the half where it is 1.

**Example.** Take the address `0x7f12_3456_7abc` and slice it, shifting right and keeping 9 bits each time:

| Field | Bits | Computation | Value |
| --- | --- | --- | --- |
| Level-1 index (top) | 47–39 | `(a >> 39) & 511` | 254 |
| Level-2 index | 38–30 | `(a >> 30) & 511` | 72 |
| Level-3 index | 29–21 | `(a >> 21) & 511` | 418 |
| Level-4 index (bottom) | 20–12 | `(a >> 12) & 511` | 359 |
| Offset in page | 11–0 | `a & 0xfff` | `0xabc` |

So the walk (section 1.4) will read entry 254 of the top table, then entry 72 of the next, then 418, then 359. Then it adds `0xabc` to the frame address it found.

**Canonical addresses.** A 64-bit register has 64 − 48 = 16 bits more than the hardware translates. The CPU requires bits 63–48 to be copies of bit 47; an address that obeys this is **canonical**. Any other address faults at once. Why not simply ignore those 16 bits? Because then programs would start hiding data in them, and a future CPU that translates more bits (5-level paging, below) would break those programs. Making the bits strictly checked keeps them free for later. The result is a huge unusable "hole" in the middle of the address space, between the user half (bits 63–48 all 0) and the kernel half (all 1).

**The names of the levels.** Every vendor names the four levels differently. You'll see these in Figure 1.3 and in interviews:

- **x86** calls them PML4, PDPT, PD and PT.
- **arm64** calls them levels 0, 1, 2 and 3.
- **Linux** calls them PGD, PUD, PMD and PTE (spelled out under "In Linux" below).

On arm64, the top bits of the address also pick which of two root registers to start from: one for user addresses, one for kernel addresses (section 1.4). With two roots, the kernel half has its own tables that never change, and a process switch only replaces the user root.

![Figure 1.3: 48-bit virtual address split into four 9-bit indices and a 12-bit offset](../figures/fig-1-3-va-bit-split.svg)

*Figure 1.3. Memorise the 9-9-9-9-12 split. The names differ by vendor; the bits are the same.*

**Variations.**

- **5-level paging** (x86 calls it LA57) adds a fifth 9-bit level on top: 48 + 9 = 57-bit addresses, and 2⁵⁷ bytes = 128 PB. Only machines with enormous memory need it, because the extra level makes every walk one read longer.
- **Bigger base pages.** On arm64 the base page (the "granule") can be 4 KB, 16 KB or 64 KB. With 16 KB pages: 16 KB = 2¹⁴, so the offset is 14 bits. A table is one 16 KB page of 8-byte entries, so it holds 16384 / 8 = 2048 = 2¹¹ entries, which is 11 bits per level. Bigger pages mean fewer faults and fewer TLB misses, because each one covers more memory. They also waste more, because the last page of every region is on average half empty: about 8 KB lost per region with 16 KB pages, against 2 KB with 4 KB pages. Apple silicon (iOS, macOS) uses 16 KB pages.

### In Linux

**The level names.** Linux names the levels, from the top: **PGD** (page global directory), **P4D** (page 4th-level directory), **PUD** (page upper directory), **PMD** (page middle directory) and **PTE** (page table entry). With four hardware levels, P4D doesn't exist in hardware. The kernel "folds" it away at build time: the P4D step compiles to nothing. That way one copy of the generic memory code works on both 4-level and 5-level hardware. You'll hear "a PMD-level mapping" for a 2 MB huge page (section 1.10).

**Page size is a build-time choice on arm64.** One kernel binary uses one page size, because the size is baked into constants and table layouts throughout the kernel. Every program on the device has to cope with it.

**16 KB pages on Android (a likely interview topic).**

- **What changed.** Android 15 made the platform work with any page size, so a device can ship an arm64 kernel built for 16 KB pages.
- **Why.** Each fault, TLB entry and page-table entry now covers 16 KB / 4 KB = 4× more memory. So an app launch that touches 200 MB takes about 12,800 faults instead of 51,200, and the TLB reaches 4× further. Google reports about 3% faster app launch on average (up to 30% for some apps), about 4.5% lower power during launch, and about 8% faster boot. The price is somewhat more memory use, because every partly used page now wastes up to 16 KB instead of 4 KB ([Android blog](https://android-developers.googleblog.com/2025/05/prepare-play-apps-for-devices-with-16kb-page-size.html)).
- **What breaks.** Native libraries (`.so` files) are in ELF, the executable file format Linux and Android use. An ELF file is made of **segments**: chunks of the file that the loader maps into memory with `mmap()`. `mmap()` can only map whole pages at page-aligned file offsets, because each virtual page is backed by one page-sized piece of the file in the page cache, and the page cache holds files in page-aligned pieces. A library whose segments start at multiples of 4 KB may have a segment starting at, say, file offset 0x5000. That isn't a multiple of 16 KB (0x4000), so a 16 KB kernel can't map it where the library expects, and the library fails to load. The fix is to rebuild with 16 KB alignment (`-Wl,-z,max-page-size=16384`). Code that hard-codes 4096 as the page size, instead of asking with `getpagesize()` or `sysconf(_SC_PAGESIZE)`, also breaks.
- **Deadline.** Since 1 November 2025, Google Play requires new apps and updates that target Android 15 or later to support 16 KB pages.

## 1.4 The page-table walk

### The concept

**What it is.** The **page-table walk** is the procedure that turns a virtual address into a physical one by reading the page-table tree: one entry per level, top to bottom.

**Why the table is a tree.** A flat table would need one entry per possible page. 48 address bits minus 12 offset bits leaves 36 bits of page number, so 2³⁶ entries × 8 bytes = 2³⁹ bytes = 512 GB per process. A tree only needs tables for the parts of the address space that are in use. Each top-level entry covers 2³⁹ bytes (512 GB). If it is empty, no lower tables exist for that slice. A small process with code near the bottom and a stack near the top needs one top table, plus one table per level for each of the two areas: about 7 tables, roughly 28 KB.

**Who does it, and when.** On x86 and arm64, **hardware** walks the tables whenever the TLB (section 1.5) has no answer. The OS only builds the tables; no OS code runs on an ordinary miss. Misses happen millions of times a second, and a dedicated hardware walker is much faster than stopping the program and running OS code each time. (Some older designs such as MIPS made the OS refill the TLB in software. Nice to know.)

**How it works, following the address from section 1.3** (`0x7f12_3456_7abc`, indices 254, 72, 418, 359, offset `0xabc`):

1. **Find the root.** The CPU reads the physical address of the top-level table from a special register. It has to be a *physical* address, as do the addresses inside every entry: the walker is in the middle of translating, so it can't use virtual addresses to find the tables. On x86 that register is **CR3**. On arm64 it is **TTBR0_EL1** for user addresses, and its sibling TTBR1_EL1 for kernel addresses. ("EL1" means the register belongs to exception level 1, arm's name for kernel privilege.) Each process has its own root, and switching processes means loading a new value here.
2. **Level 1.** The CPU reads entry 254 of the top table. The entry holds the physical address of a level-2 table.
3. **Levels 2 and 3.** It reads entry 72 of that table, then entry 418 of the next. Each gives the address of the next table down.
4. **Level 4.** It reads entry 359 of the last table: the **PTE** (page-table entry). The PTE holds the frame's physical address.
5. **Finish.** It adds the offset `0xabc` and performs the access. It also saves the translation in the TLB.

If any entry along the way is marked "not present", the walk stops and the CPU raises a page fault (section 1.6).

![Figure 1.4: four-level page-table walk from the root register to the 4 KB frame](../figures/fig-1-4-page-table-walk.svg)

*Figure 1.4. Four dependent memory reads per miss: each read needs the previous one's answer. A huge-page entry at level 3 (2 MB) or level 2 (1 GB) ends the walk early.*

**What's in an entry.** Besides the next table's (or the frame's) physical address, each entry carries flag bits:

- **present**: the entry is valid. If clear, any access faults.
- **writable**: writes are allowed. If clear, a write faults (this is how copy-on-write works, section 1.6).
- **user**: user code may access it. Kernel memory has this clear.
- **no-execute**: instructions may not be fetched from this page. It stops a buffer overflow from running injected code.
- **accessed**: the CPU sets this bit itself whenever the page is used.
- **dirty**: the CPU sets this bit itself whenever the page is written.

The last two flags are how the OS learns what programs are doing. The OS never sees individual loads and stores (they run at full speed, without the OS), so it relies on the hardware to record them. Reclaim (section 1.8) clears the accessed bits and later checks which came back on, to find pages nobody uses. It checks the dirty bit to know which file pages have changes that must be written to the file before the frame is freed.

**What it costs.** Four memory reads that must happen one after another, because each read's result is the address of the next. If they hit the CPU's data caches, the walk is cheap. A read that misses all the caches waits for RAM, roughly 100 ns, so a worst-case walk costs several hundred nanoseconds: over a thousand cycles at 3 GHz. Programs that touch lots of memory randomly (big hash tables, databases, model weights) pay this often. You'd notice it with `perf stat -e dTLB-load-misses`.

### In Linux

- **Context switch.** Switching to another process means loading the new process's root table address into CR3 (x86) or TTBR0_EL1 (arm64). The kernel half needs no change. On x86, the kernel copies the same kernel entries into the top-level table of every process, so all processes point at the same lower kernel tables. On arm64, the kernel half lives behind the separate TTBR1_EL1, which a process switch doesn't touch.
- **The VMM bridge: two-dimensional walks.** In a VM there are two translations. The guest's own page tables turn a guest-virtual address into a **guest-physical address** (what the guest thinks is RAM). Then a second set of tables, owned by the host, turns that into a host-physical address. Intel calls the second set **EPT** (extended page tables). Arm calls it **stage 2**. The catch: every guest table entry lives at a guest-physical address, so reading it needs its own host walk. That is 4 guest reads, plus 5 host walks of 4 reads each (one per guest table, one for the final data address): up to **24 memory reads** per TLB miss, or (4 + 1) × (4 + 1) − 1, against 4 without virtualization. That's why huge pages matter so much for guest RAM: each level a huge page removes is saved in every one of those host walks (section 1.10).

## 1.5 The TLB, ASIDs and shootdowns

### The concept

**What it is.** The **TLB** (translation lookaside buffer) is a small cache inside each CPU core that remembers recent translations: page number → frame number plus permissions.

**Why it exists.** A walk costs four dependent memory reads, and programs access memory billions of times a second. Without a cache, translation would cost more than the work itself. Programs reuse the same pages again and again, so a small cache catches almost everything.

**Why it's small.** The TLB is checked on every single memory access and must answer within about a cycle. Hardware that searches many entries that fast is expensive in chip area and power, so the TLB holds far fewer entries than the data caches.

**How it works, following one example.** A loop sums a 16 KB array of `int`s that starts at a page boundary. That's four 4 KB pages.

1. An `int` is 4 bytes, so one 4 KB page holds 4096 / 4 = 1,024 of them, and the whole array is 16 KB / 4 = 4,096 loads.
2. The first load from page 1 misses in the TLB. The hardware walks the tables and stores the translation in the TLB.
3. The next 1,023 loads from page 1 are on the same page, so they use the same translation. They hit the TLB and cost nothing extra.
4. The first load from each of pages 2, 3 and 4 misses again, once per page, because each is a new page number.

Total: 4 walks for 4,096 loads, a hit rate above 99.9%.

```mermaid
flowchart LR
    A["CPU issues virtual address"] --> B{"In the TLB?"}
    B -- "yes (common)" --> C["Frame + offset:<br/>access the data"]
    B -- "no" --> D["Hardware walks<br/>the page tables<br/>(up to 4 reads)"]
    D --> E{"Entry present and<br/>access allowed?"}
    E -- "yes" --> F["Save in TLB"] --> C
    E -- "no" --> G["Page fault:<br/>the kernel runs<br/>(section 1.6)"]
```

*Figure 1.5. The fast path is a TLB hit. The kernel runs only when the walk fails.*

**What it costs: TLB reach.** A TLB holds only a limited number of entries: dozens in the first level, roughly a thousand or two in the second on current cores. **TLB reach**, the amount of memory the TLB can cover at once, is entries × page size. With 4 KB pages, 1,500 entries × 4 KB = 6,000 KB, about 6 MB. A program that touches 1 GB at random has about a 6 MB / 1 GB ≈ 0.6% chance that the page it wants is in the TLB, so it misses nearly every time. Bigger pages raise the reach (sections 1.3 and 1.10).

**Context switches and address-space tags.** A TLB entry belongs to one address space. Page `0x404` means one frame in A and another in B. A plain TLB is looked up by page number only, so after switching to B, B's access to page `0x404` would hit A's entry and reach A's frame. To prevent that, a CPU without tags must flush the whole TLB on every switch, and B then starts with an empty cache and pays a walk for every page it touches. So CPUs tag each entry with a small **address-space ID**: x86 calls it a **PCID** (process-context identifier), arm64 an **ASID** (address-space identifier). Entries from several processes can then sit in the TLB together. A switch just changes the "current ID", and lookups match only entries with that ID. The tags are small (x86's PCID is 12 bits, so 2¹² = 4,096 IDs; arm64's ASID is 8 or 16 bits, so 256 or 65,536). When the OS runs out, it reuses an ID, and must flush that ID's old entries first.

**Shootdowns.**

- **What it is.** A **TLB shootdown** removes a translation from the TLBs of *all* cores that might hold it.
- **Why it's needed.** Hardware does not keep TLBs consistent with the page tables, or with each other. (Data caches are kept consistent by hardware watching every write. Doing the same for TLBs would mean checking every write against every core's TLB, while page tables change rarely, so CPU designers leave it to the OS.) If the OS edits a PTE, a core that cached the old translation keeps using it until that entry is flushed.
- **When it happens.** Whenever the OS removes or weakens a mapping that other cores may have cached. The usual cases: `munmap()`, `mprotect()` taking away permissions, moving a page to another frame, evicting a page, and copy-on-write.
- **How it works on x86, following `munmap()` in an 8-thread process whose threads run on 8 cores:**
  1. The kernel clears the PTEs for the range.
  2. It flushes those entries from its own core's TLB.
  3. It sends an **IPI** (inter-processor interrupt: one core interrupting another) to each of the other 7 cores that may have run this process.
  4. Each of those cores stops what it is doing, flushes the entries, and acknowledges.
  5. The first core waits for every acknowledgement. Only then does it free the frames. If it freed them earlier, a thread on another core could still write through a stale entry into a frame that now belongs to someone else.
- **On arm64.** The kernel issues a broadcast **TLBI** (TLB invalidate) instruction, which the hardware delivers to all cores. It follows it with a barrier instruction, which waits until every core has finished invalidating (the same "wait before freeing" as step 5). No interrupts are needed, because the arm architecture defines this broadcast in hardware; x86 has no equivalent instruction.
- **What it costs and how you'd notice.** Each interrupted core stops its own work, and the initiating core waits for the slowest one. So a shootdown costs microseconds, and more cores means more interruptions and a longer wait. On x86, `grep TLB /proc/interrupts` shows a "TLB shootdowns" count per CPU. **Interview angle:** this is why unmapping memory in a big multithreaded process is slow, and why memory allocators batch their unmaps: one shootdown for a batch of pages costs about the same as one for a single page.

### In Linux

The two architectures side by side:

| | x86-64 | arm64 |
| --- | --- | --- |
| Root register | One `CR3`; kernel entries copied into each top-level table | `TTBR0_EL1` (user) and `TTBR1_EL1` (kernel), picked by the top address bits |
| Base page sizes | 4 KB; huge pages of 2 MB and 1 GB | 4, 16 or 64 KB, fixed when the kernel is built |
| Address-space tag | PCID (12 bits) | ASID (8 or 16 bits) |
| Shootdown | IPI to each core that may cache it | Broadcast `TLBI ... IS` instructions; no IPI |

- **`mm_cpumask()`** returns the set of CPUs that have run a given address space. Linux uses it to send shootdown IPIs only to those cores, rather than to every core: a core that never ran the process can't have cached its translations.
- **MMU notifiers** are callbacks that let another component keep its own copy of a process's mappings in sync. KVM registers one for every VM. When the host changes a page-table entry behind guest RAM (reclaiming a page, moving it, or merging pages into a huge page), the notifier tells KVM to remove the matching EPT or stage-2 entry. This is needed because an EPT entry is a second, separate copy of the host's translation. Changing the host PTE doesn't touch it, so without the notifier the guest would keep reading and writing the old frame. **The VMM bridge:** it's a shootdown for the second translation stage.

## 1.6 Page faults

### The concept

**What it is.** A **page fault** is the CPU stopping your program in the middle of an instruction, because it could not translate the address that instruction used, and handing control to the OS to sort it out.

**Why it exists.** The OS doesn't want to give a program physical memory until the program really uses it. A program that asks for 1 GB and touches 10 MB should cost only 10 MB. So the OS records "this range is yours" (section 1.2) and leaves the page table empty. The fault is the moment the OS learns the memory is actually needed. Giving out memory this way is **demand paging**.

**When it happens.** On any load, store or instruction fetch whose page-table entry is missing ("not present"). Also when the entry is present but forbids that kind of access, such as a write to a page marked read-only.

**How it works, following one example.** Your program calls `malloc(1 GB)`. For a request that big, `malloc` calls `mmap()`, which creates an anonymous region and returns address `0x7f00_0000_0000`. Nothing is in RAM yet.

1. The program writes to that address. The CPU misses in the TLB, walks the page table, and finds no entry. It raises a page-fault exception. The instruction has not completed.
2. The CPU switches to kernel mode and records two things the kernel needs to fix the problem: the faulting address (x86 puts it in a register called CR2), and whether the access was a read, a write or an instruction fetch.
3. The kernel looks up which region of the address space contains the address. It finds the 1 GB anonymous region `mmap()` created, which allows writes. So the access is legal.
4. The kernel takes a free 4 KB frame and fills it with zeros, so the program can't see data left by the frame's previous owner. It then writes a PTE pointing at the frame, marked present and writable.
5. The kernel returns to the program, and the CPU re-runs the same instruction. Re-running is safe because the fault happened before the instruction had any effect. This time translation succeeds. The program never knew.

Writing anywhere else in the same 4 KB page now just works. The first write to the *next* 4 KB page repeats the whole sequence.

```mermaid
sequenceDiagram
    participant P as Your program
    participant C as CPU (MMU)
    participant K as Kernel
    P->>C: store to 0x7f00_0000_0000
    C->>C: TLB miss, walk: no entry
    C->>K: page fault (address, "write")
    K->>K: find region: anonymous, writable, so legal
    K->>K: take free frame, fill with zeros
    K->>K: write PTE: page → frame, writable
    K-->>C: return from fault
    C->>P: re-run the store: succeeds
```

*Figure 1.6. A demand-zero fault. The program sees nothing but a slightly slow store.*

**The general rule.** For every fault the OS asks one question: *does a region allow this access?* If yes, it makes or fixes the mapping and retries the instruction. If no, it signals the process.

```mermaid
flowchart LR
    F["Page fault<br/>at address A"] --> V{"A region<br/>covers A?"}
    V -- "no" --> SEGV["SIGSEGV<br/>(no mapping)"]
    V -- "yes" --> P{"Region allows<br/>this access?"}
    P -- "no" --> SEGV2["SIGSEGV<br/>(bad access)"]
    P -- "yes" --> PTE{"What is in<br/>the PTE?"}
    PTE -- "empty,<br/>anonymous" --> Z["Demand-zero:<br/>zeroed frame (minor)"]
    PTE -- "empty,<br/>file-backed" --> FC{"In page<br/>cache?"}
    FC -- "yes" --> MIN["Map it (minor)"]
    FC -- "no" --> IO["Read from storage<br/>(major)"]
    PTE -- "points to<br/>swap" --> SW["Swap in"]
    PTE -- "read-only,<br/>write fault" --> COW["Copy-on-write"]
```

*Figure 1.7. Every legal fault ends with a new or fixed PTE and the instruction retried. The two SIGSEGV exits are the only real errors.*

**The cases, one by one.**

**1. Demand-zero (first touch of anonymous memory).** This is the example above. One refinement: if the first access is a *read*, the answer must be zeros, and one shared page of zeros gives the right answer to every reader. So the kernel maps a single system-wide zero page, read-only, and the read costs no frame. Because that mapping is read-only, a later write faults again, and only then gets a private zeroed frame. Cost: a minor fault, microseconds, because the work is a trap, a frame allocation, zeroing 4 KB, and one PTE write, with nothing to wait for.

**2. Copy-on-write (CoW).**

- **What it is.** Two processes share one frame until one of them writes it. Only then is that one page copied.
- **Why.** `fork()` creates a child that starts as a copy of the parent. Copying hundreds of MB would make `fork()` slow, and it would be wasted work because the child usually calls `exec()` at once and throws its memory away.
- **How, step by step:**
  1. `fork()` copies the parent's page tables, not its memory, so both processes now point at the same frames. It marks every private writable page read-only in *both* processes. Both, because a write by either one must trap: if the parent could still write freely, the child would see the parent's changes.
  2. The child writes to a heap page. The PTE is read-only, so the CPU faults.
  3. The kernel compares the region with the PTE. The region says writable, but the PTE says read-only, so the program is allowed to write and the PTE is only read-only on purpose. That combination means copy-on-write, not a bug.
  4. It allocates a new frame, copies the 4 KB, and points the child's PTE at the copy, now writable. Then it flushes the old TLB entry. Otherwise the child's core could keep reading the old frame through a cached translation, and see the parent's later writes.
  5. Later the parent writes the same page. The kernel keeps a count of how many page tables map each frame, and the old frame's count has dropped to one. A copy would be wasted, so it simply makes the parent's PTE writable.
- **Cost.** A minor fault plus a 4 KB copy, paid only for pages that actually get written. Private file mappings (`MAP_PRIVATE`) use the same trick: you read the file's page until you write it, then you get a private copy.

![Figure 1.8: copy-on-write before and after a write by the child](../figures/fig-1-7-copy-on-write.svg)

*Figure 1.8. `fork()` is cheap because copying is put off until the first write, page by page.*

**3. File-backed fault.**

- **When.** The first touch of a page in a mapped file: program code, a shared library, or a model-weights file you `mmap()`ed.
- **How.** The kernel works out which page of the file the address corresponds to and looks for it in the page cache.
  - If another process or an earlier `read()` already loaded it, the kernel just maps that frame: a minor fault.
  - If not, it starts a read from storage and puts the faulting thread to sleep until the data arrives: a major fault. The thread sleeps, rather than spinning, because a storage read takes far longer than switching to another thread, so the CPU can do useful work meanwhile.
  - Usually it also reads the next several pages in the same request (**readahead**). Programs mostly read files in order, and one larger read from flash costs little more than one small one.

**4. Swap-in.**

- **When.** The program touches an anonymous page the OS earlier moved out to swap (section 1.8).
- **How.** When the OS evicted the page, it left a not-present PTE. When the present bit is clear the CPU ignores every other bit, so the OS is free to use them, and it stores where in swap the page went. A PTE used this way is called a **swap entry**. On the fault the kernel reads those bits, reads the page back into a fresh frame, and maps it.
- **Cost.** From compressed RAM, microseconds plus decompression. From flash or disk, it's a major fault.

**5. Bad access.**

- **When.** No region contains the address (a wild or freed pointer), or the region forbids the access (writing to code, executing data).
- **What happens.** The kernel sends the process **`SIGSEGV`**, the segmentation-fault signal, which kills it unless it is handled.
- **A related signal.** Touching a file mapping beyond the end of the file gets **`SIGBUS`** (bus error). Example: you map a 10 KB file with a 16 KB mapping. The page covering bytes 8–12 KB holds the file's last 2 KB, and the rest of that page reads as zeros, because a page has to be filled with something. Touching byte 13,000 gives `SIGBUS`: that page contains no part of the file, so there is no data to map. Silently returning zeros would hide bugs such as another process truncating the file under you.

**Minor vs. major.**

- A **minor fault** needs no I/O (demand-zero, CoW, or a page already in the page cache). It costs microseconds.
- A **major fault** waits for storage. A single flash read takes on the order of 100 µs, and longer when the device is busy or the request queue is full. So a major fault costs from hundreds of microseconds to milliseconds. At 60 frames a second a frame has 1000 / 60 ≈ 16.7 ms, so a few major faults on the UI thread can miss one. (Windows calls these soft and hard faults.)
- **Avoiding faults.** Latency-critical threads avoid faults entirely by touching all their memory in advance and locking it in RAM. `mlock()` and `mlockall()` lock pages so reclaim never evicts them, which means they never need to fault back in. The `MAP_POPULATE` flag makes `mmap()` fault every page in up front.

**Faults inside the kernel.** When the kernel reads or writes a user address on a process's behalf, that access can fault too. The classic case is copying the buffer you passed to `read()`. The kernel handles it like a user fault: if the address is valid, it maps the page and continues. If the address is bad, the system call returns an error (`EFAULT`) instead of crashing the kernel. Why not check the buffer before copying? Checking would cost a walk per page, and another thread could unmap the buffer between the check and the copy anyway. So the kernel just tries the copy and handles the fault if it comes.

### In Linux

The code path, top to bottom. Each name is explained below the tree.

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

- **The arch handler** (`exc_page_fault()` on x86, `do_page_fault()` on arm64) is the CPU-specific entry point. It reads the faulting address and access type from CPU registers and finds the VMA.
- **`handle_mm_fault()`** is the architecture-independent page-fault handler. Every CPU's fault code calls it, and so does KVM when a guest needs a host page. It is the function to name, and to trace, when someone asks "what happens on a fault?".
- **`do_anonymous_page()`** handles case 1: it allocates a zeroed frame for a first touch of anonymous memory (or maps the shared zero page on a read).
- **`do_fault()`** handles case 3: it finds the file page in the page cache or starts the read, including readahead.
- **`do_swap_page()`** handles case 4: it reads a swapped-out page back in.
- **`do_wp_page()`** ("write-protect page") handles case 2: a write to a present but read-only PTE. It does the copy-on-write copy, or just flips the PTE to writable when the process is the only user.
- **`copy_from_user()`** and **`copy_to_user()`** are how kernel code copies data between a user pointer and the kernel. If the user address is bad, the fault handler looks up the faulting instruction in the kernel's **exception table**, a list of "instructions allowed to fault, and where to jump if they do". It jumps to fix-up code, and the call returns an error, so the system call fails with `-EFAULT`. A fault on a bad *kernel* address has no such entry. It's a kernel bug, reported as an **oops**: a kernel crash report that kills the offending task and may take down the system.

**Locking.** Before Linux 6.4, every fault took `mmap_lock` for reading. So one thread calling `mmap()` (which takes it for writing) stalled page faults in all the other threads. Now **per-VMA locks** let most faults lock only the one VMA they need ([LWN](https://lwn.net/Articles/937943)).

**Measure it.**

- `/usr/bin/time -v ./prog` prints "Major (requiring I/O) page faults" and "Minor (reclaiming a frame) page faults".
- `perf stat -e page-faults,major-faults ./prog` counts both.
- System-wide, `pgmajfault` in `/proc/vmstat` counts major faults since boot.

**The VMM bridge.** You registered guest RAM with KVM as a **memslot**: KVM's record that maps a range of guest-physical addresses onto a range of your VMM's virtual addresses (`KVM_SET_USER_MEMORY_REGION`). Here's what happens when a guest touches guest RAM that has no EPT or stage-2 entry yet:

1. The CPU exits to KVM inside the kernel. Your VMM's `KVM_RUN` doesn't return.
2. KVM uses the memslot to convert the guest-physical address into your VMM's virtual address.
3. If that host page isn't present, KVM faults it in through `handle_mm_fault()`, exactly like a fault in your own process.
4. KVM installs the EPT or stage-2 entry and resumes the guest.

Because the host side is an ordinary user-memory fault, everything in this chapter applies to guest RAM unchanged: swap, huge pages, userfaultfd.

## 1.7 Getting physical memory

### The concept

The kernel needs RAM for two kinds of request, and they're served by two allocators.

**1. The frame allocator.**

- **What it is.** The frame allocator hands out physical frames, either one at a time or as a run of contiguous frames ("contiguous" means adjacent in physical memory).
- **Why contiguous runs matter.** Two common users need adjacent frames. A huge page (section 1.10) is one table entry mapping one physical block, so the block must be contiguous by definition. And a device that doesn't go through an MMU of its own sees plain physical addresses, so a buffer it reads must be one unbroken physical range.
- **The classic design.** The **buddy allocator**. Free memory is kept in blocks whose sizes are powers of two (1, 2, 4, 8… frames), with one free list per size. Powers of two let any block be split exactly in half, again and again, and let the allocator find a block's partner by arithmetic (below).

**How the buddy allocator works, following one example** (Figure 1.9). Memory has one free 64 KB block, and someone asks for 16 KB.

1. There's no free 16 KB block, so the allocator takes the 64 KB block and splits it into two 32 KB halves. The two halves are each other's **buddy**.
2. It keeps one 32 KB half on the free list and splits the other into two 16 KB buddies.
3. It hands out one 16 KB block and puts the other on the 16 KB free list.
4. Later the 16 KB block is freed. Its buddy is free too, so they merge back into 32 KB. That block's buddy is also free, so they merge again into 64 KB.

Merging is cheap because a block's buddy is found by flipping one bit of its address. Why: a block of size 2ᵏ always starts at a multiple of 2ᵏ (splitting keeps that true), so two buddies differ only in bit *k*. For example, a 16 KB block (16 KB = 2¹⁴) at `0x10000` has its buddy at `0x10000` XOR `0x4000` = `0x14000`. No searching is needed.

![Figure 1.9: buddy allocator splitting a 64 KB block for a 16 KB request, then merging on free](../figures/fig-1-9-buddy-split.svg)

*Figure 1.9. Split on the way down, merge with the buddy on the way back. Merging stops as soon as a buddy is in use.*

**2. The object allocator.**

- **What it is.** The object allocator carves pages into many small, same-size objects. Kernel code mostly needs small things: a 192-byte structure for each open file, a 64-byte entry for each cached directory lookup. Giving each one a whole 4 KB frame would waste most of it.
- **The classic design.** The **slab allocator** (first built for Solaris; Linux, FreeBSD and others use descendants of it). It keeps one cache per object type or size. Each cache owns some pages, already cut into objects, plus a free list. A 4 KB page holds 4096 / 192 = 21 objects of 192 bytes, with 64 bytes left over.
- **The fast path.** Each CPU core has its own free list, so most allocations take an object from the local list with no lock at all. No lock is needed because no other core ever touches that list.

**Fragmentation.**

- **What it is.** After hours of use, free memory is scattered in small pieces between pages that are in use. There may be 500 MB free in total but no 2 MB run of adjacent free frames. Then a large contiguous request fails, even though plenty of memory is free. Examples: a huge page, or a 16 MB camera buffer.
- **Why it happens.** Frames are freed in whatever order programs finish with them. A 2 MB run is 2 MB / 4 KB = 512 frames, and a single long-lived page anywhere among them is enough to spoil the whole run.
- **Fix 1: compaction.** The OS moves in-use pages that are allowed to move to one end of memory, fixing each page's PTE and shooting down stale TLB entries, until large free runs reappear. Like defragmenting a disk. Most user pages can move, because programs reach them only through page tables, which the OS can fix. Most kernel memory can't, because kernel code holds plain pointers into it, and nobody could find and fix all of those.
- **Fix 2: reservation.** Set a region aside at boot for big buffers.

**Allocation context matters.**

- **Sleeping.** Some allocations may **sleep**: the requesting task blocks, and the CPU runs something else until memory is freed. That gives the OS time to reclaim (section 1.8).
- **Code that can't sleep.** Two kinds of code can't block:
  - An **interrupt handler** runs because hardware interrupted whatever the CPU was doing. It isn't a task that can be put to sleep and woken later.
  - Code holding a **spinlock** (a lock whose waiters spin in a loop rather than sleeping) mustn't sleep either. Other cores wanting the lock would burn CPU spinning until it woke. Worse, if the code that would wake it needs the same lock, nothing ever wakes it: a deadlock.
- **The consequence.** Allocations from those places must succeed from what is free right now, or fail at once.

### In Linux

**Nodes and zones.** Before the allocator names make sense, you need two words:

- A **node** is a bank of RAM close to a group of CPUs. Big servers have several (this is **NUMA**, non-uniform memory access: RAM attached to another CPU socket is slower to reach). Phones have one.
- Each node's RAM is divided into **zones** by what the memory can be used for. **ZONE_DMA** and **ZONE_DMA32** hold low physical addresses for devices that can only reach the bottom 16 MB or 4 GB. Those limits come from address width: a device with 24 address lines can reach 2²⁴ bytes = 16 MB, and one with 32 lines 2³² bytes = 4 GB. **ZONE_NORMAL** is everything else. **ZONE_MOVABLE**, when configured, holds only pages that compaction may move.
- Each zone has its own free lists and its own reclaim thresholds (section 1.8).

**The buddy allocator in Linux.**

- It keeps one free list per **order** per zone. Order *n* means 2ⁿ contiguous pages, from order 0 (one 4 KB page) to order 10 (2¹⁰ = 1,024 pages, 4 MB) by default.
- Single-page requests, the most common kind, come from fast per-CPU lists. Chapter 11 has a working model.
- **How you'd notice fragmentation:** `cat /proc/buddyinfo` prints, for each zone, how many free blocks of each order exist. Here's one line from a real machine:

```text
Node 0, zone   Normal  19000   8938   3583   2621   1076   2806   1744    597     35      0      0
```

Columns run from order 0 to order 10. This zone has 19,000 free single pages but no free order-9 blocks (2⁹ = 512 pages = 2 MB) and no order-10 blocks (4 MB). A 2 MB request from this zone would need compaction first, even though the zone has well over 100 MB free in total.

**Other names to know:**

- **CMA** (contiguous memory allocator) reserves a region at boot for big contiguous buffers: camera, display, video codecs. It doesn't leave the region idle. It lends it out for movable pages, and when a driver claims a buffer, CMA moves those pages elsewhere. On a phone this is how the camera gets 16 MB of adjacent frames on demand.
- **`kmalloc()`** is the kernel's general-purpose `malloc`. It returns small, physically contiguous objects from the slab allocator, rounded up to size classes such as 64, 128 or 192 bytes. Rounding up means a few dozen caches can serve every size, at the cost of some wasted bytes per object. Linux's slab implementation is called **SLUB**. `sudo slabtop` and `/proc/slabinfo` show how much memory each cache uses: the first place to look for a kernel memory leak.
- **`vmalloc()`** allocates large kernel buffers that are contiguous in *virtual* address space but built from scattered frames. The kernel maps them in the vmalloc area (Figure 1.2). It's slower than `kmalloc()` because it allocates each frame separately and writes a PTE for each, and freeing needs a TLB shootdown. But it never needs a large physical run, so it works even when memory is fragmented.
- **`struct page`** is the kernel's small descriptor for every physical frame. It records who uses the frame, how many users it has, and which reclaim list (section 1.8) it's on. It is typically 64 bytes, so these descriptors cost 64 / 4096 ≈ 1.6% of RAM. **`struct folio`** groups one or more contiguous pages that are managed as one unit. Modern memory-management code passes folios around. Nice to know.

**GFP flags** ("get free pages" flags) are passed to every kernel allocation to say what the allocator is allowed to do to satisfy it. The two you must know:

- **`GFP_KERNEL`**: the caller may sleep. So the allocator may reclaim memory, write pages out, and wait for I/O. It's the normal choice in code running on behalf of a process.
- **`GFP_ATOMIC`**: never sleeps. It may dip into a small emergency reserve of free pages. For interrupt handlers and code holding a spinlock. It fails more often, because it can only use what is free at that instant, so callers must handle `NULL`.

**Interview angle:** "Why can't you use `GFP_KERNEL` in an interrupt handler?" Because it may sleep to reclaim memory, and interrupt context can't sleep.

## 1.8 Reclaim: what happens when memory runs low

### The concept

**What it is.** **Reclaim** (also called page replacement) is the OS taking frames back from their current use so they can be handed out again. It does this by dropping the page in a frame, or saving it elsewhere first.

**Why it exists.** An OS deliberately keeps RAM full. Unused RAM does nothing, so the OS keeps file data you've read in the page cache in case you read it again. That means a busy system almost never has much free memory. When a program needs a frame and few are free, something already in RAM has to go.

**What it costs to evict each kind of page.**

- **Clean file page** (file data not changed since it was read): just drop it. A later fault re-reads it from the file. The cheapest kind.
- **Dirty file page** (file data that was written in memory): write it back to the file first, then drop it. The change exists only in RAM, so dropping it unwritten would lose the program's write.
- **Anonymous page** (heap, stack): there is no file to re-read it from. It has to be saved to **swap** first.
- **Kernel caches** (for example the cache of recent file-name lookups): the OS asks each cache to shrink itself.

**Swap.**

- **What it is.** Swap is a storage area where the OS parks anonymous pages so their frames can be reused.
- **Why it exists.** Without swap, anonymous memory can never be evicted. Then an idle app's 200 MB heap occupies RAM forever, and the OS can only reclaim file pages: often the very code that running apps need.
- **On a phone, swap is compressed RAM.** Writing pages to flash is slow, and every write wears the flash a little. Program data (pointers, small integers, text, runs of zeros) typically compresses to about half its size. Compressing two pages into the space of one and keeping them in RAM frees one frame per two pages, with no flash I/O.

**Which page to evict.**

- **The ideal.** The ideal victim is the page that will be used furthest in the future. That's **Belady's optimal** algorithm, which needs to know the future.
- **The approximation.** Real OSes guess with **LRU** (least recently used): evict the page nobody has touched for the longest time. It works because programs have locality: a page used recently is likely to be used again soon, so the page idle longest is a good guess for the one needed furthest in the future.
- **How the OS knows.** Tracking every access exactly would mean running OS code on every load and store, billions of times a second. Instead the OS uses the hardware **accessed bit** in each PTE (section 1.4): the CPU sets it on any access, and the OS clears it from time to time.

The textbook version is the **clock** (or "second chance") algorithm. Follow one sweep (Figure 1.10):

1. Arrange all frames in a circle, with a "hand" pointing at one.
2. When a frame is needed, look at the page under the hand. If its accessed bit is **1**, it was used recently. Clear the bit to 0 (a second chance) and move the hand on.
3. If the bit is already **0**, the page hasn't been used since the hand last passed. Evict it and use its frame.

Why this approximates LRU: a page whose bit is still 0 when the hand comes back has not been used for a whole lap, so it is among the least recently used. A page touched at least once per lap always has its bit set again before the hand returns, so it survives. An idle page is evicted within two laps: the first pass clears its bit (if set), and the second finds it still clear.

![Figure 1.10: the clock algorithm sweeping pages and clearing accessed bits](../figures/fig-1-12-clock-algorithm.svg)

*Figure 1.10. The hand clears accessed bits until it finds one already clear. Busy pages keep getting their bit set again and survive.*

**When to reclaim.** If the OS reclaimed only when an allocation found nothing free, that allocation would stall while the OS freed memory. So the OS keeps a cushion of free memory:

1. A background thread wakes when free memory drops below a lower threshold. Because nobody is waiting on this thread, its reclaim work doesn't delay any program, and it can run on an otherwise idle core.
2. It reclaims until free memory is comfortably above a higher threshold, then sleeps again.
3. Two thresholds instead of one stop it from flapping. With one threshold, freeing a single page would put it back above, and the next allocation below, waking and sleeping it on every page.
4. If programs allocate faster than the background thread frees, an allocating task finds nothing free and must reclaim itself. This is **direct reclaim**, and that task stalls.

**When reclaim fails: thrashing.** Sometimes the working sets of the running programs (the pages each one actively uses) add up to more than RAM. Then every page the OS evicts is needed again moments later and faults back in, and making room for it evicts another page that is also needed. The system **thrashes**: storage or compression is busy all the time, programs spend their time waiting on faults, and no useful work gets done. The only real fix is to kill something, because that frees a whole working set at once and leaves the rest fitting in RAM. Who chooses depends on the OS:

- **Desktop and server Linux.** The kernel's **OOM killer** ("out of memory") picks a victim, mostly by size, because killing the biggest process frees the most memory with a single kill.
- **Android.** A user-space service kills apps by importance: cached background apps first, the visible app later, the foreground app last.
- **iOS.** iPhones have historically not swapped to flash. iOS compresses memory, and the kernel's **Jetsam** mechanism kills apps by priority band.

**Measure pressure, not free memory.** On a healthy phone, "free memory" is low all the time, because the cache fills RAM. The useful signal is **memory pressure**: what share of time tasks spend stalled waiting for memory, in direct reclaim, faulting pages back in, or waiting on swap. Phones act on pressure.

### In Linux

#### Watermarks, kswapd and direct reclaim

Linux implements the two thresholds as **watermarks**: per-zone levels of free memory (zones are explained in section 1.7). Each zone has three:

- **high**: above this, nothing needs doing.
- **low**: below this, background reclaim starts.
- **min**: below this, normal allocations must reclaim themselves. The pages below *min* are a reserve for allocations that can't wait (section 1.7) and for reclaim itself, which needs a little memory to make progress.

**kswapd** is a kernel thread, one per node (section 1.7), that does the background reclaim. There is one per node because each node's memory is balanced separately. It wakes when free memory in a zone drops below *low*, frees memory until it is back above *high*, and then sleeps. Its whole job is to make sure programs that ask for memory don't have to wait. You can see it in `top` as `kswapd0`. If it is using a lot of CPU, the system is under sustained memory pressure.

**Direct reclaim** is what happens when kswapd falls behind. The task that is allocating memory reclaims (and maybe compacts) memory itself before its allocation can succeed. That task stalls, because its allocation can't complete until frames are freed, and freeing them may mean compressing pages or writing dirty ones out. On a phone, that can be a dropped frame.

Follow an app that allocates steadily while the phone is busy (Figure 1.11):

1. Free memory falls below **low**. The allocation still succeeds immediately, but it wakes kswapd.
2. kswapd reclaims in the background until free memory is back above **high**. Nobody waits.
3. If allocations outrun kswapd and free memory falls below **min**, a normal allocation enters direct reclaim. The app's thread stalls until it has freed memory. Only allocations that can't sleep (`GFP_ATOMIC`, section 1.7) may take pages from the reserve below *min*.
4. If repeated reclaim frees nothing, the kernel calls the OOM killer.

![Figure 1.11: zone watermarks and the reclaim escalation ladder](../figures/fig-1-8-watermarks.svg)

*Figure 1.11. Stay between low and high: kswapd keeps up and nobody waits. Direct reclaim below min is where users feel stalls.*

**How you'd notice.**

- `/proc/zoneinfo` shows each zone's `min`, `low` and `high` values in pages.
- In `/proc/vmstat`, the `allocstall_*` counters go up each time a task enters direct reclaim. Rising numbers mean kswapd isn't keeping up.

**Two knobs** ([vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html)):

- **`vm.watermark_scale_factor`** sets the gap between the watermarks. The default is 10, meaning 0.1% of memory (about 8 MB on an 8 GB phone), and the maximum is 3000. Raising it wakes kswapd earlier, giving it more room to work before anyone hits *min*. You spend more memory on the free cushion to avoid direct-reclaim stalls.
- **`vm.swappiness`** (0 to 200, default 60) tells reclaim how to weigh swapping anonymous pages against dropping file pages. At 100 the two count as equally costly. With compressed swap, swapping is cheaper than re-reading flash, so values above 100 make sense on a device.

#### Choosing what to evict: the LRU lists and MGLRU

**The classic Linux LRU.** Linux keeps pages on **LRU lists**, one pair for anonymous pages and one pair for file pages. They are separate because the two kinds cost different amounts to evict (see above), and reclaim needs to choose how much to take from each.

- Each pair has an **active** list (pages in regular use) and an **inactive** list (eviction candidates).
- A new page starts on the inactive list. If its accessed bit shows it was used again, it is promoted to active. Starting on inactive protects the working set: if a program reads a huge file once, those pages pass through the inactive list and are evicted, instead of pushing out pages that are used again and again.
- Reclaim takes victims from the tail of the inactive list, and moves idle active pages down to inactive as the list runs short.
- It's the clock idea with two hands.

**MGLRU (multi-generational LRU).** MGLRU is the newer replacement, merged in Linux 6.1. It sorts pages by age into between two and four **generations** instead of two lists ([docs](https://docs.kernel.org/admin-guide/mm/multigen_lru.html)).

- **Why it exists.** The classic lists often guessed wrong about which pages were hot, because two lists can't say *how* old a page is, only "recent or not". Checking accessed bits one page at a time was also expensive. Both cost CPU and caused needless evictions, which matter most on phones.
- **Aging.** "Aging" periodically creates a new youngest generation. It walks process page tables in batches, and every page it finds with the accessed bit set has the bit cleared and moves to the youngest generation. Walking a page table is cheap because one 4 KB table holds 512 PTEs side by side, read in a row. The old way started from each page and looked up every PTE that maps it, which means scattered reads.
- **Eviction.** Eviction takes pages from the oldest generation.
- **Refaults.** A **refault** is a page that was evicted and then needed again soon after. It's a sign reclaim chose badly: the eviction saved nothing and cost a fault. MGLRU uses a feedback loop that watches refaults to balance evicting anonymous pages against file pages.
- **Protecting the working set.** The `min_ttl_ms` setting (in `/sys/kernel/mm/lru_gen/`) protects the pages used in the last N milliseconds. If the kernel can't free memory without evicting them, it calls the OOM killer instead. Interview line: trading a kill for a frozen UI.
- **On Android.** Android's common kernels build MGLRU in and switch it on by default.
- **How you'd notice bad choices.** `workingset_refault_anon` and `workingset_refault_file` in `/proc/vmstat` count refaults. If they climb fast, the working set doesn't fit.

**Shrinkers** are callbacks that kernel caches register so that reclaim can ask them to give memory back. The two big examples are the cache of directory-name lookups (the dentry cache) and the cache of file metadata (the inode cache).

#### zram: compressed swap in RAM

**zram** is a block device (a "disk", as far as the rest of the kernel is concerned) whose storage is compressed RAM. Being a block device means the kernel's existing swap code, which writes pages to a disk, can use it unchanged. Android uses it as its swap device ([docs](https://docs.kernel.org/admin-guide/blockdev/zram.html)).

- **Why.** Swapping to flash is slow and wears it out. Compressing pages into RAM frees memory with no I/O at all. The kernel docs assume roughly 2:1 compression, so two 4 KB anonymous pages end up taking about one 4 KB frame: half the memory is freed.
- **How a swap-out and swap-in work**, following one idle app's heap page (Figure 1.12):
  1. Reclaim picks an anonymous page from the oldest generation of a background app.
  2. It writes the page to the swap device, zram. zram compresses the 4 KB, to perhaps 1.5 KB, and stores it in a pool of RAM.
  3. The kernel replaces the PTE with a **swap entry**: a not-present PTE that records where in swap the page lives. It frees the 4 KB frame.
  4. Later the user switches back to the app, and the app touches the page. It faults (section 1.6, case 4).
  5. The kernel reads the swap entry, asks zram for the page, decompresses it into a new frame, and maps it again.
- **What it costs.** CPU time to compress and decompress, and the compressed pool still uses RAM. Pages that compress badly (already-compressed images, say) gain little. zram can optionally write idle or incompressible pages on to a real storage partition.
- **How you'd notice.** `zramctl`, or `cat /sys/block/zram0/mm_stat`, shows the original data size, the compressed size and the RAM actually used.

```mermaid
flowchart TB
    subgraph OUT["Swap-out (reclaim)"]
        direction LR
        A["Idle anonymous page<br/>picked by reclaim"] --> B["zram compresses<br/>4 KB → ~1.5 KB"]
        B --> C["PTE becomes a<br/>swap entry"]
        C --> D["4 KB frame freed"]
    end
    subgraph IN["Swap-in (page fault)"]
        direction LR
        E["App touches page:<br/>PTE not present"] --> F["Kernel reads<br/>the swap entry"]
        F --> G["zram decompresses<br/>into a new frame"]
        G --> H["PTE points at frame;<br/>instruction retried"]
    end
    OUT -. "later, when the app<br/>touches the page" .-> IN
```

*Figure 1.12. Compressed swap trades CPU time for memory. No flash I/O is involved, so a swap-in from zram is still a fast fault.*

#### PSI: measuring the pain

**PSI** (pressure stall information) is Linux's measurement of memory pressure. It also covers CPU and I/O.

- **What it measures.** The share of wall-clock time that tasks spent stalled waiting for memory: in reclaim, refaulting, or waiting on swap.
- **Why it exists.** Free memory doesn't tell you whether anyone is suffering. Stall time does.
- **How you read it.** `cat /proc/pressure/memory` gives two lines, with averages over the last 10, 60 and 300 seconds:
  - `some`: the share of time at least one task was stalled on memory.
  - `full`: the share of time *all* non-idle tasks were stalled at once, so no useful work happened at all.

```text
some avg10=0.00 avg60=0.00 avg300=0.00 total=1993032092
full avg10=0.00 avg60=0.00 avg300=0.00 total=965885919
```

**Triggers.** Reading the file again and again would wake the CPU constantly (bad for battery) and would still notice trouble late. So a monitor can instead register a trigger and `poll()` until the kernel says it fired ([docs](https://docs.kernel.org/accounting/psi.html)). The trigger string is "*some or full*, *stall threshold*, *time window*", both numbers in microseconds. This listing waits for 150 ms of stall within any 1-second window:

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

Windows may be from 500 ms to 10 s. A monitor without the `CAP_SYS_RESOURCE` privilege must use a window that is a multiple of 2 s, so that unprivileged programs can't make the kernel do the bookkeeping for very short windows. The 1 s window above therefore fails with `EINVAL` when run unprivileged.

**Android's lmkd** (low memory killer daemon) is the reference design. It is a user-space service that registers PSI triggers. When one fires, it kills apps in priority order, using the importance score Android's activity manager gives each app (cached in the background, perceptible, visible, foreground). It replaced an older killer that lived inside the kernel and was removed in Linux 4.12 ([AOSP](https://source.android.com/docs/core/perf/lmkd)). It lives in user space because only user space knows which app the user is looking at.

#### The OOM killer

**What it is.** The kernel's last resort. When reclaim makes no progress and an allocation can't be satisfied, it picks one process and kills it to free its memory.

**How it chooses.** It gives each process a **badness** score: roughly its resident memory plus its swap plus its page tables. Those are exactly what killing the process would free, so the highest score is the kill that frees the most. The score is adjusted by `/proc/<pid>/oom_score_adj`, which runs from −1000 to 1000. −1000 exempts a process; Android uses this to protect system services. The highest score loses: the kernel sends it `SIGKILL`. A dying process can be stuck waiting on something before it exits, so the kernel also frees the victim's anonymous memory directly rather than waiting.

**How you'd notice.** The kernel log (`dmesg`) shows a line like `Out of memory: Killed process 1234 (name)`, followed by a dump of memory state.

**On a device**, reaching the kernel OOM killer means the user-space killer was too slow. By then the UI has usually frozen for seconds.

## 1.9 cgroup memory controls

### The concept

**What it is.** A way to give *groups* of processes their own memory budgets, rather than having only one global pool.

**Why it exists.** On a phone, the foreground app, the system UI, and a dozen background services all compete for the same RAM. A global policy can't express "background sync may use at most 300 MB, and never take memory the camera app needs". With groups you can. There are three general tools:

- **Hard limit.** The group may never exceed this. At the limit it must free its own memory, and if it can't, one of its processes is killed.
- **Soft limit** (throttle). Above this the group is slowed down: its tasks are made to reclaim their own memory, but nothing is killed.
- **Protection.** Memory below this level belongs to the group. Reclaim takes from other groups first.

### In Linux

A **cgroup** (control group) is a set of processes that share resource limits. Cgroups are arranged as a tree of directories under `/sys/fs/cgroup`. You move a process into a group by writing its PID into the group's `cgroup.procs` file. You set limits by writing to other files in the same directory. Android puts apps into cgroups this way.

The memory files in cgroup v2, the current version ([docs](https://docs.kernel.org/admin-guide/cgroup-v2.html)):

- **`memory.max`** is the hard limit. When the group reaches it, the group's own tasks must reclaim memory from the group. If that fails, the OOM killer runs *inside the group* and picks a victim among its processes only, because the problem is the group's own limit: killing something outside wouldn't bring the group under it.
- **`memory.high`** is the throttle. Above it, the group's tasks are forced into heavy reclaim and slowed down, but it never invokes the OOM killer. It's the preferred way to contain a group, because a slowed-down group gives a user-space manager time to decide what to do, while a kill is instant and final.
- **`memory.low`** is best-effort protection: the group's memory below this amount is reclaimed only if no unprotected memory is left anywhere. "Best effort" because if every group were protected, the kernel would still need to take memory from somewhere.
- **`memory.min`** is hard protection: memory below this is never reclaimed.
- **`memory.reclaim`**: writing a size here makes the kernel reclaim that much from the group now. It's used to squeeze background apps before they're needed.
- **`memory.oom.group`**: if set, an OOM kill in this group kills every process in it together. Useful for an app and its helper processes, which are useless apart.
- **`memory.pressure`** is PSI for this group alone, with the same format and triggers.
- **`memory.events`** counts how often the limits were hit: `high` (throttled), `max` (hit the hard limit), `oom` and `oom_kill`.

**Example.** A background sync service runs in a group with `memory.high` set to 300M.

1. It downloads a large file and its page cache and heap grow past 300 MB.
2. Each further allocation by the service first reclaims memory from the service's own group. Its pages, not the foreground app's, are the ones evicted, because this reclaim is triggered by the group's own limit and only looks inside the group.
3. The service slows down; `high` in `memory.events` counts up; nothing is killed.
4. The foreground app, protected by `memory.low`, never notices.

**Interview angle:** "How would you keep the foreground app responsive?"

- Protect it with `memory.low`.
- Cap background groups with `memory.high`.
- Watch per-group `memory.pressure`.
- Kill from user space, by priority, before the kernel has to.

## 1.10 Huge pages

### The concept

**What it is.** A **huge page** is a block of memory mapped by a single entry one level higher in the page-table tree. With 4 KB base pages, a level-3 entry normally points at a table of 512 PTEs covering 512 × 4 KB = 2 MB. If instead it points straight at a 2 MB block of memory, that one entry maps all 2 MB. A level-2 entry covers 512 × 2 MB = 1 GB the same way. The walk then stops early, and the address bits that would have indexed the skipped level become part of the offset: 9 + 12 = 21 bits, and 2²¹ bytes = 2 MB.

**Why it exists.** Programs that touch large amounts of memory run out of TLB reach (section 1.5). Mapping 1 GB with 4 KB pages takes 1 GB / 4 KB = 262,144 translations; with 2 MB pages it takes 1 GB / 2 MB = 512. One TLB entry now covers 2 MB / 4 KB = 512 times more memory, and each walk is one read shorter.

**When it's used.** Either the program asks explicitly, or the OS uses huge pages automatically when it can.

**How an automatic huge page gets created, following one example.** A program `mmap()`s 1 GB of anonymous memory, and the OS is set to use huge pages automatically.

1. The program first touches an address in a 2 MB-aligned chunk of the region.
2. On the fault, the OS checks that the whole aligned 2 MB chunk lies inside the region. It must, because one huge-page entry maps the whole chunk: if part of it lay outside, the program could use addresses it never reserved. The OS then tries to allocate 2 MB of contiguous free frames (an order-9 block, section 1.7).
3. If it succeeds, it zeroes all 2 MB and writes one level-3 entry marked "huge". The rest of that 2 MB will never fault.
4. If it fails, it falls back to a normal 4 KB page. A background thread may later gather the 512 small pages into one huge page.

**What it costs.**

- **Finding 2 MB of contiguous free RAM.** On a fragmented system that means compaction (section 1.7) inside the fault: a latency spike.
- **Bloat.** A 2 MB page whose program uses 8 KB still takes 2 MB.
- **A bigger first touch.** Zeroing 2 MB is 512 times more work than zeroing 4 KB, so one fault gets slower even as total faults drop.

### In Linux

**Explicit huge pages: hugetlbfs.** **hugetlbfs** is a pool of huge pages reserved in advance (for example, by writing a count to `/proc/sys/vm/nr_hugepages`). Programs get them by mapping files in a hugetlbfs mount or with `mmap(MAP_HUGETLB)`. They're guaranteed, because they were set aside before memory fragmented, and they're never swapped. The price is that the memory is set aside whether used or not.

**Automatic huge pages: THP.** **THP** (transparent huge pages) is the automatic kind, for anonymous memory and shared memory ([docs](https://docs.kernel.org/admin-guide/mm/transhuge.html)).

- **Modes.** Set in `/sys/kernel/mm/transparent_hugepage/enabled`:
  - `always`: anywhere possible.
  - `madvise`: only in regions the program marks with `madvise(MADV_HUGEPAGE)`.
  - `never`.
- **khugepaged** is a kernel thread that scans memory in the background and collapses runs of 512 small pages into one huge page. That's step 4 of the example above.
- **How you'd notice.** `AnonHugePages` in `/proc/meminfo` shows how much anonymous memory is in THPs. In `/proc/vmstat`, `thp_fault_alloc` counts faults that got a huge page and `thp_fault_fallback` counts faults that had to fall back to 4 KB pages.
- **The size depends on the base page.** A level-3 ("PMD") entry covers one full table's worth of pages. With 4 KB pages that's 512 × 4 KB = 2 MB. With 16 KB pages it's 2048 × 16 KB = 32 MB, and with 64 KB pages 8192 × 64 KB = 512 MB. Blocks that big are rarely free on a phone and waste a lot when partly used, so phones with bigger base pages don't use PMD-sized THP.

**mTHP (multi-size THP).**

- **What it is.** For anonymous memory since Linux 6.8, mTHP lets the kernel allocate in-between sizes from 16 KB up, as one physically contiguous block, still mapped with ordinary 4 KB PTEs. Keeping 4 KB PTEs means programs still see 4 KB pages: they can change permissions on a single 4 KB page, and the kernel can split the block back up if it must.
- **Switching it on.** Each size is enabled separately in `/sys/kernel/mm/transparent_hugepage/hugepages-<size>kB/enabled`.
- **Why it helps.** A 64 KB block is far easier to find than 2 MB, and wastes less. It is filled in one fault instead of 64 KB / 4 KB = 16, so it cuts faults on densely used memory 16× ([LWN](https://lwn.net/Articles/954094/)).

**arm64 contiguous PTEs** (Linux 6.9).

- **What it is.** Arm64 page-table entries have a **contiguous bit**. When 16 adjacent, aligned 4 KB PTEs (16 × 4 KB = 64 KB) map one physically contiguous 64 KB block and all have the bit set, the TLB may cache the whole block as a single entry. The bit is the kernel's promise that the 16 entries really do form one block, so the hardware can safely treat them as one. Linux sets this bit automatically for suitable mTHP blocks ([LWN](https://lwn.net/Articles/955575/)).
- **Why it matters.** mTHP plus contiguous PTEs is the "huge pages for phones" story: most of the TLB win, at a size compaction can actually deliver, and still compatible with apps that assume 4 KB pages.

![Figure 1.13: the same 64 KB mapped with 4 KB pages, 16 KB pages, and a 64 KB mTHP folio with the contiguous bit](../figures/fig-1-10-mapping-sizes.svg)

*Figure 1.13. Bigger mapping units cut faults and TLB entries. The 64 KB mTHP case keeps 4 KB PTEs, so 4 KB-page apps still work, yet costs one fault and one TLB entry. A "folio" is the kernel's name for a block of contiguous pages managed as one (section 1.7).*

**Large folios in the page cache.** File systems can also cache files in multi-page blocks, so file mappings (model weights, say) get the same benefit. Nice to know.

**The VMM bridge.** Backing guest RAM with huge pages shortens the two-dimensional walk (section 1.4). It pays off fully only when both levels use them. A 2 MB guest page on top of 4 KB host pages still needs 4 KB TLB entries. The TLB caches the combined translation, guest-virtual straight to host-physical. The guest's 2 MB block is contiguous only in guest-physical memory; the host may have scattered it across 512 unrelated 4 KB frames. So the combined mapping is only contiguous 4 KB at a time.

## 1.11 Pinning pages

### The concept

**What it is.** **Pinning** a page is a promise from the OS that the page stays in the same physical frame and stays in RAM until someone unpins it.

**Why it exists.** Normally the OS may move, swap or reclaim any user page, because it can fix the page table afterwards and the program never knows. Some hardware doesn't go through the page table:

- A device doing **DMA** (direct memory access) reads and writes RAM by itself, using addresses it was given in advance. A network card, a GPU or an NVMe drive all work this way.
- If the OS moved the page, the device would keep writing to the old frame, which might by then belong to someone else.

So memory a device will access must be pinned for as long as the device might touch it.

**When it happens.** Whenever a driver sets up DMA into user memory: direct I/O, GPU buffers, network zero-copy, high-speed I/O rings, and passing a whole device through to a VM.

**How it works, following one example.** Your VMM passes a physical network card through to a guest. The card must DMA straight into guest RAM. The device-passthrough framework (VFIO, below) does this when the VMM registers guest memory for DMA:

1. The VMM asks the kernel to make its guest-RAM mapping reachable by the device.
2. The kernel walks the range page by page, faulting in any page not yet in RAM.
3. It pins every page: it marks each frame "do not move, do not reclaim".
4. It programs the **IOMMU** (the MMU for devices: hardware that translates the addresses a device uses into physical addresses) so that the card's guest-physical addresses lead to those frames.
5. The guest's driver now gives the card buffer addresses, and the card DMAs into guest RAM directly.

**What it costs.**

- A pinned page can't be compacted, swapped, reclaimed or moved. Pinning a lot of memory therefore defeats overcommit, because pinned memory must really exist in RAM. It also fragments RAM: each pinned frame stays exactly where it is, and one immovable frame spoils its whole 2 MB run (section 1.7).
- In the example, *all* of guest RAM is pinned. The guest can tell the card to DMA into any guest page at any moment, and the VMM can't know which ones in advance, so every page must stay put. A VM with a passed-through device therefore can't be overcommitted at all.
- **How you'd notice.** Huge-page and CMA allocations start failing even with plenty of free memory. Or the pin itself fails because it exceeds the process's locked-memory limit (`ulimit -l`). VFIO charges pinned pages against that limit, because pinned memory can't be reclaimed, just like memory locked with `mlock()`, and the limit stops one user from tying up all of RAM.

### In Linux

- **`pin_user_pages()`** takes a range of user addresses, faults the pages in if needed, and pins them so they can't be moved or freed until `unpin_user_pages()` is called. It's the variant meant for DMA. The older **`get_user_pages()`** also takes a reference on each page but doesn't mark it as being used for DMA. A file system could then write a page back to disk while a device was still writing into it, and save half-updated data. Pinned pages are marked, so the rest of the kernel can tell. That's why the separate pin API exists ([docs](https://docs.kernel.org/core-api/pin_user_pages.html)).
- **`FOLL_LONGTERM`** is a flag for pins with no time bound, such as VFIO passthrough or RDMA (network cards that read and write remote machines' memory directly). Before pinning, the kernel moves the page *out* of CMA regions and ZONE_MOVABLE. Those areas promise their pages can always be moved, and a long-term pin would break that promise.
- **VFIO** is the Linux framework that gives a user-space process (your VMM) safe, direct control of a physical device, using the IOMMU to fence it in. Its DMA-mapping ioctl is what pins guest RAM in the example above.

## 1.12 userfaultfd: page faults handled in user space

### The concept

**What it is.** **User-space paging** lets a program, rather than the kernel, decide what goes into a page when a fault happens.

**Why it exists.** Normally the kernel decides what goes into a page on a fault: zeros, file data, or a swapped-out copy. Sometimes the data lives somewhere the kernel can't read by itself:

- in a VM snapshot on another machine,
- in a compressed archive only your program understands,
- in an object your garbage collector is busy moving.

User-space paging lets your program fill in the page on demand. The idea is old: Mach's **external pagers** let a user-space server supply the pages of a memory object.

**When it happens.** Only for memory ranges a program has explicitly registered, and only on the fault kinds it asked for.

**How it works, following one example: resuming a VM from a snapshot.** A 4 GB guest's memory is saved in a snapshot file. The goal is to start running in milliseconds, without first loading 4 GB.

1. The VMM maps 4 GB of empty anonymous memory for guest RAM and registers the range for user-space paging.
2. The VMM starts a handler thread, restores vCPU state, and starts the vCPUs at once.
3. A vCPU touches guest memory at a page nobody has loaded yet. Through KVM this becomes an ordinary host fault on the VMM's mapping (section 1.6). The vCPU thread sleeps in the kernel.
4. The kernel sends the handler thread a message containing the faulting address.
5. The handler reads that 4 KB from the snapshot file (or network) and asks the kernel to install it at that address.
6. The kernel maps the page and wakes the vCPU thread. Its access is retried and succeeds.

Pages the guest never touches are never loaded. Firecracker restores microVMs this way ([docs](https://github.com/firecracker-microvm/firecracker/blob/main/docs/snapshotting/handling-page-faults-on-snapshot-resume.md)).

```mermaid
sequenceDiagram
    participant T as Faulting thread<br/>(app thread or vCPU)
    participant K as Kernel
    participant H as Handler thread
    participant S as Backing store<br/>(snapshot file, network,<br/>GC's old copy)
    T->>K: touches a registered page<br/>that has no contents yet
    K-->>H: fault message: address
    Note over T,K: faulting thread sleeps in the kernel
    H->>S: get the data for that page
    S-->>H: page contents
    H->>K: install page (UFFDIO_COPY)
    K->>K: map page, wake faulting thread
    K-->>T: access retried, succeeds
```

*Figure 1.14. The kernel still owns the page tables; user space only decides what goes into the page.*

**Two other uses worth knowing.**

- **Garbage collection on Android.** A **garbage collector** (GC) is the part of a language runtime that finds unused objects and frees them. A *compacting* GC also moves live objects together to remove gaps. Android's runtime, **ART**, has a concurrent compacting GC that uses user-space paging. It shipped through the updatable ART module from around the Android 13 era, on kernels with userfaultfd.
  - **The problem.** While the GC moves objects, app threads keep running and might read an object that hasn't been moved yet. The traditional fix is a **read barrier**: extra code on every object load that checks whether the object has moved. That slows every load.
  - **The trick.** ART instead has the app thread fault on the first touch of a page that isn't compacted yet. The GC then compacts that page on demand and installs it. The cost is one fault per page instead of a check on every load.
- **Live snapshots.** Write-protect a range. Each first write to a page then traps, so the handler can copy the page's old contents before letting the write go ahead.

**What it costs.** Every fault in the range is a round trip through another thread: the faulting thread sleeps, the handler wakes and works, then the faulting thread wakes. That's two thread switches plus whatever the handler does. And if the handler thread dies or deadlocks, every thread that faults on the range hangs forever, because the kernel has handed the job of filling those pages to the handler and has no other way to fill them.

### In Linux

**userfaultfd** is the Linux interface for this. A program gets a file descriptor (`uffd`) from the `userfaultfd()` system call and registers memory ranges with it. The handler thread `read()`s fault messages from the descriptor and resolves them with ioctls ([docs](https://docs.kernel.org/admin-guide/mm/userfaultfd.html)). It offers three modes:

| Mode | Fires when | Resolve with | Used for |
| --- | --- | --- | --- |
| Missing | The page has no mapping at all | `UFFDIO_COPY` (copy in data), `UFFDIO_ZEROPAGE` | Lazy loading, snapshot restore, ART's GC |
| Minor | The data is already in the page cache, but this process hasn't mapped it (shared memory, hugetlbfs) | `UFFDIO_CONTINUE` (map the existing page) | Lazily mapping shared memory whose contents already exist |
| Write-protect | A write hits a page the handler protected | `UFFDIO_WRITEPROTECT` (lift the protection) | Live snapshots, recording which pages a program writes |

The demo below shows the whole protocol:

1. The main thread creates the descriptor and does a version handshake (`UFFDIO_API`).
2. It maps four anonymous pages and registers them in missing mode.
3. A handler thread waits for fault messages and answers each with `UFFDIO_COPY`.

Each first touch of a registered page blocks until the handler fills it.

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

- **Who handles the fault.** Usually a separate handler thread, as above. With the `UFFD_FEATURE_SIGBUS` option, the faulting thread instead gets a `SIGBUS` signal and resolves the fault itself.
- **If the handler dies, the faulting threads hang.** A lazy-loading VMM must treat its fault handler as critical: a crashed handler leaves vCPUs stuck in the kernel.
- **Security.** By default (`vm.unprivileged_userfaultfd=0`), an unprivileged process can only catch faults taken in user mode. Catching faults the *kernel* takes on user memory (inside `copy_from_user()`, say) needs the `CAP_SYS_PTRACE` privilege. Being able to pause the kernel in the middle of a copy makes race-condition exploits much easier.

## 1.13 What changes on a consumer device

- **Latency, not throughput, is the goal.** Direct reclaim and major faults on the UI thread show up as dropped frames. The budgets are RAM and battery.
- **Bigger mapping units, sized for phones.** Use 16 KB base pages (section 1.3), and mTHP with contiguous PTEs (section 1.10), instead of 2 MB THP, which needs too much contiguous memory.
- **The biggest tenant is often model weights.** Map them read-only from flash with `mmap()` of the file. They're then clean file pages: under pressure they can be dropped and re-read later, with no swap needed.
- **The rest of the toolkit.** Compressed swap (zram), pressure-driven user-space killing (PSI plus lmkd), per-app cgroup limits, and CMA for camera and display buffers (sections 1.7 to 1.9).

**How to talk about this as a VMM engineer:** "Guest RAM is just a big anonymous mapping to the host. EPT or stage-2 faults land in the same `handle_mm_fault()` as any process fault. Huge pages shorten the two-level walk, device passthrough pins pages, and userfaultfd lets the VMM supply pages lazily, for example on snapshot restore. On a device the same machinery is tuned for latency: compressed swap, pressure signals and a user-space killer."

## Self-test

1. Name four things virtual memory buys you over using physical addresses directly.
   <details><summary>Answer</summary>Isolation between processes; the same simple layout in every process wherever its frames are; lazy allocation (and so overcommit); sharing frames between processes; the freedom to swap, compress or move pages without the program noticing.</details>
2. A program `mmap()`s 1 GB and touches 10 MB of it. What do VSZ and RSS show, and why do they differ?
   <details><summary>Answer</summary>VSZ (virtual size) grows by 1 GB because a region was recorded. RSS (resident set size) grows by about 10 MB because frames are assigned only on first touch, one page at a time.</details>
3. Why does a 4 KB-page, 4-level table use exactly 9 bits per level?
   <details><summary>Answer</summary>A table is one 4 KB page of 8-byte entries = 512 entries = 2⁹. Four levels × 9 bits + 12 offset bits = 48-bit addresses.</details>
4. Why not one flat page table?
   <details><summary>Answer</summary>For 48 bits it would need 2³⁶ entries × 8 B = 512 GB per process. A tree only allocates tables for the parts of the address space actually in use.</details>
5. What do the accessed and dirty bits in a PTE tell the OS, and who sets them?
   <details><summary>Answer</summary>The CPU sets accessed on any use and dirty on any write. Reclaim uses accessed to find pages nobody is using, and dirty to know which file pages must be written back before their frame can be freed.</details>
6. What does an address-space tag (ASID on arm64, PCID on x86) buy you?
   <details><summary>Answer</summary>TLB entries carry the ID of their address space, so switching processes doesn't require flushing the TLB; entries of several processes coexist.</details>
7. What is a TLB shootdown, why is it needed, and how do x86 and arm64 differ?
   <details><summary>Answer</summary>Removing a stale translation from every core that may cache it, after a mapping is removed or weakened. Hardware doesn't keep TLBs consistent with page tables. x86 sends inter-processor interrupts and waits for every core to acknowledge; arm64 uses broadcast TLBI instructions in hardware.</details>
8. Walk the first write to freshly `mmap()`ed anonymous memory in Linux.
   <details><summary>Answer</summary>TLB miss → walk finds no PTE → page fault → find the VMA (under a per-VMA lock) → the region allows writes → handle_mm_fault → do_anonymous_page allocates a zeroed frame (which may enter reclaim) and writes the PTE → return; the instruction re-runs and succeeds. A minor fault: no I/O.</details>
9. After `fork()`, the child writes to a heap page. What happens?
   <details><summary>Answer</summary>The PTE is read-only (fork made both copies read-only) but the region is writable, so the kernel treats it as copy-on-write: allocate a new frame, copy 4 KB, map the copy writable in the child, flush the stale TLB entry.</details>
10. Minor vs. major fault? Give one of each.
    <details><summary>Answer</summary>Minor: fixed without I/O (demand-zero, copy-on-write, page already in the page cache). Major: waits for storage (first read of a file page not in the page cache, swap-in from disk).</details>
11. When do you get SIGSEGV vs. SIGBUS?
    <details><summary>Answer</summary>SIGSEGV: no region contains the address, or the access breaks the region's permissions. SIGBUS: for example, touching a page of a file mapping that lies entirely past the end of the file.</details>
12. A 16 KB request arrives and the only free block is 64 KB. What does the buddy allocator do, and what happens on free?
    <details><summary>Answer</summary>Split 64 → 32 + 32, keep one 32 free, split the other into 16 + 16, hand out one 16 and keep the other free. On free, merge with the free 16 KB buddy into 32, then with the free 32 KB buddy into 64.</details>
13. Why can't you use `GFP_KERNEL` in an interrupt handler?
    <details><summary>Answer</summary>GFP_KERNEL allows the allocator to sleep (to reclaim memory or wait for I/O), and an interrupt handler isn't a task that can be put to sleep. Use GFP_ATOMIC and handle failure.</details>
14. How does the clock algorithm approximate LRU?
    <details><summary>Answer</summary>Sweep pages in a circle. If a page's accessed bit is set, clear it and move on (a second chance); if it's already clear, the page hasn't been used since the last sweep, so evict it.</details>
15. Why is a clean file page cheaper to evict than an anonymous page?
    <details><summary>Answer</summary>The clean page can be dropped and re-read from its file later. An anonymous page exists nowhere else, so it must be saved to swap (compressed RAM on a phone) first.</details>
16. kswapd or direct reclaim: which hurts latency, and when does each run?
    <details><summary>Answer</summary>Direct reclaim. kswapd is a background thread woken when free memory falls below the low watermark; it stops above high. Direct reclaim runs in the allocating task itself when free memory is below min, so that task stalls.</details>
17. What is zram, and what does it trade?
    <details><summary>Answer</summary>A block device whose storage is compressed RAM, used as swap. It trades CPU time (compress, decompress) for memory, avoiding slow and flash-wearing writes to storage.</details>
18. Why do phones decide kills from user space on pressure signals rather than letting the kernel OOM killer run?
    <details><summary>Answer</summary>User space knows each app's importance (foreground, visible, cached), and pressure (time lost to stalls) shows trouble before memory is truly exhausted. The kernel OOM killer acts only after reclaim has failed, when the UI has already frozen, and it chooses mostly by size rather than importance.</details>
19. PSI `some` vs. `full`?
    <details><summary>Answer</summary>some: the share of time at least one task was stalled on memory. full: the share of time every non-idle task was stalled at once, so no useful work happened.</details>
20. Why use `memory.high` rather than `memory.max` for a background app group?
    <details><summary>Answer</summary>memory.high throttles the group with reclaim but never OOM-kills; memory.max is a hard wall that triggers an OOM kill inside the group.</details>
21. Name the costs of huge pages.
    <details><summary>Answer</summary>Finding 2 MB of contiguous free memory (compaction stalls at fault time), bloat (a mostly empty huge page still occupies 2 MB), and a slower individual fault (zeroing 2 MB).</details>
22. Why must DMA buffers be pinned, and why can't a long-term-pinned page stay in CMA?
    <details><summary>Answer</summary>The device uses the address it was given directly, so the page must not move or be evicted. CMA must be able to move its borrowed pages out to hand out contiguous buffers, so the kernel moves a page out of CMA before a FOLL_LONGTERM pin.</details>
23. Give two non-obvious uses of userfaultfd, and say what happens if the handler thread crashes.
    <details><summary>Answer</summary>Lazy loading, e.g. restoring a VM snapshot and loading guest RAM on first touch (Firecracker); Android ART's concurrent compacting GC, which compacts a page on first touch instead of using a read barrier; live snapshots with write-protect mode. If the handler dies, threads faulting on registered pages hang in the kernel.</details>
24. Why move a phone to 16 KB pages or 64 KB mTHP instead of 2 MB THP, and what breaks with 16 KB pages?
    <details><summary>Answer</summary>Each fault, TLB entry and page-table entry covers 4–16× more memory, so launches and boot get faster, while 16–64 KB blocks are still easy to find without heavy compaction and waste far less than 2 MB. What breaks: native libraries whose ELF segments are aligned to 4 KB (they can't be mapped), and code that hard-codes 4096 as the page size; memory use also rises a little.</details>
