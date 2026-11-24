# Chapter 2: Concurrency and synchronization

The Linux Kernel posting lists kernel concurrency, synchronization, memory ownership and resource lifetimes as a minimum qualification. Interviewers test it by asking which lock you'd pick, why, and what breaks if you pick wrong.

## 2.1 Execution contexts

"Can this code sleep?" decides almost every locking question.

| Context | May sleep | Examples |
| --- | --- | --- |
| Process context | Yes | System calls, kernel threads, workqueues, threaded IRQ handlers |
| Softirq (bottom half) | No | Network receive, timers, tasklets |
| Hard IRQ | No; IRQs are off on that CPU | A device's primary interrupt handler |
| NMI | No; can't even take ordinary spinlocks | Perf sampling, watchdog |

`CONFIG_DEBUG_ATOMIC_SLEEP` catches mistakes with "BUG: sleeping function called from invalid context".

## 2.2 Lock types

| Lock | Kind | Use it when |
| --- | --- | --- |
| `mutex` | Sleeping, has an owner | Default in process context |
| `spinlock_t` | Spinning (sleeping on PREEMPT\_RT) | Short sections; data shared with IRQ or softirq code |
| `raw_spinlock_t` | Always spinning | Scheduler, interrupt controllers, anything that must never sleep |
| `rw_semaphore` | Sleeping, many readers | Long read-mostly sections (`mmap_lock`) |
| `semaphore` | Sleeping, no owner | Counting; rare today |
| `seqlock_t` | Readers retry, never block the writer | Small data read constantly (timekeeping) |
| `local_lock` | CPU-local | Per-CPU data |
| RCU | Readers take no lock | Read-mostly pointers and lists |

Rules from the kernel's [lock types doc](https://docs.kernel.org/locking/locktypes.html):

- A sleeping lock can't be taken inside a spinning or CPU-local lock. A spinning lock can nest inside anything.
- Every lock except a semaphore has an owner: the task that took it must release it.
- On PREEMPT\_RT (in mainline since 6.12), `spinlock_t` becomes a sleeping lock built on `rt_mutex`, and `raw_spinlock_t` stays a true spinlock. A device team cares because RT is how you bound audio latency.

Pick the spinlock variant by who else touches the data:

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

Use `spin_lock_bh()` when the other user is a softirq, and plain `spin_lock()` when no interrupt-context code touches the data.

## 2.3 RCU

