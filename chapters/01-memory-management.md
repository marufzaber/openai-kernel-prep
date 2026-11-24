# Chapter 1: Memory management

Memory is the scarcest resource on a consumer device, and it's the subsystem closest to your migration work. Know four paths cold: translating an address, handling a fault, reclaiming under pressure, and tracking who touched what.

## 1.1 Address translation

A process's address space is an `mm_struct` holding a set of VMAs (`vm_area_struct`), one per mapped range. Since 6.1 the VMAs live in a maple tree, which readers can walk under RCU.

Linux models up to five page-table levels: PGD → P4D → PUD → PMD → PTE. Levels a configuration doesn't need are folded away at build time.

|  | x86-64 | arm64 |
| --- | --- | --- |
| Usual layout | 48-bit addresses, 4 levels, 4 KB pages | 48-bit addresses, 4 levels with 4 KB pages (39-bit uses 3 levels) |
| Page sizes | 4 KB base; 2 MB and 1 GB huge | 4 KB, 16 KB or 64 KB base, fixed at build time |
| Root pointer | One `CR3`; kernel in the upper half | `TTBR0_EL1` for user, `TTBR1_EL1` for kernel, chosen by the upper address bits |
| TLB tag | PCID | ASID |
| TLB shootdown | IPI to the other CPUs | Broadcast `TLBI` instructions; no IPI needed |

![Figure 1.1: page-table walk · 48-bit address, 4 KB pages](../figures/fig-1-1-page-table-walk.png)

Figure 1.1. A TLB miss costs up to four memory reads. A 2 MB mapping stops at the PMD and saves one.

A larger base page means fewer TLB misses and fewer faults, and more memory wasted per mapping. That trade is live on devices: Apple silicon uses 16 KB pages, and Android added 16 KB support in Android 15.

## 1.2 The page-fault path

```text
CPU exception
└─ do_page_fault()                  arm64  (x86: exc_page_fault → do_user_addr_fault)
   ├─ lock_vma_under_rcu()          per-VMA read lock, 6.4+; falls back to mmap_lock
   └─ handle_mm_fault()
      └─ __handle_mm_fault()        allocates missing upper levels
         └─ handle_pte_fault()
            ├─ do_anonymous_page()  first touch of anonymous memory: zero-filled page
            ├─ do_fault()           file-backed: page cache lookup, readahead, maybe I/O
            ├─ do_swap_page()       PTE holds a swap entry: bring the page back
            └─ do_wp_page()         write to a read-only PTE: copy-on-write or reuse
```

