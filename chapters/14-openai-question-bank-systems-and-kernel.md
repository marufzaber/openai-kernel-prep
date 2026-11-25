# Chapter 14: OpenAI question bank: systems and kernel

> **Why it matters:** These are the short-answer questions of the technical conversations and the kernel deep dive: both roles, every systems round. Drill them out loud in under two minutes each, then open the answer and compare.

## At a glance

The 10 most likely to come up, as OS ideas first. If you can only drill ten, drill these.

- **Q12. What happens in `read()`?** Trap into kernel mode → dispatch by call number → find the open file behind the descriptor → serve from the file cache (storage on a miss) → copy to the caller → return, maybe switching tasks.
- **Q13. A program allocates 1 GB, then touches it.** Allocation only reserves address space; each first touch faults in a zeroed page (**demand paging**). Under pressure the OS reclaims memory, and as a last resort kills a process. Same as guest RAM in your VMM.
- **Q15. Why can't you sleep holding a spinlock?** Waiters busy-wait, and a holder that disabled preemption or interrupts may never be scheduled again: deadlock.
- **Q1. What may an interrupt handler do?** Acknowledge the device and defer the rest. It has no thread of its own to put to sleep, so no blocking, no sleeping locks, no touching user memory.
- **Q5. Which primitive protects shared state?** Don't share → atomic → spinlock (interrupt involved or tiny section) → sleeping lock (holder may block) → read-copy-update (read-mostly pointers).
- **Q16. A bad pointer reaches a system call.** The kernel checks the range is user memory and recovers from a fault there with an error instead of crashing. Copy user data once, validate the copy, use only the copy.
- **Q27. What must happen before `fsync()` returns?** The file's data reaches its blocks, the metadata change commits in the journal, and the drive's write cache is flushed, in that order.
- **Q37. The device hangs after about three days.** Detect it (watchdog, lockup detectors), keep the log across the reboot, then suspect time arithmetic that breaks when a counter wraps, slow leaks and saturating counters.
- **Q33. Model inference runs and the UI stutters.** Measure first; then give the UI priority and a fast core, cap the background work, and check for priority inversion on shared locks.
- **D3 / D6. Lifetime bugs.** Take a reference while the lookup is still protected; stop timers and deferred work *before* the object is freed.
- **The Linux names behind these:** `ksys_read()`, `copy_to_user()`, `copy_from_user()`, ext4's jbd2 journal, `hung_task`, `time_after()`, cgroup `cpu.max` and `uclamp.min`, `kref_get_unless_zero()`. Each is explained where its question is.

## How to drill

Answer out loud, timed; open the answer and note what you *missed*; start the next session with those. Give the any-OS answer first: the **In Linux** part is the follow-up a kernel interviewer pushes into. Section references point to the chapter that teaches the topic.

## Group A: embedded fundamentals

Questions marked **(Reported)** are listed in a prep site's OpenAI embedded guide ([Dataford](https://dataford.io/interview-guides/openai/embedded-engineer), aggregated, not first-hand); the rest are close variants. All are any-OS concepts; the Linux line is the follow-up.

**1. Process, thread, interrupt handler: what's the difference, and what may an interrupt handler do?** (Reported.)

<details><summary>Answer</summary>

A process has its own address space. Threads share one and each has its own stack. An interrupt handler runs on top of whatever was interrupted, with no context of its own to sleep in. So it must not block, take sleeping locks, or touch user memory: it acknowledges the device and defers the rest to a thread.

**In Linux:** the deferred part runs in a threaded IRQ handler, a softirq or a workqueue (section 9.3).

</details>

**2. How do you tell a memory leak from fragmentation from stack exhaustion?**

<details><summary>Answer</summary>

- **Leak:** allocated bytes grow steadily and never come back.
- **Fragmentation:** allocations fail while total free memory is still ample (no large enough contiguous block).
- **Stack exhaustion:** corruption or a fault right at a stack boundary.

Confirm with allocator statistics over time, the largest free block, and stack high-water marks or guard pages.

</details>

**3. How do you debug a stack overflow?**

<details><summary>Answer</summary>

Put a guard page or canary below the stack so the overflow faults immediately. Read the fault address and stack pointer from the crash log, then find the deep call chain or large local array.

**In Linux:** `CONFIG_VMAP_STACK` (allocate kernel stacks in a virtually mapped area) gives every kernel stack a guard page for exactly this.

</details>

**4. Design an interrupt handler for a sensor that fires 1,000 times a second.**

<details><summary>Answer</summary>

The handler only reads status and acknowledges. Samples go into a pre-allocated ring (section 11.1) and are processed in a thread. Bound the worst-case time with interrupts off, and say what happens on overflow: drop the oldest and count it.

</details>

**5. Which primitive protects shared state?**

<details><summary>Answer</summary>

In order of preference:

