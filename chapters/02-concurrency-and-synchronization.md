# Chapter 2: Concurrency and synchronization

> **Why it matters:** The Linux Kernel posting lists "kernel concurrency, synchronization, memory ownership, and resource lifetimes" as a minimum qualification, and the OS Engineer role assumes it. Expect it in the kernel deep-dive and in code review rounds: "which lock, why, and what breaks if you pick wrong?"

## At a glance

**The concepts (any OS):**

- **Four things can overlap with kernel code:** other CPUs, a task that preempts you on the same CPU, a hardware interrupt, and deferred interrupt work. A lock is only correct if it excludes every one of them that touches the data.
- **"Can this code sleep?" decides almost every lock choice.** Code running for a thread may block. Interrupt handlers, and any code holding a spinning lock, run in **atomic context** and must finish without blocking.
- **Spinning locks** suit short sections and atomic context. **Sleeping locks** (mutexes) are the default everywhere else. Never block while holding a spinning lock.
- **If an interrupt handler shares data with thread code, the thread code must disable local interrupts while it holds the lock.** Otherwise the interrupt can arrive on the same CPU, spin on a lock its own CPU holds, and hang forever.
- **Read-mostly data can have free readers.** With **RCU** (read-copy-update, an epoch-based scheme), writers publish a new version with one pointer store and free the old one after a **grace period**, once every reader that could have seen it has finished.
- **Lifetimes:** for every pointer, say what keeps the object alive: a lock held for the whole use, or a reference count. A lookup must never revive an object whose count already hit zero. Stop timers and callbacks before you free what they point at.
- **Arm is weakly ordered.** The CPU can make independent stores visible in a different order. x86 hides most of this, so lock-free code that "works on x86" can break on an Arm phone SoC. **Publish with a release store, consume with an acquire load.**
- **Deadlock needs a cycle.** Prevent it with one global lock order. **Priority inversion** is fixed by priority inheritance.

**In Linux:**

- Interrupt-safe locking is `spin_lock_irqsave()`; softirq-safe is `spin_lock_bh()`. `mutex` is the sleeping default.
- RCU is `rcu_read_lock()`, `rcu_assign_pointer()`, `synchronize_rcu()` / `kfree_rcu()`. Lookups take references with `kref_get_unless_zero()`.
- Ordering is `smp_store_release()` / `smp_load_acquire()`. `READ_ONCE()` / `WRITE_ONCE()` only stop the compiler.
- On PREEMPT_RT, `spinlock_t` sleeps; code that truly can't sleep uses `raw_spinlock_t`.
- lockdep proves lock-order deadlocks before they happen. KCSAN finds data races.

## 2.1 What can run at the same time as your code

**The concept.** A **race** is a bug where the result depends on the timing of two pieces of code touching the same data. A **critical section** is code that must not overlap with another critical section on the same data. Any kernel faces four sources of overlap:

1. **Other CPUs.** A phone SoC has 6–8 cores, and any of them can run the same function on the same data at the same moment.
2. **Preemption.** If the kernel is preemptible, the scheduler can stop your thread mid-function and run another one on the same CPU.
3. **Hardware interrupts.** A device raises an interrupt; the CPU stops whatever it was doing and runs the handler.
4. **Deferred interrupt work.** Handlers do the minimum and defer the rest (processing received packets, timer callbacks) to run soon after, still outside any thread. Windows calls these DPCs (deferred procedure calls); Linux calls them softirqs.

Each tool covers some of these:

- A lock between CPUs handles (1).
- Disabling preemption handles (2).
- Disabling interrupts on the local CPU handles (3) and (4), but only on that CPU.

Real code usually needs a combination.

**From the VMM side:** your vCPU threads and I/O threads are cases (1) and (2): ordinary threads on several cores, preempted by the scheduler. Cases (3) and (4) have no everyday user-space equivalent except **signal handlers**, which interrupt a thread at an arbitrary instruction. Keep that analogy: "what's safe in an interrupt handler" is a stricter version of "what's async-signal-safe".

**In Linux.** The kernel can be built non-preemptible, voluntarily preemptible, or fully preemptible (`CONFIG_PREEMPT`). Write code that is correct under full preemption. Softirqs run when a hard interrupt returns, or in the per-CPU `ksoftirqd` thread when there's too much of them.

