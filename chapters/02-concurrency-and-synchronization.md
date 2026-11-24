# Chapter 2: Concurrency and synchronization

> **Why it matters:** The Linux Kernel posting lists "kernel concurrency, synchronization, memory ownership, and resource lifetimes" as a minimum qualification, and the OS Engineer role assumes it. Expect it in the kernel deep-dive and in code review rounds: "which lock, why, and what breaks if you pick wrong?"

## At a glance

- **Four things run concurrently with your kernel code:** other CPUs, a preempting task on the same CPU, a hard interrupt, and a softirq. A lock is only correct if it handles every one that can touch the data.
- **The question that decides almost every lock choice is "can this code sleep?"** Process context can; softirq, hard IRQ and NMI context (together, **atomic context**) can't.
- **Spinlocks are for short sections and atomic context.** If the data is also touched by an interrupt handler, take the lock with `spin_lock_irqsave()` in process context, or the IRQ can interrupt the lock holder on the same CPU and spin forever. Use `_bh` for softirqs.
- **Mutexes are the default in process context.** They sleep instead of spinning, so they can't be taken in atomic context, and you can't sleep while holding a spinlock.
- **RCU makes readers free:** no lock, no shared writes. Writers publish a new version with one pointer store and free the old one after a **grace period**, when every pre-existing reader has finished.
- **Seqlocks** suit small data that's read constantly and written rarely (the clock): readers retry if a write raced with them. **Per-CPU data** avoids sharing altogether.
- **Lifetimes:** "who keeps this object alive while I use it?" The answer is a lock held for the whole use, or a reference count. A lookup must take its reference with `kref_get_unless_zero()` so it never resurrects an object that is being freed.
- **Cancel async work before freeing.** Timers, work items and IRQ handlers that point at an object are the classic use-after-free.
- **arm64 is weakly ordered.** Independent loads and stores can become visible in any order. x86 only reorders a store with a later load, so lock-free code that "works on x86" can break on the Arm SoC.
- **Publish with release, consume with acquire.** `smp_store_release()` / `smp_load_acquire()` is the message-passing pair; `READ_ONCE()` / `WRITE_ONCE()` only stop the compiler from mangling an access.
- **On PREEMPT_RT, `spinlock_t` sleeps.** Code that truly can't sleep uses `raw_spinlock_t`.
- **Tools:** lockdep proves lock-order deadlocks without them happening, KCSAN finds data races, `CONFIG_DEBUG_ATOMIC_SLEEP` catches sleeping in atomic context.

## 2.1 What can run at the same time as your code

A **race** is a bug where the result depends on the timing of two pieces of code touching the same data. A **critical section** is the code that must not overlap with another critical section on the same data. Kernel code faces four sources of overlap:

1. **Other CPUs.** A phone SoC has 6–8 cores; any of them can run the same function on the same data at the same moment.
2. **Preemption.** On a preemptible kernel the scheduler can stop your task mid-function and run another task on the same CPU.
3. **Hard interrupts.** A device raises an interrupt; the CPU stops whatever it was doing and runs the handler.
4. **Softirqs.** Deferred interrupt work (network receive, timers, block completion) that runs when a hard IRQ returns, or in the `ksoftirqd` thread.

**From the VMM side:** your vCPU threads and I/O threads are case (1) and (2): ordinary threads on several cores, preempted by the scheduler. Cases (3) and (4) have no everyday userspace equivalent except **signal handlers**, which interrupt a thread at an arbitrary instruction. Hold on to that analogy: "what's safe in a hard IRQ handler" is a stricter version of "what's async-signal-safe".

A spinlock alone handles (1). Disabling preemption handles (2). Disabling interrupts handles (3) and (4), but only on the local CPU. Real code usually needs a combination, which is what the lock variants in 2.4 package up.

## 2.2 Execution contexts

The kernel is always running in one of four **contexts**, and the context decides what the code may do.

- **Process context:** code running on behalf of a task: system calls, kernel threads, workqueue items, threaded IRQ handlers. There is a task to put to sleep, so it **may sleep**.
- **Softirq context** (a "bottom half"): deferred interrupt work. It borrows whatever task it interrupted, so there's nothing it may put to sleep.
- **Hard IRQ context:** the device's interrupt handler. Local interrupts are off for its duration, so it must be short.
- **NMI context:** a non-maskable interrupt (perf sampling, hard-lockup watchdog; pseudo-NMI on arm64). It can interrupt code that holds any lock, so it can't even take an ordinary spinlock.