RCU lets readers run with no lock and no shared writes, so they scale perfectly. An updater makes a new version, publishes it with one pointer store, and frees the old version only after a **grace period**: the point at which every reader that might hold the old pointer has finished ([What is RCU?](https://docs.kernel.org/RCU/whatisRCU.html)).

![Figure 2.1: RCU update timeline · two readers and one updater](../figures/fig-2-1-rcu-timeline.png)

Figure 2.1. Reader A started before the publish, so the updater must wait for it. Reader B started after and never delays the free.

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

Rules to state without hesitation:

- Readers can't sleep inside `rcu_read_lock()`. If they must, use SRCU. KVM does: memslots are read under `kvm->srcu`, which is why a vCPU can sleep while holding it.
- RCU doesn't serialize updaters. They still need a lock.
- `synchronize_rcu()` blocks for a full grace period, typically milliseconds. In atomic context use `call_rcu()` or `kfree_rcu()`.
- A pointer from `rcu_dereference()` is dead after `rcu_read_unlock()` unless you took a reference first.
- An "RCU stall" warning means a CPU stayed in the kernel without passing a quiescent state (21 s by default). It's usually a loop with preemption off, not an RCU bug.

## 2.4 Object lifetimes

The question is always "who owns this memory, and what guarantees it's alive while I use it?" The standard answers:

- **Reference counts:** `refcount_t` saturates and warns instead of wrapping. `kref` wraps it with a release callback.
- **Device-managed resources:** `devm_*` allocations are freed automatically when the driver unbinds.
- **Async work:** cancel timers and work items (`timer_shutdown_sync()`, `cancel_work_sync()`) before freeing the object they point to. Forgetting is the classic use-after-free.
- **Lookups:** an object found in a table is only safe if the table's lock is held for the whole use, or a reference was taken while it was still guaranteed alive.

The last case has a race worth knowing by heart: a lookup running against the final `put`.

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

RCU keeps the memory valid during the walk. `kref_get_unless_zero()` refuses an object whose count already hit zero. Neither is enough alone.

## 2.5 Memory ordering

x86 only reorders a store followed by a load. arm64 is weakly ordered: without barriers, independent loads and stores can be observed in any order. Code that "works on x86" can fail on the Arm chip a device ships with.

| Primitive | What it guarantees |
| --- | --- |
| `READ_ONCE()` / `WRITE_ONCE()` | One access, no tearing or refetching by the compiler. Marks intentional lockless access. |
| `smp_store_release()` / `smp_load_acquire()` | Everything written before the release is visible after the matching acquire. The message-passing pair. |
| `smp_mb()` | Full barrier: orders all earlier accesses before all later ones. |
| `atomic_t`, `refcount_t` | Atomic read-modify-write. |

Two patterns cover most questions.

**Publish after initialize.** Fill the slot, then release-store the index. The reader acquire-loads the index, then reads the slot. That's the ring buffer in Chapter 11, `rcu_assign_pointer()`, and the KVM dirty ring. The KVM API makes the point directly: weakly ordered architectures must use acquire/release on the ring's flags, and `KVM_CAP_DIRTY_LOG_RING_ACQ_REL` is the only variant they expose.

**Check-then-sleep (lost wakeup).** Two sides each write one variable and read the other. Without a full barrier, both can miss the other's write.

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

If the sleeper tested `condition` before setting its state, a wakeup landing in between would be lost. In real code, use `wait_event()`, which encodes this loop.

## 2.6 Deadlocks and the tools that find them

| Tool | Finds | How |
| --- | --- | --- |
| lockdep (`CONFIG_PROVE_LOCKING`) | Lock-order inversions, IRQ-unsafe locking | Records the order of lock classes on every path; reports a cycle the first time one becomes possible |
| KCSAN | Data races | Sampled soft watchpoints on plain accesses ([docs](https://docs.kernel.org/dev-tools/kcsan.html)) |
| `CONFIG_DEBUG_ATOMIC_SLEEP` | Sleeping in atomic context | Checks in `might_sleep()` |
| `lock_stat` | Contention | Wait and hold times per lock class |

lockdep's value is that the deadlock never has to happen. If path 1 takes A then B and path 2 takes B then A, it reports on the second path even on a single-threaded test run.

Priority inversion is a deadlock's cousin: a low-priority task holds a lock a high-priority task needs, and a medium task starves the holder. `rt_mutex` fixes it with priority inheritance. An ordinary `mutex` doesn't.

## 2.7 Avoiding locks

- **Per-CPU data** (`this_cpu_inc()`): no sharing, so no lock and no cache-line bouncing. Sum across CPUs when reading.
- **False sharing:** two hot fields in one cache line slow each other down. Split them with `____cacheline_aligned`.
- **Seqlock read side:**

Compilable version: [`code/kernel/demo_wait.c`](../code/kernel/demo_wait.c)

```c
do {
	seq = read_seqbegin(&lock);
	snapshot = shared;              /* may be torn; the retry catches it */
} while (read_seqretry(&lock, seq));
```

## Self-test

1. **A counter is bumped in a hard IRQ handler and cleared by a syscall. Which locking?** `spin_lock()` in the handler, `spin_lock_irqsave()` in the syscall path. Otherwise the IRQ can interrupt the lock holder on the same CPU and spin forever.
2. **Why no `mutex_lock()` in a softirq?** It may sleep. A softirq runs on top of whatever task it interrupted, so there's nothing it may legitimately put to sleep.
3. **What does `synchronize_rcu()` wait for?** Every reader that started before the call. Readers that start later don't delay it.
4. **A reader wants to keep an object after `rcu_read_unlock()`. How?** Take a reference with `kref_get_unless_zero()` inside the read section.
5. **Name a bug that shows on arm64 and hides on x86.** Publishing an index with a plain store before the data it guards is visible. x86 keeps store order; arm64 doesn't.
6. **`spinlock_t` on PREEMPT\_RT?** It sleeps. Code that truly can't sleep needs `raw_spinlock_t`.
7. **`READ_ONCE()` vs. `smp_load_acquire()`?** The first only stops the compiler from tearing or repeating the load. The second also orders later accesses after it, pairing with a release store.
