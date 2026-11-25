# Chapter 6: Scheduling

> **Why it matters:** on a phone, the part of the OS that decides which thread runs next decides the two things users notice: whether each video frame and audio buffer is ready on time, and how long the battery lasts. Both roles ask "what happens between a thread being woken up and it actually running?", how fair sharing of the CPU works at whiteboard level, the "priority inversion" bug (an urgent thread stuck behind a less urgent one), and how a phone with fast and slow cores picks a core and a clock speed.

## At a glance

A computer has a few CPUs (a phone has about 8 cores) and usually hundreds of **threads**, the independent streams of instructions that programs are made of. Most threads are waiting for something, such as a key press, a network packet or a timer. The ones that could run right now are **runnable**. The **scheduler** is the part of the OS that decides which runnable thread runs on each CPU, and for how long.

**When it decides.** The scheduler runs when the current thread stops to wait (it **blocks**), when a waiting thread's event arrives (it **wakes up**), and on a regular timer interrupt, the **tick**, every few milliseconds. It can take the CPU away from a thread that hasn't finished; that is **preemption**. Preemption can't happen at every instruction inside the OS kernel, because the kernel is sometimes in the middle of updating shared data, so the switch waits for the next **preemption point**, a place where switching is known to be safe. How far apart those points are sets the worst-case delay.

**Where threads wait.** Each CPU keeps its own **run queue**, the list of runnable threads waiting for that CPU. One shared list would make every CPU fight over one lock. Separate lists drift out of balance, so the OS picks a CPU carefully when a thread wakes up and moves threads around now and then (**load balancing**).

**Who goes first.** Threads come in priority bands. **Real-time** threads have a fixed priority, and the highest-priority one always runs. Everything else is **time-shared**: the CPU is split in proportion to each thread's **weight** (its share setting). The modern way to do the split is to keep a "virtual clock" per thread that runs slower for heavier threads and always run a thread whose clock is behind. Linux's version is called **EEVDF**, and it also lets a thread ask to be picked *sooner* without getting *more* CPU.

**When priorities go wrong.** **Priority inversion** is a high-priority thread stuck waiting for a lock held by a low-priority thread, while a medium-priority thread keeps the low one from running. The fix is **priority inheritance**: temporarily lend the lock holder the waiter's priority.

**On a phone, three decisions are linked:** which kind of core a thread runs on (fast "big" cores or efficient "little" ones), how fast that core is clocked, and which thread runs. All three need the same input, an estimate of how much CPU each thread needs, so the scheduler keeps that estimate. Hints from the platform ("this is the app on screen") beat guessing, so the OS lets user space boost or cap threads.

### Key terms

- **Thread / task** — a single stream of instructions with its own registers and stack. A process is one or more threads sharing memory. Linux calls each thread a "task".
- **Runnable / blocked (sleeping)** — runnable means the thread could run now if it had a CPU. Blocked means it is waiting for an event and the scheduler ignores it.
- **Scheduler** — the OS code that picks which runnable thread runs on each CPU next.
- **Context switch** — saving one thread's registers and loading another's so the CPU continues the second one. It costs roughly a few microseconds, plus the time to refill caches.
- **Tick** — a periodic timer interrupt (every 4 ms at 250 per second) that lets the scheduler check whether the current thread has used up its turn.
- **Time slice** — how long a thread may run before the scheduler considers switching to another.
- **Preemption** — the OS taking the CPU from a thread that didn't block or give it up.
- **Preemption point** — a place in kernel code where it is safe to switch threads, so a pending preemption happens there.
- **Run queue** — the per-CPU set of runnable threads waiting for that CPU.
- **Load balancing** — moving runnable threads from busy CPUs to idle or less busy ones.
- **Affinity** — the set of CPUs a thread is allowed to run on.
- **Real-time policy** — fixed-priority scheduling: the highest-priority runnable thread always runs, until it blocks.
- **Fair (time-sharing) policy** — sharing the CPU among ordinary threads in proportion to their weights.
- **Weight / nice** — weight is a thread's share setting; nice is the user-facing number (−20 to 19) that sets it. Lower nice means more weight.
- **Virtual runtime** — a per-thread clock that advances as the thread runs, more slowly for heavier threads. The fair scheduler runs threads whose virtual runtime is behind.
- **EEVDF** — "earliest eligible virtual deadline first", Linux's fair scheduler since 6.6.
- **Scheduling latency** — the time from a thread's event happening to the thread actually running.
- **IPI (inter-processor interrupt)** — one CPU interrupting another, for example to tell it "a thread on your queue should run now".
- **Priority inversion / priority inheritance** — the bug where a high-priority thread waits on a low-priority one that can't run, and the fix that temporarily raises the low one.
- **Utilization** — the scheduler's running estimate of how much of a CPU a thread uses, on a 0–1024 scale.
- **CPU frequency (DVFS)** — how fast a core is clocked. Lower frequency allows lower voltage and saves power. DVFS (dynamic voltage and frequency scaling) is changing it at run time.
- **big.LITTLE** — a chip with fast, power-hungry cores and slow, efficient cores (sometimes a middle tier).
- **Capacity** — how much work a core can do at its top frequency, on a scale where the fastest core is 1024.
- **EAS (energy-aware scheduling)** — Linux's way of placing a waking thread on the core where it costs the least energy.
- **uclamp** — a per-thread or per-group floor and ceiling on the utilization the scheduler assumes, used as a "boost" or "cap" hint.
- **cgroup** — a kernel "control group": a set of processes that share limits, such as a CPU share or a CPU quota.

```mermaid
flowchart LR
    W["Thread wakes<br/>(I/O done, timer, event)"] --> P["Pick a CPU<br/>for it"]
    P --> Q["Put it on that<br/>CPU's run queue"]
    Q --> C["Pick next: highest<br/>priority band, then<br/>fair share within it"]
    C --> R["It runs; the OS<br/>estimates how much<br/>CPU it needs"]
    R --> F["That estimate sets<br/>the CPU frequency"]
    R --> B["Load balancing may<br/>move it later"]
```

*Figure 6.1: the chapter in one picture. Where a thread runs, when it runs, and how fast that CPU is clocked are three separate decisions that feed each other.*

## 6.1 What the scheduler decides, and when

### The concept

**What it is.** The **scheduler** is the OS code that chooses, for each CPU, which runnable thread runs next and for how long.

**Why it exists.** There are far more threads than CPUs. Without a scheduler, the first thread to get a CPU would keep it until it finished, so a long computation would freeze the screen, and a thread waiting for the disk would waste the CPU while it waited.