## 2.2 Execution contexts

**The concept.** At any moment, kernel code runs either on behalf of a thread or on behalf of an interrupt. That **context** decides what the code may do:

- **Thread context:** a system call, a kernel thread, a queued work item. There is a thread to put to sleep, so the code **may block**: wait for I/O, take a sleeping lock, take a page fault.
- **Interrupt context:** a hardware interrupt handler or deferred interrupt work. It borrowed whatever thread was running when the interrupt hit. Blocking would put that unrelated thread to sleep, maybe while it holds a lock the handler needs, so it **may not block**.

**Atomic context** is any code that must finish without sleeping. That covers interrupt context, and also thread code while it holds a spinning lock or has preemption disabled.

Other OSes encode the same rule differently. Windows has **IRQLs** (interrupt request levels): code at DISPATCH_LEVEL or above can't wait or touch pageable memory. An RTOS usually provides separate "from ISR" versions of its API that never block.

**In Linux.** There are four contexts:

- **Process context:** syscalls, kernel threads, workqueue items, threaded IRQ handlers. May sleep.
- **Softirq context:** the "bottom half" (deferred interrupt work). May not sleep.
- **Hard IRQ context:** the device's handler, with local interrupts off for its duration. Keep it short.
- **NMI context:** a non-maskable interrupt (perf sampling, the hard-lockup watchdog; pseudo-NMI on arm64). It can land while any lock is held, so it can't even take an ordinary spinlock.

```mermaid
flowchart TD
    NMI["Non-maskable interrupt (NMI)<br/>no sleep, no ordinary locks"] -->|can interrupt| HI["Hardware interrupt handler<br/>(hard IRQ)<br/>no sleep; local IRQs off"]
    HI -->|can interrupt| SI["Deferred interrupt work<br/>(Linux: softirq)<br/>no sleep"]
    SI -->|"can interrupt<br/>(runs on IRQ exit)"| PC["Thread context: syscall,<br/>kernel thread, work item<br/>may sleep"]
    OT["Another thread"] -->|can preempt| PC
```

**Figure 2.1: What can interrupt what on one CPU. Arrows point from the interrupter to the code it interrupts. Hard IRQs don't nest in Linux; an NMI can land anywhere.**

| Context | May sleep? | `mutex_lock()`? | Spinlock? | Typical code |
| --- | --- | --- | --- | --- |
| Process | Yes | Yes | Yes | Syscalls, kthreads, workqueues |
| Softirq | No | No | Yes | Net RX, timers, tasklets |
| Hard IRQ | No | No | Yes | Device interrupt handler |
| NMI | No | No | No | perf, watchdog |

`might_sleep()` (a debug check at the top of every function that can sleep) catches sleeping in atomic context. With `CONFIG_DEBUG_ATOMIC_SLEEP` on, it prints "BUG: sleeping function called from invalid context". Functions that may sleep include `mutex_lock()`, `kmalloc(GFP_KERNEL)`, `copy_from_user()` and anything that waits.

**Bridge:** when your VMM calls `KVM_RUN`, the vCPU thread enters the kernel in process context, so KVM may sleep there (it does, when the guest executes WFI). When your VMM writes an irqfd, KVM's injection callback runs from the eventfd's wakeup path, which can be atomic context. That's why that path takes spinlocks and defers anything that might sleep to a work item.

**Interview angle:** "Why can't a softirq call `mutex_lock()`?" Because it would sleep, and a softirq has no thread of its own. It would put to sleep whatever unrelated thread it interrupted, possibly one holding locks it needs.

## 2.3 Atomic operations

**The concept.** An **atomic operation** is a read-modify-write (increment, compare-and-swap) that no other CPU can split in half. It's the cheapest synchronization there is, and it's what every lock is built from. Use one when the shared state is a single integer or flag. As soon as two values must change together, you need a lock.

Hardware provides atomics two ways. Older Arm cores use a **load-exclusive / store-exclusive** pair that retries if another CPU touched the line in between. Newer Arm cores (LSE) and x86 have single instructions such as `LDADD` and `LOCK XADD`. In C11 and C++ these are `atomic_int` and `std::atomic<int>`.

