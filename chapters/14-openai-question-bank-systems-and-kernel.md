# Chapter 14: OpenAI question bank: systems and kernel

> **Why it matters:** These are the short-answer questions of the technical conversations and the kernel deep-dive: both roles, every systems round. Drill them out loud: say your answer in under two minutes, then open the answer and compare.

## At a glance

The 10 most likely to come up. If you can only drill ten, drill these.

- **Q12. Trace a `read()`.** libc traps → kernel entry saves registers → `ksys_read()` → fd table → `struct file` → filesystem read → page cache (storage on a miss) → `copy_to_user()` → return, maybe rescheduling on the way out.
- **Q13. Allocate 1 GB, then touch it.** `mmap` only creates a VMA; each first touch faults in a zeroed page; under pressure, reclaim, then the OOM killer. Same as guest RAM in your VMM.
- **Q16. Why can't you sleep holding a spinlock?** Other CPUs spin on it until you wake, and with preemption or interrupts off you may never be scheduled again: deadlock.
- **Q1. What may an interrupt handler do?** Acknowledge the device and defer work. It can't sleep, take a mutex, or touch user memory.
- **Q5. Which primitive protects shared state?** No sharing if possible → atomic → spinlock (IRQ or tiny section) → mutex (holder may sleep) → RCU (read-mostly pointers).
- **Q17 + D2. A bad user pointer reaches a syscall.** `copy_from_user()` checks the range and turns a fault into `-EFAULT`. Copy user data once, validate the copy, use only the copy (no double fetch).
- **Q27. What happens on `fsync()` in ext4?** Data blocks first (ordered mode), then the jbd2 commit with a cache flush + FUA, then return.
- **Q42. The device hangs after about three days.** Lockup detectors, `hung_task`, watchdog pretimeout, pstore. Suspect counter wrap (`time_after()`), slow leaks, saturating counters.
- **Q36. Model inference runs and the UI stutters.** Trace first; then UI in a higher-weight cgroup with `uclamp.min`, inference capped with `cpu.max`, check for priority inversion on shared locks.
- **D3 / D6. Lifetime bugs.** Take the reference inside the RCU read section with `kref_get_unless_zero()`; stop work items and timers *before* the final put.

## How to drill

1. Read the question; answer out loud, timed.
2. Open the answer. Note what you missed, not what you said differently.
3. Next session, start with the ones you missed.

Section references point to the chapter that teaches the topic.

## Group A: reported for OpenAI embedded roles

