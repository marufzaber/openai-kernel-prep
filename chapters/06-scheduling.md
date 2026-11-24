# Chapter 6: Scheduling

> **Why it matters:** On a device the scheduler decides the two things users notice: whether a frame or audio buffer meets its deadline, and how long the battery lasts. Both roles ask "what happens between a wakeup and the task running?", EEVDF at whiteboard level, priority inversion, and how a big.LITTLE phone picks a core and a frequency.

## At a glance

- **The scheduler decides which runnable task runs on each CPU, and for how long.** It runs when a task blocks, when one wakes up, on the periodic tick, and when a preempted task's CPU reaches a **preemption point**.
- **Preemption is two steps:** set a "need resched" flag, then switch at the next safe point (return to user space, interrupt exit, `preempt_enable()`). The preemption model decides how soon that point comes.
- **Every CPU has its own runqueue.** A CPU only picks from its own queue; tasks move between queues at wakeup (placement) and by load balancing.
- **Classes in strict order:** stop > deadline > real-time (`SCHED_FIFO`/`SCHED_RR`, priorities 1–99) > fair (normal tasks, EEVDF) > ext (BPF) > idle. A lower class runs only when every higher one is empty.
- **EEVDF** (the fair scheduler since 6.6): each task has a virtual runtime; it is **eligible** if it hasn't had more than its share (lag ≥ 0); among eligible tasks, run the one with the **earliest virtual deadline** (vruntime + slice). A shorter slice means lower latency, not more CPU.
- **Wakeup path:** `try_to_wake_up()` → pick a CPU → enqueue → should it preempt the current task? → switch at the next preemption point. Wakeup-to-running is **scheduling latency**.
- **Load balancing** pulls tasks from the busiest CPU to idle ones, inside a hierarchy of **scheduling domains** (SMT siblings, cluster, whole chip).
- **Priority inversion:** a high-priority task waits on a lock held by a low one, which a medium one keeps preempting. Fix: **priority inheritance** (`rt_mutex`, PI futexes): boost the lock holder.
- **PELT + schedutil:** the scheduler tracks each task's utilization (decaying average, ~32 ms half-life) and asks cpufreq for `1.25 × max_freq × util`. That 25% headroom means ~80% busy.
- **EAS** (energy-aware scheduling) places each waking task on the CPU where total energy is lowest, using an energy model of big and little cores, unless the system is over-utilized.
- **uclamp** tells the scheduler to treat a task or group as at least / at most a given utilization: boost the foreground app, cap background work. **cgroup** `cpu.weight` shares CPU; `cpu.max` sets a hard quota.

```mermaid
flowchart LR
    W["Task wakes<br/>(I/O done, timer, eventfd)"] --> P["Pick a CPU<br/>(EAS on big.LITTLE)"]
    P --> Q["Enqueue on that<br/>CPU's runqueue"]
    Q --> C["Pick next: highest class,<br/>then EEVDF within fair"]
    C --> R["Runs; PELT tracks<br/>its utilization"]
    R --> F["schedutil sets<br/>CPU frequency"]
    R --> B["Load balancer may<br/>move it later"]
```

*Figure 6.1. The chapter in one line: where a task runs, when it runs, and how fast that CPU is clocked are three separate decisions that feed each other.*

## 6.1 What the scheduler decides, and when

A **task** is the kernel's unit of scheduling: one thread. `struct task_struct` (the kernel's per-thread descriptor: state, priority, CPU, memory, files). A process is a group of tasks sharing an address space.

At any moment a task is in one of a few states:

```mermaid
stateDiagram-v2
    [*] --> Runnable: fork / clone
    Runnable --> Running: picked by schedule()
    Running --> Runnable: preempted<br/>(slice over, higher-priority wakeup)
    Running --> Sleeping: blocks<br/>(I/O, lock, futex, sleep)
    Sleeping --> Runnable: woken<br/>(try_to_wake_up)
    Running --> Zombie: exit()
    Zombie --> [*]: parent wait() reaps it
```