**In Linux.** `atomic_t` (a 32-bit integer only touched through atomic helpers) and `atomic64_t` cover counters and flags. One ordering rule is worth knowing ([atomic_t.txt](https://docs.kernel.org/core-api/wrappers/atomic_t.html)):

- Atomics that **return a value** (`atomic_inc_return()`, `atomic_cmpxchg()`) are fully ordered, like a full barrier on each side.
- Atomics that **return nothing** (`atomic_inc()`) imply no ordering at all.

## 2.4 Spinlocks and interrupts

**The concept.** A **spinlock** is a lock where a waiter loops ("spins") until the holder releases it. It never sleeps, so it works in atomic context. It's cheap when sections are short (a few hundred instructions). A spinlock holder must not be preempted, or every other CPU would spin while it sits descheduled, so taking one also disables preemption.

The danger is an interrupt on the **same CPU**:

1. A syscall on CPU 0 takes the lock.
2. A device interrupts CPU 0, and its handler tries to take the same lock.
3. The handler spins, waiting for the holder. The holder can't run until the handler returns. CPU 0 is stuck forever.

```mermaid
sequenceDiagram
    participant T as Thread code on CPU 0
    participant L as Lock
    participant H as Interrupt handler on CPU 0
    T->>L: acquire (interrupts still enabled)
    Note over T,H: device interrupt arrives on CPU 0
    H->>L: acquire: held, so spin
    Note over H: spins forever: the holder can't run<br/>until this handler returns
    Note over T,H: Fix: thread code disables local<br/>interrupts while it holds the lock
```

**Figure 2.2: The same-CPU interrupt deadlock. Other CPUs are fine; the problem is that the interrupt runs on top of the lock holder.**

The fix: thread code disables interrupts **on its own CPU** while holding the lock. Other CPUs' interrupt handlers still run and simply spin until the lock is free. Every kernel with interrupt handlers has this rule; an RTOS often uses "disable interrupts" alone as its critical section on a single core.

**In Linux.** The lock variants package up the combinations:

| Data shared between | Process side | Other side |
| --- | --- | --- |
| Process and process | `spin_lock()` (or a mutex) | `spin_lock()` |
| Process and softirq | `spin_lock_bh()` | `spin_lock()` |
| Process and hard IRQ | `spin_lock_irqsave()` | `spin_lock()` in the handler |
| Softirq and hard IRQ | `spin_lock_irqsave()` in the softirq | `spin_lock()` in the handler |

- `spin_lock_irqsave(lock, flags)` (take the lock and disable local interrupts, saving their previous state in `flags`) is the safe default when you don't know whether IRQs are already off. `spin_lock_irq()` assumes they were on and unconditionally re-enables them on unlock.
- `spin_lock_bh()` (take the lock and disable softirqs on this CPU) is cheaper than disabling all interrupts.
- A hard IRQ handler can use plain `spin_lock()` because local IRQs are already off.

Compilable version: [`code/kernel/demo_sync.c`](../code/kernel/demo_sync.c)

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

**PREEMPT_RT.** The real-time patches have been in mainline since 6.12. Under `CONFIG_PREEMPT_RT`, `spinlock_t` becomes a sleeping lock (built on `rt_mutex`) so high-priority tasks are never stuck behind long non-preemptible sections, and most IRQ handlers run in threads. `raw_spinlock_t` (a spinlock that spins even on RT) is kept for the scheduler, interrupt controllers and other code that truly can't sleep ([lock types](https://docs.kernel.org/locking/locktypes.html)). A device team cares because RT is how you bound audio and input latency.

## 2.5 Mutexes, reader-writer locks and priority inversion

**The concept.** A **mutex** is a sleeping lock: a waiter is put to sleep and woken when the lock is released. It costs a context switch when contended, but waiters burn no CPU, and the holder may itself sleep (allocate memory, wait for hardware). It's the default lock in thread context. A mutex has an **owner**: only the thread that locked it may unlock it.

A **reader-writer lock** lets many readers in at once but a writer alone. It helps when read sections are long. For short read sections it often loses, because every reader still writes the lock's shared counter, and that cache line bounces between CPUs. A **semaphore** is a counter with no owner, used to limit how many threads may proceed at once.

**Priority inversion** is the classic scheduling hazard with sleeping locks:

1. A low-priority thread holds a lock.
2. A high-priority thread blocks on it.
3. A medium-priority thread, which needs no lock, keeps the low one off the CPU. The high-priority thread now waits on the medium one.

The fix is **priority inheritance**: while a thread holds a lock that a higher-priority thread waits for, it runs at the waiter's priority. The Mars Pathfinder resets in 1997 were this bug, and RTOS mutexes (VxWorks, FreeRTOS) offer priority inheritance for that reason.

**In Linux.**

- `struct mutex` is the sleeping lock. It behaves like the `pthread_mutex_t` you use in the VMM, which sleeps in the kernel via a futex when contended. It can't be taken recursively, in atomic context, or while holding a spinlock. Nice to know: it spins briefly before sleeping if the owner is running on another CPU ("optimistic spinning"), so short sections stay fast.
- `rw_semaphore` (the sleeping reader-writer lock) is the one to know: `mmap_lock` (the lock on a process's address space, Chapter 1) is one.
- `rwlock_t` is the spinning version. Readers can starve writers, so new code usually prefers RCU.
- `rt_mutex` implements priority inheritance; a plain mutex doesn't. PREEMPT_RT builds its sleeping spinlocks on it.

## 2.6 Seqlocks and per-CPU data

**The concept.** Two more ways to avoid making readers pay:

- **Sequence lock (seqlock).** Writers take an ordinary lock and bump a sequence counter before and after writing, so the counter is odd during a write. A reader records the counter, copies the data, and retries if the counter was odd or has changed. Readers never block writers and never write shared memory. It suits small data read constantly and written rarely, like the current time.
- **Per-CPU data.** Give each CPU its own copy of a variable, so nothing is shared and nothing needs a lock. A reader that wants the total sums all the copies; the sum is approximate while updates continue, which is fine for statistics.

The seqlock's catch: a reader may see half-written data before it retries. So never follow a pointer read under a seqlock, because the writer may already have freed its target.

**False sharing:** two hot variables that happen to sit in the same 64-byte cache line force that line to bounce between CPUs even though nothing is logically shared. Per-CPU data and careful struct layout avoid it.

**In Linux.** The timekeeping state behind `clock_gettime()` is protected by a seqlock, which is how the vDSO reads the time without a syscall (Chapter 3). Compilable version: [`code/kernel/demo_wait.c`](../code/kernel/demo_wait.c)

```c
do {
	seq = read_seqbegin(&lock);
	snapshot = shared;              /* may be torn; the retry catches it */
} while (read_seqretry(&lock, seq));
```

`this_cpu_inc(counter)` (increment this CPU's copy, safe against preemption and local interrupts) is how the kernel keeps hot statistics. `____cacheline_aligned_in_smp` puts a field on its own cache line.

## 2.7 Which lock do I use?

**The concept.** Walk from the cheapest option to the most expensive, and stop at the first that fits. Each step down accepts more cost: sharing, then blocking readers, then spinning.

```mermaid
flowchart TD
    A["Shared, mutable data"] --> B["Can each CPU keep its own copy?"]
    B -->|yes| PCPU(["Per-CPU data"])
    B -->|no| C["Just one integer or flag?"]
    C -->|yes| AT(["Atomic integer<br/>(atomic_t, refcount_t)"])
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

**Figure 2.3: Yellow boxes are questions, rounded boxes are answers, with the Linux name in brackets where it differs from the concept.**

**Interview angle:** say the context first ("this runs in the IRQ handler and in a syscall"), then the lock. That shows you know why, not just what.

## 2.8 RCU from zero

**The concept.**

*The problem.* A routing table, a config struct or a list of devices is read millions of times a second and changed rarely. Even a reader-writer lock makes every reader write a shared counter. We want readers that write nothing shared.

*The idea.* **RCU** (read-copy-update) splits an update into two halves:

1. **Publish.** The writer builds a new version of the object, fills it in completely, then swaps a single pointer to it. A pointer store is atomic, so every reader sees either the whole old version or the whole new one.
2. **Reclaim.** The old version can't be freed yet, because a reader that loaded the old pointer may still be using it. The writer waits for a **grace period** and only then frees it.

*What a grace period is.* Readers mark their read sections and promise not to block inside one. A grace period is any interval long enough that **every reader that was running when it started has finished**. Readers that start later don't matter: they can only see the new pointer.

*Detecting it cheaply.* If a read section can't contain a context switch, then a CPU that context-switches, goes idle or returns to user mode can't still be inside an old read section. That moment is a **quiescent state**. Once every CPU has passed through one since the publish, the grace period is over, and readers paid nothing to make that true.

![Figure 2.4: RCU timeline with one writer and two reader CPUs](../figures/fig-2-4-rcu-grace-period.svg)

**Figure 2.4: The grace period starts at the publish and ends when every CPU has passed a quiescent state. Reader 1 started before the publish, so the free waits for it. Reader 2 started after and never delays the free.**

This family of techniques is called **safe memory reclamation**. FreeBSD's kernel has `epoch(9)` for the same job, and **hazard pointers** solve it by having each reader announce the pointer it's using. **User-space analogy:** RCU is the "swap a `std::shared_ptr` to an immutable config" pattern, except readers don't touch a refcount; instead the writer waits until every thread has provably stopped looking.

**In Linux.** In the classic implementation, `rcu_read_lock()` just disables preemption, so the read side costs nothing. (Nice to know: with `CONFIG_PREEMPT_RCU` readers can be preempted, and the kernel tracks preempted readers explicitly. The rules for you are the same.) The names interviewers use:

- `rcu_read_lock()` / `rcu_read_unlock()` (mark a read section; no sleeping inside).
- `rcu_dereference(p)` (load an RCU-protected pointer inside a read section; free on arm64, but it documents the access for tools).
- `rcu_assign_pointer(p, v)` (publish: a release store, so the object's initialization is visible before the pointer).
- `synchronize_rcu()` (block until a grace period has passed; milliseconds) and `call_rcu()` / `kfree_rcu()` (queue a callback or a free to run after one, without blocking).

Compilable version: [`code/kernel/demo_sync.c`](../code/kernel/demo_sync.c)

```c
struct cfg {
	int threshold;
	struct rcu_head rcu;
};

static struct cfg __rcu *cur_cfg;
static DEFINE_SPINLOCK(cfg_lock);              /* serializes updaters only */

int cfg_threshold(void)
{
	struct cfg *c;
	int v;

	rcu_read_lock();                        /* no sleeping until unlock */
	c = rcu_dereference(cur_cfg);
	v = c ? c->threshold : 0;
	rcu_read_unlock();                      /* c must not be used after this */
	return v;
}

int cfg_update(int threshold)
{
	struct cfg *new, *old;

	new = kmalloc(sizeof(*new), GFP_KERNEL);
	if (!new)
		return -ENOMEM;
	new->threshold = threshold;             /* initialize fully, then publish */

	spin_lock(&cfg_lock);
	old = rcu_dereference_protected(cur_cfg, lockdep_is_held(&cfg_lock));
	rcu_assign_pointer(cur_cfg, new);       /* readers now see old or new */
	spin_unlock(&cfg_lock);

	if (old)
		kfree_rcu(old, rcu);            /* free after a grace period */
	return 0;
}
```

Rules to state without hesitation ([What is RCU?](https://docs.kernel.org/RCU/whatisRCU.html)):

- **RCU doesn't serialize writers.** Two writers still need a lock between them.
- **Readers can't sleep.** If they must, use **SRCU** (sleepable RCU, with a separate domain per user). KVM reads its memslots under `kvm->srcu`: a vCPU can take a page fault and sleep mid-lookup, while your VMM's `KVM_SET_USER_MEMORY_REGION` swaps in a new memslot array and waits out an SRCU grace period before freeing the old one. That's RCU you've already relied on.
- **`synchronize_rcu()` sleeps for a grace period.** In atomic context, or in a hot path, use `call_rcu()` or `kfree_rcu()`.
- **A pointer from `rcu_dereference()` is dead after `rcu_read_unlock()`** unless you took a reference first (section 2.9).
- **Readers may see stale data** for a short while after an update. RCU fits data where that's fine (routing, config, lists of objects), not a bank balance.
- **An "RCU stall" warning** means a CPU didn't pass a quiescent state for 21 seconds (the default). It's almost always a loop with preemption or interrupts off, not an RCU bug.

## 2.9 Object lifetimes and the lookup-vs-free race

**The concept.** Every pointer you use needs an answer to "what keeps this object alive right now?" There are three good answers:

1. **A lock held for the whole use.** The object can't be removed while you hold the lock that guards its container.
2. **A reference count.** Each user holds a reference; whoever drops the last one frees the object.
3. **A read section** under RCU or another reclamation scheme, for the short time you're inside it.

Asynchronous callbacks are users too. A timer, a queued work item or an interrupt handler that holds a pointer to an object must be **cancelled and waited for before the object is freed**. Forgetting this is the most common driver use-after-free, in any OS.

**The race to know by heart.** A table holds objects. Thread A looks one up; thread B drops the last reference and frees it. If A just copies the pointer out of the table, nothing stops B from freeing it in between.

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

**Figure 2.5a: Without a reference, the lookup returns a pointer nobody is keeping alive.**

The fix has two parts:

1. Take a reference **while the object is still guaranteed alive**: under the table's lock, or inside a read section whose free is deferred.
2. **Refuse an object whose count has already reached zero.** Its release is already running; incrementing from zero would revive a dying object.

**In Linux.**

- `refcount_t` (an atomic counter that saturates and warns instead of wrapping to zero, defeating overflow exploits) and `kref` (a `refcount_t` plus a release callback run when it hits zero).
- `kref_get_unless_zero()` (increment only if the count isn't already zero) is part 2 of the fix.
- `timer_shutdown_sync()`, `cancel_work_sync()` and `free_irq()` stop async users before a free.
- `devm_*` resources (device-managed allocations) are freed automatically when the driver unbinds, which removes whole error-path ladders (Chapter 9).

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

**Figure 2.5b: With a reference taken inside the read section, the last `put` happens after A is done. If B had won and hit zero first, `kref_get_unless_zero()` would fail and A would treat the object as gone.**

Compilable version: [`code/kernel/demo_sync.c`](../code/kernel/demo_sync.c)

```c
struct session {
	u32 id;
	struct kref ref;
	struct hlist_node node;
	struct rcu_head rcu;
};

static DEFINE_HASHTABLE(sessions, 6);
static DEFINE_SPINLOCK(sessions_lock);

static void session_release(struct kref *ref)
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
	hash_for_each_possible_rcu(sessions, s, node, id) {
		/* The object may be on its way out: only take a live reference. */
		if (s->id == id && kref_get_unless_zero(&s->ref)) {
			rcu_read_unlock();
			return s;
		}
	}
	rcu_read_unlock();
	return NULL;
}

void session_put(struct session *s)
{
	kref_put(&s->ref, session_release);
}
```

RCU keeps the memory valid during the walk; `kref_get_unless_zero()` refuses an object that is dying. Neither is enough alone: without RCU the memory could be freed under the walk, and without the "unless zero" check A could revive an object whose release is already running.

## 2.10 Memory ordering on arm64

**The concept.**

*Why order isn't guaranteed.* Two layers reorder memory accesses that look sequential in your C code:

- **The compiler** may reorder plain accesses, merge two loads into one, re-read a variable instead of keeping it in a register, or split ("tear") a store into pieces.
- **The CPU** may make its stores visible to other CPUs in a different order than it issued them (store buffers), and execute loads early.

x86 is **strongly ordered** (TSO, total store order): the only reordering other CPUs can see is a store followed by a later load to a different address. Arm is **weakly ordered**: any two independent accesses to different addresses can be observed in either order. Locks hide all of this, because lock and unlock include the right barriers. It matters the moment you write lock-free code.

*The message-passing bug.* CPU 0 fills in data and sets a flag. CPU 1 waits for the flag and reads the data.

```c
/* CPU 0 */                      /* CPU 1 */
data = 42;                       while (!flag)
flag = 1;                                ;
                                 r = data;     /* can read 0 on arm64 */
```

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

**Figure 2.6: On arm64 the two stores (and the two loads) can be reordered, so CPU 1 sees the flag before the data. x86 would never show this outcome.**

*The fix: release and acquire.* These are the C11 / C++ memory-model terms, and every OS uses them:

- A **release store** can't be reordered with any earlier access. Everything written before it is visible to whoever sees the stored value.
- An **acquire load** can't be reordered with any later access.
- They work only **in pairs**: a release on the publishing side, an acquire on the consuming side, on the same variable. Together they give "if you see my flag, you see my data".

*The store-then-load case needs a full barrier.* Acquire/release can't order a store followed by a load. The **lost-wakeup** problem is exactly that: the sleeper writes "I'm going to sleep" then reads the condition, while the waker writes the condition then reads "is anyone asleep?". Without a full barrier on both sides, each can miss the other's write, and the sleeper sleeps forever.

**How to talk about this as a VMM engineer:** you've already handled this exact problem in virtio queues, where the guest and the VMM are two CPUs sharing memory. Say "the producer writes the descriptor, then release-stores the index; the consumer acquire-loads the index, then reads the descriptor", and that virtio's `virtio_wmb()` / `virtio_rmb()` exist for the same reason.

**In Linux.**

```c
/* CPU 0 */                                /* CPU 1 */
data = 42;                                 while (!smp_load_acquire(&flag))
smp_store_release(&flag, 1);                       cpu_relax();
                                           r = data;     /* always 42 */
```

- `smp_store_release(p, v)` is a release store; on arm64 it's one `STLR` instruction.
- `smp_load_acquire(p)` is the matching acquire load; on arm64 it's `LDAR`.

| Primitive | Stops compiler reordering | Stops CPU reordering | Use for |
| --- | --- | --- | --- |
| `READ_ONCE()` / `WRITE_ONCE()` | Yes, for that one access (no tearing, merging, re-reading) | No | Marking a deliberate lockless access to a shared variable |
| `smp_load_acquire()` / `smp_store_release()` | Yes | One direction each | Message passing, ring indices, publication |
| `smp_wmb()` / `smp_rmb()` | Yes | Stores only / loads only | Older code; `DMB ISHST` / `DMB ISHLD` on arm64 |
| `smp_mb()` | Yes | All accesses, both directions | Store-then-load patterns; `DMB ISH` on arm64 |

Where you meet these: ring buffers between producer and consumer (Chapters 3 and 11), `rcu_assign_pointer()` (a release store), and the virtio rings in `drivers/virtio/`.

The lost-wakeup fix in kernel code. Compilable version: [`code/kernel/demo_wait.c`](../code/kernel/demo_wait.c)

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

`set_current_state()` (mark this task as about to sleep, followed by a full barrier) makes the state change visible before `condition` is read. If the sleeper tested `condition` first, a wakeup landing in between would see the task still running, skip the wakeup, and the sleeper would sleep forever. In real code use `wait_event()` (sleep until a condition is true), which encodes this loop.

## 2.11 Deadlocks and the tools that find them

**The concept.** A **deadlock** needs a cycle of waiting. The two classics:

- **ABBA:** path 1 takes lock A then B; path 2 takes B then A. Each holds one and waits for the other. Fix: one global lock order, documented next to the locks.
- **Self-deadlock:** taking a lock you already hold, including the interrupt case in section 2.4.

Deadlocks are rare in testing and common in the field, so the useful tools find a cycle that *could* happen rather than waiting for one that does. Windows' Driver Verifier has a deadlock-detection mode on the same principle.

**In Linux.**

| Tool | Finds | How |
| --- | --- | --- |
| lockdep (`CONFIG_PROVE_LOCKING`) | Lock-order cycles, IRQ-unsafe lock use | Records the order in which lock *classes* are taken on every path; reports a cycle the first time it becomes possible |
| KCSAN | Data races | Compiler instrumentation plus sampled watchpoints on plain accesses ([docs](https://docs.kernel.org/dev-tools/kcsan.html)) |
| `CONFIG_DEBUG_ATOMIC_SLEEP` | Sleeping in atomic context | Checks in `might_sleep()` |
| KASAN | Use-after-free, out-of-bounds | Shadow memory checks on every access (Chapter 5) |
| `lock_stat` (nice to know) | Contention | Wait and hold times per lock class |

lockdep's power is that the deadlock never has to happen. If one test takes A then B and another takes B then A, it reports on the second, even on a single-threaded run. It also flags a lock taken in a hard IRQ handler and elsewhere with IRQs enabled: the exact bug from section 2.4. KCSAN is why lockless accesses should use `READ_ONCE()` / `WRITE_ONCE()`: marked accesses tell it the race is intentional.

## Self-test

1. Name the four things that can run concurrently with a piece of kernel code.
   <details><summary>Answer</summary>Another CPU, a thread that preempts you on the same CPU, a hardware interrupt handler, and deferred interrupt work (softirqs in Linux, DPCs in Windows).</details>
2. Why can't interrupt-context code block?
   <details><summary>Answer</summary>It has no thread of its own; it runs on top of whatever thread it interrupted. Blocking would put that unrelated thread to sleep, possibly while it holds a lock the handler needs.</details>
3. Spinlock or mutex: how do you choose?
   <details><summary>Answer</summary>If the holder may sleep, or the section is long, use a mutex. If the lock is needed in atomic context (interrupt handlers), or the section is a few hundred instructions, use a spinlock. Never sleep while holding a spinlock.</details>
4. Explain priority inversion and its fix.
   <details><summary>Answer</summary>A low-priority thread holds a lock a high-priority thread needs, and a medium-priority thread keeps the low one from running. Priority inheritance temporarily raises the holder to the waiter's priority (<code>rt_mutex</code> in Linux).</details>
5. A counter is incremented in a hard IRQ handler and cleared by a syscall. Which locking on each side?
   <details><summary>Answer</summary><code>spin_lock()</code> in the handler (IRQs are already off), <code>spin_lock_irqsave()</code> in the syscall. Otherwise the IRQ can interrupt the lock holder on the same CPU and spin forever.</details>
6. What does an RCU grace period wait for, and how can the kernel detect its end cheaply?
   <details><summary>Answer</summary>Every reader that started before the update. Read sections can't span a context switch, so once every CPU has passed a quiescent state (context switch, idle, user mode), all of them are finished.</details>
7. A reader wants to keep an object after `rcu_read_unlock()`. How?
   <details><summary>Answer</summary>Take a reference inside the read section with <code>kref_get_unless_zero()</code>, and treat failure as "not found".</details>
8. Why `kref_get_unless_zero()` rather than `kref_get()` in a lookup?
   <details><summary>Answer</summary>The count may already have hit zero and the release may be running. A plain get would revive a dying object and lead to a use-after-free once release frees it.</details>
9. Name a bug that shows on arm64 and hides on x86.
   <details><summary>Answer</summary>Publishing a flag or index with a plain store after writing the data it guards. x86 keeps store order; arm64 doesn't. Fix with a release store and an acquire load (<code>smp_store_release()</code> / <code>smp_load_acquire()</code>).</details>
10. Why does a lost wakeup need a full barrier rather than acquire/release?
    <details><summary>Answer</summary>Each side stores one variable and then loads another. Acquire/release can't order a store before a later load; only a full barrier (<code>smp_mb()</code>, inside <code>set_current_state()</code>) can.</details>
11. `READ_ONCE()` vs. `smp_load_acquire()`?
    <details><summary>Answer</summary><code>READ_ONCE()</code> only stops the compiler from tearing, merging or repeating the load. <code>smp_load_acquire()</code> also stops the CPU from moving later accesses before it, pairing with a release store.</details>
12. What does `spinlock_t` become on PREEMPT_RT, and what do you use if you truly can't sleep?
    <details><summary>Answer</summary>A sleeping lock built on <code>rt_mutex</code>. Use <code>raw_spinlock_t</code>.</details>
13. Why is a seqlock a bad fit for protecting a pointer to an object?
    <details><summary>Answer</summary>A reader may read the pointer mid-update and dereference it before it retries, and the writer may already have freed the target. Use RCU for pointers.</details>
14. Your driver frees its private struct in `remove()`, and a crash shows a timer callback touching freed memory. What's missing?
    <details><summary>Answer</summary>Stopping the async work first: <code>timer_shutdown_sync()</code> (and <code>cancel_work_sync()</code>, <code>free_irq()</code> for other callbacks) before the free.</details>
15. Which atomics give you ordering for free in Linux?
    <details><summary>Answer</summary>Value-returning ones (<code>atomic_inc_return()</code>, <code>cmpxchg</code>) are fully ordered. Void ones (<code>atomic_inc()</code>) give no ordering.</details>