**The unit is a thread.** A **thread** has its own registers and stack. A **process** is one or more threads sharing one address space (one set of memory mappings). The scheduler picks threads, not processes, because each thread can run on its own CPU. At any moment a thread is in one of a few states:

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Runnable: created
    Runnable --> Running: picked
    Running --> Runnable: preempted<br/>(turn over, or a more<br/>urgent thread woke)
    Running --> Sleeping: blocks<br/>(I/O, lock, sleep)
    Sleeping --> Runnable: woken
    Running --> Zombie: exits
    Zombie --> [*]: parent collects<br/>its exit status
```

*Figure 6.2: the scheduler only chooses among Runnable threads. Everything else in this chapter is about moving threads between these states.*

A thread that has exited stays a **zombie** until its parent process reads its exit status, because that status has to be kept somewhere until someone asks for it.

**When the scheduler runs.** There are four occasions:

1. **The current thread blocks.** It asks to wait for I/O, a lock or a timer, so it has nothing to do and the CPU is free. This is voluntary.
2. **A thread wakes up** and is more urgent than the one running (**wakeup preemption**).
3. **The tick.** A timer interrupt arrives every few milliseconds, and the scheduler checks whether the current thread has used up its **time slice**, its allowed turn. Without the tick, a thread that never blocks would never give the CPU up.
4. A thread changes its own priority or the CPUs it may use, or it **yields** (says "let someone else go").

**Cooperative vs. preemptive.** A cooperative scheduler switches only in case 1, so one thread stuck in a loop freezes the system; early Mac OS, Windows 3.x and many tiny embedded loops worked this way. A preemptive scheduler can also take the CPU away (cases 2 and 3). Every modern general-purpose OS is preemptive for user programs.

**How preemption works, step by step.** Say thread A is computing on CPU 0, and thread B, which has been waiting for a network packet, should run instead.

1. The packet arrives and B becomes runnable. The scheduler decides B is more urgent than A.
2. It does **not** switch on the spot. It sets a "this CPU should reschedule" flag on A. If A is running on a different CPU, it sends that CPU an **IPI** (inter-processor interrupt) so it notices the flag soon.
3. CPU 0 keeps running A until it reaches a **preemption point**, a place where switching is safe: returning from the kernel to the user program, finishing an interrupt handler, or leaving a section of kernel code that had switching turned off.
4. At that point the kernel sees the flag, saves A's registers, loads B's (a **context switch**) and continues B.

The reason for the two steps: kernel code is often in the middle of updating shared data or holding a **spinlock**, a lock whose waiters keep looping ("spinning") on other CPUs until it is free. Switching away at that exact instruction could leave the data half-updated or make other CPUs spin for a whole time slice.

**Kernel preemption is the design question.** A user program can always be preempted, because the timer interrupt that ends its turn is itself a preemption point. Kernel code is different, so an OS chooses how often its kernel code offers preemption points. More points mean a lower worst-case delay before an urgent thread runs, but more overhead (each point checks the flag, and locks must be designed for it). A hard real-time OS makes almost everything preemptible.

**What it costs.** A context switch costs roughly a few microseconds directly, and more indirectly, because the new thread's data isn't in the CPU caches yet. A thread that blocks and wakes thousands of times a second spends a noticeable share of its time switching.

### In Linux

- **`struct task_struct`** is the kernel's record for one thread. It holds the thread's state, priority, scheduling policy, the CPU it is on, and pointers to its memory map and open files. You'd care because every scheduler function takes or returns one; Linux calls a thread a **task**.
- **Task states.** Both Running and Runnable are `TASK_RUNNING`, because the kernel already knows which task is on each CPU and doesn't need a separate state for it. Sleeping is either `TASK_INTERRUPTIBLE`, which a signal can wake (for example a thread blocked in `read()` on a socket), or `TASK_UNINTERRUPTIBLE`, which only the awaited event can end (typically disk I/O the kernel can't abandon halfway). The second shows up as state "D" in `ps`. You'd notice D-state tasks as a high load average with idle CPUs, because Linux's load average (the average number of tasks wanting to run over the last 1, 5 and 15 minutes, shown by `uptime`) counts them as well as runnable tasks.
- **`schedule()`** is the core function that picks the next task for this CPU and switches to it. Every path in this section ends in a call to it.
- **`TIF_NEED_RESCHED`** is the per-task "please reschedule me" flag from step 2 above. Preemption points check it. One such point is **`preempt_enable()`**: kernel code that must not be switched away from wraps itself in `preempt_disable()` / `preempt_enable()`, and `preempt_enable()` calls `schedule()` if the flag was set in the meantime.
- **The tick rate** is the build option `CONFIG_HZ`, between 100 and 1000 ticks per second. The kernel's default (and arm64's) is 250, so a tick every 1000 / 250 = 4 ms. Android's GKI (Generic Kernel Image, the common kernel all Android devices ship) is built fully preemptible (`CONFIG_PREEMPT=y`).
- **How you'd see it:** `/proc/<pid>/status` lists `voluntary_ctxt_switches` (the thread blocked) and `nonvoluntary_ctxt_switches` (it was preempted). A latency-sensitive thread with many involuntary switches is being pushed off the CPU by something else.

How soon a preemption point arrives in kernel code depends on the kernel's build-time **preemption model**:

| Model | Kernel code is preempted | Why you'd pick it |
| --- | --- | --- |
| None | Only when it blocks or returns to user space | Throughput servers: fewest switches, best cache use |
| Voluntary | Also at explicit checkpoints such as `cond_resched()` (a call long-running kernel loops make to say "switch now if someone is waiting") | Older desktop default: cheap, fixes the worst delays |
| Full | Anywhere except inside spinlocks and sections that disabled preemption | Desktop and mobile: an urgent thread waits at most for the current locked section |
| Lazy (6.13) | Fair tasks at the next tick; real-time tasks immediately | Close to "None" for throughput, but real-time tasks still get in quickly |
| RT (mainline in 6.12) | Almost anywhere: most spinlocks become sleeping locks, and interrupt handlers run as threads | A bounded worst case, because almost no code can block preemption for long |

**The VMM bridge.** A vCPU thread is an ordinary task. Inside `KVM_RUN`, KVM loops "enter guest, handle the exit, re-enter" (Chapter 4). Before re-entering, it checks the need-resched flag and calls `schedule()` if it is set. The host tick interrupting the guest causes a VM exit, so the tick is a preemption point for the vCPU thread too. When the guest idles (`WFI` on arm64, `HLT` on x86), KVM puts the vCPU thread to sleep, after optionally spinning briefly ("halt polling"), until an interrupt for the guest arrives.

## 6.2 Per-CPU run queues

### The concept

**What it is.** A **run queue** is the data structure holding the runnable threads waiting for a CPU.

**Why the layout matters.** There are two designs:

- **One global queue.** Balance is perfect, because any idle CPU takes the next thread. But every scheduling decision on every CPU takes the same lock, so with 8 CPUs switching thousands of times a second they queue up behind each other. Threads also bounce between CPUs, and each move loses the data the thread had in the old CPU's caches.
- **One queue per CPU.** Each CPU decides alone with its own lock, and a thread tends to stay where its cached data is. But queues drift out of balance (one CPU has three threads waiting while another is idle), so the OS needs to choose a good CPU when a thread wakes up and to rebalance now and then.

Every mainstream OS uses per-CPU queues (sometimes one per cluster of cores sharing a cache), because the lock contention of a global queue grows with the number of CPUs while the cost of occasional balancing doesn't.

**Affinity** restricts which CPUs a thread may use. You'd set it to pin a latency-critical thread to a CPU nothing else uses, or to keep background work off a core reserved for something else.

### In Linux

- **`struct rq`** is one CPU's run queue. It holds that CPU's runnable tasks, split into one sub-queue per scheduling class (section 6.3), plus its own lock and the CPU's clock and load figures.
- A CPU only ever picks from its own run queue, so the hot path takes only its own lock and never waits for another CPU. A task moves to another CPU's run queue at only two moments: when it wakes up (section 6.5 picks a CPU) and when load balancing moves it (section 6.6).
- **Affinity** is set with the `sched_setaffinity()` system call, the `taskset` command, or **cpusets** (a cgroup feature that confines a whole group of processes to some CPUs).
- **How you'd see it:** `vmstat 1` prints `r`, the number of runnable tasks. If `r` stays above the number of CPUs, threads are waiting for a CPU.

## 6.3 Scheduling policies and priority bands

### The concept

**What it is.** A **scheduling policy** is a rule for choosing among threads. An OS runs several policies at once, in strict priority bands, because different work needs different guarantees:

- **Real-time (fixed priority).** Each thread has a static priority, and the highest-priority runnable thread always runs until it blocks or a higher one wakes. This gives predictable timing, which audio and input handling need. The danger is that a runaway real-time thread starves everything below it. There are two flavours: run until you block (FIFO), and take turns with threads of equal priority (round-robin).
- **Deadline.** Each thread declares "I need X ms of CPU every Y ms". The OS admits it only if all declared needs fit on the CPUs, then always runs the thread whose deadline is earliest (**EDF**, earliest deadline first). The guarantees are strong, but few programs know their X and Y, so it is rarely used outside specialised systems.
- **Time-sharing (fair).** Everything else. Threads share the CPU by weight, and the OS may adjust priorities on the fly to favour interactive threads.
- **Idle.** Run only when nothing else is runnable.

How other OSes do it, in one line each: Windows has 32 priority levels, 16–31 real-time and 1–15 dynamic (boosted when I/O completes and for the window in front). iOS and macOS expose **QoS classes** (user-interactive, user-initiated, utility, background) that apps attach to work, and the OS maps them to priorities and core choice. A small real-time OS (FreeRTOS, Zephyr) typically has only fixed-priority preemptive scheduling.

### In Linux

A **scheduling class** is Linux's name for one pluggable policy module with its own queue and rules. `pick_next_task()`, the loop inside `schedule()` that chooses the next task, asks each class in priority order and runs the first task any class offers. So a lower class runs only when every higher class has nothing runnable on that CPU.

```mermaid
flowchart LR
    S["stop<br/>(kernel-internal,<br/>e.g. taking a CPU offline)"] --> D["deadline<br/>SCHED_DEADLINE"]
    D --> R["real-time<br/>SCHED_FIFO / SCHED_RR"]
    R --> F["fair<br/>SCHED_NORMAL /<br/>BATCH / IDLE"]
    F --> X["ext<br/>SCHED_EXT"]
    X --> I["idle<br/>(per-CPU idle task)"]