- A **minor fault** is resolved without I/O (zero-fill, or the page is already in the page cache). A **major fault** waits for storage. On a device, a major fault on the UI thread is a dropped frame.
- Before 6.4, every fault took the process-wide `mmap_lock` for reading, so one thread calling `mmap()` stalled faults in every other thread. Per-VMA locks removed that for most faults ([LWN](https://lwn.net/Articles/937943)).
- `userfaultfd` hooks in here. A missing fault in a registered range calls `handle_userfault()`, which queues a message and puts the thread to sleep.
- A kernel-mode fault on a user address is fixed up through the exception table, which is how `copy_from_user()` returns `-EFAULT`. Any other kernel fault is an oops.

## 1.3 Physical allocation

- **Buddy allocator:** one free list per order, 0 to 10 (4 KB to 4 MB with 4 KB pages). Order-0 requests come from per-CPU lists without taking the zone lock. Chapter 11 has a working model.
- **Migrate types** (unmovable, movable, reclaimable, CMA) group pages so compaction can rebuild large blocks.
- **CMA** reserves a region at boot for large contiguous buffers (camera, display, codecs). It lends the region to movable pages until a driver claims it.
- **Slab (SLUB)** carves pages into objects for `kmalloc()`. `vmalloc()` gives virtually contiguous memory built from scattered pages.
- **Folios** (5.16): a `struct folio` is one or more pages managed as a unit. New mm code takes folios, which removes the head-page/tail-page ambiguity of `struct page`.
- **GFP flags** say what the allocator may do. `GFP_KERNEL` may sleep and reclaim. `GFP_ATOMIC` never sleeps and may dip into reserves, so it's the one for IRQ context and under spinlocks. `GFP_NOWAIT` fails fast.

## 1.4 Reclaim and memory pressure

Each zone has three watermarks: high, low and min. Free memory falling through them is the escalation ladder.

![Figure 1.2: memory-pressure escalation · 4 stages and the PSI shortcut](../figures/fig-1-2-memory-pressure.png)

Figure 1.2. The design goal on a device is to stay out of the two coloured boxes: act on PSI while kswapd can still keep up.

| Kind of page | Cost to reclaim |
| --- | --- |
| Clean file page | Drop it; a later fault re-reads it |
| Dirty file page | Write it back first |
| Anonymous page | Needs swap; on a device that means zram |
| Slab (dentries, inodes) | Shrinker callbacks |

Knobs and facts worth quoting ([vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html)):

- `vm.swappiness` ranges 0–200, default 60. At 100, swap and file I/O count as equal cost. With zram, swap is cheaper than flash I/O, so values above 100 are reasonable.
- `vm.watermark_scale_factor` (default 10, meaning 0.1% of memory; maximum 3000) sets how early kswapd wakes. Raising it spends free memory to avoid direct-reclaim stalls.
- **MGLRU** (6.1) replaces the active/inactive lists with numbered generations. Aging clears accessed bits in batches. Eviction takes the oldest generation and never the two youngest. `lru_gen/min_ttl_ms` protects the last N ms of working set and calls the OOM killer if it can't, which trades a kill for a frozen UI ([docs](https://docs.kernel.org/admin-guide/mm/multigen_lru.html)).
- **zram** is a compressed RAM block device used as swap. The docs assume about 2:1 compression. It costs CPU time, not flash writes ([docs](https://docs.kernel.org/admin-guide/blockdev/zram.html)).
- **OOM killer:** picks the task with the highest badness score (resident, swap and page-table memory), shifted by `oom_score_adj`. A value of −1000 exempts the task.

cgroup v2 gives per-group control ([docs](https://docs.kernel.org/admin-guide/cgroup-v2.html)):

| File | Meaning |
| --- | --- |
| `memory.min` | Hard protection: never reclaimed below this |
| `memory.low` | Best-effort protection |
| `memory.high` | Throttle point: heavy reclaim, never an OOM kill |
| `memory.max` | Hard limit: OOM kill inside the cgroup |
| `memory.reclaim` | Write an amount to reclaim it proactively |
| `memory.oom.group` | Kill the whole cgroup together or not at all |

**PSI (pressure stall information)** measures time lost to waiting, which is what users feel. `some` means at least one task was stalled. `full` means every non-idle task was stalled at once. Read `/proc/pressure/memory`, or register a trigger and `poll()` it ([docs](https://docs.kernel.org/accounting/psi.html)):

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

Windows can be 500 ms to 10 s. An unprivileged monitor must use a multiple of 2 s. When I ran this sample without `CAP_SYS_RESOURCE`, the 1 s window returned `EINVAL` and a 2 s window worked.

Android's `lmkd` is the reference design for a device: a user-space daemon on PSI triggers. Its defaults are a 70 ms partial stall for the low-memory signal and a 700 ms complete stall for the critical one. It kills by app priority band. The in-kernel low-memory killer it replaced was removed in 4.12 ([AOSP](https://source.android.com/docs/core/perf/lmkd)).

## 1.5 Huge pages

- **THP** backs anonymous and shmem memory with PMD-size pages: 2 MB with a 4 KB base page, 32 MB with 16 KB, 512 MB with 64 KB. Modes are `always`, `madvise` and `never`. `khugepaged` collapses small pages in the background ([docs](https://docs.kernel.org/admin-guide/mm/transhuge.html)).
- **mTHP** (6.8) allocates in-between sizes such as 16 KB to 64 KB, still mapped by PTEs. It cuts fault counts, and on arm64 the contiguous-PTE bit lets one TLB entry cover the run.
- Costs: compaction stalls at fault time (the `defrag` setting), and memory bloat when a mostly empty huge page stays resident.
- For migration you know the catch: dirty tracking at 2 MB granularity is useless, so KVM splits huge mappings when dirty logging starts.

## 1.6 Pinning pages (GUP)

- `get_user_pages()` takes a plain reference. `pin_user_pages()` (`FOLL_PIN`) marks the page as possibly under DMA by adding 1024 to its refcount, so `folio_maybe_dma_pinned()` can tell ([docs](https://docs.kernel.org/core-api/pin_user_pages.html)).
- `FOLL_LONGTERM` is for pins with no bounded lifetime, such as RDMA or VFIO passthrough. The kernel first migrates the page out of CMA and movable zones, because a pinned page can never move again.
- A pinned page can't be migrated, compacted or reclaimed. That's why device passthrough pins all guest RAM and defeats overcommit.

## 1.7 userfaultfd

| Mode | Fires when | Resolve with | Used for |
| --- | --- | --- | --- |
| Missing | The page isn't present | `UFFDIO_COPY`, `UFFDIO_ZEROPAGE` | Postcopy migration |
| Minor | The page is in the page cache but not mapped (shmem, hugetlbfs) | `UFFDIO_CONTINUE` | Postcopy over shared memory |
| Write-protect | A write hits a protected page | `UFFDIO_WRITEPROTECT` | Snapshots, user-space dirty tracking |

Postcopy works like this: the destination registers guest RAM and starts the vCPUs. A handler thread fetches each faulting page from the source and installs it with `UFFDIO_COPY`. KVM needed no changes, because guest faults go through the same host fault path ([docs](https://docs.kernel.org/admin-guide/mm/userfaultfd.html)).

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

Output: `page 0 starts with 'A'` through `page 3 starts with 'D'`. Each first touch blocked in the kernel until the handler thread supplied the page.

With the default `vm.unprivileged_userfaultfd=0`, an unprivileged process can only catch faults taken in user mode. Catching kernel-mode faults needs `CAP_SYS_PTRACE`, because stalling the kernel inside `copy_from_user()` widens race windows for exploits.

## 1.8 What changes on a device

| Topic | Server (your world) | Consumer device |
| --- | --- | --- |
| Swap | Often none, or disk | zram, always |
| Out of memory | Kernel OOM killer per cgroup | A user-space killer on PSI acts first and kills by app priority |
| Goal | Throughput and density | No dropped frames, fast app resume, battery life |
| Large buffers | hugetlbfs, 1 GB pages | CMA for camera and display; mTHP |
| Biggest tenant | Guest RAM | Model weights: map them read-only from flash so clean pages can be dropped |

## Self-test

1. **Walk the first write to fresh anonymous memory.** Exception → `do_page_fault` → per-VMA lock → `handle_mm_fault` → `do_anonymous_page` allocates a zeroed folio (possibly entering reclaim), charges the memcg, sets the PTE, returns. No I/O, so it's a minor fault.
2. **kswapd or direct reclaim: which hurts latency?** Direct reclaim. It runs in the allocating task below the min watermark. kswapd runs in the background between low and high.
3. **Why not `GFP_KERNEL` in an interrupt handler?** It may sleep to reclaim, and IRQ context can't sleep. Use `GFP_ATOMIC` or move the work to a thread.
4. **PSI `some` vs. `full`?** `some`: at least one task stalled. `full`: all non-idle tasks stalled, meaning no useful work was done.
5. **Which ioctl resolves a postcopy fault?** `UFFDIO_COPY` for a missing page (`UFFDIO_CONTINUE` for a minor fault on shared memory).
6. **Why can't a long-term pinned page sit in CMA?** A pin makes it unmovable, and CMA must be able to evict pages to hand out contiguous ranges. The kernel migrates the page out first.
7. **What does MGLRU change?** Generations instead of two lists, batched accessed-bit scanning through page tables, and a working-set floor (`min_ttl_ms`).
