# Chapter 2: Concurrency and synchronization

> **Why it matters:** The Linux Kernel posting lists "kernel concurrency, synchronization, memory ownership, and resource lifetimes" as a minimum qualification, and the OS Engineer role assumes it. Expect it in the kernel deep-dive and in code review rounds: "which lock, why, and what breaks if you pick wrong?"

## At a glance

**The story of this chapter, in plain words.**

A phone's processor has 6 to 8 cores, and the kernel's code runs on all of them at once. Two cores can run the same kernel function on the same piece of data at the same moment. Even on one core, the kernel's own code can be paused halfway through so that something more urgent runs first. That urgent thing can be another thread chosen by the scheduler, or an **interrupt**: a signal from a hardware device (a touch controller, a network chip) that makes the core drop what it's doing and run the device's handler code right away.

When two of these overlapping pieces of code touch the same data, and at least one of them changes it, the result can depend on exact timing. That is a **race**, and it shows up as a corrupted counter, a broken list or a crash that happens once a week. The cure is to make the overlapping pieces take turns, using a **lock**: a variable that only one piece of code can "hold" at a time, so the others wait.

The kernel has two basic ways to wait for a lock. A **spinlock** makes the waiter loop on the CPU until the lock is free. A **mutex** puts the waiter to sleep, so the CPU can run something else, and wakes it when the lock is released. Which one you may use depends on one question: **is this code allowed to sleep?** Code running on behalf of a thread (a system call, for example) may sleep. Code running because of an interrupt has no thread of its own to put to sleep, so it may not. Code that may not sleep is said to run in **atomic context**, and it can only use spinlocks.

One trap is worth remembering above all: if an interrupt handler and ordinary thread code share a spinlock, the thread code must switch off interrupts on its own core while it holds the lock. Otherwise the interrupt can arrive on that core, try to take the lock the core already holds, and spin forever.

Locks make every reader pay. For data that is read constantly and changed rarely, the kernel uses **RCU** (read-copy-update): readers take no lock at all. A writer builds a new copy of the data, swaps one pointer so new readers see the copy, then waits until every reader that might still be looking at the old copy has finished before freeing it. That wait is called a **grace period**.

Every object a piece of code uses must be kept alive while it uses it. Something must answer "why hasn't this been freed yet?": a lock held for the whole use, or a **reference count** (a counter of current users; whoever drops it to zero frees the object). Getting this wrong gives a **use-after-free**, the most common serious kernel bug.

Arm processors can make one core's writes visible to other cores in a different order than the program wrote them. That happens because each core parks its writes in a small private queue and, on Arm, may let them out in any order, which makes the hardware faster and cheaper. x86 processors promise to let writes out in program order. So code that skips locks and "works on x86" can fail on an Arm phone. The fix is a **release store** on the writing side paired with an **acquire load** on the reading side.

Finally, two threads can each hold one lock and wait forever for the other's: a **deadlock**. You prevent it by always taking locks in one agreed order. A related hazard, **priority inversion**, is when an urgent thread waits on a lock held by an unimportant thread that never gets the CPU. It's fixed by **priority inheritance**: temporarily giving the lock holder the waiter's priority.

### Key terms

- **Thread** — one stream of execution with its own registers and stack. The kernel schedules threads onto CPU cores.
- **Scheduler** — the part of the OS that decides which thread runs on each core next.
- **Preemption** — the scheduler stopping a running thread before it chooses to stop, so another thread can run on that core.
- **Interrupt** — a hardware signal that makes a core pause its current code and immediately run a short **interrupt handler** for the device that raised it.
- **Deferred interrupt work** — the part of an interrupt's processing that the handler postpones to run a moment later, still not on behalf of any thread.
- **Race** — a bug where the outcome depends on the timing of two pieces of code touching the same data.
- **Critical section** — a stretch of code that must not overlap with another critical section on the same data.
- **Lock** — a variable that at most one piece of code can hold at a time; others must wait until it's released.
- **Sleep (block)** — a thread giving up the CPU until some event wakes it; the core runs other threads meanwhile.
- **Thread context** — kernel code running on behalf of a thread; it may sleep.
- **Interrupt context** — kernel code running because of an interrupt; it borrowed whatever thread was on the core and must not sleep.
- **Atomic context** — any code that must finish without sleeping: interrupt context, or thread code holding a spinlock.
- **Atomic operation** — a single read-modify-write (such as "add 1") that no other core can split in half.
- **Spinlock** — a lock whose waiters loop on the CPU until it is free. Usable in atomic context.
- **Mutex** — a lock whose waiters sleep until it is free. The default in thread context.
- **RCU (read-copy-update)** — a scheme where readers take no lock and writers replace data by publishing a new copy, freeing the old one later.
- **Grace period** — the wait, in RCU, until every reader that might hold the old copy has finished.
- **Reference count** — a counter of an object's current users; the user who drops it to zero frees the object.
- **Use-after-free** — touching memory after it has been freed and possibly reused for something else.
- **Memory ordering** — the order in which one core's reads and writes become visible to other cores.
- **Release store / acquire load** — a paired write and read that guarantee "if you see my write, you also see everything I wrote before it".
- **Deadlock** — two or more threads each waiting for a lock another one holds, forever.
- **Priority inversion / priority inheritance** — an urgent thread stuck behind a lock held by a low-priority thread; fixed by lending the holder the urgent thread's priority.

## 2.1 What can run at the same time as your code

### The concept

**What it is.** A **race** is a bug where the result depends on the exact timing of two pieces of code that touch the same data. A **critical section** is a stretch of code that must run without another critical section on the same data overlapping it.

**Why it matters.** Almost no operation in C is a single indivisible step. Even `count++` is three steps for the CPU: load `count` from memory into a register, add 1, store the register back. If two pieces of code interleave those steps, an update is lost.

**How it goes wrong, following one example.** A driver counts received packets in a global `count`, which is 5. Two cores each receive a packet at the same time and run `count++`:

1. Core 0 loads `count` and gets 5.
2. Core 1 loads `count` and also gets 5, because core 0 hasn't stored yet.
3. Core 0 adds 1 and stores 6.
4. Core 1 adds 1 and stores 6.
5. Two packets arrived; the counter says one did. No error is reported anywhere.

```mermaid
sequenceDiagram
    participant C0 as Core 0
    participant M as count in memory
    participant C1 as Core 1
    Note over M: count = 5
    C0->>M: load: gets 5
    C1->>M: load: gets 5
    Note over C0: 5 + 1 = 6
    Note over C1: 5 + 1 = 6
    C0->>M: store 6
    C1->>M: store 6
    Note over M: count = 6, but two packets arrived
```

**Figure 2.1: A lost update. Each core's load-add-store is correct on its own; interleaving them drops one increment.**

A counter that's off by one is the mild case. If the shared data is a linked list, the same interleaving can leave a pointer aimed at freed memory, and the kernel crashes later in unrelated code.

**Who can overlap with kernel code.** Any kernel faces four sources of overlap:

1. **Other CPU cores.** A phone SoC (system-on-chip: the one chip holding the CPU cores, GPU and most controllers) has 6 to 8 cores. Any of them can run the same function on the same data at the same moment. This is what happened in the example above.
2. **Preemption.** **Preemption** means the scheduler stops a running thread before it finishes, to run another thread on the same core. If the kernel is preemptible, your thread can be paused between the load and the store of `count++`, and the thread that replaces it can run the same code.
3. **Hardware interrupts.** An **interrupt** is a signal from a device telling the CPU "I need attention now", for example "a packet arrived" or "the touch screen was touched". The core finishes its current instruction, saves where it was, and jumps to the device's **interrupt handler**. When the handler returns, the interrupted code continues as if nothing happened. The interrupted code didn't choose this moment; it can be in the middle of anything.
4. **Deferred interrupt work.** An interrupt handler normally runs with further interrupts switched off on its core, so that a second interrupt can't land in the middle of the first handler and find its data half-updated. But while they're off, every other device on that core is kept waiting, so the handler must be very short. It does the minimum (acknowledge the device, grab the data) and postpones the rest (processing the packet, running expired timer callbacks) to run a moment later. That postponed work still runs outside any thread. Windows calls it DPCs (deferred procedure calls); Linux calls it softirqs.

Each source has its own defense. A lock shared between cores handles (1). Disabling preemption handles (2), because then the scheduler can't switch threads on this core. Disabling interrupts on the local core handles (3), and also (4), because deferred work only starts when an interrupt finishes. But it works only on that core: each core has its own interrupt on/off switch, so other cores still take interrupts. Real code usually needs a combination, which is what the rest of this chapter is about.

**From the VMM side:** your vCPU threads and I/O threads are cases (1) and (2): ordinary threads on several cores, preempted by the scheduler. Cases (3) and (4) have no everyday user-space equivalent except **signal handlers**, which interrupt a thread at an arbitrary instruction. Keep that analogy: "what's safe in an interrupt handler" is a stricter version of "what's async-signal-safe".