```

*Figure 6.3: strict priority from left to right. A runnable real-time task always beats every fair task.*

| Class | Policies | Picks by | Used for |
| --- | --- | --- | --- |
| Deadline | `SCHED_DEADLINE` | Earliest deadline first, from a declared runtime, deadline and period | Periodic work that needs guaranteed CPU (rare on devices) |
| Real-time | `SCHED_FIFO`, `SCHED_RR` | Fixed priority 1–99. FIFO runs until it blocks; RR takes turns among equal priorities | Audio, input, display threads |
| Fair | `SCHED_NORMAL`, `SCHED_BATCH`, `SCHED_IDLE` | EEVDF, the weighted fair-sharing algorithm of section 6.4 | Everything else |
| Ext | `SCHED_EXT` | A BPF program (a small verified program loaded into the kernel at run time), since 6.12 | Custom policies loaded without rebuilding the kernel. If the program misbehaves or leaves tasks waiting too long, the kernel unloads it and tasks fall back to the fair class |

- **Setting a policy:** the `sched_setattr()` system call sets any policy and its parameters for a thread. From a shell, `chrt -f -p 50 <pid>` makes a thread `SCHED_FIFO` at priority 50, and `ps -eo pid,cls,rtprio,ni,comm` shows each thread's class (`TS` for fair, `FF` for FIFO, `RR`), real-time priority and nice value.

**Starvation guard.** A runaway real-time thread can't lock the machine up, because fair tasks are guaranteed a small share: by default 50 ms of every second. Older kernels enforce this with **RT throttling**: real-time tasks may use `sched_rt_runtime_us` = 950 000 µs of every `sched_rt_period_us` = 1 000 000 µs, and 1 000 000 − 950 000 = 50 000 µs = 50 ms is left for everyone else ([docs](https://docs.kernel.org/scheduler/sched-rt-group.html)). Since 6.12, a **fair server** does this job instead: a deadline-class entity that reserves that time for fair tasks and runs them in it, so the guarantee comes from boosting the starved fair tasks rather than stopping the real-time ones ([LWN](https://lwn.net/Articles/990750/)).

## 6.4 Fair scheduling

### The concept

**What it is.** A **fair scheduler** shares the CPU among ordinary (time-sharing) threads in proportion to their **weight**. Two threads of equal weight each get half; a thread with twice the weight gets twice as much.

**Why it exists.** Most threads have no deadline, but users still expect a busy background job not to make the foreground app sluggish, and expect "lower priority" to mean "less CPU", not "none".

**The textbook progression**, each step fixing the previous one's flaw:

1. **Round-robin.** Each thread gets a fixed time slice in turn. It is simple, but it ignores priority, and an interactive thread waits behind every CPU hog.
2. **Multi-level feedback queue (MLFQ).** There are several queues by priority. A thread that uses its whole slice drops a level, while one that blocks early stays high, so interactive threads float up without declaring anything. Classic Unix and Windows' dynamic boosts are in this family. The weakness is that it guesses: a thread can game it by blocking just before its slice ends.
3. **Proportional share with virtual time.** Give each thread a **virtual runtime**, a clock that advances while the thread runs, more slowly the heavier the thread is. Always run a thread whose virtual runtime is behind. Over time, every thread's virtual runtime stays level, and that is exactly weighted fairness, because a heavy thread must run longer in real time to advance its clock by the same amount.

**One example of virtual time.** Threads A (weight 2) and B (weight 1) are both always runnable. A's clock advances at half speed, B's at full speed.

1. Both clocks are at 0. The scheduler runs A for 2 ms; A's clock moves to 1.
2. B is behind (0 < 1), so B runs 1 ms; its clock moves to 1.
3. They are level again, and the pattern repeats: in every 3 ms, A gets 2 ms and B gets 1 ms, which is the 2 : 1 weight ratio.

**The remaining problem: how soon, not just how much.** Fairness decides how much CPU a thread gets over time. It doesn't decide how soon a thread runs after it becomes runnable. An audio thread needs little CPU but needs it promptly. The modern answer gives each thread a **virtual deadline**: a thread that asks for short slices gets an earlier deadline, so it is picked sooner, but it runs for less each time, so its total share is unchanged.

### In Linux: EEVDF

**Weights.** The fair class takes weights from the **nice** value, −20 (most CPU) to 19 (least). Nice 0 is weight 1024, and each nice step changes the weight by about 1.25×; for example nice 1 is weight 820. Why 1.25: two busy threads at nice 0 and nice 1 then get 1024 / (1024 + 820) ≈ 55% and 820 / 1844 ≈ 45% of a CPU, so one nice step moves about 10% of the CPU between them, whatever the starting nice values are. You set it with `nice` and `renice`.

**Virtual runtime in Linux.** Each task's **vruntime** advances by (real time run) × 1024 / weight. A nice-0 task running 1 ms advances 1 ms. A nice-5 task (weight 335) running 1 ms advances 1 × 1024 / 335 ≈ 3 ms, so it must run 3 times less to keep its clock level. Let **V** be the weight-averaged vruntime of all runnable tasks on the CPU: the point where a task that had received exactly its share would be.

**EEVDF** ("earliest eligible virtual deadline first") replaced the older CFS (Completely Fair Scheduler) as an option in 6.6, and the conversion was completed in 6.12 ([docs](https://docs.kernel.org/scheduler/sched-eevdf.html), [LWN](https://lwn.net/Articles/969062/)). It uses four ideas:

1. **Lag** is how much CPU a task was owed minus what it got. It is proportional to V − vruntime. Positive lag means the task is owed time; negative lag means it ran ahead of its share.
2. **Eligible** means lag ≥ 0 (vruntime ≤ V). A task that has run ahead of its share must wait until the others catch up. This is what keeps the shares fair.
3. **Virtual deadline** = vruntime + slice × 1024 / weight. A task's **slice** is how long it wants to run per turn. By default it is `base_slice` = 0.75 ms × (1 + log₂ of the number of CPUs, counting at most 8): 0.75 ms on 1 CPU, 0.75 × (1 + 2) = 2.25 ms on 4 CPUs, and 0.75 × (1 + 3) = 3 ms on 8 or more. The slice grows with CPU count because, as the kernel's own comment puts it, with more CPUs the delay users actually see is smaller (a waiting task has more CPUs that might free up), so each turn can be longer; it grows with log₂ rather than linearly because that relationship isn't linear.
4. **Pick:** among eligible tasks, run the one with the earliest virtual deadline.

![Figure 6.4: EEVDF timeline with a 3 ms-slice task and a 1 ms-slice task](../figures/fig-6-1-eevdf-timeline.svg)

*Figure 6.4: two equal-weight tasks, A asking for 3 ms slices and B for 1 ms. Equal weight means equal CPU (6 ms each per 12 ms). The short slice buys B an early deadline, so it never waits long; it doesn't buy B more CPU.*

Follow the first steps of the figure. At t = 0 both tasks have vruntime 0, so both are eligible. A's deadline is 0 + 3 = 3 and B's is 0 + 1 = 1, so B runs first. After 1 ms, B's vruntime is 1 and V is 0.5, so B is ahead of the average and not eligible; A runs its full 3 ms slice. Each later pick follows the same two rules.

**Asking for lower latency.** A latency-sensitive task asks for a shorter slice by calling `sched_setattr()` with the slice, in nanoseconds, in the `sched_runtime` field (a field that before 6.12 was only used by the deadline class). CFS had only weight, plus wakeup heuristics that tried to guess which tasks were interactive. The cost: a task that asks for a very short slice is preempted often, so it pays more context switches and its caches stay colder.

**Sleeping doesn't erase debt.** If a task with negative lag (it ran ahead) went to sleep and came back with a clean slate, it could nap for a moment at the end of every slice and jump the queue. So since 6.12, such a task stays on the run queue after it sleeps, marked for **deferred dequeue**: it can't be picked, because it isn't eligible, and it is removed once virtual time has caught up and its lag is back to zero.

**Interview angle:** "How does a task get lower latency without getting more CPU?" A shorter slice gives an earlier virtual deadline, so it is picked sooner. But it runs for less time per pick, so its total share, which only the weight decides, is unchanged.

## 6.5 From wakeup to running

### The concept

**What it is.** **Scheduling latency** (or wakeup latency) is the time from "the event a thread was waiting for happened" to "the thread is running on a CPU".

**Why it matters.** For an audio thread with a 10 ms buffer, or a UI thread with a 16.7 ms frame budget (1000 ms / 60 frames), every millisecond spent waiting for a CPU is a millisecond less to do the work.

**How it works, following one example.** A music app's audio thread is blocked waiting for the sound hardware to say "buffer nearly empty". The hardware raises an interrupt.

1. **Mark it runnable.** The interrupt handler signals the event, and the OS moves the audio thread from Sleeping to Runnable.
2. **Pick a CPU.** The OS chooses where the thread should run: the CPU it last ran on (its data may still be in that CPU's cache), an idle CPU nearby, or the most energy-efficient one.
3. **Queue it.** It goes on that CPU's run queue. If that is another CPU, an IPI pokes it.
4. **Decide whether to preempt.** The OS compares the audio thread with whatever is running on that CPU. If the audio thread is more urgent, it sets that CPU's need-reschedule flag.
5. **Switch.** The switch happens at that CPU's next preemption point.

Step 5 is usually the longest, because it depends on what the target CPU happens to be doing: if it is in a long stretch of kernel code with preemption disabled, the audio thread waits for it to end. That is why kernel preemption models (section 6.1) matter for latency.

### In Linux

**`try_to_wake_up()`** is the function behind every wakeup in the kernel. It takes a sleeping task, puts it back on a run queue and decides whether to preempt. Whether a mutex was unlocked, a timer fired, a pipe got data or an eventfd was written, the waker ends up here.

```mermaid
flowchart LR
    A["Event: I/O done,<br/>timer, unlock,<br/>eventfd write"] --> B["try_to_wake_up(p)"]
    B --> C["select_task_rq():<br/>previous CPU, idle CPU<br/>sharing its cache, or most<br/>energy-efficient CPU"]
    C --> D["Enqueue on that<br/>CPU's run queue<br/>(IPI if remote)"]
    D --> E{"Preempt the<br/>current task?"}
    E -- "no" --> G["p waits<br/>its turn"]
    E -- "yes" --> F["Set<br/>TIF_NEED_RESCHED"]
    F --> H["Next preemption<br/>point: schedule()<br/>switches to p"]