*Figure 6.2. Linux calls both Running and Runnable `TASK_RUNNING`; the difference is only whether it's on a CPU right now. Sleeping is `TASK_INTERRUPTIBLE` (signals wake it) or `TASK_UNINTERRUPTIBLE` (the "D" state in `ps`).*

`schedule()` (the core function that picks the next task and context-switches to it) runs on four occasions:

1. **The current task blocks.** It sets its state to sleeping and calls `schedule()` itself. This is voluntary.
2. **A task wakes up** and should run before the current one (wakeup preemption).
3. **The periodic tick** (every 1–10 ms: `CONFIG_HZ` is 1000 to 100; Android commonly uses 250, i.e. 4 ms) finds the current task has used up its slice.
4. A task changes its own priority or affinity, or yields.

**How preemption works.** In cases 2 and 3 the scheduler doesn't switch on the spot. It sets `TIF_NEED_RESCHED` (a per-task "please reschedule me" flag) on the running task (sending an IPI if that task is on another CPU). The switch happens at the next **preemption point**: return to user space, exit from an interrupt, or `preempt_enable()` (re-enables preemption after a section where it was disabled; if the flag is set, it calls `schedule()`).

How soon a preemption point arrives in kernel code depends on the build's **preemption model**:

| Model | Kernel code is preempted | Typical use |
| --- | --- | --- |
| None | Only when it blocks or returns to user space | Throughput servers |
| Voluntary | Also at explicit `cond_resched()` / `might_sleep()` points | Older desktop default |
| Full | Anywhere outside spinlocks and preempt-off sections | Desktop, mobile |
| Lazy (6.13) | Fair tasks at the next tick; RT and deadline tasks immediately | A simpler middle ground |
| RT (mainline in 6.12) | Almost anywhere; most spinlocks sleep, IRQ handlers are threads | Bounded worst-case latency |

**The VMM bridge.** A vCPU thread is an ordinary task. Inside `KVM_RUN`, KVM loops "enter guest, handle exit, re-enter". Before re-entering it checks the need-resched flag and calls `schedule()` if set, so the host tick interrupting the guest is a preemption point too. When the guest executes `HLT`, KVM puts the vCPU thread to sleep (after optional halt-polling) until an interrupt is injected.

## 6.2 Per-CPU runqueues