The last three are **atomic context**: code that must finish without sleeping. Holding a spinlock or running with preemption disabled also puts process-context code into atomic context.

```mermaid
flowchart TD
    NMI["NMI<br/>no sleep, no ordinary locks"] -->|can interrupt| HI["Hard IRQ handler<br/>no sleep; local IRQs off"]
    HI -->|can interrupt| SI["Softirq<br/>no sleep"]
    SI -->|"can interrupt<br/>(runs on IRQ exit)"| PC["Process context: syscall, kthread, workqueue<br/>may sleep"]
    OT["Another task"] -->|can preempt| PC
```

**Figure 2.1: What can interrupt what on one CPU. Arrows point from the interrupter to the code it interrupts. Hard IRQs don't nest in Linux; an NMI can land anywhere.**

| Context | May sleep? | `mutex_lock()`? | Spinlock? | Typical code |
| --- | --- | --- | --- | --- |
| Process | Yes | Yes | Yes | Syscalls, kthreads, workqueues |
| Softirq | No | No | Yes | Net RX, timers, tasklets |
| Hard IRQ | No | No | Yes | Device interrupt handler |
| NMI | No | No | No | perf, watchdog |

Sleeping in atomic context is caught at runtime by `might_sleep()` (a debug check at the top of every function that can sleep), which prints "BUG: sleeping function called from invalid context" when `CONFIG_DEBUG_ATOMIC_SLEEP` is on. Functions that may sleep include `mutex_lock()`, `kmalloc(GFP_KERNEL)`, `copy_from_user()` and anything that waits.

**Bridge:** when your VMM calls `KVM_RUN`, the vCPU thread enters the kernel in process context, so KVM may sleep there (it does, when the guest executes WFI). When your VMM writes an irqfd, KVM's injection callback runs from the eventfd's wakeup path, which can be atomic context; that's why that path takes spinlocks and defers anything that might sleep to a work item.

**Interview angle:** "Why can't a softirq call `mutex_lock()`?" Because it would sleep, and a softirq has no task of its own; it would put to sleep whatever unrelated task it interrupted, possibly one holding locks it needs.

## 2.3 Atomic operations

An **atomic operation** is a read-modify-write (increment, compare-and-swap) that no other CPU can split in half. `atomic_t` (a 32-bit integer that is only touched through atomic helpers) and `atomic64_t` cover counters and flags. It's the kernel's version of C11 `atomic_int`. (Nice to know: on arm64 these compile to single LSE instructions such as `LDADD`, or to load-exclusive/store-exclusive retry loops on older cores.)

Use an atomic when the shared state is one integer. As soon as two values must change together, you need a lock.