```

*Figure 6.5: scheduling latency is the sum of these steps. The long pole is usually the last arrow: how long until the target CPU reaches a preemption point.*

- **`select_task_rq()`** asks the waking task's scheduling class to choose a CPU. For fair tasks it prefers the previous CPU (warm cache), or an idle CPU that shares a cache with it, or, on big.LITTLE phones, the energy-aware choice of section 6.9.
- **Wakeup preemption rules.** A real-time task always preempts a fair one, because its class comes first. Between two fair tasks, EEVDF preempts if the woken task is eligible and has an earlier virtual deadline than the running one.
- **How you'd measure it:** `perf sched record` followed by `perf sched latency` reports per-task wakeup delays. The bcc/bpftrace tool `runqlat` draws a histogram of time spent runnable but waiting. In a trace, the gap between a task's `sched_wakeup` event and the `sched_switch` that puts it on a CPU is its wakeup latency.

**The VMM bridge.** Every irqfd and ioeventfd you wire up ends here. A guest's write to a virtio notify address signals an ioeventfd, which is an eventfd, and writing an eventfd calls `try_to_wake_up()` on whatever thread is waiting on it: your device thread or a **vhost** kernel worker. Device latency in a VM is mostly this path.

## 6.6 Load balancing

### The concept

**What it is.** **Load balancing** is moving runnable threads between CPUs' run queues so that no CPU sits idle while another has threads waiting.

**Why it exists.** Per-CPU queues (section 6.2) drift out of balance, because threads block, wake and exit at different rates and their demand changes over time. One CPU can end up with three runnable threads while another is idle, which wastes capacity and adds latency.

**The trade-off is cache warmth.** Moving a thread to another CPU throws away the data it had in that CPU's caches, and it has to refetch it from memory. So balancing is eager between nearby CPUs that share a cache (moving is cheap) and reluctant across distant ones in another cluster or another memory node (moving is expensive).

There are two styles. With **pull**, an idle or lightly loaded CPU takes work from a busy one. With **push**, a busy CPU hands work off. Hardware topology shapes both.

### In Linux

**Scheduling domains** are the levels of CPU grouping Linux balances across, built at boot to mirror the hardware: SMT siblings (two hardware threads on one core), then a cluster of cores sharing an L2 cache, then the whole chip (then memory nodes on large servers).

- **Periodic balancing.** On the tick, each CPU checks its domains, smallest first. If another group in the domain is busier, it pulls tasks from the busiest CPU in that group. Bigger domains are balanced less often, because moving a task across them costs more cache warmth.
- **Newly idle balancing.** A CPU that is about to go idle first tries to pull work, because an idle CPU next to a queue of waiting tasks is pure waste.
- **Idle CPUs with the tick stopped.** An idle CPU may turn its tick off to save power (section 6.11), so it can't balance itself. One busy CPU does it on behalf of the idle ones (**nohz idle balance**).
- **Misfit tasks.** On big.LITTLE phones, a task whose utilization is too big for the little core it is on is a "misfit" and is actively moved to a big core, because no amount of waiting will make it fit.
- **Cache-hot tasks** (ones that ran very recently) are skipped, because their data is most likely still in the old CPU's cache and moving them would throw it away. Affinity is always respected.
- **Real-time tasks** are balanced separately by push/pull: a real-time task that can't run on its CPU because a higher-priority one is there is pushed to a CPU running something lower-priority, because a real-time task should never wait while a lower priority runs somewhere.

## 6.7 Priority inversion and priority inheritance

### The concept

**What it is.** **Priority inversion** is a high-priority thread H effectively waiting for a lower-priority thread M, even though H and M share nothing.

**How it happens, step by step.** Three threads share one CPU: H (high), M (medium) and L (low). H and L both use one lock; M uses no lock.

1. L takes the lock.
2. H wakes, preempts L and tries to take the lock. It is held, so H blocks.
3. M wakes. M outranks L, so M runs, and L, which holds the lock, can't run.
4. H now waits until M finishes and L can finish its critical section. How long that is depends on M, which has nothing to do with the lock, so H's delay is unbounded.

The famous case is the 1997 Mars Pathfinder lander, which kept resetting because a high-priority task was blocked this way and a watchdog timer (a timer that resets the system if the software stops checking in on time) fired. The fix was turning on priority inheritance for one mutex in its RTOS (VxWorks).

![Figure 6.6: priority inversion without and with priority inheritance](../figures/fig-6-2-priority-inversion.svg)

*Figure 6.6: inheritance bounds H's wait to the length of L's critical section.*

**Two fixes:**

- **Priority inheritance (PI).** While H is blocked on a lock, the holder L runs at H's priority, so M can't preempt it. L finishes its critical section quickly, unlocks and drops back to low priority, and H runs. The boost has to follow chains: if L is itself blocked on a second lock, that lock's holder is boosted too.
- **Priority ceiling.** Each lock has a ceiling, the highest priority of any thread that uses it. Whoever takes the lock runs at the ceiling at once, so no thread that could want the lock can preempt the holder. It is simpler to analyse, but you must know every user of the lock in advance, which is easy in a small RTOS and hard in a general-purpose OS.

Or avoid the shared lock altogether, for example with a lock-free queue between the high- and low-priority threads.

**How you'd notice it.** A high-priority thread misses deadlines only when unrelated medium-priority work is busy. In a trace, you'd see it blocked on a lock while the holder is runnable but not running.

### In Linux

- **`struct rt_mutex`** is the kernel's mutex that implements priority inheritance, including chains. It is used where inversion matters, and it is the building block for the user-space version.
- **PI futexes** give user space the same thing. A futex is the kernel half of a user-space lock: the kernel is involved only when a thread has to wait. You get a PI one with `pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT)`. POSIX also offers a priority ceiling (`PTHREAD_PRIO_PROTECT`), which glibc implements in user space rather than with PI futexes.
- **Under PREEMPT_RT**, most kernel spinlocks become rt_mutex-based sleeping locks, so priority inheritance covers kernel locks too.
- Nice to know: **proxy execution** (driven largely by Google for Android) generalises the idea to ordinary mutexes and fair tasks: the blocked waiter lends its place in the scheduler to the lock holder, which runs in its stead. A first step, limited to tasks on the same run queue, landed in 2025 behind `CONFIG_SCHED_PROXY_EXEC`; moving the donation across CPUs is still being worked on ([LWN](https://lwn.net/Articles/1030842/)).

**Interview angle:** "Your audio thread glitches only when a background download runs. Why?" Look for a lock the audio thread shares with a normal-priority thread: classic inversion. Fix it with a PI mutex, or remove the shared lock (lock-free queue).

## 6.8 Load tracking and CPU frequency

### The concept

**What it is.** **DVFS** (dynamic voltage and frequency scaling) is changing how fast a CPU core is clocked while the system runs. Someone has to choose the frequency many times a second.

**Why it exists.** Power grows with frequency times voltage squared, and a lower frequency allows a lower voltage, so running slower saves much more power than it loses speed (Chapter 7). A phone wants each core as slow as possible while still finishing its work on time.

**What the choice needs.** The best input is how busy the CPU *will* be. Old frequency governors sampled CPU load on a timer, which was slow (they reacted one sampling period late) and blind to which thread caused the load. The modern approach puts the estimate in the scheduler: it tracks each thread's recent CPU demand, so when a busy thread lands on a CPU, the frequency can rise at once.

**The trade-off to name.** Averaging demand over a long window is stable but slow to react. A short window reacts fast but jitters. Phones add explicit boosts on touch input, because the first frames after a touch can't wait for an average to ramp up.

### In Linux

**PELT** (per-entity load tracking) is how the scheduler estimates each task's demand. It keeps a decaying average of how much of the time the task was running, where each millisecond of history counts a little less than the one after it, so that a period 32 ms ago counts half as much as now (a half-life of about 32 ms). The result is the task's **utilization**, on a 0–1024 scale where 1024 means "always running on the fastest CPU at its top frequency". The same task therefore shows a higher utilization on a little core, because it needs a bigger fraction of that slower core.

**Following one example.** A thread that was idle starts running flat out at t = 0. Its true need is 1024, but its utilization climbs as 1024 × (1 − ½^(t / 32 ms)): about 512 after 32 ms, 768 after 64 ms, 896 after 96 ms.

**schedutil** is the cpufreq governor (the policy module that picks the frequency) that reads these utilization numbers straight from the scheduler. For fair tasks it requests f = 1.25 × f_max × util / 1024. For real-time tasks it requests the maximum frequency, because their latency matters more than their power ([docs](https://docs.kernel.org/admin-guide/pm/cpufreq.html)).

- **Why 1.25.** It leaves 25% headroom. With f_max = 2.0 GHz and util = 400, schedutil asks for 1.25 × 2.0 × 400 / 1024 ≈ 0.98 GHz. At that speed, work that would fill 400/1024 of a 2.0 GHz CPU fills (400 / 1024) × (2.0 / 0.98) ≈ 80% of the slower one. So a CPU settles at about 80% busy, with room for a spike before PELT catches up.
- **I/O-wait boost.** A task that just woke from waiting on I/O gets a temporary frequency boost, because tasks that alternate between short computation and I/O never run long enough for PELT to notice them.
- **How you'd see it:** `/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor` names the governor, and `scaling_cur_freq` shows the current frequency.

![Figure 6.7: PELT utilization ramp and the frequency schedutil requests](../figures/fig-6-3-pelt-ramp.svg)

*Figure 6.7: a thread that suddenly needs the whole CPU is believed only gradually. Because of the 1.25 headroom, the requested frequency hits the top when utilization reaches 1024 / 1.25 ≈ 819, about 74 ms after the thread started: four or five 60 Hz frames late.*

The weakness to name: PELT ramps over tens of milliseconds, so the first frames after a touch can run at a low frequency. Devices compensate by boosting with uclamp when input arrives (section 6.10).

## 6.9 Energy-aware scheduling on big.LITTLE

### The concept

**What it is.** **big.LITTLE** (or "heterogeneous") chips mix **big** cores, which are fast and power-hungry, with **little** cores, which are slow and efficient, and sometimes a middle tier. **Energy-aware placement** is choosing, for each thread, the core that can finish its work in time for the least energy.

**Why it exists.** The same work costs very different energy depending on where it runs. A little core running a light thread may use a fraction of the energy a big core would, while a heavy thread on a little core would miss its frame. Spreading threads evenly, as on a server, would waste battery.

**What it needs.** The scheduler needs an **energy model** (the power cost of each core type at each frequency) and an estimate of each thread's demand (section 6.8). Then, at wakeup, it can ask: "if I put this thread on core X, what frequency would X need, and how much power would the whole chip draw?"

**When it stops applying.** When the system is nearly saturated, there is no spare capacity to be clever with, and the priority is getting the work done at all, so the scheduler spreads work for throughput instead. Apple's chips make the same decision with QoS classes and a closed-loop performance controller; Android and Linux use EAS.

### In Linux

- **Capacity.** Each core has a **capacity**: how much work it does at its top frequency, where the biggest core is 1024 and a little core might be a few hundred. On arm64 you can read it in `/sys/devices/system/cpu/cpuN/cpu_capacity`.
- **Performance domain.** CPUs that share one clock (so they must all run at the same frequency) form a **performance domain**. This matters because putting a task on one CPU may raise the frequency, and the power, of every CPU in its domain.
- **EAS** (energy-aware scheduling) uses the **energy model** (power cost at each frequency for each performance domain) to place each waking fair task where the total energy is lowest ([docs](https://docs.kernel.org/scheduler/sched-energy.html)).

```mermaid
flowchart LR
    W["Fair task<br/>wakes"] --> O{"Over-utilized?<br/>(any CPU above<br/>~80% of capacity)"}
    O -- "yes" --> LB["Skip EAS:<br/>spread for<br/>performance"]
    O -- "no" --> FIT["Per performance<br/>domain: CPU with most<br/>spare capacity that<br/>fits the task"]
    FIT --> E["Estimate total<br/>energy for each<br/>candidate"]
    E --> PICK{"Cheaper than<br/>previous CPU?"}
    PICK -- "yes" --> MV["Move there<br/>(often a<br/>little core)"]
    PICK -- "no" --> ST["Stay on<br/>previous CPU"]