**How you'd notice a race.** Usually you don't, at first: counters drift, a list walk crashes once a week, or a bug vanishes when you add a `printk()` (the kernel's `printf`) because the extra work changed the timing. That is why the kernel has race detectors (section 2.11) instead of relying on tests.

### In Linux

The kernel can be built with three preemption models, chosen at compile time:

- `CONFIG_PREEMPT_NONE`: kernel code is not preempted. A thread in the kernel gives up the core only when it sleeps, returns to user space, or reaches an explicit "reschedule if someone is waiting" check point in the code.
- `CONFIG_PREEMPT_VOLUNTARY`: the same, with many more of those explicit check points spread through the kernel.
- `CONFIG_PREEMPT`: kernel code can be preempted almost anywhere, except where preemption is explicitly turned off (for example, while holding a spinlock).

Write code that is correct under full preemption; then it is correct under all three, because the other two models only allow fewer of the interleavings that full preemption allows.

Linux's deferred interrupt work is called a **softirq**. Softirqs normally run right after a hardware interrupt handler returns, on the same core. If they pile up (a network flood, say), the kernel hands the rest to `ksoftirqd`, a kernel thread (a thread that lives entirely inside the kernel and never runs user code), one per core, so the backlog competes fairly with other threads instead of starving them.

## 2.2 Execution contexts

### The concept

**What it is.** At any moment, kernel code runs either on behalf of a thread or because of an interrupt. That situation is called its **context**, and it decides what the code is allowed to do.

**Why it exists.** The question that matters is "can this code **sleep**?" Sleeping (also called blocking) means the code tells the scheduler "I can't continue until something happens; run someone else and wake me later". The scheduler marks the current thread as waiting and switches the core to another thread. That only works if there is a thread that can be marked as waiting.

- **Thread context:** a system call, a kernel thread, or a queued work item (a function the kernel runs later in a worker thread). There is a thread to put to sleep, so the code **may sleep**: wait for disk I/O, take a sleeping lock, or take a page fault (a trap to fetch memory that isn't loaded yet, which may itself wait for disk; Chapter 1).
- **Interrupt context:** a hardware interrupt handler or deferred interrupt work. It didn't get a thread of its own; it borrowed whatever thread was running when the interrupt arrived. If it slept, it would put that unrelated thread to sleep, possibly while that thread holds a lock the handler needs, and nothing would ever wake it. So it **may not sleep**.

**Atomic context** is the general name for code that must finish without sleeping. It covers interrupt context, and also thread code at moments when it has promised not to sleep: while holding a spinlock, or while preemption or interrupts are disabled. "Atomic" here means "can't be paused", not "atomic operation".

**Following one example.** Your phone's Wi-Fi chip receives a packet:

1. The chip raises an interrupt. Core 2 was running a thread from the camera app; it saves that thread's place and jumps to the Wi-Fi driver's interrupt handler. This is interrupt context.
2. The handler reads a status register, notes "packet in buffer 7", and schedules deferred work. It must not sleep: the camera thread underneath it has nothing to do with Wi-Fi.
3. The handler returns. Before resuming the camera thread, the core runs the deferred work, which hands the packet to the network stack. Still interrupt context, still no sleeping.
4. The packet lands in a socket's queue and wakes the app thread sleeping in `recv()`. When that thread runs, it copies the data out in thread context, where sleeping is fine (the copy might take a page fault).

**What breaks if you get it wrong.** Sleeping in atomic context can hang the core, or deadlock it. Kernels detect it where they can and print a warning (shown below for Linux).

Other OSes encode the same rule differently. Windows has **IRQLs** (interrupt request levels): code at DISPATCH_LEVEL or above may not wait or touch memory that can be paged out. An RTOS usually provides separate "from ISR" versions of its API that never block.

### In Linux

The four kinds of kernel code, from most restricted to least:

- **NMI** (non-maskable interrupt): an interrupt that can't be switched off, used for profiling samples and for the watchdog that detects a core stuck with interrupts disabled. Because it can't be switched off, it can arrive while the code it interrupted holds a spinlock. If the NMI handler then tried to take that same lock, it would spin forever on top of the holder (the trap explained in section 2.4), and unlike an ordinary interrupt there is no way to hold it off. So an NMI handler can't take ordinary spinlocks at all. On arm64 it is a "pseudo-NMI" built from interrupt priorities, when enabled.
- **Hard IRQ**: a hardware interrupt handler. Linux runs it with interrupts disabled on that core, so handlers don't nest. That keeps handlers simple and bounds how deep the stack can grow, since at most one handler is active per core.
- **Softirq** (also called the "bottom half", because it is the later half of interrupt processing): deferred interrupt work, such as network receive processing and timer callbacks.
- **Process context**: Linux's name for thread context. System calls, kernel threads, workqueue items (functions queued to run later in a kernel worker thread) and threaded IRQ handlers (interrupt handlers that Linux runs in a dedicated kernel thread so they may sleep) all live here.

```mermaid
flowchart TD
    NMI["Non-maskable interrupt (NMI)<br/>no sleep, no ordinary locks"] -->|can interrupt| HI["Hardware interrupt handler<br/>(hard IRQ)<br/>no sleep; local IRQs off"]
    HI -->|can interrupt| SI["Deferred interrupt work<br/>(Linux: softirq)<br/>no sleep"]
    SI -->|"can interrupt<br/>(runs on IRQ exit)"| PC["Thread context: syscall,<br/>kernel thread, work item<br/>may sleep"]
    OT["Another thread"] -->|can preempt| PC
```

**Figure 2.2: What can interrupt what on one core. Arrows point from the interrupter to the code it interrupts. Hard IRQs don't nest in Linux; an NMI can land anywhere.**

| Context | May sleep? | Sleeping lock? | Spinlock? | Typical code |
| --- | --- | --- | --- | --- |
| Process | Yes | Yes | Yes | Syscalls, kernel threads, workqueue items, threaded IRQ handlers |
| Softirq | No | No | Yes | Network receive, timer callbacks |
| Hard IRQ (local IRQs off) | No | No | Yes | Device interrupt handler; keep it short |
| NMI | No | No | No | Profiling samples, hard-lockup watchdog |

**What "may sleep" includes.** Some calls sleep only sometimes, which is why the bug hides in testing:

- `mutex_lock()` sleeps if the mutex is taken (section 2.5).
- `kmalloc(size, GFP_KERNEL)` is the kernel's `malloc`. The `GFP_KERNEL` flag ("get free pages, normal kernel allocation") tells the allocator it may sleep to free up memory if RAM is short. In atomic context you pass `GFP_ATOMIC` instead, which never sleeps. It fails more often, because it can't wait for memory to be freed; it can only hand out what is free right now (plus a small emergency reserve).
- `copy_from_user()` copies from a user program's memory and may take a page fault (Chapter 3).

**How you'd notice.** `might_sleep()` is a check placed at the top of every kernel function that can sleep. When the kernel is built with `CONFIG_DEBUG_ATOMIC_SLEEP`, it verifies the caller is not in atomic context and, if it is, prints "BUG: sleeping function called from invalid context" with a stack trace, even on runs where the function didn't actually need to sleep. Turn it on in every debug build.

**Bridge:** when your VMM calls `ioctl(vcpu_fd, KVM_RUN)`, the vCPU thread enters the kernel in process context, so KVM may sleep there. It does: when the guest executes WFI ("wait for interrupt", the Arm instruction an idle guest runs), KVM puts your vCPU thread to sleep until an interrupt is due. When your VMM writes to an irqfd (an eventfd, a kernel counter with a file descriptor, that KVM watches; writing it injects a guest interrupt; Chapter 3), KVM's injection callback runs from the eventfd's wakeup path while a spinlock is held: atomic context. That's why that path uses spinlocks and pushes anything that might sleep to a work item.

## 2.3 Atomic operations

### The concept

**What it is.** An **atomic operation** is a read-modify-write on one memory location, such as "add 1" or "if it's 0, set it to 1", that the hardware performs as one indivisible step. No other core can sneak in between the read and the write.

**Why it exists.** It is the smallest fix for the lost update in section 2.1: an atomic increment can't be interleaved, so two increments always add 2. It is also the building block of every lock: a lock is acquired by atomically changing "free" to "taken".

**When to use it.** When the shared state is a single integer or flag: a statistics counter, a "device is open" flag, a reference count. As soon as two values must change together (a pointer and a length, say), one atomic each is not enough, because another core can see one updated and not the other. Then you need a lock.

**How it works.** The hardware has to own the memory location exclusively for the duration. CPUs keep recently used memory in caches, in chunks of 64 bytes called **cache lines**. A cache-coherence protocol (the hardware rules that keep all cores' caches consistent) lets one core hold a line in "exclusive" state, so no other core can write it until it is released. An atomic increment of `count` then goes like this:

1. Core 0 requests the cache line holding `count` in exclusive state. If core 1 has a copy, core 1's copy is invalidated.
2. Core 0 reads 5, adds 1, writes 6, all while holding the line exclusively.
3. Core 1's increment now has to fetch the line from core 0; it reads 6 and writes 7.

Processors expose this two ways:

- **Load-exclusive / store-exclusive** (older Arm cores): load the value and mark the location as watched; compute; store only if nobody else wrote it in between, otherwise loop and retry.
- **Single atomic instructions**: newer Arm cores (the LSE extension, "large system extensions") have `LDADD` and friends; x86 has `LOCK XADD`. One instruction avoids the retry loop, which under heavy contention can fail again and again as other cores keep touching the line.

In C11 and C++ these are `atomic_int` and `std::atomic<int>`, which you have used in a VMM.

**What it costs.** An atomic on a line no one else is using is nearly as cheap as a plain write, because the core already holds the line exclusively and doesn't need to ask any other core for it. An atomic on a line many cores hammer is slow, because the line has to travel between cores for every operation ("cache-line bouncing"). You notice it as a hot spot on that instruction in a `perf` profile (Chapter 5) that grows with core count. Section 2.6 shows how to avoid sharing the line at all.

### In Linux

`atomic_t` is a struct holding a 32-bit integer that you may only touch through atomic helper functions such as `atomic_inc()`, `atomic_read()` and `atomic_cmpxchg()` (compare-and-exchange: "if the value equals X, replace it with Y, and tell me what it was"). The wrapper struct exists so that a plain `count++` on it won't compile. `atomic64_t` is the 64-bit version. `refcount_t` is a special atomic counter for reference counts, covered in section 2.9.

One ordering rule is worth knowing ([atomic_t.txt](https://docs.kernel.org/core-api/wrappers/atomic_t.html)). "Ordering" means whether other memory accesses around the atomic can be reordered past it, which section 2.10 explains:

- Atomics that **return a value** (`atomic_inc_return()`, `atomic_cmpxchg()`) are fully ordered, as if a full barrier sat on each side.
- Atomics that **return nothing** (`atomic_inc()`) imply no ordering at all, and a **failed** conditional op such as `atomic_cmpxchg()` is unordered too.

The reasoning behind the split: a value-returning atomic usually feeds a decision ("was I the one who dropped the count to zero? then I free the object"), and that decision must not see stale memory, so full ordering is the safe default. A void atomic usually just bumps a statistic, where barriers would be pure cost on Arm.

## 2.4 Spinlocks and interrupts

### The concept

**What it is.** A **spinlock** is a lock where a waiter loops on the CPU, checking again and again ("spinning"), until the holder releases it.

**Why it exists.** It never sleeps, so it is the only kind of lock usable in atomic context, such as in an interrupt handler. It is also the cheapest lock when the protected code is short (up to a few hundred instructions). The arithmetic: a sleeping lock that has to wait costs two context switches (go to sleep, be woken), roughly a few microseconds, which at 2–3 GHz is thousands of cycles. Spinning for a few hundred instructions is far less than that.

**How it works, following one example.** The lock is an integer in memory: 0 means free, 1 means taken. Two cores both want to update the driver's `stats` struct:

1. Core 0 atomically changes the lock from 0 to 1 (section 2.3). It succeeds, so core 0 holds the lock.
2. Core 1 tries the same change, sees the lock is already 1, and loops, re-reading it.
3. Core 0 updates `stats` and stores 0 into the lock.
4. Core 1's next read sees 0; its atomic change to 1 succeeds; it enters.

**The preemption rule.** A spinlock holder must not be preempted. If the scheduler paused core 0's thread while it held the lock, core 1 would spin uselessly for a whole scheduling period. So taking a spinlock also disables preemption on that core, and releasing it re-enables preemption. That's why code holding a spinlock is in atomic context: it must not sleep, because sleeping would be the ultimate "paused while holding the lock".

**The danger: an interrupt on the same core.** Suppose a counter is updated both by a system call and by a device's interrupt handler, and both take the same spinlock:

1. A system call running on core 0 takes the lock.
2. The device raises an interrupt, and core 0 jumps to the handler, on top of the system call. The system call is frozen mid-critical-section.
3. The handler tries to take the same lock. It's held, so the handler spins.
4. The holder can't release it until the handler returns, and the handler won't return until it gets the lock. Core 0 is stuck forever.

```mermaid
sequenceDiagram
    participant T as Thread code on core 0
    participant L as Lock
    participant H as Interrupt handler on core 0
    T->>L: acquire (interrupts still enabled)
    Note over T,H: device interrupt arrives on core 0
    H->>L: acquire: held, so spin
    Note over H: spins forever: the holder can't run<br/>until this handler returns
    Note over T,H: Fix: thread code disables local<br/>interrupts while it holds the lock
```

**Figure 2.3: The same-core interrupt deadlock. Other cores are fine; the problem is that the interrupt runs on top of the lock holder.**

**The fix.** Thread code disables interrupts **on its own core** while holding the lock. Now the interrupt waits (the hardware holds it pending) until the lock is released and interrupts are re-enabled, and then the handler runs and takes the free lock. Interrupts arriving on other cores still run immediately; their handlers simply spin until core 0 releases the lock, which is fine because core 0 is making progress. Every kernel with interrupt handlers has this rule. A single-core RTOS often uses "disable interrupts" alone as its critical section.

**What it costs and how you'd notice.**

- Spinning burns the waiting core. If a lock is held for long, many cores can be busy doing nothing, which shows as high system CPU time and a hot spot in the lock function in a profile.
- Interrupts disabled for long delay every device on that core: audio glitches, dropped touch events.
- A core stuck spinning forever gets caught by Linux's watchdogs, which print "soft lockup" (a core hasn't scheduled for many seconds) or "hard lockup" (a core hasn't taken interrupts) warnings.

### In Linux

The basic calls are `spin_lock(&lock)` and `spin_unlock(&lock)` on a `spinlock_t` variable. Linux packages "take the lock and also disable X" into variants:

- `spin_lock_irqsave(&lock, flags)` takes the lock and disables interrupts on this core, saving whether they were enabled before into the local variable `flags`. `spin_unlock_irqrestore(&lock, flags)` releases the lock and restores interrupts to exactly that saved state. It's the safe default when you don't know whether interrupts are already off (your caller may have disabled them).
- `spin_lock_irq()` / `spin_unlock_irq()` do the same without saving: unlock unconditionally re-enables interrupts, which is a bug if your caller had them disabled.
- `spin_lock_bh()` takes the lock and disables softirqs (the "bottom halves") on this core, but leaves hardware interrupts on. It's cheaper: disabling softirqs only bumps a per-core counter that the softirq code checks before running, and devices still get their interrupts serviced on time. It's enough when the other user of the data is a softirq rather than a hard IRQ handler, because softirqs only run when that counter is zero.

Which variant goes on which side:

| Data shared between | Thread side | Other side |
| --- | --- | --- |
| Thread and thread | `spin_lock()` (or a mutex) | `spin_lock()` |
| Thread and softirq | `spin_lock_bh()` | `spin_lock()` in the softirq |
| Thread and hard IRQ | `spin_lock_irqsave()` | `spin_lock()` in the handler |
| Softirq and hard IRQ | `spin_lock_irqsave()` in the softirq | `spin_lock()` in the handler |

The handler side uses plain `spin_lock()` because Linux already runs hard IRQ handlers with interrupts disabled on that core, so nothing on that core can interrupt it. Likewise, a core runs its softirqs one at a time and never starts a second while one is running, so a softirq can't be interrupted by another softirq on its own core.

Here is the counter example from above. Notice the plain `spin_lock()` in the handler and `spin_lock_irqsave()` in the thread-context reader. `irqreturn_t` and `IRQ_HANDLED` are just the handler's return type and its "this interrupt was mine" value. Compilable version: [`code/kernel/demo_sync.c`](../code/kernel/demo_sync.c)

```c
struct stats {
	spinlock_t lock;
	u64 events;
};

static struct stats st = { .lock = __SPIN_LOCK_UNLOCKED(st.lock) };

static irqreturn_t demo_irq(int irq, void *data)
{
	spin_lock(&st.lock);                    /* IRQs are already off here */
	st.events++;
	spin_unlock(&st.lock);
	return IRQ_HANDLED;
}

u64 stats_read_and_clear(void)                  /* process context */
{
	unsigned long flags;
	u64 v;

	/* Without irqsave, the IRQ could fire on this CPU and deadlock. */
	spin_lock_irqsave(&st.lock, flags);
	v = st.events;
	st.events = 0;
	spin_unlock_irqrestore(&st.lock, flags);
	return v;
}
```

**PREEMPT_RT.** A real-time kernel is one built so that the delay before a high-priority thread runs has a small, predictable upper bound. Linux's real-time option, `CONFIG_PREEMPT_RT`, has been in mainline since 6.12. Under it, `spinlock_t` turns into a sleeping lock (built on `rt_mutex`, section 2.5), so a high-priority thread is never stuck behind a long stretch of code that can't be preempted. Most interrupt handlers also move into threads. For the few places that truly can't sleep (the scheduler itself, interrupt-controller code), there is `raw_spinlock_t`: a spinlock that keeps spinning even on RT ([lock types](https://docs.kernel.org/locking/locktypes.html)). A device team cares because RT is how you bound audio and input latency.

## 2.5 Mutexes, reader-writer locks and priority inversion

### The concept

**What it is.** A **mutex** (short for "mutual exclusion") is a lock whose waiters sleep instead of spinning. A waiter is put to sleep and woken when the lock is released.

**Why it exists.** Spinning is fine for a few hundred instructions but wasteful for anything longer, and impossible if the holder itself needs to sleep (for example, to allocate memory or wait for a device). With a mutex, waiting threads cost no CPU and the holder may sleep. That makes it the default lock in thread context.

**How it works, following one example.** Two threads call into a camera driver that serializes configuration with a mutex:

1. Thread A calls `lock`. The mutex is free, so A claims it with one atomic compare-and-swap that writes "owner = A". This **fast path** never enters the scheduler.
2. Thread B calls `lock` and sees owner = A. B adds itself to the mutex's list of waiters, marks itself as sleeping and calls the scheduler. Core 1 now runs some other thread.
3. A finishes, calls `unlock`, sees a waiter, and wakes B: B is marked runnable and put back in the scheduler's queue.
4. B runs again, claims the mutex, and continues.

```mermaid
sequenceDiagram
    participant A as Thread A
    participant M as Mutex
    participant B as Thread B
    A->>M: lock: free, owner = A (one atomic op)
    B->>M: lock: owned by A
    Note over B: join wait list, sleep<br/>(core runs other work)
    Note over A: critical section, may sleep itself
    A->>M: unlock: waiter present, wake B
    M-->>B: woken
    B->>M: owner = B
```

**Figure 2.4: A contended mutex. B costs no CPU while it waits, but pays a sleep and a wakeup.**

A mutex has an **owner**: only the thread that locked it may unlock it. That is what lets debugging tools check lock usage and lets priority inheritance (below) know whom to boost.

**What it costs.** Uncontended: one atomic operation, the same as a spinlock. Contended: two context switches (B going to sleep and later waking), each costing microseconds, plus the delay before the scheduler actually runs B. A heavily contended mutex shows up as threads spending time in the "sleeping, uninterruptible" (`D`) state in `top` and as wait time in scheduler traces.

**Reader-writer locks.** A **reader-writer lock** lets many readers hold it together, but a writer only alone. It helps when read sections are long and writes are rare. For short read sections it often loses: every reader still has to write the lock's shared reader count, so the lock's cache line bounces between cores (section 2.3) as badly as with a plain lock. RCU (section 2.8) solves that.

**Semaphores.** A **semaphore** is a counter with no owner: `down` waits until the count is positive and decrements it, `up` increments it. It limits how many threads may proceed at once (say, "at most 4 requests in flight to this device"). Because it has no owner, tools can check less, so new code prefers a mutex when it just needs exclusion.

**Priority inversion.** This is the classic hazard with sleeping locks. Follow three threads on one core:

1. Low-priority thread L takes a lock.
2. High-priority thread H wakes, preempts L, and asks for the lock. It's held, so H sleeps.
3. Medium-priority thread M wakes. It doesn't need the lock, and it outranks L, so M runs, for as long as it likes.
4. H, the most important thread, now waits for M, which it outranks. Its priority has effectively been "inverted".

The fix is **priority inheritance**: while H waits on a lock held by L, L temporarily runs at H's priority. Now M can't preempt L, L finishes its critical section quickly, releases the lock, drops back to low priority, and H runs. Section 6.7 has the details and the Mars Pathfinder story.

### In Linux

- **`struct mutex`** is the kernel's sleeping lock, taken with `mutex_lock()` and released with `mutex_unlock()`. It behaves like the `pthread_mutex_t` you use in the VMM. That user-space mutex takes the lock with an atomic instruction in user space, and only when it's contended calls into the kernel with the **futex** syscall ("fast user-space mutex": "put me to sleep until this memory word changes"). Rules: it can't be taken recursively, because the second `mutex_lock()` would wait for the owner, which is itself, forever. It can't be taken in atomic context or while holding a spinlock, because it may sleep. Nice to know: if the owner is currently running on another core, a waiter spins briefly before sleeping ("optimistic spinning"), because the lock will probably be free in a moment.
- **`struct rw_semaphore`** is the sleeping reader-writer lock, with `down_read()` / `up_read()` for readers and `down_write()` / `up_write()` for writers. The one every interviewer knows is `mmap_lock`: the lock on a process's list of memory regions (Chapter 1). Page faults take it for reading; `mmap()` and `munmap()` take it for writing.
- **`rwlock_t`** is the spinning reader-writer lock. A writer must wait until the reader count drops to zero, and with a steady stream of overlapping readers it never does, so writers can starve. New code usually prefers RCU.
- **`struct rt_mutex`** is a mutex with priority inheritance; a plain `mutex` doesn't do inheritance. PREEMPT_RT builds its sleeping spinlocks on it.
- **Scope-based unlocking** (`<linux/cleanup.h>`, since 6.5): `guard(mutex)(&dev->lock);` takes the lock and releases it automatically when the enclosing scope ends, on every return path, like a C++ `std::lock_guard`. `scoped_guard(spinlock_irqsave, &l) { ... }` limits it to one block. New code and reviews use it widely, so expect to read it ([docs](https://docs.kernel.org/core-api/cleanup.html)).

## 2.6 Seqlocks and per-CPU data

### The concept

Two more ways to keep readers from paying for a lock.

#### Sequence locks

**What it is.** A **sequence lock (seqlock)** lets readers read without taking any lock, and detect afterwards whether a writer interfered, in which case they simply try again.

**Why it exists.** Some small data is read constantly and written rarely, and the readers must not slow the writer down. The classic case is the current time: every app reads it all the time, and a timer interrupt updates it many times a second. With a lock, a flood of readers could delay the timer's update.

**How it works, following the clock example.** The time is two fields, `sec` and `nsec`, plus a sequence counter `seq`. A writer increments `seq` before and after writing, so `seq` is odd exactly while a write is in progress.

1. Before the update, `seq` = 10, `sec` = 99, `nsec` = 999,000,000.
2. A reader reads `seq` (10, even, so no write in progress) and copies `sec` = 99.
3. The timer interrupt's writer takes its own ordinary lock (writers still exclude each other), sets `seq` = 11, writes `sec` = 100 and `nsec` = 0, sets `seq` = 12.
4. The reader copies `nsec` = 0. Its snapshot is 99 s + 0 ns, which is wrong by a whole second.
5. The reader re-reads `seq`: 12, not the 10 it started with. It throws the snapshot away and retries, and this time gets 100 s + 0 ns, consistent.

```mermaid
sequenceDiagram
    participant R as Reader
    participant D as seq, sec, nsec
    participant W as Writer (timer)
    R->>D: read seq = 10 (even: OK)
    R->>D: copy sec = 99
    W->>D: seq = 11, sec = 100, nsec = 0, seq = 12
    R->>D: copy nsec = 0 (torn: 99 s + 0 ns)
    R->>D: re-read seq = 12, changed: retry
    R->>D: seq = 12, copy 100 s + 0 ns, seq still 12: done
```

**Figure 2.5: A seqlock reader notices it overlapped a write and retries. Readers never write shared memory, so they never slow the writer.**

**What it costs.** Readers never block writers, because they never take the writers' lock, and they never write shared memory (they only read `seq`), so they don't bounce cache lines. The price: a reader can retry repeatedly under heavy writing, and it may see half-written data before it notices. So **never follow a pointer read under a seqlock**: the writer may already have freed what it pointed to, and your dereference happens before the retry check. Seqlocks are for plain values; use RCU for pointers.

#### Per-CPU data

**What it is.** **Per-CPU data** gives each core its own private copy of a variable, so nothing is shared and nothing needs a lock.

**Why it exists.** A counter bumped on every packet by every core is the worst case for an atomic: the cache line bounces on every increment. If each core increments its own copy, the line stays in that core's cache.

**How it works.** With 8 cores, the "packets received" counter is an array of 8 counters, one per core, each on its own cache line. A core increments only its own slot, with preemption disabled for that instant. Otherwise a thread could load core 3's slot, be moved to core 5 by the scheduler, and store its stale value back into core 3's slot, overwriting increments made by core 3's new thread in between: the lost update of section 2.1 again. A reader that wants the total adds up all 8. The sum is slightly stale if increments keep happening while it adds, which is fine for statistics but not for, say, a reference count.

**False sharing.** Two unrelated hot variables that happen to share one 64-byte cache line force that line to bounce between cores even though nothing is logically shared. Per-CPU data and careful struct layout (putting hot fields on separate lines) avoid it. You notice it as a mysterious slowdown that appears when two unrelated features run on different cores.

### In Linux

The time that `clock_gettime()` returns is protected by a seqlock. That lets the **vDSO** read it without a syscall. (The vDSO is a small library the kernel maps into every process, so some calls, like reading the clock, run entirely in user space; Chapter 3.) The reader side in kernel C, where `read_seqbegin()` returns the starting sequence number and `read_seqretry()` returns true if a writer interfered. Compilable version: [`code/kernel/demo_wait.c`](../code/kernel/demo_wait.c)

```c
do {
	seq = read_seqbegin(&lock);
	snapshot = shared;              /* may be torn; the retry catches it */
} while (read_seqretry(&lock, seq));
```

For per-CPU counters, `DEFINE_PER_CPU(u64, counter)` declares one copy per core, and `this_cpu_inc(counter)` increments the current core's copy in a way that is safe against preemption and local interrupts. This is how the kernel keeps its hot statistics. `____cacheline_aligned_in_smp` is an attribute that puts a struct field on its own cache line, to prevent false sharing.

## 2.7 Which lock do I use?

### The concept

Walk from the cheapest option to the most expensive, and stop at the first that fits. Each step down accepts more cost: sharing data between cores, then making readers wait, then spinning.

```mermaid
flowchart TD
    A["Shared, mutable data"] --> B["Can each CPU keep its own copy?"]
    B -->|yes| PCPU(["Per-CPU data"])
    B -->|no| C["Just one integer or flag?"]
    C -->|yes| AT(["Atomic integer<br/>(atomic_t)"])
    C -->|no| D["Read-mostly, and readers must never block?"]
    D -->|"yes: pointer to an object"| RCU(["RCU readers<br/>+ a lock for writers"])
    D -->|"yes: small plain values"| SEQ(["Seqlock"])
    D -->|no| E["May the holder sleep?"]
    E -->|yes| MUT(["Mutex, or a sleeping<br/>reader-writer lock"])
    E -->|no| F["Also touched in interrupt context?"]
    F -->|"hard IRQ"| IRQ(["Spinlock + local IRQs off<br/>(spin_lock_irqsave)"])
    F -->|"deferred work"| BH(["Spinlock + softirqs off<br/>(spin_lock_bh)"])
    F -->|no| SP(["Plain spinlock"])
    classDef q fill:#fff4d6,stroke:#b08900
    class B,C,D,E,F q
```

**Figure 2.6: Yellow boxes are questions, rounded boxes are answers, with the Linux name in brackets where it differs from the concept. RCU is explained in the next section.**

**Interview angle:** say the context first ("this runs in the IRQ handler and in a syscall"), then the lock. That shows you know why, not just what.

## 2.8 RCU from zero

### The concept

**What it is.** **RCU** (read-copy-update) is a way to share read-mostly data where readers take no lock and write nothing shared, and writers replace the data instead of changing it in place.

**Why it exists.** A routing table, a configuration struct or a list of devices is read millions of times a second and changed rarely. Even a reader-writer lock makes every reader write the lock's shared counter, and that cache line bounces between cores (section 2.3). With RCU, a reader's cost is close to that of reading a plain pointer.

**The idea.** A writer splits an update into two halves:

1. **Publish.** The writer allocates a new copy of the object, fills it in completely, then switches a single shared pointer to it. An aligned pointer store is one indivisible write (the CPU writes all 8 bytes in a single access), so every reader sees either the whole old pointer or the whole new one, and therefore either the whole old version or the whole new version, never a mix.
2. **Reclaim.** The old version can't be freed yet: a reader that loaded the old pointer a moment ago may still be using it. The writer waits for a **grace period** and only then frees it.

**What a grace period is.** Readers mark the start and end of each **read section** (the code that uses the pointer), and promise not to sleep inside one. A grace period is any wait long enough that **every reader that was inside a read section when the wait began has left it**. Readers that start later don't matter: they can only find the new pointer.

**Detecting the end cheaply.** Because a read section can't contain a sleep or a context switch, a core that context-switches, goes idle or returns to user mode can't still be inside an old read section. Such a moment is called a **quiescent state**. Once every core has passed through one since the publish, the grace period is over. The writer finds this out by watching what cores do anyway; readers do nothing extra.

**Following one example.** A network driver keeps its configuration (`threshold` = 10) behind a pointer `cur_cfg`. Core 1 and core 2 read it on every packet. An admin changes the threshold to 20 on core 0:

1. Core 1 starts a read section, loads `cur_cfg` (pointing to the old copy, threshold 10), and starts using it.
2. Core 0 allocates a new struct, sets threshold = 20, and stores its address into `cur_cfg`. This is the publish.
3. Core 2 starts a read section after the publish and loads the new pointer: threshold 20. It never touches the old copy.
4. Core 0 waits. Core 2 finishes its packet and context-switches (a quiescent state). Core 1 finishes with the old copy, leaves its read section, and later returns to user mode (another quiescent state).
5. Every core has now passed a quiescent state since step 2, so no one can still hold the old pointer. Core 0 frees the old struct.

![Figure 2.7: RCU timeline with one writer and two reader CPUs](../figures/fig-2-4-rcu-grace-period.svg)

**Figure 2.7: The grace period starts at the publish and ends when every CPU has passed a quiescent state (QS). Reader 1 started before the publish, so the free waits for it. Reader 2 started after and never delays the free.**

**What it costs.**

- Old copies stay in memory until the grace period ends, so a burst of updates temporarily uses more memory.
- A writer that waits synchronously for a grace period sleeps for milliseconds, so updates are slow. RCU only pays off when reads vastly outnumber writes.
- Readers may see the old value for a short time after the update. That's fine for routing or config; it's wrong for a bank balance.
- If one core never reaches a quiescent state (it is stuck in a loop with preemption off), grace periods stop ending, old copies pile up, and the kernel prints an "RCU stall" warning.

This family of techniques is called **safe memory reclamation**. FreeBSD's kernel has `epoch(9)` for the same job, and **hazard pointers** solve it by having each reader announce the pointer it's using. **User-space analogy:** RCU is the "swap a `std::shared_ptr` to an immutable config" pattern, except readers don't touch a reference count; instead the writer waits until every thread has provably stopped looking.

### In Linux

In the classic, non-preemptible implementation, entering a read section just disables preemption, which costs almost nothing. That is also exactly what makes the quiescent-state trick sound: with preemption off, no context switch can happen inside a read section, so a context switch on a core proves the core has left every read section. (Nice to know: with `CONFIG_PREEMPT_RCU`, readers can be preempted, and the kernel tracks preempted readers explicitly. The rules for you are the same.) The names interviewers use:

- `rcu_read_lock()` / `rcu_read_unlock()` mark the start and end of a read section. Nothing inside may sleep.
- `rcu_dereference(p)` loads an RCU-protected pointer inside a read section. On arm64 it compiles to an ordinary load, with no barrier. No barrier is needed because a CPU can't load `p->field` before it knows the value of `p`, so the data read through the pointer is never older than the pointer itself (Arm guarantees this for loads that depend on a previous load's value). The macro still matters, because it documents the access so checking tools can verify you're inside a read section.
- `rcu_assign_pointer(p, v)` is the publish. It is a release store (section 2.10), which guarantees that the new object's contents are visible to other cores before the pointer to it is.
- `synchronize_rcu()` blocks the caller until a grace period has passed, which takes milliseconds. `call_rcu()` instead queues a callback to run after a grace period, and `kfree_rcu()` queues a free, both without blocking.
- `__rcu` is a marker on a pointer declaration that says "this pointer is RCU-protected", so the static checker complains if you read it without `rcu_dereference()`.

The example from above, in kernel C. The reader takes no lock; the writer takes a spinlock only to stop two writers racing each other. `rcu_dereference_protected()` is how a writer reads the pointer: no read section needed, because the lock it holds prevents changes; `lockdep_is_held()` lets the kernel's lock checker (lockdep, section 2.11) verify in debug builds that the lock really is held. Compilable version: [`code/kernel/demo_sync.c`](../code/kernel/demo_sync.c)

```c
struct cfg { int threshold; struct rcu_head rcu; };
static struct cfg __rcu *cur_cfg;               /* set at init, never NULL */
static DEFINE_SPINLOCK(cfg_lock);               /* serializes updaters only */

int cfg_threshold(void)                         /* reader: no locks, no shared writes */
{
	int v;

	rcu_read_lock();                        /* no sleeping until unlock */
	v = rcu_dereference(cur_cfg)->threshold;
	rcu_read_unlock();                      /* the pointer is dead after this */
	return v;
}

int cfg_update(int threshold)                   /* writer: copy, publish, defer free */
{
	struct cfg *new = kmalloc(sizeof(*new), GFP_KERNEL), *old;

	if (!new)
		return -ENOMEM;
	new->threshold = threshold;             /* initialize fully, then publish */
	spin_lock(&cfg_lock);
	old = rcu_dereference_protected(cur_cfg, lockdep_is_held(&cfg_lock));
	rcu_assign_pointer(cur_cfg, new);       /* readers now see old or new */
	spin_unlock(&cfg_lock);
	kfree_rcu(old, rcu);                    /* free after a grace period */
	return 0;
}
```

The `struct rcu_head rcu` field inside `struct cfg` is a small bookkeeping slot that `kfree_rcu()` uses to queue the object for freeing.

Rules to state without hesitation ([What is RCU?](https://docs.kernel.org/RCU/whatisRCU.html)):

- **RCU doesn't serialize writers.** Two writers still need a lock between them.
- **Readers can't sleep.** If they must, use **SRCU** (sleepable RCU), a variant where readers may sleep and each user gets its own separate grace-period domain, so one slow reader only delays its own users. KVM reads its memslots (its table mapping guest physical memory to your VMM's memory) under `kvm->srcu`: a vCPU can take a page fault and sleep mid-lookup, while your VMM's `KVM_SET_USER_MEMORY_REGION` swaps in a new memslot array and waits out an SRCU grace period before freeing the old one. That's RCU you've already relied on.
- **`synchronize_rcu()` sleeps for a grace period.** In atomic context, or in a hot path, use `call_rcu()` or `kfree_rcu()`.
- **A pointer from `rcu_dereference()` is dead after `rcu_read_unlock()`** unless you took a reference first (section 2.9).
- **Readers may see stale data** for a short while after an update.
- **An "RCU stall" warning** (a console message containing "detected stalls on CPUs/tasks") means a core didn't pass a quiescent state for 21 seconds, the usual default ([stall warnings](https://docs.kernel.org/RCU/stallwarn.html)). It's almost always a loop with preemption or interrupts off, not an RCU bug.

## 2.9 Object lifetimes and the lookup-vs-free race

### The concept

**What it is.** Every pointer your code uses needs an answer to "what keeps this object from being freed right now?" A **use-after-free** is what happens when the answer is "nothing": the code touches memory that has been freed and possibly reused for something else.

**Why it matters.** A use-after-free doesn't crash at the moment of the mistake. It reads or corrupts whatever object now lives in that memory, so the crash appears later, in unrelated code, or never, and an attacker who controls what gets allocated there can turn it into control of the kernel. It is the most common serious kernel bug class.

There are three good answers to "what keeps it alive?":

1. **A lock held for the whole use.** The object can't be removed while you hold the lock that guards the table or list it lives in.
2. **A reference count.** Each user holds a reference (increments the count when it starts using the object, decrements when done); whoever drops the count to zero frees the object.
3. **A read section** under RCU or another reclamation scheme, for the short time you're inside it.

**Asynchronous callbacks are users too.** A timer, a queued work item or an interrupt handler holding a pointer to an object will run later, on its own schedule. It must be **cancelled, and waited for if it's already running, before the object is freed**. Forgetting this is the most common driver use-after-free, in any OS.

**The race to know by heart, following one example.** A driver keeps a table of open sessions. Thread A handles a request for session 7; thread B is closing session 7.

1. A takes the table lock, finds session 7, copies out the pointer, and releases the table lock.
2. B takes the table lock, removes session 7, releases the lock, and frees the session's memory.
3. A reads `session->field`. The memory is freed: use-after-free.

```mermaid
sequenceDiagram
    participant A as Thread A (lookup)
    participant T as Table
    participant B as Thread B (last release)
    A->>T: lock, find obj, unlock
    B->>T: lock, remove obj, unlock
    Note over B: free(obj)
    Note over A: obj->field  (use-after-free)
```

**Figure 2.8a: Without a reference, the lookup returns a pointer nobody is keeping alive.**

**The fix has two parts:**

1. Take a reference **while the object is still guaranteed alive**: under the table's lock, or inside an RCU read section whose free is deferred until after a grace period.
2. **Refuse an object whose count has already reached zero.** If the count is zero, the object's release (the code that frees it) is already running or about to; incrementing from zero would "revive" an object that is about to be freed anyway. So the lookup must use "increment unless zero" and treat failure as "not found".

**How you'd notice.** In production: random crashes in unrelated code, often in the memory allocator. In testing: a memory checker such as KASAN (section 2.11) reports "use-after-free" with the stack of the bad access, the stack that freed the memory and the stack that allocated it.

### In Linux

- **`refcount_t`** is an atomic counter specialized for reference counts. Unlike `atomic_t`, if the count ever overflows or is incremented from zero, it stops at a fixed maximum ("saturates") and prints a warning, instead of wrapping around. The reason: a 32-bit count that wraps from 4,294,967,295 back to 0 would free an object that is still in use, which attackers exploit by taking billions of references on purpose. A saturated count never reaches zero, so the worst outcome is a leaked object, which is safe.
- **`struct kref`** wraps a `refcount_t` and adds a convention: `kref_put(&obj->ref, release)` drops a reference and calls your `release` function when the count hits zero. `kref_get()` takes a reference when you already hold one.
- **`kref_get_unless_zero()`** increments the count only if it isn't already zero and reports whether it succeeded. It is part 2 of the fix.
- **Stopping async users before a free:** `timer_shutdown_sync()` stops a timer and waits for its callback to finish if it's running; `cancel_work_sync()` does the same for a queued work item; `free_irq()` unregisters an interrupt handler and waits for any running instance to finish.
- **`devm_*` functions** ("device-managed" allocations, such as `devm_kzalloc()`) tie a resource to a device, and the kernel frees them automatically when the driver detaches from it. That removes long, error-prone cleanup code (Chapter 9).

```mermaid
sequenceDiagram
    participant A as Thread A (lookup)
    participant T as Table
    participant B as Thread B (put)
    A->>T: rcu_read_lock, find obj
    Note over A: kref_get_unless_zero: 1 to 2, success
    A->>T: rcu_read_unlock
    Note over B: kref_put: 2 to 1, no free
    Note over A: use obj safely
    Note over A: kref_put: 1 to 0, release, kfree_rcu
```

**Figure 2.8b: With a reference taken inside the read section, the last `put` happens after A is done. If B had won and hit zero first, `kref_get_unless_zero()` would fail and A would treat the object as gone.**

The session table in kernel C. Things to read past: `DEFINE_HASHTABLE(sessions, 6)` declares a hash table with 2^6 buckets; `hash_for_each_possible_rcu()` walks the bucket where `id` would be, in a way that is safe inside an RCU read section; `hash_del_rcu()` unlinks an entry so new lookups miss it while current readers can finish walking past it; `container_of()` turns a pointer to the embedded `ref` field back into a pointer to the whole `struct session`. Compilable version: [`code/kernel/demo_sync.c`](../code/kernel/demo_sync.c)

```c
struct session { u32 id; struct kref ref; struct hlist_node node; struct rcu_head rcu; };
static DEFINE_HASHTABLE(sessions, 6);
static DEFINE_SPINLOCK(sessions_lock);          /* serializes add/remove */

static void session_release(struct kref *ref)   /* runs when the count hits 0 */
{
	struct session *s = container_of(ref, struct session, ref);

	spin_lock(&sessions_lock);
	hash_del_rcu(&s->node);                 /* new lookups can't find it */
	spin_unlock(&sessions_lock);
	kfree_rcu(s, rcu);                      /* current RCU readers finish first */
}

struct session *session_get(u32 id)
{
	struct session *s;

	rcu_read_lock();
	hash_for_each_possible_rcu(sessions, s, node, id)
		/* The object may be on its way out: only take a live reference. */
		if (s->id == id && kref_get_unless_zero(&s->ref)) {
			rcu_read_unlock();
			return s;
		}
	rcu_read_unlock();
	return NULL;
}

void session_put(struct session *s) { kref_put(&s->ref, session_release); }
```

RCU keeps the memory valid during the walk; `kref_get_unless_zero()` refuses an object that is dying. Neither is enough alone: without RCU the memory could be freed under the walk, and without the "unless zero" check A could revive an object whose release is already running.

## 2.10 Memory ordering on arm64

### The concept

**What it is.** **Memory ordering** is the order in which one core's reads and writes become visible to other cores. You'd expect it to be the order the program wrote them in. Often it isn't.

**Why it isn't guaranteed.** Two layers reorder memory accesses that look sequential in your C code, because doing so makes programs faster:

- **The compiler** may reorder plain accesses to different variables, merge two loads into one, re-read a variable instead of keeping it in a register, or split ("tear") one store into several smaller ones. It assumes no other thread is watching, unless you tell it otherwise.
- **The CPU** puts each store into a private **store buffer** (a small queue of pending writes inside each core) and drains it to the cache later, not necessarily in order. It may also execute loads early, before earlier instructions finish. Other cores see the results in whatever order they reach the shared cache.

How much reordering other cores can see depends on the processor:

- **x86 is strongly ordered.** Its model is called TSO (total store order): the store buffer drains in program order, so other cores see stores in the order they were made. The only reordering another core can observe is a store followed by a later load of a different address, because the load can be answered from the cache while the earlier store is still waiting in the buffer.
- **Arm is weakly ordered.** Any two accesses to different addresses, with no dependency between them, can be observed in either order.

**When it matters.** Locks hide all of this, because taking and releasing a lock includes the right ordering instructions. It matters the moment you share data **without** a lock: a flag, a ring buffer index, a pointer published for RCU.

**The message-passing bug, following one example.** Core 0 fills in `data` and then sets `flag` to say "data is ready". Core 1 waits for the flag and reads the data.

```c
/* CPU 0 */                      /* CPU 1 */
data = 42;                       while (!flag)
flag = 1;                                ;
                                 r = data;     /* can read 0 on arm64 */
```

1. Core 0 stores `data = 42`. The store sits in core 0's store buffer.
2. Core 0 stores `flag = 1`. This store happens to reach the cache first.
3. Core 1 loads `flag` and sees 1.
4. Core 1 loads `data` and sees the old value, 0, because 42 is still in core 0's store buffer. (Core 1 could also have executed its `data` load early, with the same result.)
5. Core 0's `data = 42` becomes visible, too late.

```mermaid
sequenceDiagram
    participant C0 as CPU 0
    participant M as Memory as seen by other CPUs
    participant C1 as CPU 1
    Note over C0: store data = 42 (sits in store buffer)
    C0->>M: store flag = 1 becomes visible first
    C1->>M: load flag returns 1
    C1->>M: load data returns 0 (stale)
    C0->>M: data = 42 becomes visible, too late
```

**Figure 2.9: On arm64 the two stores (and the two loads) can be reordered, so CPU 1 sees the flag before the data. x86 would never show this outcome.**

**The fix: release and acquire.** These are the C11 / C++ memory-model terms, and every OS uses them:

- A **release store** is a store that can't be reordered with any memory access before it. Everything the core wrote before the release store is visible to any core that sees the stored value.
- An **acquire load** is a load that can't be reordered with any memory access after it. Nothing after it can be executed early, before it.
- They work only **in pairs**: a release on the publishing side, an acquire on the consuming side, on the same variable. Together they give "if you see my flag, you see my data".

A **memory barrier** (also called a fence) is a separate instruction that stops reordering across it. A **full barrier** stops every kind of reordering in both directions; it costs more than a release or acquire.

**When a full barrier is required: the lost wakeup.** Acquire and release can't order a store followed by a later load. A release store only keeps *earlier* accesses before it, and an acquire load only keeps *later* accesses after it; neither rule says anything about a load that comes after a store, so the load is free to complete first (exactly the store-buffer effect above). One important pattern needs exactly that. A thread waiting for a condition does "announce I'm going to sleep (store), then check the condition (load)". The thread that makes the condition true does "set the condition (store), then check whether anyone is asleep (load)". Without a full barrier on both sides, this can happen:

1. The sleeper's store "I'm sleeping" is still in its store buffer; it loads the condition and sees false.
2. The waker stores "condition = true" (still in its store buffer), loads the sleeper's state and sees "running", so it decides no wakeup is needed.
3. The sleeper goes to sleep. Nobody will ever wake it. This is a **lost wakeup**: the thread hangs even though the condition is true.

```mermaid
sequenceDiagram
    participant S as Sleeper
    participant W as Waker
    Note over S: store state = SLEEPING<br/>(not yet visible)
    S->>S: load condition: false
    Note over W: store condition = true<br/>(not yet visible)
    W->>W: load sleeper state: RUNNING, so no wakeup
    Note over S: sleeps forever
    Note over S,W: Fix: a full barrier between<br/>each side's store and load
```

**Figure 2.10: A lost wakeup. Each side's store hasn't reached the other side before its own load. A full barrier on both sides forces at least one of them to see the other's write.**

**How to talk about this as a VMM engineer:** you've already handled this exact problem in virtio queues, where the guest and the VMM are two CPUs sharing memory. Say "the producer writes the descriptor, then release-stores the index; the consumer acquire-loads the index, then reads the descriptor", and that virtio's `virtio_wmb()` / `virtio_rmb()` exist for the same reason.

**How you'd notice.** An ordering bug shows up as a rare wrong value or a rare hang, only on Arm and only under load. It almost never reproduces under a debugger. The tool that finds it before it ships is a race detector (section 2.11) plus review: every lockless shared variable should have its release/acquire pair written down.

### In Linux

The fixed message-passing code:

```c
/* CPU 0 */                                /* CPU 1 */
data = 42;                                 while (!smp_load_acquire(&flag))
smp_store_release(&flag, 1);                       cpu_relax();
                                           r = data;     /* always 42 */
```

- `smp_store_release(p, v)` is a release store of `v` into `*p`. On arm64 it is one `STLR` instruction ("store-release").
- `smp_load_acquire(p)` is the matching acquire load. On arm64 it is `LDAR` ("load-acquire").
- `cpu_relax()` is a hint to the CPU that this is a spin-wait loop, so it can save power or yield to a sibling hardware thread.

The `smp_` prefix means "only needed on multi-core builds". The other primitives you will read in code:

| Primitive | Stops compiler reordering | Stops CPU reordering | Use for |
| --- | --- | --- | --- |
| `READ_ONCE()` / `WRITE_ONCE()` | Yes, for that one access (no tearing, merging, re-reading) | No | Marking a deliberate lockless access to a shared variable |
| `smp_load_acquire()` / `smp_store_release()` | Yes | One direction each | Message passing, ring indices, publication |
| `smp_wmb()` / `smp_rmb()` | Yes | Stores only / loads only | Older code; `DMB ISHST` / `DMB ISHLD` on arm64 |
| `smp_mb()` | Yes | All accesses, both directions | Store-then-load patterns; `DMB ISH` on arm64 |

(`DMB` is Arm's data memory barrier instruction; the suffix says which accesses it orders.)

Where you meet these: ring buffers between a producer and a consumer (Chapters 3 and 11), `rcu_assign_pointer()` (a release store), and the virtio rings in `drivers/virtio/`.

**The lost-wakeup fix in kernel code.** The sleeping side uses three calls. `set_current_state(TASK_INTERRUPTIBLE)` marks the current thread as "about to sleep, wake me on a signal or a wakeup" and then executes a full barrier. `schedule()` asks the scheduler to run someone else; since the thread is marked as sleeping, it won't run again until woken. `wake_up_process(task)` marks a sleeping task runnable again. Compilable version: [`code/kernel/demo_wait.c`](../code/kernel/demo_wait.c)

```c
/* sleeper */
for (;;) {
	set_current_state(TASK_INTERRUPTIBLE);  /* store + full barrier */
	if (condition)
		break;
	schedule();
}
__set_current_state(TASK_RUNNING);

/* waker */
condition = true;
wake_up_process(sleeper);                       /* reads the task state */
```

Because the state change is visible before `condition` is read, one of two things happens: the sleeper sees `condition` true and doesn't sleep, or the waker sees the sleeper's state and wakes it. If `schedule()` is called after the wakeup already reset the state to running, it simply returns. If the sleeper tested `condition` before setting its state, the gap in Figure 2.10 would reopen. In real code use `wait_event(wq, condition)` (sleep on a wait queue until the condition is true), which wraps this loop correctly.

## 2.11 Deadlocks and the tools that find them

### The concept

**What it is.** A **deadlock** is a set of threads each waiting for a lock held by another member of the set, so none can ever proceed.

**Why it happens.** It needs a cycle of waiting. The two classics:

- **ABBA.** Path 1 takes lock A then lock B. Path 2 takes B then A. Each can end up holding one and waiting for the other.
- **Self-deadlock.** A thread takes a lock it already holds, including the interrupt case in section 2.4, where the "second taker" is a handler running on top of the holder.

**How ABBA happens, following one example.** A driver has a `dev->lock` (A) protecting device state and a `list_lock` (B) protecting a global list of devices.

1. Thread 1 (a configuration ioctl) takes A, then needs B to update the list.
2. Meanwhile thread 2 (a periodic scan) took B to walk the list and now needs A to read one device's state.
3. Thread 1 waits for B (held by 2); thread 2 waits for A (held by 1). Neither will ever release.

```mermaid
sequenceDiagram
    participant T1 as Thread 1 (ioctl)
    participant A as Lock A (dev)
    participant B as Lock B (list)
    participant T2 as Thread 2 (scan)
    T1->>A: take A
    T2->>B: take B
    T1->>B: wait for B (held by Thread 2)
    T2->>A: wait for A (held by Thread 1)
    Note over T1,T2: cycle: both wait forever
```

**Figure 2.11: An ABBA deadlock. It only happens if both threads get their first lock before either gets its second, which is why it hides in testing.**

**The fix: one global lock order.** Decide that A is always taken before B, write that rule next to the lock declarations, and restructure thread 2 to take A first (or drop B before taking A). A cycle can't form if every path climbs the same order.

**What it costs and how you'd notice.** A deadlocked thread sits forever in uninterruptible sleep (state `D` in `ps`) or, with spinlocks, a core spins forever. Linux's "hung task" detector prints a warning for a thread stuck in `D` state for a long time, and the lockup detectors from section 2.4 catch spinning cores. But deadlocks are rare in testing and common in the field, so the useful tools find a cycle that **could** happen rather than waiting for one that does. Windows' Driver Verifier has a deadlock-detection mode on the same principle.

### In Linux

- **lockdep** (enabled with `CONFIG_PROVE_LOCKING`) is the kernel's lock-order checker. It groups locks into **classes**: all locks initialized at the same place in the source, such as every device's `dev->lock`, are one class. Tracking classes rather than individual locks keeps the bookkeeping small (a system may have thousands of `dev->lock` instances), and it catches more: if any device's lock is taken before the list lock on one path and after it on another, that's the same bug for every device. Every time any path takes a lock while holding another, lockdep records "class X taken before class Y". The first time it sees an order that would close a cycle, it prints a report headed "possible circular locking dependency detected", with both stacks. The deadlock never has to happen: if one test takes A then B and another takes B then A, lockdep reports on the second, even on a single-threaded run ([design doc](https://docs.kernel.org/locking/lockdep-design.html)).
- lockdep also checks the interrupt rule from section 2.4. A lock ever taken in an interrupt handler is "IRQ-safe"; a lock ever taken with interrupts enabled is "IRQ-unsafe". A lock that is both is exactly the same-core deadlock, and lockdep reports it.
- **KCSAN** (the Kernel Concurrency Sanitizer) finds data races: two cores accessing the same variable at the same time, at least one writing, with no lock. It uses compiler instrumentation and sampled watchpoints on plain accesses ([docs](https://docs.kernel.org/dev-tools/kcsan.html)). Accesses marked with `READ_ONCE()` / `WRITE_ONCE()` tell it the race is intentional, which is one reason to mark every deliberate lockless access.
- **`CONFIG_DEBUG_ATOMIC_SLEEP`** turns on the `might_sleep()` checks from section 2.2, catching sleeping in atomic context.
- **KASAN** (the Kernel Address Sanitizer) catches use-after-free and out-of-bounds accesses by keeping "shadow memory" that records which bytes are valid and checking it on every access (Chapter 5).

Run all four in debug and CI builds; they cost too much speed and memory for production.

## Linux names in one place

A quick review sheet; every name here was explained in its section.

- Contexts: process context, softirq, hard IRQ, NMI; `ksoftirqd`; `might_sleep()` with `CONFIG_DEBUG_ATOMIC_SLEEP`; `GFP_KERNEL` vs. `GFP_ATOMIC`.
- Spinlocks: `spin_lock()`, `spin_lock_irqsave()`, `spin_lock_bh()`; `raw_spinlock_t` on PREEMPT_RT.
- Sleeping locks: `mutex`, `rw_semaphore` (e.g. `mmap_lock`), `rt_mutex` for priority inheritance; `guard()` for scope-based unlock.
- Cheap readers: `seqlock_t` with `read_seqbegin()` / `read_seqretry()`; per-CPU data with `this_cpu_inc()`.
- RCU: `rcu_read_lock()`, `rcu_dereference()`, `rcu_assign_pointer()`, `synchronize_rcu()`, `kfree_rcu()`; SRCU for sleeping readers.
- Lifetimes: `refcount_t`, `kref`, `kref_get_unless_zero()`; `timer_shutdown_sync()`, `cancel_work_sync()`, `free_irq()`.
- Ordering: `READ_ONCE()` / `WRITE_ONCE()`, `smp_store_release()` / `smp_load_acquire()`, `smp_mb()`; `set_current_state()` + `schedule()`, or `wait_event()`.
- Tools: lockdep, KCSAN, KASAN.

## Self-test

1. Why can two cores both running `count++` lose an update?
   <details><summary>Answer</summary><code>count++</code> is a load, an add and a store. If both cores load the same old value before either stores, both store the same new value, and one increment disappears.</details>
2. Name the four things that can run concurrently with a piece of kernel code.
   <details><summary>Answer</summary>Another core, a thread that preempts you on the same core, a hardware interrupt handler, and deferred interrupt work (softirqs in Linux, DPCs in Windows).</details>
3. Why can't interrupt-context code sleep?
   <details><summary>Answer</summary>It has no thread of its own; it runs on top of whatever thread it interrupted. Sleeping would put that unrelated thread to sleep, possibly while it holds a lock the handler needs, and nothing would wake it.</details>
4. Spinlock or mutex: how do you choose?
   <details><summary>Answer</summary>If the holder may sleep, or the section is long, use a mutex. If the lock is needed in atomic context (interrupt handlers), or the section is a few hundred instructions, use a spinlock. Never sleep while holding a spinlock.</details>
5. Why does taking a spinlock disable preemption?
   <details><summary>Answer</summary>If the holder were preempted, every other core wanting the lock would spin uselessly until the holder was scheduled again.</details>
6. A counter is incremented in a hard IRQ handler and cleared by a syscall. Which locking on each side?
   <details><summary>Answer</summary><code>spin_lock()</code> in the handler (IRQs are already off), <code>spin_lock_irqsave()</code> in the syscall. Otherwise the IRQ can interrupt the lock holder on the same core and spin forever.</details>
7. Explain priority inversion and its fix.
   <details><summary>Answer</summary>A low-priority thread holds a lock a high-priority thread needs, and a medium-priority thread keeps the low one from running. Priority inheritance temporarily raises the holder to the waiter's priority (<code>rt_mutex</code> in Linux).</details>
8. Why is a reader-writer lock often no faster than a plain lock for short reads?
   <details><summary>Answer</summary>Every reader still writes the lock's shared reader count, so its cache line bounces between cores just as with a plain lock.</details>
9. Why is a seqlock a bad fit for protecting a pointer to an object?
   <details><summary>Answer</summary>A reader may read the pointer mid-update and dereference it before it retries, and the writer may already have freed the target. Use RCU for pointers.</details>
10. What does an RCU grace period wait for, and how can the kernel detect its end cheaply?
    <details><summary>Answer</summary>Every reader that was in a read section when the update was published. Read sections can't contain a context switch, so once every core has passed a quiescent state (context switch, idle, user mode), all of them are finished.</details>
11. A reader wants to keep an object after `rcu_read_unlock()`. How?
    <details><summary>Answer</summary>Take a reference inside the read section with <code>kref_get_unless_zero()</code>, and treat failure as "not found".</details>
12. Why `kref_get_unless_zero()` rather than `kref_get()` in a lookup?
    <details><summary>Answer</summary>The count may already have hit zero and the release may be running. A plain get would revive a dying object and lead to a use-after-free once release frees it.</details>
13. Your driver frees its private struct in `remove()`, and a crash shows a timer callback touching freed memory. What's missing?
    <details><summary>Answer</summary>Stopping the async work first: <code>timer_shutdown_sync()</code> (and <code>cancel_work_sync()</code>, <code>free_irq()</code> for other callbacks) before the free.</details>
14. Name a bug that shows on arm64 and hides on x86.
    <details><summary>Answer</summary>Publishing a flag or index with a plain store after writing the data it guards. x86 keeps store order; arm64 doesn't. Fix with a release store and an acquire load (<code>smp_store_release()</code> / <code>smp_load_acquire()</code>).</details>
15. Why does a lost wakeup need a full barrier rather than acquire/release?
    <details><summary>Answer</summary>Each side stores one variable and then loads another. Acquire/release can't order a store before a later load; only a full barrier (<code>smp_mb()</code>, inside <code>set_current_state()</code>) can.</details>
16. `READ_ONCE()` vs. `smp_load_acquire()`?
    <details><summary>Answer</summary><code>READ_ONCE()</code> only stops the compiler from tearing, merging or repeating the load. <code>smp_load_acquire()</code> also stops the CPU from moving later accesses before it, pairing with a release store.</details>
17. Which atomics give you ordering for free in Linux?
    <details><summary>Answer</summary>Value-returning ones (<code>atomic_inc_return()</code>, a successful <code>cmpxchg</code>) are fully ordered. Void ones (<code>atomic_inc()</code>) and failed conditional ones give no ordering.</details>
18. What does `spinlock_t` become on PREEMPT_RT, and what do you use if you truly can't sleep?
    <details><summary>Answer</summary>A sleeping lock built on <code>rt_mutex</code>. Use <code>raw_spinlock_t</code>.</details>
19. How does lockdep find an ABBA deadlock that never actually happened?
    <details><summary>Answer</summary>It records, for each lock class, which classes were taken while it was held. When a new acquisition would close a cycle in that graph, it reports it, regardless of timing.</details>