Ordering rule worth knowing ([atomic_t.txt](https://docs.kernel.org/core-api/wrappers/atomic_t.html)): atomics that **return a value** (`atomic_inc_return()`, `atomic_cmpxchg()`) are fully ordered, like a full barrier on each side. Atomics that **return nothing** (`atomic_inc()`) imply no ordering at all.

## 2.4 Spinlocks and their variants

A **spinlock** is a lock where a waiter loops ("spins") until the holder releases it. It never sleeps, so it works in atomic context, and it's cheap when sections are short (a few hundred instructions). `spin_lock()` also disables preemption, so the holder is never switched out while other CPUs spin on it.

The danger is an interrupt on the **same CPU**:

1. A syscall on CPU 0 takes `st.lock` with plain `spin_lock()`.
2. The device interrupts CPU 0. Its handler calls `spin_lock(&st.lock)`.
3. The handler spins, waiting for the holder. The holder can't run until the handler returns. CPU 0 is stuck forever.

The fix is to disable local interrupts while holding the lock in process context. That is what the variants do:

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

**PREEMPT_RT.** The real-time patches have been in mainline since 6.12. Under `CONFIG_PREEMPT_RT`, `spinlock_t` becomes a sleeping lock (built on `rt_mutex`) so that high-priority tasks are never blocked behind long non-preemptible sections, and most IRQ handlers run in threads. `raw_spinlock_t` (a spinlock that spins even on RT) is reserved for the scheduler, interrupt controllers and other code that truly can't sleep ([lock types](https://docs.kernel.org/locking/locktypes.html)). A device team cares because RT is how you bound audio and input latency.

## 2.5 Mutexes and reader-writer locks

A **mutex** is a sleeping lock: a waiter is put to sleep and woken when the lock is released. It behaves like the `pthread_mutex_t` you use in the VMM (which sleeps in the kernel via futex when contended). Use it by default in process context, and whenever the critical section might sleep (allocate with `GFP_KERNEL`, copy from user space, wait for hardware).

- It has an **owner**: only the task that locked it may unlock it, and it can't be taken recursively.
- Nice to know: it spins briefly before sleeping if the owner is running on another CPU ("optimistic spinning"), so short sections are still fast.
- It can't be used in atomic context, and you can't take one while holding a spinlock.

A **reader-writer lock** lets many readers in at once but a writer alone.

- `rw_semaphore` (sleeping reader-writer lock) is the one to know: `mmap_lock` (the lock on a process's address space, Chapter 1) is one. Good for long, read-mostly sections.
- `rwlock_t` is the spinning version. Readers can starve writers and the shared counter bounces between CPUs, so new code usually prefers RCU.
- A **semaphore** is a counting lock with no owner. It's rare in new code.

**Priority inversion:** a low-priority task holds a lock a high-priority task needs, and a medium-priority task keeps the low one from running. `rt_mutex` fixes this with **priority inheritance** (the holder temporarily runs at the waiter's priority). An ordinary mutex doesn't.

## 2.6 Seqlocks and per-CPU data

A **seqlock** pairs a spinlock for writers with a sequence counter that readers check. The writer increments the counter before and after writing, so it's odd during a write. A reader records the counter, copies the data, and retries if the counter was odd or has changed. Readers never block the writer, which suits small data read constantly, like the timekeeping state behind `clock_gettime()`.

Compilable version: [`code/kernel/demo_wait.c`](../code/kernel/demo_wait.c)

```c
do {
	seq = read_seqbegin(&lock);
	snapshot = shared;              /* may be torn; the retry catches it */
} while (read_seqretry(&lock, seq));
```

The catch: a reader may see half-written data before retrying. Never follow a pointer read under a seqlock, because the writer may have freed its target.

**Per-CPU data** gives each CPU its own copy of a variable, so there's no sharing and no lock. `this_cpu_inc(counter)` (increment this CPU's copy, safe against preemption and local interrupts) is how the kernel keeps hot statistics; a reader sums all CPUs' copies. The read is approximate while updates continue, which is fine for counters.

**False sharing:** two hot variables that happen to sit in the same 64-byte cache line force that line to bounce between CPUs even though nothing is logically shared. Separate them with `____cacheline_aligned_in_smp`.

## 2.7 Which lock do I use?

```mermaid
flowchart TD
    A["Shared, mutable data"] --> B["Can each CPU keep its own copy?"]
    B -->|yes| PCPU(["Per-CPU data"])
    B -->|no| C["Just one integer or flag?"]
    C -->|yes| AT(["atomic_t / refcount_t"])
    C -->|no| D["Read-mostly, and readers must never block?"]
    D -->|"yes: pointer to an object"| RCU(["RCU readers + a lock for updaters"])
    D -->|"yes: small plain values"| SEQ(["seqlock"])
    D -->|no| E["May the holder sleep?"]
    E -->|yes| MUT(["mutex, or rw_semaphore for many long readers"])
    E -->|no| F["Also touched in interrupt context?"]
    F -->|"hard IRQ"| IRQ(["spin_lock_irqsave()"])
    F -->|softirq| BH(["spin_lock_bh()"])
    F -->|no| SP(["spin_lock()"])
    classDef q fill:#fff4d6,stroke:#b08900
    class B,C,D,E,F q
```

**Figure 2.2: Yellow boxes are questions, rounded boxes are answers. Walk down from the cheapest option. Each "no" accepts more cost: sharing, then blocking readers, then spinning.**

When you answer this in an interview, say the context first ("this runs in the IRQ handler and in a syscall"), then the lock. That shows you know why, not just what.

## 2.8 RCU from zero

**The problem.** A routing table, a config struct or a list of devices is read millions of times a second and changed rarely. Even a reader-writer lock makes every reader write to a shared counter, and that cache line bounces between all CPUs. We want readers that write nothing shared.

**The idea.** **RCU** (read-copy-update) splits an update into two halves:

1. **Publish.** The updater builds a new version of the object, fills it in completely, then swaps a single pointer to it. A pointer store is atomic, so every reader sees either the whole old version or the whole new one.
2. **Reclaim.** The old version can't be freed yet: a reader that loaded the old pointer may still be using it. The updater waits for a **grace period** and only then frees it.

**What a grace period is.** Readers mark their critical sections with `rcu_read_lock()` / `rcu_read_unlock()`, and they promise not to sleep inside one. A grace period is any interval long enough that **every reader that was running when it started has finished**. Readers that start later don't matter: they can only see the new pointer.

**How the kernel detects it cheaply.** In classic RCU, `rcu_read_lock()` just disables preemption, so it costs nothing. A reader therefore can't be running across a context switch. A CPU that context-switches, goes idle or returns to user space is in a **quiescent state**: it can't still be inside an old reader. Once every CPU has passed through a quiescent state since the publish, the grace period is over. (Nice to know: with `CONFIG_PREEMPT_RCU` readers can be preempted, and the kernel also tracks preempted readers explicitly. The rule for you is the same.)

**Userspace analogy:** RCU is the "swap a `std::shared_ptr` to an immutable config" pattern, except readers don't touch a refcount; instead the writer waits until every thread has provably stopped looking.

![Figure 2.3: RCU timeline with one updater and two reader CPUs](../figures/fig-2-3-rcu-grace-period.svg)

**Figure 2.3: The grace period starts at the publish and ends when every CPU has passed a quiescent state. Reader 1 started before the publish, so the free waits for it. Reader 2 started after and never delays the free.**

The kernel names, all of which interviewers use:

- `rcu_read_lock()` / `rcu_read_unlock()` (mark a read-side critical section; no sleeping inside).
- `rcu_dereference(p)` (load an RCU-protected pointer inside a read section; free on arm64, but it documents the access for tools).
- `rcu_assign_pointer(p, v)` (publish: a release store, so the object's initialization is visible before the pointer).
- `synchronize_rcu()` (block until a grace period has passed; milliseconds) and `call_rcu()` / `kfree_rcu()` (queue a callback or free to run after one, without blocking).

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

- **RCU doesn't serialize updaters.** Two writers still need a lock between them.
- **Readers can't sleep.** If they must, use **SRCU** (sleepable RCU, with a separate domain per user). KVM reads its memslots under `kvm->srcu`: a vCPU can take a page fault and sleep mid-lookup, while your VMM's `KVM_SET_USER_MEMORY_REGION` swaps in a new memslot array and waits out an SRCU grace period before freeing the old one. That's RCU you've already relied on.
- **`synchronize_rcu()` sleeps for a grace period.** In atomic context, or in a hot path, use `call_rcu()` or `kfree_rcu()`.
- **A pointer from `rcu_dereference()` is dead after `rcu_read_unlock()`** unless you took a reference first (section 2.9).
- **Readers may see stale data** for a short while after an update. RCU fits data where that's fine (routing, config, lists of objects), not a bank balance.
- **An "RCU stall" warning** means a CPU didn't pass a quiescent state for 21 seconds (the default). It's almost always a loop with preemption or interrupts off, not an RCU bug.

## 2.9 Object lifetimes and the lookup-vs-free race

Every pointer you use needs an answer to "what keeps this object alive right now?" There are three good answers:

1. **A lock held for the whole use.** The object can't be removed while you hold the lock that guards its container.
2. **A reference count.** `refcount_t` (an atomic counter that saturates and warns instead of wrapping to zero, defeating overflow exploits) or `kref` (a `refcount_t` plus a release callback run when it hits zero). Whoever drops the last reference frees the object.
3. **An RCU read section**, for the short time you're inside it.

Two related rules:

- **Cancel async work before freeing.** A timer, work item or IRQ handler that holds a pointer to the object must be stopped first: `timer_shutdown_sync()`, `cancel_work_sync()`, `free_irq()`. Forgetting this is the most common driver use-after-free.
- **`devm_*` resources** (device-managed allocations) are freed automatically when the driver unbinds, which removes whole error-path ladders (Chapter 9).

**The race to know by heart.** A table holds objects. Thread A looks one up; thread B drops the last reference and frees it. If A just copies the pointer out of the table, nothing stops B from freeing it in between.

```mermaid
sequenceDiagram
    participant A as Thread A (lookup)
    participant T as Table
    participant B as Thread B (last put)
    A->>T: lock, find obj, unlock
    B->>T: lock, remove obj, unlock
    Note over B: kfree(obj)
    Note over A: obj->field  (use-after-free)
```

**Figure 2.4a: Without a reference, the lookup returns a pointer nobody is keeping alive.**

The fix: take a reference **while the object is still guaranteed alive** (under the lock, or inside an RCU read section whose free is deferred), and refuse objects whose count has already reached zero.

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

**Figure 2.4b: With a reference taken inside the read section, the last `put` happens after A is done. If B had won and hit zero first, `kref_get_unless_zero()` would fail and A would treat the object as gone.**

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

RCU keeps the memory valid during the walk; `kref_get_unless_zero()` (increment the count only if it isn't already zero) refuses an object that is dying. Neither is enough alone: without RCU the memory could be freed under the walk, and without the "unless zero" check A could revive an object whose release is already running.

## 2.10 Memory ordering on arm64

**Why order isn't guaranteed.** Two layers reorder memory accesses that look sequential in your C code:

- **The compiler** may reorder plain accesses, merge two loads into one, re-read a variable instead of keeping it in a register, or split ("tear") a store into pieces.
- **The CPU** may make its stores visible to other CPUs in a different order than it issued them (store buffers), and execute loads early.

x86 is **strongly ordered** (TSO): the only reordering other CPUs can see is a store followed by a later load to a different address. arm64 is **weakly ordered**: any two independent accesses to different addresses can be observed in either order. Locks hide all of this because lock and unlock include the right barriers. It matters the moment you write lock-free code.

**The message-passing bug.** CPU 0 fills in data and sets a flag. CPU 1 waits for the flag and reads the data.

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

**Figure 2.5: On arm64 the two stores (and the two loads) can be reordered, so CPU 1 sees the flag before the data. x86 would never show this outcome.**

**The fix: release and acquire.**

```c
/* CPU 0 */                                /* CPU 1 */
data = 42;                                 while (!smp_load_acquire(&flag))
smp_store_release(&flag, 1);                       cpu_relax();
                                           r = data;     /* always 42 */
```

- `smp_store_release(p, v)` (a store that can't be reordered with any earlier access) guarantees everything written before it is visible to whoever sees `v`. On arm64 it's one `STLR` instruction.
- `smp_load_acquire(p)` (a load that can't be reordered with any later access) pairs with it. On arm64 it's `LDAR`.
- They work only **in pairs**: a release on one side, an acquire on the other.

The other primitives:

| Primitive | Stops compiler reordering | Stops CPU reordering | Use for |
| --- | --- | --- | --- |
| `READ_ONCE()` / `WRITE_ONCE()` | Yes, for that one access (no tearing, merging, re-reading) | No | Marking a deliberate lockless access to a shared variable |
| `smp_load_acquire()` / `smp_store_release()` | Yes | One direction each | Message passing, ring indices, publication |
| `smp_wmb()` / `smp_rmb()` | Yes | Stores only / loads only | Older code; `DMB ISHST` / `DMB ISHLD` on arm64 |
| `smp_mb()` | Yes | All accesses, both directions | Store-then-load patterns; `DMB ISH` on arm64 |

**How to talk about this as a VMM engineer:** you've already handled this exact problem in the dirty ring and in virtio queues, where the guest and the VMM are two CPUs sharing memory. Say "the producer writes the descriptor, then release-stores the index; the consumer acquire-loads the index, then reads the descriptor", and that virtio's `virtio_wmb()` / `virtio_rmb()` exist for the same reason.

Where you meet these: ring buffers between producer and consumer (Chapters 3 and 11), `rcu_assign_pointer()` (a release store), and the KVM dirty ring. The KVM API is explicit about it: weakly ordered architectures must use acquire/release on the ring's flags, and `KVM_CAP_DIRTY_LOG_RING_ACQ_REL` is the only variant they expose ([KVM API](https://docs.kernel.org/virt/kvm/api.html)).

**The store-then-load case needs a full barrier.** Acquire/release can't order a store followed by a load. The lost-wakeup problem is exactly that: each side writes one variable and then reads the other.

Compilable version: [`code/kernel/demo_wait.c`](../code/kernel/demo_wait.c)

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

A **deadlock** needs a cycle of waiting. The two classics:

- **ABBA:** path 1 takes lock A then B; path 2 takes B then A. Each holds one and waits for the other. Fix: one global lock order, documented next to the locks.
- **Self-deadlock:** taking a lock you already hold, including the IRQ case in 2.4.

| Tool | Finds | How |
| --- | --- | --- |
| lockdep (`CONFIG_PROVE_LOCKING`) | Lock-order cycles, IRQ-unsafe lock use | Records the order in which lock *classes* are taken on every path; reports a cycle the first time it becomes possible |
| KCSAN | Data races | Compiler instrumentation plus sampled watchpoints on plain accesses ([docs](https://docs.kernel.org/dev-tools/kcsan.html)) |
| `CONFIG_DEBUG_ATOMIC_SLEEP` | Sleeping in atomic context | Checks in `might_sleep()` |
| KASAN | Use-after-free, out-of-bounds | Shadow memory checks on every access (Chapter 5) |
| `lock_stat` (nice to know) | Contention | Wait and hold times per lock class |

lockdep's power is that the deadlock never has to happen. If one test takes A then B and another takes B then A, it reports on the second, even on a single-threaded run. It also flags a lock taken in a hard IRQ handler and elsewhere with IRQs enabled: the exact bug from 2.4. KCSAN is why lockless accesses should use `READ_ONCE()` / `WRITE_ONCE()`: marked accesses tell it the race is intentional.

## Self-test

1. A counter is incremented in a hard IRQ handler and cleared by a syscall. Which locking on each side?
   <details><summary>Answer</summary><code>spin_lock()</code> in the handler (IRQs are already off), <code>spin_lock_irqsave()</code> in the syscall. Otherwise the IRQ can interrupt the lock holder on the same CPU and spin forever.</details>
2. Why can't a softirq call `mutex_lock()`?
   <details><summary>Answer</summary>It may sleep, and a softirq runs on top of whatever task it interrupted. There's no task of its own to put to sleep.</details>
3. What does `synchronize_rcu()` wait for, and how does the kernel know when it's done?
   <details><summary>Answer</summary>Every RCU reader that started before the call. Readers can't run across a context switch, so once every CPU has passed a quiescent state (context switch, idle, user mode), all of them are finished.</details>
4. A reader wants to keep an object after `rcu_read_unlock()`. How?
   <details><summary>Answer</summary>Take a reference inside the read section with <code>kref_get_unless_zero()</code>, and treat failure as "not found".</details>
5. Why `kref_get_unless_zero()` rather than `kref_get()` in a lookup?
   <details><summary>Answer</summary>The count may already have hit zero and the release may be running. A plain get would revive a dying object and lead to a use-after-free once release frees it.</details>
6. Name a bug that shows on arm64 and hides on x86.
   <details><summary>Answer</summary>Publishing a flag or index with a plain store after writing the data it guards. x86 keeps store order; arm64 doesn't. Fix with <code>smp_store_release()</code> / <code>smp_load_acquire()</code>.</details>
7. `READ_ONCE()` vs. `smp_load_acquire()`?
   <details><summary>Answer</summary><code>READ_ONCE()</code> only stops the compiler from tearing, merging or repeating the load. <code>smp_load_acquire()</code> also stops the CPU from moving later accesses before it, pairing with a release store.</details>
8. What does `spinlock_t` become on PREEMPT_RT, and what do you use if you truly can't sleep?
   <details><summary>Answer</summary>A sleeping lock built on <code>rt_mutex</code>. Use <code>raw_spinlock_t</code>.</details>
9. Why is a seqlock a bad fit for protecting a pointer to an object?
   <details><summary>Answer</summary>A reader may read the pointer mid-update and dereference it before it retries, and the writer may already have freed the target. Use RCU for pointers.</details>
10. Your driver frees its private struct in `remove()`, and a crash shows a timer callback touching freed memory. What's missing?
    <details><summary>Answer</summary>Stopping the async work first: <code>timer_shutdown_sync()</code> (and <code>cancel_work_sync()</code>, <code>free_irq()</code> for other callbacks) before the free.</details>
11. Which atomics give you ordering for free?
    <details><summary>Answer</summary>Value-returning ones (<code>atomic_inc_return()</code>, <code>cmpxchg</code>) are fully ordered. Void ones (<code>atomic_inc()</code>) give no ordering.</details>