`struct rq` (one per CPU: the runqueue, holding that CPU's runnable tasks, split into one sub-queue per class, plus its own lock).

- Each CPU only ever picks from its own runqueue. That avoids a global lock and keeps tasks on CPUs whose caches are warm.
- A task moves to another CPU's runqueue at only two moments: when it wakes up (Section 6.4 picks a CPU) and when the load balancer migrates it (Section 6.5).
- **Affinity** (`sched_setaffinity()`, cpusets) restricts which runqueues a task may use.

## 6.3 Scheduling classes

A **scheduling class** is a pluggable policy with its own queue and rules. `pick_next_task()` (the class iterator inside `schedule()`) asks each class in order and runs the first task offered.

```mermaid
flowchart LR
    S["stop<br/>(migration, hotplug)"] --> D["deadline<br/>SCHED_DEADLINE"]
    D --> R["real-time<br/>SCHED_FIFO / SCHED_RR"]
    R --> F["fair (EEVDF)<br/>SCHED_NORMAL / BATCH / IDLE"]
    F --> X["ext<br/>SCHED_EXT (BPF)"]
    X --> I["idle<br/>(per-CPU idle task)"]
```

*Figure 6.3. Strict priority from left to right: a runnable real-time task always beats every fair task.*

| Class | Policies | Picks by | Used for |
| --- | --- | --- | --- |
| Stop | none | Always first | Internal: CPU hotplug, forced migration |
| Deadline | `SCHED_DEADLINE` | Earliest deadline first, with declared runtime/deadline/period | Periodic work with guaranteed CPU (rare on devices) |
| Real-time | `SCHED_FIFO`, `SCHED_RR` | Fixed priority 1–99; FIFO runs until it blocks, RR round-robins equal priorities | Audio, input, display threads |
| Fair | `SCHED_NORMAL`, `SCHED_BATCH`, `SCHED_IDLE` | EEVDF, weighted by nice | Everything else |
| Ext | `SCHED_EXT` | A BPF program (6.12) | Custom policies loaded at run time |
| Idle | none | Only when nothing else | Puts the CPU into an idle state |

**Starvation guard.** A runaway real-time thread can't lock the machine: fair tasks keep a small share, by default 50 ms of every second. Older kernels enforce this with **RT throttling** (`sched_rt_runtime_us` = 950 000 of a 1 s period); newer ones with a deadline-class **fair server** that reserves that time for fair tasks ([docs](https://docs.kernel.org/scheduler/sched-rt-group.html)).

## 6.4 The fair class: EEVDF

The fair class shares CPU in proportion to **weight**. Nice 0 is weight 1024; each nice step changes weight by about 1.25×, which shifts CPU share by about 10%.

**Virtual runtime (vruntime)** is a task's CPU time scaled by its weight: a nice-0 task's vruntime advances at wall-clock speed, a heavier task's more slowly. Fairness means keeping everyone's vruntime level. Let **V** be the weighted average vruntime of the runnable tasks.

EEVDF ("earliest eligible virtual deadline first") replaced CFS starting in 6.6 ([docs](https://docs.kernel.org/scheduler/sched-eevdf.html)). Four ideas:

1. **Lag** = the CPU a task was owed minus what it got, proportional to V − vruntime. Positive lag: it's owed time.
2. **Eligible** = lag ≥ 0 (vruntime ≤ V). A task that has run ahead of its share must wait.
3. **Virtual deadline** = vruntime + slice / weight. A task's **slice** is how long it wants to run per turn (default roughly 0.75–3 ms, scaled with CPU count).
4. **Pick:** among eligible tasks, the earliest virtual deadline.

![Figure 6.4: EEVDF timeline with a 3 ms-slice task and a 1 ms-slice task](../figures/fig-6-1-eevdf-timeline.svg)

*Figure 6.4. Equal weight means equal CPU (6 ms each per 12 ms). The short slice buys B an early deadline, so it never waits long; it doesn't buy B more CPU.*

**Why this design.** It separates *how much* CPU (weight) from *how soon* (slice). A latency-sensitive task asks for a shorter slice with `sched_setattr()` (the syscall for setting any scheduling policy and its parameters; for fair tasks the `sched_runtime` field is the requested slice). CFS had only weight, plus wakeup heuristics that tried to guess which tasks were interactive.

**Sleeping doesn't erase debt.** A task that goes to sleep with negative lag (it ran ahead) stays on the runqueue, marked for deferred dequeue, until its lag decays back to zero. So it can't nap briefly to wipe its debt and jump the queue.

**Interview angle:** "How does a task get lower latency without getting more CPU?" A shorter slice gives an earlier deadline, so it's picked sooner; but it runs for less time per pick, so its total share is unchanged.

## 6.5 From wakeup to running

`try_to_wake_up()` (the function behind every wakeup: puts a sleeping task back on a runqueue) does this:

```mermaid
flowchart LR
    A["Event: I/O done,<br/>timer, unlock,<br/>eventfd write"] --> B["try_to_wake_up(p)"]
    B --> C["select_task_rq():<br/>prev CPU, idle<br/>sibling, or EAS"]
    C --> D["Enqueue on that<br/>CPU's runqueue<br/>(IPI if remote)"]
    D --> E{"Preempt the<br/>current task?"}
    E -- "no" --> G["p waits<br/>its turn"]
    E -- "yes" --> F["Set<br/>TIF_NEED_RESCHED"]
    F --> H["Next preemption<br/>point: schedule()<br/>switches to p"]
```

*Figure 6.5. Scheduling latency = the sum of these steps. The long pole is usually the last arrow: how long until the target CPU reaches a preemption point.*

- `select_task_rq()` (asks the task's class to choose a CPU; for fair tasks it prefers the previous CPU for cache warmth, or an idle CPU sharing its cache, or the EAS pick).
- Wakeup preemption: an RT task always preempts a fair one. Between fair tasks, EEVDF preempts if the woken task is eligible and has an earlier deadline.
- **Measure it** with `perf sched latency`, `runqlat` (bcc/bpftrace), or the `sched_wakeup` → `sched_switch` tracepoints.

**The VMM bridge.** Every irqfd/ioeventfd you wire up ends here. A guest's MMIO write signals an ioeventfd (an eventfd); writing an eventfd calls `try_to_wake_up()` on whatever thread waits on it: your device thread or a **vhost** kernel worker. Device latency in a VM is mostly this path.

## 6.6 Load balancing

Per-CPU runqueues drift out of balance, so the kernel periodically moves tasks. CPUs are grouped into **scheduling domains** that mirror the hardware: SMT siblings, then a cluster sharing an L2, then the whole package (then NUMA nodes on servers).

- **Periodic balancing:** from the tick, each CPU checks its domains, smallest first. If another group is busier, it **pulls** tasks from the busiest CPU in that group. Bigger domains are balanced less often, because migrating across them costs more cache warmth.
- **Newly idle balancing:** a CPU about to go idle first tries to pull work.
- **Idle CPUs with the tick stopped** are balanced on their behalf by one busy CPU (**nohz idle balance**).
- **Misfit tasks** (big.LITTLE): a task whose utilization is too big for a little core is actively moved to a big one.
- Balancing skips **cache-hot** tasks (ran very recently) and respects affinity.

## 6.7 Priority inversion and priority inheritance

**Priority inversion:** a high-priority task H waits for a lock held by a low-priority task L. A medium task M, which needs no lock, preempts L. Now H is effectively waiting on M, for as long as M runs.

![Figure 6.6: priority inversion without and with priority inheritance](../figures/fig-6-2-priority-inversion.svg)

*Figure 6.6. Inheritance bounds H's wait to L's critical section.*

**Priority inheritance (PI):** while H is blocked on a lock, the holder L runs at H's priority, so M can't preempt it. When L unlocks, it drops back.

- `struct rt_mutex` (the kernel mutex that implements priority inheritance, including chains: if L is itself blocked on another lock, the boost propagates to that holder).
- User space gets it through **PI futexes**: `pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT)`.
- Under PREEMPT_RT, most kernel spinlocks become rt_mutex-based sleeping locks, so PI covers the kernel too.
- Nice to know: **proxy execution** (driven largely by Android) generalises this to ordinary mutexes and fair tasks: the blocked task's scheduling context is used to run the lock holder.

**Interview angle:** "Your audio thread glitches only when a background download runs. Why?" Check for a lock shared with a normal-priority thread: classic inversion. Fix with a PI mutex, or remove the shared lock (lock-free queue).

## 6.8 Load tracking and CPU frequency

- **PELT** (per-entity load tracking) keeps a decaying average of how much each task runs, with a half-life of about 32 ms. Utilization is on a 0–1024 scale relative to the fastest CPU at its top frequency, so the same task shows higher utilization on a little core.
- **schedutil** is the cpufreq governor that reads these numbers straight from the scheduler. For fair tasks it requests `f = 1.25 × f_max × util / max`; for RT tasks it requests the maximum frequency ([docs](https://docs.kernel.org/admin-guide/pm/cpufreq.html)).
- The 1.25 factor leaves 25% headroom, so a CPU settles at about 80% busy at its chosen frequency.
- An **I/O-wait boost** raises frequency for tasks that just woke from I/O.

The weakness to name: PELT ramps over tens of milliseconds, so the first frames after a touch can run at a low frequency. Devices compensate by boosting with uclamp on input (Section 6.10).

## 6.9 Energy-aware scheduling on big.LITTLE

Phone chips mix **big** cores (fast, power-hungry) and **little** cores (slow, efficient), sometimes a middle tier. Each core has a **capacity** (the biggest = 1024; a little core might be a few hundred). CPUs that share a clock form a **performance domain**.

**EAS** uses an **energy model** (a table of power cost at each frequency for each performance domain) to place each waking task where total energy is lowest ([docs](https://docs.kernel.org/scheduler/sched-energy.html)).

```mermaid
flowchart LR
    W["Fair task<br/>wakes"] --> O{"Over-utilized?<br/>(a CPU > 80%)"}
    O -- "yes" --> LB["Skip EAS:<br/>spread for<br/>performance"]
    O -- "no" --> FIT["Per performance<br/>domain: CPU with most<br/>spare capacity that<br/>fits the task"]
    FIT --> E["Estimate total<br/>energy for each<br/>candidate"]
    E --> PICK{"Cheaper than<br/>previous CPU?"}
    PICK -- "yes" --> MV["Move there<br/>(often a<br/>little core)"]
    PICK -- "no" --> ST["Stay on<br/>previous CPU"]
```

*Figure 6.7. EAS is a wakeup-time decision. It assumes spare capacity exists; once any CPU is over-utilized it steps aside and ordinary load balancing takes over.*

- `find_energy_efficient_cpu()` (the EAS placement function, called from the fair class's wakeup path).
- The doc's worked example: moving a task to CPU1 costs 1364 units, staying on CPU0 costs 1437, moving to a big core costs 1485. CPU1 wins.
- A task "fits" a CPU if its utilization (with roughly 20% margin) is below that CPU's capacity. A task that outgrows a little core becomes a **misfit** and is migrated up.
- Requirements: asymmetric capacities, an energy model, schedutil, frequency-invariant load tracking. Not supported with SMT.

## 6.10 uclamp and cgroup CPU controls

**uclamp** (utilization clamping) sets a floor and a ceiling on the utilization the scheduler *assumes* for a task, without changing how it actually runs:

- `uclamp.min` = "treat me as at least this busy": schedutil picks a higher frequency, EAS picks a bigger core. Used to boost the foreground app, the UI thread, or the touch-handling path.
- `uclamp.max` = "treat me as at most this busy": keeps background work on little cores at low frequency.
- Set per task with `sched_setattr()`, or per group with `cpu.uclamp.min` / `cpu.uclamp.max` (in percent).

cgroup v2 CPU files ([docs](https://docs.kernel.org/admin-guide/cgroup-v2.html)):

- `cpu.weight` (1–10000, default 100): proportional share when CPUs are contended. Free when idle.
- `cpu.max` ("quota period", default `max 100000`): hard cap, e.g. `50000 100000` = half a CPU. Gotcha: a multi-threaded group can burn its quota early in the period and then sit **throttled** for the rest, a latency spike that looks like a hang.
- `cpu.pressure`: CPU PSI for the group (time runnable but waiting for a CPU).

**Device pattern:** foreground app group gets high `cpu.weight` and a `uclamp.min` boost; background group gets low weight and a `uclamp.max` cap. Android does exactly this through its cgroup/task-profile layer.

## 6.11 Idle states

- When a CPU has nothing to run, the **cpuidle** governor picks an idle state by comparing the predicted idle time with each state's exit latency and break-even residency.
- Deeper states save more power and take longer to wake from. A wrong guess wastes energy either way.
- **PM QoS** lets a driver or app cap the acceptable exit latency while it needs fast response.
- With **NO_HZ** (tickless idle), an idle CPU stops its periodic tick, so it can stay asleep longer.
- Every wakeup costs energy. Batch timers and align periodic work so the CPU sleeps in long stretches.

## 6.12 Worked example: a glitch-free audio thread

An audio callback that runs every 10 ms and misses once is an audible click. The checklist:

1. Run it as `SCHED_FIFO` at a moderate priority, below critical kernel threads.
2. Call `mlockall()` and pre-fault its memory, so it never takes a page fault (Chapter 1).
3. Inside the callback: no allocation, no blocking I/O, no lock shared with a normal-priority thread.
4. Where a lock is unavoidable, use a priority-inheritance mutex.
5. Keep heavy interrupt load off its CPU with IRQ affinity.
6. On the kernel side, PREEMPT_RT bounds how long the kernel can delay it.
7. Measure worst-case wakeup latency with `cyclictest` under load, not the average.

How to talk about this as a VMM engineer: "I've tuned vCPU and I/O threads: pinning, isolating CPUs, priorities for the device thread, and halt-polling versus wakeup latency. A phone has the same problem with the UI and audio threads, plus two extra knobs servers don't use much: frequency (schedutil and uclamp) and core type (EAS)."

## Self-test

1. What are the four occasions on which `schedule()` runs?
   <details><summary>Answer</summary>The current task blocks; a wakeup should preempt it; the tick finds its slice used up; it changes priority/affinity or yields. In the preemption cases the switch happens at the next preemption point after TIF_NEED_RESCHED is set.</details>
2. What is a preemption point? Name three.
   <details><summary>Answer</summary>A place where the kernel checks the need-resched flag and may switch: return to user space, exit from an interrupt, preempt_enable() (and cond_resched() in voluntary mode).</details>
3. List the scheduling classes in priority order.
   <details><summary>Answer</summary>stop, deadline, real-time (FIFO/RR), fair (EEVDF), ext (BPF), idle.</details>
4. Which task does EEVDF pick?
   <details><summary>Answer</summary>Among eligible tasks (lag ≥ 0, i.e. vruntime ≤ the average V), the one with the earliest virtual deadline (vruntime + slice/weight).</details>
5. How does a task get lower latency without more CPU?
   <details><summary>Answer</summary>Request a shorter slice (sched_setattr, sched_runtime): earlier deadline so it's picked sooner, but each turn is shorter so its share is unchanged.</details>
6. Walk the path from an eventfd write to the waiting thread running.
   <details><summary>Answer</summary>eventfd write → try_to_wake_up → select_task_rq picks a CPU → enqueue (IPI if remote) → wakeup-preemption check sets TIF_NEED_RESCHED → next preemption point on that CPU → schedule() switches to it.</details>
7. Explain priority inversion and how rt_mutex fixes it.
   <details><summary>Answer</summary>High waits on a lock held by Low; Medium preempts Low, so High waits on Medium indefinitely. Priority inheritance boosts Low to High's priority while High is blocked, so Medium can't preempt it.</details>
8. Why does schedutil multiply by 1.25?
   <details><summary>Answer</summary>Headroom: the CPU ends up about 80% utilized at the chosen frequency, leaving room for load spikes before PELT catches up.</details>
9. When does EAS switch off, and what takes over?
   <details><summary>Answer</summary>When any CPU is over-utilized (above ~80% of capacity). Normal load balancing and placement take over, because spare capacity can no longer be assumed.</details>
10. What does `uclamp.min` change, and what doesn't it change?
    <details><summary>Answer</summary>It raises the utilization the scheduler assumes, so schedutil picks a higher frequency and EAS a bigger core. It doesn't give the task more CPU time or a higher priority.</details>
11. `cpu.max` is `50000 100000` and the app stutters every 100 ms. Why?
    <details><summary>Answer</summary>Its threads burn the 50 ms quota early in each 100 ms period, then the whole group is throttled until the next period: CFS bandwidth throttling. Raise the quota, or use cpu.weight instead.</details>
12. A `SCHED_FIFO` thread spins forever. What happens?
    <details><summary>Answer</summary>Fair tasks still get about 50 ms per second: RT throttling on older kernels, the fair server on newer ones. Other RT tasks of lower priority on that CPU starve.</details>