1. **No sharing**: per-CPU data or message passing.
2. **Atomic** for a single counter or flag.
3. **Spinlock** (a lock whose waiters busy-wait) when an interrupt handler is involved or the section is tiny.
4. **Mutex** (a lock whose waiters sleep) when the holder may block.
5. **RCU** (read-copy-update: readers take no lock; writers publish a new copy and free the old one only after every reader that might see it has finished) for read-mostly pointers (Chapter 2).

</details>

**6. What is priority inversion and how is it fixed?** (Reported.)

<details><summary>Answer</summary>

A low-priority task holds a lock a high-priority task needs, and a medium-priority task keeps the holder off the CPU, so the high-priority task waits on the medium one. **Priority inheritance** temporarily raises the holder to the waiter's priority. Most RTOSes offer it on mutexes; in Linux it's the `PTHREAD_PRIO_INHERIT` mutex attribute (built on PI futexes) and the kernel's rt-mutexes.

</details>

**7. How do you trade RAM, flash, CPU time, latency and energy?**

<details><summary>Answer</summary>

Name the scarce resource first. A lookup table spends flash to save CPU; compression spends CPU to save RAM; batching spends latency to save energy. Then give the number that justifies the choice.

</details>

**8. Explain caches, virtual memory and DMA to a new engineer.**

<details><summary>Answer</summary>

Caches keep recently used memory close to the CPU, so data layout and false sharing matter. Virtual memory gives each process its own address map, enforced by the MMU (Chapter 1). DMA lets a device read and write RAM directly, which needs address translation (an IOMMU) and cache syncing (section 9.5).

</details>

**9. Write a filter that removes noise from a sensor stream in real time.** (Reported.)

<details><summary>Answer</summary>

An exponential moving average needs one state variable: `y += (x - y) >> k` in fixed point; larger `k` smooths more and lags more. A median of the last few samples rejects spikes better. State which noise you're fighting.

</details>

**10. Explain Rust ownership and borrowing to a C++ programmer.** (Reported, if you claim Rust.)

<details><summary>Answer</summary>

One owner per value, like a `unique_ptr` the compiler enforces everywhere. Borrows are references the compiler proves can't outlive the owner, and a mutable borrow excludes all other borrows (Chapter 10).

</details>

**46. Design a driver framework for a family of sensors on different buses (I2C, SPI).** (Reported.)

<details><summary>Answer</summary>

Separate three things: the **bus** (how bytes move: I2C, SPI), the **device** (which registers mean what), and the **class interface** user space sees (a sample stream with units and timestamps, regardless of chip). Each sensor driver describes its registers once against a register-access layer that hides the bus, so one driver serves the I2C and SPI variants. The board description (device tree or ACPI) says which chip sits on which bus, and the driver model matches and probes it (Chapter 9). Buffered samples go through a ring with timestamps taken in the interrupt.

**In Linux:** **regmap** (register-map abstraction over I2C, SPI and MMIO, with caching) and the **IIO** subsystem (industrial I/O: the class interface for ADCs, IMUs and other sensors, with buffers and triggers).

</details>

**47. Design logging for a device with limited flash. How do you ensure no logs are lost in a crash?** (Reported.)

<details><summary>Answer</summary>

- **Hot path in RAM:** a fixed-size ring of records, overwriting the oldest and counting drops (section 16.4). Writing to flash on every line wears it out and adds latency.
- **Crash survival:** keep the ring (or the last part of it) in a reserved RAM region that survives a warm reset, and copy it to flash on the next boot. On a panic, flush synchronously; on a hard hang, the watchdog reset still leaves the RAM region.
- **On flash:** append-only segments, each record with a length, sequence number and CRC, so recovery stops cleanly at a torn tail (section 16.3). Rotate segments by size, rate-limit chatty sources, and batch writes so each flash page is written once.
- **Say the limit honestly:** a power cut loses whatever was only in volatile RAM; shrink that window with periodic flushes, or a small capacitor-backed write on brown-out where hardware allows.

**In Linux:** the printk ring buffer read through `/dev/kmsg`, **pstore/ramoops** (kernel log kept in reserved RAM across reboot, section 5.9), and a user-space logger that writes size-capped files.

</details>

## Group B: likely from the job postings

### The concept

**11. What happens between power-on and the first user process?** (Reported.)

<details><summary>Answer</summary>

Boot ROM → bootloader → kernel early setup (memory, interrupts, timers) → drivers initialise → root filesystem mounted → the first user process (`init`) starts the rest. Each stage verifies the signature of the next before running it, so a tampered stage doesn't boot (sections 7.6 and 8.6).

</details>

**12. Trace a `read()` system call.**

<details><summary>Answer</summary>

**Any OS:**

1. The C library puts the call number and arguments in registers and executes a trap instruction (`svc` on arm64, `syscall` on x86-64).
2. The CPU switches to kernel mode at a fixed entry point, which saves the user registers and dispatches by call number.
3. The kernel looks up the open file behind the descriptor in the process's table and calls that filesystem's read.
4. The data comes from the in-memory file cache, or from storage on a miss, and is copied into the caller's buffer.
5. Return to user mode, possibly switching to another task on the way out.