Reported by a prep site ([Dataford](https://dataford.io/interview-guides/openai/embedded-engineer)).

**1. Process, thread, interrupt handler: what's the difference, and what may an interrupt handler do?**

<details><summary>Answer</summary>

A process has its own address space. Threads share one and each has its own stack. An interrupt handler runs on top of whatever was interrupted, with no context of its own to sleep in. So it must not block, take sleeping locks, or touch user memory: it acknowledges the device and defers the rest to a thread or bottom half (section 9.3).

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

Put a guard page or canary below the stack so the overflow faults immediately. Read the fault address and stack pointer from the crash log, then find the deep call chain or large local array. The kernel's `VMAP_STACK` gives every kernel stack a guard page for exactly this.

</details>

**4. Design an interrupt handler for a sensor that fires 1,000 times a second.**

<details><summary>Answer</summary>

The hard handler only reads status and acknowledges. Samples go into a pre-allocated ring (section 11.1) and are processed in a thread. Bound the worst-case time with interrupts off, and say what happens on overflow: drop the oldest and count it.

</details>

**5. Which primitive protects shared state?**

<details><summary>Answer</summary>

In order of preference:

1. **No sharing**: per-CPU data or message passing.
2. **Atomic** for a single counter or flag.
3. **Spinlock** when an interrupt handler is involved or the section is tiny.
4. **Mutex** when the holder may sleep.
5. **RCU** for read-mostly pointers (Chapter 2).

</details>

**6. What is priority inversion and how is it fixed?**

<details><summary>Answer</summary>

A low-priority task holds a lock a high-priority task needs, and a medium-priority task keeps the holder off the CPU, so the high-priority task waits on the medium one. **Priority inheritance** temporarily raises the holder to the waiter's priority.

</details>

**7. How do you trade RAM, flash, CPU time, latency and energy?**

<details><summary>Answer</summary>

Name the scarce resource first. A lookup table spends flash to save CPU; compression spends CPU to save RAM; batching spends latency to save energy. Then give the number that justifies the choice.

</details>

**8. Explain caches, virtual memory and DMA to a new engineer.**

<details><summary>Answer</summary>

Caches keep recently used memory close to the CPU, so data layout and false sharing matter. Virtual memory gives each process its own address map, enforced by the MMU (Chapter 1). DMA lets a device read and write RAM directly, which needs address translation (IOMMU) and cache syncing (section 9.5).

</details>

**9. Write a filter that removes noise from a sensor stream.**

<details><summary>Answer</summary>

An exponential moving average needs one state variable: `y += (x - y) >> k` in fixed point; larger `k` smooths more and lags more. A median of the last few samples rejects spikes better. State which noise you're fighting.

</details>

**10. Explain Rust ownership and borrowing to a C++ programmer.**

<details><summary>Answer</summary>

One owner per value, like a `unique_ptr` the compiler enforces everywhere. Borrows are references the compiler proves can't outlive the owner, and a mutable borrow excludes all other borrows (Chapter 10).

</details>

## Group B: likely from the job postings

**11. What happens between power-on and the first user process?**

<details><summary>Answer</summary>

Boot ROM → bootloader → kernel decompression and early setup → driver initcalls → root filesystem mount → `init` (section 7.6). Each stage verifies the next (section 8.5).

</details>

**12. Trace a `read()` system call.**

<details><summary>Answer</summary>

1. The libc wrapper puts the syscall number in a register and traps into the kernel.
2. Entry code saves user registers and dispatches to `ksys_read()`.
3. It looks up the `struct file` in the process's fd table and calls the filesystem's read method.
4. That copies from the page cache (reading from storage on a miss) to user memory with `copy_to_user()`.
5. Return to user mode, possibly rescheduling on the way out.

</details>

**13. What happens when a program allocates 1 GB and then touches it?**

<details><summary>Answer</summary>

`malloc` calls `mmap`, which only creates a VMA (a range of address space): no memory is used yet. Each first touch page-faults and gets a zeroed page (section 1.2). If memory runs short, reclaim runs, and in the worst case the OOM killer. It's exactly what happens when your VMM `mmap`s guest RAM: the guest's first touch of each page faults it in on the host.

</details>

**14. How big is a kernel stack, and why does it matter?**

<details><summary>Answer</summary>

16 KB on x86-64, and on arm64 with 4 KB pages. It's fixed and small, so no deep recursion and no large local arrays in kernel code.

</details>

**15. What does a context switch cost?**

<details><summary>Answer</summary>

Saving and restoring registers and switching the address space take on the order of a microsecond. The larger cost is indirect: the new task runs with cold caches and TLB. Address-space tags (ASID on Arm, PCID on x86) avoid a full TLB flush; VPIDs do the same for VM exits.

</details>

**16. Why can't you sleep while holding a spinlock?**

<details><summary>Answer</summary>

Other CPUs spin waiting for the lock, burning time until you wake. With interrupts or preemption off, the scheduler may never run you again, so the system deadlocks.

</details>

**17. How does the kernel survive a bad pointer passed to a system call?**

<details><summary>Answer</summary>

`copy_from_user()` checks that the range is in user space, and any fault inside it is redirected through the exception table to return `-EFAULT` instead of crashing (section 3.2).

</details>

**18. The device hangs with no console output. What now?**

<details><summary>Answer</summary>

1. Is it alive at all? Watchdog, SysRq, a heartbeat LED.
2. Read pstore from the previous boot.
3. Enable lockup detectors and `earlycon`.
4. If truly dead, halt the CPU with JTAG and read the program counter (Chapter 5).

</details>

**19. A device won't stay asleep. How do you find out why?**

<details><summary>Answer</summary>

Read the wakeup-source and wake-IRQ statistics to see what's waking it, and look for devices stuck active under runtime PM (section 7.4).

</details>

**20. How would you design a kernel interface for a new device feature?**

<details><summary>Answer</summary>

Walk through section 3.7: who calls it, the object model, control vs. data path, blocking behaviour, how it evolves, security, failure modes, tests. Bring your KVM ioctl experience: you've lived with an interface you couldn't change.

</details>

**21. What makes a kernel patch reviewable?**

<details><summary>Answer</summary>

One logical change per patch. Each patch builds and works alone, so `git bisect` stays useful. The commit message says why, not only what. Refactoring is separate from behaviour change. Tests are included.

</details>

**22. How do you validate a kernel change against regressions?**

<details><summary>Answer</summary>

KUnit for unit tests, kselftest for user-facing behaviour, syzkaller fuzzing for new interfaces, sanitizer builds (KASAN, KCSAN, lockdep), and a before/after benchmark on a representative workload.

</details>

**23. How do you carry product-specific kernel patches responsibly?**

<details><summary>Answer</summary>

Upstream what you can first. Keep the remaining delta small and commented. Rebase onto each long-term stable release on a schedule, and track every out-of-tree patch with an owner and a reason.

</details>

**24. How do you decide between the kernel and user space for new code?**

<details><summary>Answer</summary>

Default to user space. Use the kernel only when the code must run in interrupt context, needs privileged hardware access, or the boundary crossing is too slow. Kernel code is harder to update, and a bug there compromises everything.

</details>

**25. How would you isolate untrusted code on the device?**

<details><summary>Answer</summary>

Layer a process sandbox (section 8.7) and use a protected VM for the highest-risk work (section 4.6). Say what each layer costs in memory, latency and complexity.

</details>

**26. Tell me about a hardware or firmware problem you diagnosed from software signals.**

<details><summary>Answer</summary>

Prepare one real story from your migration work (Chapter 15.4): the symptom, the misleading first theory, the signal that broke the case, and the fix, with a number.

</details>

## Group C: posting keywords Group B missed

Storage, networking, high-speed peripherals, thermal, upstreaming and regression statistics.

**27. What happens on `fsync()` in ext4?**

<details><summary>Answer</summary>

1. The file's dirty data pages are written to their final blocks first (default `data=ordered`).
2. jbd2 commits a journal transaction with the metadata.
3. The commit block goes out with a cache flush and force-unit-access, so it's on stable media.
4. Only then does `fsync` return (sections 17.2–17.3).

</details>

**28. What is write amplification, and how does the OS reduce it?**

<details><summary>Answer</summary>

The device writes more to flash than the host sent, because it erases whole blocks and must move live data to free them (roughly 1 / (1 − fraction still valid)). Reduce it with sequential, log-structured writes (f2fs), TRIM/discard of freed blocks, batching small writes, and keeping swap and chatty logs off flash (section 17.4).

</details>

**29. Walk a received network packet up the stack.**

<details><summary>Answer</summary>

1. The NIC DMAs the frame into a pre-posted receive ring and raises an interrupt.
2. The handler masks further interrupts and schedules **NAPI**, which polls the ring in softirq context with a budget.
3. GRO merges segments of the same flow.
4. The `sk_buff` passes through IP and TCP to the socket's receive queue, and the blocked reader is woken.

NAPI exists so that under load the system polls instead of taking one interrupt per packet; it's the same idea as virtio's "disable notifications while polling".

</details>

**30. What is an `sk_buff`?**

<details><summary>Answer</summary>

The kernel's packet object: metadata plus pointers into a data buffer, with headroom so headers can be pushed and pulled without copying. Clones share the data, so its lifetime and sharing rules matter.

</details>

**31. How does Wi-Fi save power on a device?**

<details><summary>Answer</summary>

The radio sleeps between beacons and wakes for the DTIM beacon to learn whether the access point holds traffic for it. The cost is latency for incoming traffic. Wake-on-WLAN patterns let the system suspend while the radio filters packets.

</details>

**32. PCIe in two minutes, from a driver's view.**

<details><summary>Answer</summary>

Enumeration reads configuration space and assigns BARs. The driver maps the BARs for registers, enables bus mastering, sets up MSI-X vectors (one per queue, steerable to CPUs), and does DMA through the DMA API, which sets up IOMMU mappings. You've seen all of this from the other side when emulating a virtio-pci device. Link power states (ASPM L1 and substates) save power and add exit latency, a classic source of mysterious stalls.

</details>

**33. USB on a device: what do you need to know?**

<details><summary>Answer</summary>

The xHCI host controller driver, class drivers above it, **autosuspend** of idle devices through runtime PM, and **gadget mode** when the device itself is the USB peripheral (e.g. for a debug link). Bugs cluster around suspend/resume and hot-unplug with I/O in flight.

</details>

**34. How does a driver handle DMA on an arm64 SoC whose devices aren't cache-coherent?**

<details><summary>Answer</summary>

With the streaming DMA API: `dma_map_single()` cleans or invalidates the CPU caches for the buffer and returns a device address; `dma_sync_single_for_cpu()` hands it back before the CPU reads. Touching the buffer between map and sync is the bug. `dma_alloc_coherent()` avoids the maintenance at the cost of uncached memory (section 9.5).

</details>

**35. How is thermal managed?**

<details><summary>Answer</summary>

Thermal zones report temperatures; trip points trigger cooling devices (CPU/GPU frequency caps, fan, charging current). Governors decide how hard to cool: `step_wise` steps through levels; `power_allocator` divides a power budget with a control loop. On a fanless device the sustained power budget, not peak speed, sets real performance.

</details>

**36. Model inference is running and the UI stutters. What do you change?**

<details><summary>Answer</summary>

1. Measure: scheduler traces show whether the UI thread is runnable but waiting.
2. Put the UI thread in a higher-weight cgroup with `uclamp.min`, so it gets a fast core at a high enough frequency.
3. Cap the inference with `cpu.max` or a lower weight.
4. Check for priority inversion on shared locks.

Avoid making the UI `SCHED_FIFO` unless its work is bounded.

</details>

**37. Who pays for a buffer shared through `dma-buf`, and when is it freed?**

<details><summary>Answer</summary>

It's freed when the last reference drops: every importer and every fd holds one. Accounting is the weak spot: a buffer allocated by one process and held by another is easy to lose, so device platforms track dma-buf usage per process separately from normal memory stats.

</details>

**38. You must change the layout of an ioctl's struct. How?**

<details><summary>Answer</summary>

You don't. Add a new command, or use a `size` field the kernel uses to tell versions apart. Reject non-zero values in unknown or reserved fields so they can be given meaning later, and keep every old layout working (section 3.3). KVM's capability checks and versioned structs are the model you already know.

</details>

**39. How do you send a patch upstream?**

<details><summary>Answer</summary>

Find maintainers and lists with `scripts/get_maintainer.pl`, run `checkpatch.pl`, write a commit message that explains why, split the series so each patch builds alone, add a cover letter, and send with `git send-email` or `b4`. For v2, list changes below the `---` line and answer every review comment with a change or a reason.

</details>

**40. A benchmark shows a 3% regression. Is it real?**

<details><summary>Answer</summary>

Pin what you can (CPU frequency, thermal state, background services), run enough iterations to see the variance, and compare distributions with a confidence interval, not single means. Re-run on a second unit of the same hardware. If the effect is smaller than run-to-run noise, say so rather than bisecting a ghost.

</details>

**41. The device leaks kernel memory over days. How do you find it?**

<details><summary>Answer</summary>

Trend `/proc/meminfo` and `/proc/slabinfo` to find which cache grows. Then use `kmemleak`, or `page_owner` for page allocations, to get the allocating stack, and check the matching free paths, especially error paths.

</details>

**42. A device hangs randomly after about three days.** (Reported.)

<details><summary>Answer</summary>

- **Instrument:** soft and hard lockup detectors, `hung_task`, a watchdog pretimeout that dumps stacks, pstore to keep the log across the reboot.
- **Suspect time arithmetic:** a 32-bit millisecond counter wraps at about 49.7 days, and comparisons written without `time_after()` break at the wrap. The kernel starts `jiffies` five minutes before its wrap point so such bugs show up early.
- **Also suspect** slow leaks and counters that saturate.

</details>

**43. When is a seqlock better than a reader-writer lock?**

<details><summary>Answer</summary>

When reads are frequent, short and can simply retry, and writers must never wait for readers. Readers take no lock: read the sequence number, copy the data, retry if it changed. Timekeeping uses it. It doesn't work if readers follow pointers that could be freed under them.

</details>

**44. What do `READ_ONCE()` and `WRITE_ONCE()` do, and not do?**

<details><summary>Answer</summary>

They stop the compiler from tearing, merging, re-reading or caching the access. They do **not** order it against other memory accesses as seen by other CPUs; for that you need acquire/release or barriers.

</details>

**45. Where do you put a new feature: a driver, a new subsystem, or user space?**

<details><summary>Answer</summary>

Start from who calls it and from what context, then pick the smallest kernel surface that works: often a thin driver exposing mechanism, with policy in a user-space service. Say how it would evolve and what you'd upstream.

</details>

## Group D: find the bug (kernel code review)

Each snippet is a pattern that ships in real bugs, and together they test the Kernel posting's "concurrency, synchronization, memory ownership, and resource lifetimes." Say what's wrong, why, and the fix, out loud; how you look matters as much as what you find. The corrected versions are compile-checked in `code/kernel/review_fixes.c`.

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
1. `u->count` dereferences a user pointer directly: invalid, and it faults or is blocked by PAN/SMAP.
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

**Fix:** inside `rcu_read_lock()`, `if (o && !kref_get_unless_zero(&o->ref)) o = NULL;`. On the release side, remove the object from the IDR (under its lock) first, then free it with `kfree_rcu()`, so readers that found it under RCU never touch freed memory (Chapter 2).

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