```

*Figure 6.8: EAS is a decision made when a task wakes. It assumes spare capacity exists; once any CPU is over-utilized it steps aside and ordinary load balancing takes over.*

**Following the docs' worked example.** For one waking task, EAS estimates the energy of the whole system for each candidate: moving the task to CPU1 costs 1364 units, staying on CPU0 costs 1437, and moving to a big core costs 1485. CPU1 wins, even though it isn't the fastest, because the task fits there and its domain can stay at a low frequency.

- **`find_energy_efficient_cpu()`** is the EAS placement function, called from the fair class's wakeup path (`select_task_rq()` from section 6.5). It is the place to start reading.
- **Fitting.** A task "fits" a CPU if its utilization, plus a margin of roughly 20%, is below that CPU's capacity. The margin is there so the task doesn't run the CPU flat out with no room to grow. A task that outgrows a little core becomes a **misfit** and is moved up (section 6.6).
- **Requirements:** cores with different capacities, an energy model, the schedutil governor, and frequency-invariant load tracking (utilization measured in a way that doesn't change when the frequency does). EAS is not supported on CPUs with SMT (two hardware threads per core). Arm's phone cores don't use SMT, so on phones this doesn't bite.

## 6.10 Hints from user space: uclamp and cgroups

### The concept

**What it is.** A **scheduling hint** is information the platform passes to the scheduler about which work matters, because the kernel sees CPU usage but doesn't know which app the user is looking at.

**Why it exists.** Heuristics guess late and sometimes wrong. The window manager knows exactly when an app comes to the front and when a touch starts, so telling the scheduler is both faster and more accurate.

Two kinds of hint exist:

- **Boosts and caps.** "Treat this thread as at least this demanding" (so it gets a fast core and a high frequency, for the UI thread), or "at most this demanding" (so background sync stays on little cores).
- **Group shares and quotas.** The foreground app's group gets a large share of the CPU when there is contention; a background group gets a small share or a hard limit.

iOS does this with QoS classes set by apps and the system. Android does it by moving apps between groups as they come to the foreground and go to the background.

### In Linux

**uclamp** (utilization clamping) sets a floor and a ceiling on the utilization the scheduler *assumes* for a task, without changing how the task actually runs:

- **`uclamp.min`** means "treat me as at least this busy". schedutil then picks a higher frequency, and EAS picks a bigger core. It is used to boost the foreground app, the UI thread or the touch-handling path, and it removes the ramp delay of Figure 6.7, because the assumed utilization starts high instead of climbing from zero.
- **`uclamp.max`** means "treat me as at most this busy". It keeps background work on little cores at low frequency even if it runs flat out.
- You set it per task with `sched_setattr()`, or per group with `cpu.uclamp.min` / `cpu.uclamp.max` (in percent).

A **cgroup** (control group) is a kernel object that groups processes so limits apply to all of them together. The cgroup v2 CPU files ([docs](https://docs.kernel.org/admin-guide/cgroup-v2.html)) are:

- **`cpu.weight`** (1–10000, default 100): the group's proportional share when CPUs are contended. It costs nothing when the CPU is idle, because a share only matters when there is something to share.
- **`cpu.max`** ("quota period", default `max 100000`): a hard cap. `50000 100000` means 50 ms of CPU per 100 ms period, which is half a CPU.
- **`cpu.pressure`**: the group's CPU **PSI** (pressure stall information), the share of recent time in which at least one of its tasks was runnable but waiting for a CPU. The system-wide figure is `/proc/pressure/cpu`. A rising "some" average tells you threads are queuing for CPU before users notice it as jank.

**The `cpu.max` gotcha, worked through.** A group with `cpu.max = 50000 100000` has 4 threads that all become busy at the start of a period. Together they burn 4 ms of quota per 1 ms of wall time, so the 50 ms quota is gone after 50 / 4 = 12.5 ms. The whole group is then **throttled** (not allowed to run) for the remaining 87.5 ms of the period. To a user, that is a regular 87 ms freeze that looks like a hang, even though the average is only half a CPU. `cpu.stat` counts it in `nr_throttled` and `throttled_usec`. The fix is a larger quota or `cpu.weight` instead.

**Device pattern.** The foreground app's group gets a high `cpu.weight` and a `uclamp.min` boost; the background group gets a low weight and a `uclamp.max` cap. Android does this through its **task profiles** (`task_profiles.json`): named profiles that move a process between cgroups and set attributes such as `cpu.uclamp.min`, `cpu.uclamp.max` and the Android-only `cpu.uclamp.latency_sensitive` as apps change state.

## 6.11 Idle states

When a CPU has nothing to run, it doesn't just spin: it enters an **idle state**, a low-power mode where parts of the core are clocked down or switched off. Deeper states save more power but take longer to wake from, and entering them costs energy, so a deep state only pays off if the CPU will stay idle longer than a "break-even" time. Linux's **cpuidle** governor predicts how long the CPU will be idle and picks the deepest state whose wake-up latency and break-even time fit that prediction. With **NO_HZ** (the "tickless" option), an idle CPU also stops its periodic tick, because waking up every 4 ms just to find nothing to do would waste power. Chapter 7 covers this in depth.

## 6.12 Worked example: a glitch-free audio thread

An audio callback that runs every 10 ms and misses its deadline once is an audible click. The checklist (the concepts apply to any OS; the Linux calls are in brackets), with the reason for each:

1. **Run it with a real-time policy** (`SCHED_FIFO`) at a moderate priority, below critical kernel threads. Then no fair task can delay it (section 6.3), but it can't starve the kernel threads that, for example, service the audio hardware's interrupts.
2. **Lock and pre-fault its memory** (`mlockall()`), so it never takes a page fault. A fault that has to read from storage takes milliseconds (Chapter 1), which is most of the 10 ms budget.
3. **Inside the callback: no allocation, no blocking I/O, no lock shared with a normal-priority thread.** Each of these can make it wait on something it doesn't control: the allocator's lock, the disk, or a low-priority lock holder.
4. **Where a lock is unavoidable, use a priority-inheritance mutex**, so a low-priority holder is boosted instead of being preempted (section 6.7).
5. **Keep heavy interrupt load off its CPU** (IRQ affinity), because a hardware interrupt handler runs before any thread, including a real-time one, so a CPU busy with interrupts delays it.
6. **On the kernel side, a fully preemptible kernel** (PREEMPT_RT) bounds how long kernel code can delay it, because almost all kernel code becomes preemptible (section 6.1).
7. **Measure worst-case wakeup latency under load** (`cyclictest`), not the average, because one late wakeup is a click even if the other thousand were on time.

How to talk about this as a VMM engineer: "I've tuned vCPU and I/O threads: pinning them, isolating CPUs, setting priorities for the device thread, and weighing halt-polling against wakeup latency. A phone has the same problem with its UI and audio threads, plus two extra knobs servers don't use much: frequency (schedutil and uclamp) and core type (EAS)."

## Self-test

1. Cooperative vs. preemptive scheduling: what's the difference, and what does kernel preemption add?
   <details><summary>Answer</summary>Cooperative switches only when a thread blocks or yields; preemptive can take the CPU away on a tick or a more urgent wakeup. Kernel preemption also allows switching while a thread is executing kernel code, not just at return to user space, which bounds latency.</details>
2. On which four occasions does the scheduler run?
   <details><summary>Answer</summary>The current thread blocks; a wakeup should preempt it; the tick finds its slice used up; it changes priority/affinity or yields. In the preemption cases the switch happens at the next preemption point after the need-resched flag (TIF_NEED_RESCHED in Linux) is set.</details>
3. Why doesn't the kernel switch threads the instant a more urgent one wakes up?
   <details><summary>Answer</summary>The running code may be halfway through updating shared data or holding a spinlock others are waiting on. So the waker only sets a flag (and sends an IPI if remote), and the switch happens at the next preemption point, where it is known to be safe.</details>
4. What is a preemption point? Name three.
   <details><summary>Answer</summary>A place where the kernel checks the need-resched flag and may switch: return to user space, exit from an interrupt, preempt_enable() (and cond_resched() in voluntary mode).</details>
5. One global run queue or one per CPU? Trade-offs.
   <details><summary>Answer</summary>Global: perfect balance, but one contended lock and threads lose cache warmth. Per-CPU: no shared lock and good locality, but needs wakeup placement and load balancing to stay even.</details>
6. Why does MLFQ favour interactive threads, and what's its weakness?
   <details><summary>Answer</summary>Threads that block before using their slice stay at high priority; CPU hogs sink. It's heuristic: a thread can game it by blocking just before its slice ends, and it guesses rather than being told what's latency-sensitive.</details>
7. Thread A has weight 2 and B weight 1, both always runnable. With virtual time, how is the CPU split and why?
   <details><summary>Answer</summary>2 : 1. A's virtual clock advances at half speed, so it must run twice as long as B to keep the clocks level, and the scheduler always runs whichever clock is behind.</details>
8. List the Linux scheduling classes in priority order.
   <details><summary>Answer</summary>stop, deadline, real-time (FIFO/RR), fair (EEVDF), ext (BPF), idle.</details>
9. Which task does EEVDF pick?
   <details><summary>Answer</summary>Among eligible tasks (lag ≥ 0, i.e. vruntime ≤ the average V), the one with the earliest virtual deadline (vruntime + slice scaled by weight).</details>
10. How does a task get lower latency without more CPU, and what does it cost?
    <details><summary>Answer</summary>Request a shorter slice (sched_setattr, sched_runtime): an earlier deadline means it's picked sooner, but each turn is shorter so its share is unchanged. The cost is more frequent preemption and context switches.</details>
11. Walk the path from an eventfd write to the waiting thread running.
    <details><summary>Answer</summary>eventfd write → try_to_wake_up → select_task_rq picks a CPU → enqueue (IPI if remote) → wakeup-preemption check sets TIF_NEED_RESCHED → next preemption point on that CPU → schedule() switches to it.</details>
12. Explain priority inversion, and compare inheritance with a priority ceiling.
    <details><summary>Answer</summary>High waits on a lock held by Low; Medium preempts Low, so High waits on Medium indefinitely. Inheritance boosts Low to High's priority only while High is blocked on it (rt_mutex, PI futexes). A ceiling raises any holder to the lock's preset ceiling as soon as it takes the lock: simpler to analyse, but needs every user known in advance.</details>
13. Why does schedutil multiply by 1.25, and what's the side effect when a thread suddenly gets busy?
    <details><summary>Answer</summary>Headroom: the CPU ends up about 80% utilized at the chosen frequency, leaving room for spikes. But PELT utilization ramps with a ~32 ms half-life, so a thread that suddenly needs the whole CPU only gets the top frequency after roughly 74 ms; uclamp.min boosts on touch avoid that wait.</details>
14. Why does energy-aware placement switch off when the system is busy, and what takes over in Linux?
    <details><summary>Answer</summary>It assumes spare capacity exists; once any CPU is over-utilized (above ~80% of capacity) the priority is throughput, so normal load balancing and placement take over.</details>
15. What does `uclamp.min` change, and what doesn't it change?
    <details><summary>Answer</summary>It raises the utilization the scheduler assumes, so schedutil picks a higher frequency and EAS a bigger core. It doesn't give the task more CPU time or a higher priority.</details>
16. `cpu.max` is `50000 100000`, the group has 4 busy threads, and the app freezes every 100 ms. Why?
    <details><summary>Answer</summary>4 threads burn the 50 ms quota in 12.5 ms of wall time, then the whole group is throttled for the remaining 87.5 ms of each period (CFS bandwidth throttling; visible in cpu.stat nr_throttled). Raise the quota, or use cpu.weight instead.</details>
17. A `SCHED_FIFO` thread spins forever. What happens?
    <details><summary>Answer</summary>Fair tasks still get about 50 ms per second: RT throttling on older kernels, the fair server since 6.12. Real-time tasks of lower priority on that CPU starve.</details>