**In Linux:** the handler is `ksys_read()` (the common body of the `read` syscall); the fd table yields a `struct file` (one open file: position, flags, operations); the cache is the **page cache**; the copy is `copy_to_user()` (copies to a user address and returns an error instead of crashing if it's bad).

</details>

**13. What happens when a program allocates 1 GB and then touches it?**

<details><summary>Answer</summary>

**Any OS with virtual memory:** a big allocation only reserves address space: no physical memory is used yet. Each first touch of a page faults, and the OS hands it a zeroed page (**demand paging**). If memory runs short, the OS reclaims caches and swaps or compresses, and as a last resort kills a process (Android's low-memory killer, iOS's jetsam).

**In Linux:** `malloc` calls `mmap`, which creates a VMA (one range of address space with uniform permissions); each fault goes through the page-fault handler (section 1.6); the last resort is the OOM killer. It's exactly what happens when your VMM `mmap`s guest RAM: the guest's first touch of each page faults it in on the host.

</details>

**14. What does a context switch cost?**

<details><summary>Answer</summary>

Saving and restoring registers and switching the address space take on the order of a microsecond. The larger cost is indirect: the new task runs with cold caches and TLB. Address-space tags in the TLB (ASID on Arm, PCID on x86) avoid a full flush on every switch; VPIDs do the same for VM exits.

</details>

**15. Why can't you sleep while holding a spinlock?**

<details><summary>Answer</summary>

Waiters on a spinlock busy-wait, burning their CPUs until you wake. And code holding a spinlock has preemption (and sometimes interrupts) off, so once you sleep the scheduler may never run you again, while the waiters spin forever: the system deadlocks. If the critical section must block, use a sleeping lock instead.

</details>

**16. How does the kernel survive a bad pointer passed to a system call?**

<details><summary>Answer</summary>

**Any OS:** the kernel never trusts a user address. It checks the range belongs to user space, and if touching it faults, the fault handler recognises the copy routine and makes the call fail with an error instead of crashing the kernel. It also copies the data in once and validates the copy, because user space can change the original at any time.

**In Linux:** `copy_from_user()` (copies from a user address; returns the bytes it couldn't copy) does the range check, and a fault inside it is redirected through the **exception table** (a list of instructions allowed to fault, with where to resume) to return `-EFAULT` (section 3.2).

</details>

**17. How do you decide between the kernel and user space for new code?**

<details><summary>Answer</summary>

Default to user space. Use the kernel only when the code must run in interrupt context, needs privileged hardware access, or the boundary crossing is too slow. Kernel code is harder to update, and a bug there compromises everything; microkernels (and Fuchsia) push even drivers out to user space for this reason. Often the answer is a thin driver exposing mechanism, with policy in a user-space service.

</details>

**18. How would you isolate untrusted code on the device?**

<details><summary>Answer</summary>

Layer it: a process sandbox (own user ID, filesystem and network view, a system-call filter, mandatory access control) for most code, and a protected VM for the highest-risk work. Say what each layer costs in memory, latency and complexity (section 8.8; protected VMs with pKVM in Chapter 4).

</details>

**19. How would you design a kernel interface for a new device feature?**

<details><summary>Answer</summary>

Walk through section 3.8: who calls it and how often, the object model (usually an fd), control vs. data path, blocking, evolution, security, failure modes, tests. Bring your KVM ioctl experience: you've lived with an interface you couldn't change.

</details>

**20. A device won't stay asleep. How do you find out why?**

<details><summary>Answer</summary>

**Any OS:** something is either waking the system (an interrupt, a timer, a network packet) or holding it awake (a driver or app that says "not now"). Find which: count wake reasons and hold-awake requests per source, then fix the worst one.

**In Linux:** read the wakeup-source statistics and the last wake IRQ, and look for devices stuck active under runtime PM (sections 7.4 and 7.5).

</details>

**21. The device hangs with no console output. What now?**

<details><summary>Answer</summary>

1. Is it alive at all? A hardware watchdog, a magic key combination, a heartbeat LED.
2. Read the log the previous boot left in RAM that survives a reset.
3. Turn on lockup detection and the earliest possible console.
4. If truly dead, halt the CPU with JTAG and read the program counter (Chapter 5).

**In Linux:** SysRq, pstore/ramoops (the RAM log that survives reboot), the soft/hard lockup detectors, and `earlycon`.

</details>

### In Linux

**22. How big is a kernel stack, and why does it matter?**

<details><summary>Answer</summary>

16 KB on x86-64, and on arm64 with 4 KB pages. It's fixed and small, so no deep recursion and no large local arrays in kernel code. (User-space threads get megabytes by default.)

</details>

**23. What makes a kernel patch reviewable?**

<details><summary>Answer</summary>

One logical change per patch. Each patch builds and works alone, so `git bisect` stays useful. The commit message says why, not only what. Refactoring is separate from behaviour change. Tests are included (Chapter 20).

</details>

**24. How do you validate a kernel change against regressions?**

<details><summary>Answer</summary>

KUnit (in-kernel unit tests) for units, kselftest for user-facing behaviour, syzkaller fuzzing for new interfaces, sanitizer builds (KASAN for memory errors, KCSAN for data races, lockdep for lock order), and a before/after benchmark on a representative workload.

</details>

**25. How do you carry product-specific kernel patches responsibly?**

<details><summary>Answer</summary>

Upstream what you can first. Keep the remaining delta small and commented. Rebase onto each long-term stable release on a schedule, and track every out-of-tree patch with an owner and a reason.

</details>

**26. Tell me about a hardware or firmware problem you diagnosed from software signals.**

<details><summary>Answer</summary>

Use your cross-boundary bug story (section 15.4): the symptom, the misleading first theory, the signal that broke the case, and the fix, with a number.

</details>

## Group C: posting keywords Group B missed

Storage, high-speed peripherals, thermal and regression statistics. More networking is in Group E.

### The concept

**27. What must happen before `fsync()` returns on a journaling filesystem?**

<details><summary>Answer</summary>

**Any OS:** the file's data must be on stable media, the metadata that points to it (size, block map) must be committed in the journal, and the drive's volatile write cache must be flushed, so a power cut can't lose either. Data goes first, so committed metadata never points at garbage.

**In Linux (ext4, default `data=ordered`):**

1. The file's dirty data pages are written to their final blocks.
2. jbd2 (ext4's journaling layer) commits a transaction with the metadata.
3. The commit block goes out with a cache flush and force-unit-access, so it's on stable media.
4. Only then does `fsync` return (sections 17.2–17.3).

</details>

**28. What is write amplification, and how does the OS reduce it?**

<details><summary>Answer</summary>

The device writes more to flash than the host sent, because it erases whole blocks and must move live data to free them (roughly 1 / (1 − fraction still valid)). Reduce it with sequential, log-structured writes (f2fs on Linux), TRIM/discard of freed blocks, batching small writes, and keeping swap and chatty logs off flash (section 17.4).

</details>

**29. Walk a received network packet up the stack.**

<details><summary>Answer</summary>

**Any OS:**

1. The network card writes the frame by DMA into a buffer the driver posted in a receive ring, then raises an interrupt.
2. Under load, one interrupt per packet would swamp the CPU, so the driver masks the interrupt and **polls** the ring in batches until it's empty, then re-enables it.
3. Packets of the same flow are merged, pass through IP and TCP, land in the socket's receive queue, and the blocked reader is woken.

**In Linux:** the polling is **NAPI** (run in softirq context with a budget per round), the merging is **GRO**, and the packet object is an `sk_buff` (Q40; Chapter 19). It's the same idea as virtio's "disable notifications while polling".

</details>

**30. How does Wi-Fi save power on a device?**

<details><summary>Answer</summary>

The radio sleeps between beacons and wakes for the DTIM beacon to learn whether the access point holds traffic for it. The cost is latency for incoming traffic. Wake-on-WLAN patterns let the system suspend while the radio filters packets.

</details>

**31. A device's DMA isn't cache-coherent. What must the driver do?**

<details><summary>Answer</summary>

**Any OS:** the CPU cache and RAM can disagree, and the device sees only RAM. Before the device reads a buffer, the CPU must **clean** (write back) its cached copy; before the CPU reads what the device wrote, it must **invalidate** its stale cached copy. Touching the buffer from the CPU while the device owns it is the bug.

**In Linux (arm64 SoCs):** the streaming DMA API does this: `dma_map_single()` (does the cache maintenance and returns the device's address for the buffer) hands the buffer to the device; `dma_sync_single_for_cpu()` hands it back before the CPU reads. `dma_alloc_coherent()` avoids the maintenance at the cost of uncached memory (section 9.5).

</details>

**32. How is thermal managed?**

<details><summary>Answer</summary>

**Any OS:** temperature sensors feed a control loop; crossing a threshold (a **trip point**) engages a cooling action: cap CPU/GPU frequency, spin a fan, cut charging current. On a fanless device the sustained power budget, not peak speed, sets real performance.

**In Linux:** thermal zones, trip points and cooling devices; governors decide how hard to cool: `step_wise` steps through levels, `power_allocator` divides a power budget with a control loop.

</details>

**33. Model inference is running and the UI stutters. What do you change?**

<details><summary>Answer</summary>

**Any OS:**

1. Measure: a scheduler trace shows whether the UI thread is runnable but waiting.
2. Give the UI more CPU share and a fast core at a high enough frequency.
3. Cap the inference's CPU share.
4. Check for priority inversion on locks the two share.

Avoid giving the UI a fixed real-time priority unless its work is bounded.

**In Linux:** put the UI in a higher-weight cgroup with `uclamp.min` (a floor on the utilisation the scheduler assumes, which steers it to a big core and higher frequency), cap the inference with `cpu.max` (a CPU-time quota per period), and don't make the UI `SCHED_FIFO` (strict real-time priority) unless its work is bounded.

</details>

**34. You must change the layout of a struct in a binary interface (an ioctl, a shared ring). How?**

<details><summary>Answer</summary>

You don't. Add a new command, or carry a `size` field so the kernel can tell versions apart. Reject non-zero values in unknown or reserved fields so they can be given meaning later, and keep every old layout working (section 3.4). KVM's capability checks and versioned structs are the model you already know.

</details>

**35. A benchmark shows a 3% regression. Is it real?**

<details><summary>Answer</summary>

Pin what you can (CPU frequency, thermal state, background services), run enough iterations to see the variance, and compare distributions with a confidence interval, not single means, on a second unit too. If the effect is smaller than run-to-run noise, say so rather than bisecting a ghost.

</details>

**36. The device leaks kernel memory over days. How do you find it?**

<details><summary>Answer</summary>

**Any OS:** trend the kernel allocator's per-type statistics to find which kind of object grows, then get the allocating call stack for the survivors and check the matching free paths, especially error paths.

**In Linux:** trend `/proc/meminfo` and `/proc/slabinfo` (per-cache object counts); then `kmemleak` (a leak scanner) or `page_owner` (records the allocating stack of each page).

</details>

**37. A device hangs randomly after about three days.** (Reported.)

<details><summary>Answer</summary>

- **Instrument:** lockup detectors, a check for tasks blocked too long, a watchdog that dumps stacks just before it resets, and a log that survives the reboot.
- **Suspect time arithmetic:** a 32-bit millisecond counter wraps at about 49.7 days, and comparisons written as `a > b` instead of a wrap-safe subtraction break at the wrap.
- **Also suspect** slow leaks and counters that saturate.

**In Linux:** soft/hard lockup detectors, `hung_task`, watchdog pretimeout, pstore. Compare ticks with `time_after()` (wrap-safe comparison of `jiffies`, the kernel's tick counter). The kernel starts `jiffies` five minutes before its wrap point so such bugs show up early.

</details>

**38. When is a sequence lock better than a reader-writer lock?**

<details><summary>Answer</summary>

When reads are frequent, short and can simply retry, and writers must never wait for readers. Readers take no lock: read the sequence number, copy the data, retry if it changed (or was odd, meaning a write was in progress). Timekeeping uses it (Linux: `seqlock_t`). It doesn't work if readers follow pointers that could be freed under them.

</details>

### In Linux

**40. What is an `sk_buff`?**

<details><summary>Answer</summary>

The kernel's packet object: metadata plus pointers into a data buffer, with headroom so headers can be pushed and pulled without copying. Clones share the data, so its lifetime and sharing rules matter (Chapter 19).

</details>

**41. PCIe in two minutes, from a driver's view.**

<details><summary>Answer</summary>

Enumeration reads configuration space and assigns BARs (the device's register windows). The driver maps the BARs, enables bus mastering, sets up MSI-X vectors (one interrupt per queue, steerable to CPUs), and does DMA through the DMA API, which sets up IOMMU mappings. You've seen all of this from the other side when emulating a virtio-pci device. Link power states (ASPM L1 and substates) save power and add exit latency, a classic source of mysterious stalls.

</details>

**42. USB on a device: what do you need to know?**

<details><summary>Answer</summary>

The xHCI host controller driver, class drivers above it, **autosuspend** of idle devices through runtime PM, and **gadget mode** when the device itself is the USB peripheral (e.g. for a debug link). Bugs cluster around suspend/resume and hot-unplug with I/O in flight.

</details>

**43. Who pays for a buffer shared through `dma-buf`, and when is it freed?**

<details><summary>Answer</summary>

A `dma-buf` is Linux's way to share one buffer between drivers and processes as an fd (camera → GPU → display). It's freed when the last reference drops: every importer and every fd holds one. Accounting is the weak spot: a buffer allocated by one process and held by another is easy to lose, so device platforms track dma-buf usage per process separately from normal memory stats.

</details>

**44. How do you send a patch upstream?**

<details><summary>Answer</summary>

Find maintainers and lists with `scripts/get_maintainer.pl`, run `checkpatch.pl`, write a commit message that explains why, split the series so each patch builds alone, add a cover letter, and send with `git send-email` or `b4`. For v2, list changes below the `---` line and answer every review comment with a change or a reason (Chapter 20).

</details>

**45. What do `READ_ONCE()` and `WRITE_ONCE()` do, and not do?**

<details><summary>Answer</summary>

They stop the compiler from tearing, merging, re-reading or caching the access (like a `volatile` access of the right width). They do **not** order it against other memory accesses as seen by other CPUs; for that you need acquire/release or barriers.

</details>

## Group D: find the bug (kernel code review)

Each snippet is a pattern that ships in real bugs, and together they test the Kernel posting's "concurrency, synchronization, memory ownership, and resource lifetimes." Say what's wrong, why, and the fix, out loud; how you look matters as much as what you find. The corrected versions are compile-checked in `code/kernel/review_fixes.c`.

**The bug classes first (any OS).** Every snippet is one of these. Name the class before the Linux detail.

| Snippet | Bug class | The rule |
| --- | --- | --- |
| D1 | Blocking while holding a busy-wait lock | Allocate or block before taking the lock |
| D2 | Trusting user memory; reading it twice | Copy in once, validate the copy, use only the copy |
| D3 | Taking a reference after the lookup's protection ends | Take it while still protected, and only if the object isn't already dying |
| D4 | Enabling an event source before its handler's data is ready | Initialise everything, then turn on the interrupt last |
| D5 | Publishing data without ordering | Write the data, then release-store the index; acquire-load before reading |
| D6 | Deferred work outliving its object | Stop timers and queued work before the final free |
| D7 | Two locks taken in opposite orders | One global lock order |
| D8 | Ignoring the caller's buffer size | Bound every copy by the caller's length and your own buffer |

**Linux names in the snippets:** `GFP_KERNEL` (allocation flag meaning "may sleep to reclaim memory"), `kref` (an embedded reference count with a release callback), `idr_find()` (look up an object by integer ID), `platform_get_irq()` / `request_irq()` (get and install an interrupt handler), `devm_*` (resource that is freed automatically when the driver detaches), `smp_store_release()` / `smp_load_acquire()` (release and acquire accesses), `cancel_work_sync()` / `timer_shutdown_sync()` (stop queued work or a timer and wait for a running one).

**D1.**

```c
spin_lock(&dev->lock);
buf = kmalloc(len, GFP_KERNEL);
if (!buf) { spin_unlock(&dev->lock); return -ENOMEM; }
list_add(&buf->node, &dev->pending);
spin_unlock(&dev->lock);
```

<details><summary>Bug and fix</summary>

**Bug:** `GFP_KERNEL` may sleep to reclaim memory, and sleeping while holding a spinlock can deadlock. Lockdep / `might_sleep()` report "sleeping function called from invalid context."

**Fix:** allocate before taking the lock; only link the buffer in under the lock. Use `GFP_ATOMIC` only if allocation truly must happen in atomic context, and then handle failure, because atomic allocations fail more often.

</details>

**D2.**

```c
struct req { u32 count; struct item __user *items; };

static long foo_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct req __user *u = (void __user *)arg;
	struct req r;
	struct item *items;

	if (copy_from_user(&r, u, sizeof(r)))
		return -EFAULT;
	if (r.count > MAX_ITEMS)
		return -EINVAL;
	items = kmalloc(r.count * sizeof(*items), GFP_KERNEL);
	if (!items)
		return -ENOMEM;
	if (copy_from_user(items, r.items, u->count * sizeof(*items))) {
		kfree(items);
		return -EFAULT;
	}
	...
```

<details><summary>Bug and fix</summary>

**Bugs:**
1. `u->count` dereferences a user pointer directly: invalid, and it faults or is blocked by PAN/SMAP (CPU features that stop the kernel touching user memory by accident).
2. It's also a **double fetch**: user space can raise `count` after the check, so the second copy overflows the buffer.
3. `r.count * sizeof(*items)` can overflow if `MAX_ITEMS` is ever raised.

**Fix:** use the validated `r.count` everywhere, and let `memdup_array_user(r.items, r.count, sizeof(*items))` allocate and copy with an overflow check (or `kmalloc_array()` + `copy_from_user()`). The rule: copy user data into the kernel once, validate the copy, use only the copy.

</details>

**D3.**

```c
struct obj *obj_lookup(u32 id)
{
	struct obj *o;

	rcu_read_lock();
	o = idr_find(&objs, id);
	rcu_read_unlock();
	if (o)
		kref_get(&o->ref);
	return o;
}
```

<details><summary>Bug and fix</summary>

**Bug:** the reference is taken after leaving the RCU read section, so the object can be freed in between: use-after-free. Even inside the section, a plain `kref_get()` is wrong, because the count may already be zero with the release in progress.

**Fix:** inside `rcu_read_lock()`, `if (o && !kref_get_unless_zero(&o->ref)) o = NULL;`. On the release side, remove the object from the IDR (under its lock) first, then free it with `kfree_rcu()` (free after an RCU grace period), so readers that found it under RCU never touch freed memory (Chapter 2).

</details>

**D4.**

```c
static int foo_probe(struct platform_device *pdev)
{
	struct foo *f;
	int irq = platform_get_irq(pdev, 0), ret;

	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->clk = clk_get(&pdev->dev, NULL);
	if (IS_ERR(f->clk))
		return PTR_ERR(f->clk);
	ret = request_irq(irq, foo_irq, IRQF_SHARED, "foo", f);
	if (ret)
		goto err_clk;
	f->regs = devm_platform_ioremap_resource(pdev, 0);
	...
```

<details><summary>Bug and fix</summary>

**Bugs:**
1. `f` leaks when `clk_get()` fails.
2. The interrupt is requested before `f->regs` is set, and a shared line can fire at once, so the handler dereferences a NULL `regs`.
3. `platform_get_irq()` can return an error, which is never checked.

**Fix:** check `irq < 0`; use `devm_kzalloc()`, `devm_clk_get()` and `devm_request_irq()` so unwinding is automatic; set up `regs` and drvdata, and request the interrupt **last**, once everything the handler touches is ready.

**The subtle part to say out loud:** with `devm_request_irq()`, the interrupt is freed only after `remove()` returns, so `remove()` must quiesce the device's interrupts first.

</details>

**D5.**

```c
/* producer, CPU 0 */                 /* consumer, CPU 1 */
ring->buf[head & mask] = val;         while (ring->head == tail) cpu_relax();
ring->head = head + 1;                v = ring->buf[tail & mask];
```

<details><summary>Bug and fix</summary>

**Bug:** nothing orders the two stores, or the two loads. On arm64 the consumer can see the new `head` and still read a stale slot. The compiler can also hoist or merge the plain accesses.

**Fix:** `smp_store_release(&ring->head, head + 1)` in the producer and `smp_load_acquire(&ring->head)` in the consumer. If the consumer is a device reading a DMA descriptor, use `dma_wmb()` before setting the descriptor's ownership bit, and `writel()` (not `writel_relaxed()`) for the doorbell (section 11.1). It's the same ordering a virtio ring needs between writing a descriptor and publishing the avail index.

</details>

**D6.**

```c
static void foo_release(struct kref *ref)
{
	struct foo *f = container_of(ref, struct foo, ref);
	kfree(f);
}
/* elsewhere: schedule_work(&f->work);  mod_timer(&f->timer, ...); */
```

<details><summary>Bug and fix</summary>

**Bug:** a queued work item or armed timer can still run after the last reference is dropped, and both use `f`: use-after-free.

**Fix:** in teardown, stop new arming, then `cancel_work_sync(&f->work)` and `timer_shutdown_sync(&f->timer)` (6.2+, which also refuses re-arming; earlier, `del_timer_sync()`) **before** the final put. Or have the work hold its own reference and drop it at the end. `cancel_work_sync()` must not be called from the work item itself or from atomic context.

</details>

**D7.**

```c
/* path 1 */                        /* path 2 */
mutex_lock(&dev->cfg_lock);         mutex_lock(&dev->io_lock);
mutex_lock(&dev->io_lock);          mutex_lock(&dev->cfg_lock);
```

<details><summary>Bug and fix</summary>

**Bug:** ABBA deadlock when the two paths run at once.

**Fix:** define one global lock order, document it next to the lock declarations, and take the locks in that order everywhere. Lockdep reports the inversion the first time both orders are seen, even if no deadlock happened, which is why kernel tests run with lockdep on.

</details>

**D8.**

```c
static ssize_t foo_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	struct foo *dev = f->private_data;
	char kbuf[64];
	int n = snprintf(kbuf, sizeof(kbuf), "%s\n", dev->name);

	return copy_to_user(ubuf, kbuf, n) ? -EFAULT : n;
}
```

<details><summary>Bug and fix</summary>

**Bugs:**
1. It ignores `len` and `*off`, so it can write past the user's buffer, and a reader looping until EOF never sees EOF.
2. `snprintf()` returns the length it *would* have written, which can exceed 64 if `name` is long, so `copy_to_user()` reads past `kbuf` and leaks kernel stack.

**Fix:** `n = scnprintf(...)` (returns bytes actually written), then `return simple_read_from_buffer(ubuf, len, off, kbuf, n);`, which handles the offset, the length and EOF.

</details>

## Group E: networking and kernel workflow

Both postings list networking among the subsystems, and the Kernel role expects upstream-style work. Chapter 19 teaches the network stack and Chapter 20 the kernel development workflow; Q23–Q25, Q29, Q40 and Q44 above belong here too.

### The concept

**48. Walk a sent packet down the stack.**

<details><summary>Answer</summary>

1. `send()` copies the data into the socket's send buffer; if the buffer is full, the caller blocks (or gets `EAGAIN`), which is how backpressure reaches the application.
2. TCP cuts the stream into segments sized to the path, adds headers, and keeps each segment until it's acknowledged, so it can retransmit.
3. IP routes it and picks the output interface; a queueing discipline orders and paces packets for that interface.
4. The driver places the buffer in a transmit ring and rings the device's doorbell; the device DMAs it out.
5. A transmit-complete interrupt (or a poll) lets the driver free the buffer.

**In Linux:** the queueing discipline is a **qdisc**; large sends travel down the stack as one big buffer and are cut into segments as late as possible, ideally by the NIC (GSO/TSO, generic and TCP segmentation offload). The same `sk_buff` (Q40) carries it from socket to driver (Chapter 19).

</details>

**49. Packets arrive faster than one CPU can process them. How does the OS spread the work?**

<details><summary>Answer</summary>

Hash each packet's flow (addresses and ports) and use the hash to pick a CPU, so one flow always lands on the same CPU (no reordering, warm caches) while different flows spread out. A multi-queue NIC does this in hardware, one receive queue and interrupt per CPU; on a single-queue NIC the OS can do it in software after the interrupt, at the cost of an inter-processor interrupt. Better still, steer the flow to the CPU where the reading thread runs.

**In Linux:** **RSS** (hardware), **RPS** (software), **RFS** (steer to the consuming thread's CPU), and **XPS** for choosing transmit queues ([scaling](https://docs.kernel.org/networking/scaling.html)).

</details>

**50. A device uploads a large file and every other connection's latency jumps to seconds. Why, and what does the OS do?**

<details><summary>Answer</summary>

**Bufferbloat:** queues along the path (the qdisc, the driver's transmit ring, the Wi-Fi firmware) fill with the bulk upload, and every small packet waits behind them. The fix is to keep queues short where you control them and to schedule fairly between flows: limit how many bytes sit in the driver ring, and use a queue manager that keeps per-flow queues and drops or marks when queueing delay grows.

**In Linux:** **BQL** (byte queue limits: caps the bytes queued in the driver ring, so the backlog stays in the qdisc where it can be managed) and the **fq_codel** qdisc (fair queueing plus a delay-based drop policy).

</details>

**51. Where can you filter or redirect packets in the kernel, and what does each point cost?**

<details><summary>Answer</summary>

The earlier the hook, the cheaper the drop and the less context you have. At the driver, before the OS builds its packet object, a drop costs almost nothing but you see raw bytes only. In the IP layer you have parsed headers and connection-tracking state. At the socket you know the owning process.

**In Linux:** **XDP** (an eBPF program in the driver's receive path, run before an `sk_buff` is allocated when the driver supports it natively), tc eBPF, **netfilter**/nftables in the IP layer (firewalling, NAT, connection tracking), and socket filters or cgroup eBPF hooks per socket or per cgroup.

</details>

### In Linux

**52. A kernel update breaks boot on the device. How do you find the commit?**

<details><summary>Answer</summary>

`git bisect` between the last good and first bad versions, with the same config and a scripted pass/fail test (`git bisect run`), so a few thousand commits take about a dozen builds. First confirm the failure reproduces reliably; a flaky test bisects to noise. Skip commits that don't build (`git bisect skip`). Then read the culprit, reproduce on a revert, and report it to the author and list with the bisect log (Chapter 20).

</details>

**53. What are the stable and longterm kernels, and what does a device team ship?**

<details><summary>Answer</summary>

Mainline releases every 9–10 weeks. **Stable** releases backport fixes to a release; a fix must be in mainline first (or have an equivalent there) and is tagged `Cc: stable@vger.kernel.org` ([stable rules](https://docs.kernel.org/process/stable-kernel-rules.html)). About one release a year becomes **longterm** (LTS), with a projected two years of support that industry interest can extend ([kernel.org](https://www.kernel.org/category/releases.html)). A device ships an LTS plus its own patches and rebases on a schedule. Android goes further: one **Generic Kernel Image** per LTS and architecture, built from the Android Common Kernel, with SoC and board code in vendor modules that bind to a stable **KMI** (kernel module interface) so the core kernel can be updated on its own ([GKI](https://source.android.com/docs/core/architecture/kernel/generic-kernel-image)).

</details>

**54. What do `Fixes:`, `Cc: stable` and `Signed-off-by:` tags mean on a patch?**

<details><summary>Answer</summary>

`Fixes: <at least 12 hex digits of the SHA> ("subject")` names the commit that introduced the bug, so maintainers and stable tooling know where to backport. `Cc: stable@vger.kernel.org` in the sign-off area asks for a stable backport; `Fixes:` alone doesn't. `Signed-off-by:` certifies the Developer's Certificate of Origin: you have the right to submit the code ([submitting patches](https://docs.kernel.org/process/submitting-patches.html)).

</details>

**55. Your change makes an old user-space program misbehave, but the new behaviour is "more correct". What happens?**

<details><summary>Answer</summary>

The change is reverted or reworked: the kernel's "no regressions" rule says it doesn't break user space, and behaviour programs rely on is ABI whether or not it was documented ([handling regressions](https://docs.kernel.org/process/handling-regressions.html)). Add the new behaviour behind a new flag, command or file instead (Q34, section 3.4).

</details>
