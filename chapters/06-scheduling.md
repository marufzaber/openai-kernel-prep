# Chapter 6: Scheduling

> **Why it matters:** On a device the scheduler decides the two things users notice: whether a frame or audio buffer meets its deadline, and how long the battery lasts. Both roles ask "what happens between a wakeup and the task running?", fair scheduling at whiteboard level, priority inversion, and how a phone with big and little cores picks a core and a frequency.

## At a glance

**The concepts (any OS):**

- **The scheduler decides which runnable thread runs on each CPU, and for how long.** It runs when a thread blocks, when one wakes up, on the periodic timer tick, and when a thread changes priority or yields.
- **Preemption is two steps:** mark "this CPU should reschedule", then switch at the next safe point (return to user space, interrupt exit, end of a non-preemptible section). How often such points occur in kernel code decides worst-case latency.
- **Per-CPU run queues** avoid a global lock and keep threads near their warm caches. Threads move between queues when they wake up (placement) and through load balancing.
- **Policies come in priority bands:** real-time threads (fixed priority, run until they block) always beat time-sharing threads. Every OS has this split: Windows (priorities 16–31 vs. 1–15), RTOSes (fixed priority only), Linux.
- **Fair scheduling** gives each thread CPU in proportion to its weight. The modern trick is **virtual time**: track how far each thread is ahead of or behind its fair share and run the one most owed. Separating *how much* CPU (weight) from *how soon* (latency) is the current design goal.
- **Wakeup latency** = pick a CPU + queue + decide whether to preempt + wait for the next preemption point. The last part is usually the long pole.
- **Priority inversion:** a high-priority thread waits on a lock held by a low one, which a medium one keeps preempting. Fix: **priority inheritance**, boost the lock holder. Mars Pathfinder's resets were this bug.
- **On a phone, three decisions are coupled:** which core type (big or little), what frequency, and which thread. The scheduler's estimate of each thread's CPU demand drives all three.
- **Hints from user space** (foreground app, UI thread) beat heuristics. iOS has QoS classes; Linux has utilization clamps and cgroups.

**In Linux:** the fair class is **EEVDF** (since 6.6); real-time is `SCHED_FIFO`/`SCHED_RR`; priority inheritance is `rt_mutex` and PI futexes; demand tracking is **PELT**, frequency is set by **schedutil**, core choice by **EAS**; hints are **uclamp** and cgroup `cpu.weight`/`cpu.max`; **sched_ext** (6.12) lets a BPF program be the policy.

```mermaid
flowchart LR
    W["Thread wakes<br/>(I/O done, timer, event)"] --> P["Pick a CPU<br/>(placement)"]
    P --> Q["Queue on that<br/>CPU's run queue"]
    Q --> C["Pick next: highest<br/>priority band, then<br/>fair share within it"]
    C --> R["Runs; OS tracks<br/>its CPU demand"]
    R --> F["Demand sets<br/>CPU frequency"]
    R --> B["Load balancer may<br/>move it later"]
```

*Figure 6.1. The chapter in one line: where a thread runs, when it runs, and how fast that CPU is clocked are three separate decisions that feed each other.*

## 6.1 What the scheduler decides, and when

### The concept

The unit of scheduling is a **thread**. A process is a group of threads sharing an address space. At any moment a thread is in one of a few states:

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Runnable: created
    Runnable --> Running: picked
    Running --> Runnable: preempted<br/>(slice over or<br/>higher-priority wakeup)
    Running --> Sleeping: blocks<br/>(I/O, lock, sleep)
    Sleeping --> Runnable: woken
    Running --> Zombie: exits
    Zombie --> [*]: parent reaps it
```

*Figure 6.2. The scheduler only chooses among Runnable threads. Everything else is about moving threads between these states.*

The scheduler runs on four occasions:

1. **The current thread blocks** (waits for I/O, a lock, a timer). This is voluntary.
2. **A thread wakes up** and should run before the current one (wakeup preemption).
3. **The periodic tick** (a timer interrupt every 1–10 ms) finds the current thread has used up its time slice.
4. A thread changes its own priority or affinity, or yields.

**Cooperative vs. preemptive.** A cooperative scheduler switches only on case 1 (early Mac OS, Windows 3.x, many small RTOS loops). A preemptive one can also take the CPU away (cases 2 and 3); every modern general-purpose OS is preemptive for user code.

**How preemption works.** In cases 2 and 3 the switch doesn't happen on the spot. The scheduler marks the running thread "needs reschedule" (sending an inter-processor interrupt if it runs on another CPU). The switch happens at the next **preemption point**: return to user space, exit from an interrupt, or the end of a kernel section that disabled preemption.

**Kernel preemption** is the design question. User code can always be preempted at an interrupt. Kernel code holds locks and touches shared state, so a kernel may allow preemption only at certain points. The more points, the lower the worst-case latency and the higher the overhead. A hard RTOS makes almost everything preemptible.

### In Linux

- `struct task_struct` (the kernel's per-thread descriptor: state, priority, CPU, memory, files). Linux calls a thread a **task**.
- Both Running and Runnable are `TASK_RUNNING`; sleeping is `TASK_INTERRUPTIBLE` (signals wake it) or `TASK_UNINTERRUPTIBLE` (the "D" state in `ps`).
- `schedule()` (the core function that picks the next task and context-switches to it).
- `TIF_NEED_RESCHED` (the per-task "please reschedule me" flag). `preempt_enable()` re-enables preemption after a section where it was disabled and calls `schedule()` if the flag is set.
- The tick is `CONFIG_HZ` = 100 to 1000 per second. Android's GKI arm64 config keeps the default 250 Hz (4 ms) and is fully preemptible (`CONFIG_PREEMPT=y`).

How soon a preemption point arrives in kernel code depends on the build's **preemption model**:

| Model | Kernel code is preempted | Typical use |
| --- | --- | --- |
| None | Only when it blocks or returns to user space | Throughput servers |
| Voluntary | Also at explicit `cond_resched()` / `might_sleep()` points | Older desktop default |
| Full | Anywhere outside spinlocks and preempt-off sections | Desktop, mobile |
| Lazy (6.13) | Fair tasks at the next tick; RT and deadline tasks immediately | A simpler middle ground |
| RT (mainline in 6.12) | Almost anywhere; most spinlocks sleep, IRQ handlers are threads | Bounded worst-case latency |

**The VMM bridge.** A vCPU thread is an ordinary task. Inside `KVM_RUN`, KVM loops "enter guest, handle exit, re-enter". Before re-entering it checks the need-resched flag and calls `schedule()` if set, so the host tick interrupting the guest is a preemption point too. When the guest executes `HLT` (x86) or `WFI` (arm64), KVM puts the vCPU thread to sleep (after optional halt-polling) until an interrupt is injected.

## 6.2 Per-CPU run queues

### The concept

A **run queue** holds the runnable threads waiting for a CPU. Two designs:

- **One global queue:** perfect balance (any idle CPU takes the next thread), but every scheduling decision contends on one lock, and threads bounce between CPUs, losing their cache contents.
- **One queue per CPU:** no shared lock and good cache locality, but queues drift out of balance, so the OS needs placement at wakeup and periodic **load balancing**.

Every mainstream OS uses per-CPU queues (sometimes per cluster). **Affinity** restricts which CPUs a thread may use: pinning a latency-critical thread, or keeping work off a core reserved for something else.

### In Linux

- `struct rq` (one per CPU: the runqueue, holding that CPU's runnable tasks, split into one sub-queue per class, plus its own lock).
- A CPU only ever picks from its own runqueue. A task moves to another CPU's runqueue at only two moments: when it wakes up (Section 6.5 picks a CPU) and when the load balancer moves it (Section 6.6).
- Affinity: `sched_setaffinity()`, `taskset`, and cpusets in cgroups.

## 6.3 Scheduling policies and priority bands

### The concept

OSes run several **scheduling policies** at once, in strict priority bands:

- **Real-time (fixed priority):** each thread has a static priority; the highest runnable one always runs, until it blocks or a higher one wakes. Predictable, but a runaway real-time thread starves everything below it. Two flavours: run-to-completion (FIFO) and round-robin among equal priorities.
- **Deadline:** each thread declares "I need X ms of CPU every Y ms"; the OS admits it only if the total fits, then runs the earliest deadline first (EDF). Strong guarantees, rarely used outside specialised systems.
- **Time-sharing (fair):** everything else. Threads share the CPU by weight; the OS may adjust priority dynamically for interactivity.
- **Idle:** run only when nothing else is runnable.

How others do it, in one line each: Windows has 32 priority levels, 16–31 real-time and 1–15 dynamic (boosted on I/O completion and for the foreground window). iOS/macOS expose **QoS classes** (user-interactive, user-initiated, utility, background) that map to priorities and core choice. An RTOS (FreeRTOS, Zephyr) is typically fixed-priority preemptive only.

### In Linux

A **scheduling class** is a pluggable policy with its own queue and rules. `pick_next_task()` (the class iterator inside `schedule()`) asks each class in order and runs the first task offered.

```mermaid
flowchart LR
    S["stop<br/>(CPU hotplug,<br/>forced CPU moves)"] --> D["deadline<br/>SCHED_DEADLINE"]
    D --> R["real-time<br/>SCHED_FIFO / SCHED_RR"]
    R --> F["fair (EEVDF)<br/>SCHED_NORMAL / BATCH / IDLE"]
    F --> X["ext<br/>SCHED_EXT (BPF)"]
    X --> I["idle<br/>(per-CPU idle task)"]
```

*Figure 6.3. Strict priority from left to right: a runnable real-time task always beats every fair task.*

| Class | Policies | Picks by | Used for |
| --- | --- | --- | --- |
| Deadline | `SCHED_DEADLINE` | Earliest deadline first, with declared runtime/deadline/period | Periodic work with guaranteed CPU (rare on devices) |
| Real-time | `SCHED_FIFO`, `SCHED_RR` | Fixed priority 1–99; FIFO runs until it blocks, RR round-robins equal priorities | Audio, input, display threads |
| Fair | `SCHED_NORMAL`, `SCHED_BATCH`, `SCHED_IDLE` | EEVDF, weighted by nice | Everything else |
| Ext | `SCHED_EXT` | A BPF program (6.12) | Custom policies loaded at run time; if the program misbehaves or stalls tasks, the kernel unloads it and falls back to fair |

**Starvation guard.** A runaway real-time thread can't lock the machine: fair tasks keep a small share, by default 50 ms of every second. Older kernels enforce this with **RT throttling** (`sched_rt_runtime_us` = 950 000 of a 1 s period); since 6.12, a deadline-class **fair server** reserves that time for fair tasks, boosting them instead of throttling the RT tasks ([docs](https://docs.kernel.org/scheduler/sched-rt-group.html)).

## 6.4 Fair scheduling

### The concept

A **fair scheduler** shares the CPU among time-sharing threads in proportion to their **weight** (priority). The textbook progression:

1. **Round-robin:** each thread gets a fixed time slice in turn. Simple; ignores priority and interactivity.
2. **Multi-level feedback queue (MLFQ):** several queues by priority; a thread that uses its whole slice drops a level, one that blocks early stays high. Interactive threads float up without declaring anything. Classic Unix and Windows' dynamic boosts are in this family. Weakness: heuristics that can be gamed.
3. **Proportional share with virtual time:** give each thread a **virtual runtime** that advances as it runs, more slowly for heavier threads. Always run a thread that is behind. Over time every thread's virtual runtime stays level, which is exactly weighted fairness.

The remaining problem: fairness says *how much* CPU a thread gets, not *how soon*. An audio thread needs little CPU but needs it promptly. The modern answer is to give each thread a **virtual deadline**: a thread that asks for short slices gets an earlier deadline, so it's picked sooner, but runs for less each time, so its total share is unchanged.

### In Linux: EEVDF

The fair class shares CPU by weight: nice 0 is weight 1024; each nice step changes weight by about 1.25×, which shifts CPU share by about 10%. Let **V** be the weighted average virtual runtime of the runnable tasks.

EEVDF ("earliest eligible virtual deadline first") replaced the older CFS in 6.6 ([docs](https://docs.kernel.org/scheduler/sched-eevdf.html)). Four ideas:

1. **Lag** = the CPU a task was owed minus what it got, proportional to V − vruntime. Positive lag: it's owed time.
2. **Eligible** = lag ≥ 0 (vruntime ≤ V). A task that has run ahead of its share must wait.
3. **Virtual deadline** = vruntime + slice / weight. A task's **slice** is how long it wants to run per turn: by default `base_slice` = 0.75 ms × (1 + log₂ CPUs, counting at most 8), so 0.75–3 ms.
4. **Pick:** among eligible tasks, the earliest virtual deadline.

![Figure 6.4: EEVDF timeline with a 3 ms-slice task and a 1 ms-slice task](../figures/fig-6-1-eevdf-timeline.svg)

*Figure 6.4. Equal weight means equal CPU (6 ms each per 12 ms). The short slice buys B an early deadline, so it never waits long; it doesn't buy B more CPU.*

**Why this design.** Since 6.12 (which completed the EEVDF conversion), a latency-sensitive task asks for a shorter slice with `sched_setattr()` (the syscall for setting any scheduling policy and its parameters; for fair tasks the `sched_runtime` field is the requested slice). CFS had only weight, plus wakeup heuristics that tried to guess which tasks were interactive.

**Sleeping doesn't erase debt.** A task that goes to sleep with negative lag (it ran ahead) stays on the runqueue, marked for deferred dequeue, until its lag decays back to zero (also 6.12). So it can't nap briefly to wipe its debt and jump the queue.

**Interview angle:** "How does a task get lower latency without getting more CPU?" A shorter slice gives an earlier deadline, so it's picked sooner; but it runs for less time per pick, so its total share is unchanged.

## 6.5 From wakeup to running

### The concept

**Scheduling latency** is the time from "the event a thread waits for happened" to "the thread runs". The steps, in any OS:

1. The event (I/O completion, timer, unlock, message) marks the thread runnable.
2. The OS picks a CPU for it: the one it last ran on (warm cache), an idle one nearby, or the most energy-efficient one.
3. It goes on that CPU's run queue; if that's another CPU, an inter-processor interrupt pokes it.
4. The OS decides whether it should preempt whatever is running there.
5. If so, the switch happens at that CPU's next preemption point.

The last step is usually the long pole, which is why kernel preemption models (Section 6.1) matter for latency.

### In Linux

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

### The concept

Per-CPU queues drift out of balance: one CPU has three runnable threads while another is idle. **Load balancing** moves threads to even them out. The trade-off is cache warmth: moving a thread to a far CPU throws away its cached data, so balancing is eager between nearby CPUs (sharing a cache) and reluctant across distant ones (another cluster, another memory node).

Two styles: **pull** (an idle or lightly loaded CPU takes work from a busy one) and **push** (a busy CPU hands work off). Hardware topology shapes both.

### In Linux

CPUs are grouped into **scheduling domains** that mirror the hardware: SMT siblings, then a cluster sharing an L2, then the whole package (then NUMA nodes on servers).

- **Periodic balancing:** from the tick, each CPU checks its domains, smallest first. If another group is busier, it **pulls** tasks from the busiest CPU in that group. Bigger domains are balanced less often, because moving tasks across them costs more cache warmth.
- **Newly idle balancing:** a CPU about to go idle first tries to pull work.
- **Idle CPUs with the tick stopped** are balanced on their behalf by one busy CPU (**nohz idle balance**).
- **Misfit tasks** (big.LITTLE): a task whose utilization is too big for a little core is actively moved to a big one.
- Balancing skips **cache-hot** tasks (ran very recently) and respects affinity.
- Real-time tasks are balanced separately by **push/pull**: an RT task that can't run on its CPU is pushed to one running something lower-priority.

## 6.7 Priority inversion and priority inheritance

### The concept

**Priority inversion:** a high-priority thread H waits for a lock held by a low-priority thread L. A medium thread M, which needs no lock, preempts L. Now H is effectively waiting on M, for as long as M runs. The famous case: the 1997 Mars Pathfinder lander kept resetting because a high-priority task was blocked this way; the fix was turning on priority inheritance for one mutex in its RTOS (VxWorks).

![Figure 6.6: priority inversion without and with priority inheritance](../figures/fig-6-2-priority-inversion.svg)

*Figure 6.6. Inheritance bounds H's wait to L's critical section.*

Two fixes:

- **Priority inheritance (PI):** while H is blocked on a lock, the holder L runs at H's priority, so M can't preempt it. When L unlocks, it drops back. Chains must propagate: if L is itself blocked on another lock, that holder is boosted too.
- **Priority ceiling:** each lock has a ceiling (the highest priority of any thread that uses it); whoever takes the lock runs at the ceiling at once. Simpler to analyse, but you must know every user of the lock in advance. Common in RTOSes.

Or avoid the shared lock: a lock-free queue between the high- and low-priority threads.

### In Linux

- `struct rt_mutex` (the kernel mutex that implements priority inheritance, including chains).
- User space gets it through **PI futexes**: `pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT)`. POSIX also offers a priority ceiling (`PTHREAD_PRIO_PROTECT`), which glibc implements in user space, not with PI futexes.
- Under PREEMPT_RT, most kernel spinlocks become rt_mutex-based sleeping locks, so PI covers the kernel too.
- Nice to know: **proxy execution** (driven largely by Google for Android) generalises this to ordinary mutexes and fair tasks: the blocked waiter lends its scheduling context to the lock holder, which runs in its place. A first, same-runqueue-only step landed in 2025 behind `CONFIG_SCHED_PROXY_EXEC`; migrating donors across CPUs is still being worked on ([LWN](https://lwn.net/Articles/1030842/)).

**Interview angle:** "Your audio thread glitches only when a background download runs. Why?" Check for a lock shared with a normal-priority thread: classic inversion. Fix with a PI mutex, or remove the shared lock (lock-free queue).

## 6.8 Load tracking and CPU frequency

### The concept

A CPU can run at several frequencies; lower frequency allows lower voltage and saves a lot of power (Chapter 7). Someone must pick the frequency, and the best input is how busy the CPU *will* be. Old governors sampled CPU load on a timer, which is slow and blind to which thread caused it. The modern approach puts the estimate in the scheduler: it tracks each thread's recent CPU demand, so when a busy thread lands on a CPU, the frequency can rise at once.

The trade-off to name: averaging over a longer window is stable but slow to react; a short window reacts fast but jitters. Phones add explicit boosts on touch input, because the first frames after a touch can't wait for an average to ramp.

### In Linux

- **PELT** (per-entity load tracking) keeps a decaying average of how much each task runs, with a half-life of about 32 ms. Utilization is on a 0–1024 scale relative to the fastest CPU at its top frequency, so the same task shows higher utilization on a little core.
- **schedutil** is the cpufreq governor that reads these numbers straight from the scheduler. For fair tasks it requests `f = 1.25 × f_max × util / max`; for RT tasks it requests the maximum frequency ([docs](https://docs.kernel.org/admin-guide/pm/cpufreq.html)).
- The 1.25 factor leaves 25% headroom, so a CPU settles at about 80% busy at its chosen frequency.
- An **I/O-wait boost** raises frequency for tasks that just woke from I/O.

The weakness to name: PELT ramps over tens of milliseconds, so the first frames after a touch can run at a low frequency. Devices compensate by boosting with uclamp on input (Section 6.10).

## 6.9 Energy-aware scheduling on big.LITTLE

### The concept

Phone chips mix **big** cores (fast, power-hungry) and **little** cores (slow, efficient), sometimes a middle tier. The same work costs very different energy depending on where it runs. So placement becomes an energy question: put each thread on the core that can finish it in time for the least energy, and use big cores only for threads that need them.

The scheduler needs an **energy model** (power cost of each core type at each frequency) and an estimate of each thread's demand (Section 6.8). When the system is nearly saturated, the energy question no longer matters: spread work for throughput. Apple's chips make the same decision with QoS classes and a closed-loop performance controller; Android and Linux use EAS.

### In Linux

Each core has a **capacity** (the biggest = 1024; a little core might be a few hundred). CPUs that share a clock form a **performance domain**. **EAS** uses the **energy model** (power cost at each frequency for each performance domain) to place each waking task where total energy is lowest ([docs](https://docs.kernel.org/scheduler/sched-energy.html)).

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
- A task "fits" a CPU if its utilization (with roughly 20% margin) is below that CPU's capacity. A task that outgrows a little core becomes a **misfit** and is moved up.
- Requirements: asymmetric capacities, an energy model, schedutil, frequency-invariant load tracking. Not supported with SMT.

## 6.10 Hints from user space: uclamp and cgroups

### The concept

The kernel sees CPU usage; it doesn't know which app the user is looking at. So device OSes let the platform pass hints down:

- **Boosts and caps:** "treat this thread as at least this demanding" (pick a fast core and frequency for the UI thread) or "at most this demanding" (keep background sync on little cores).
- **Group shares and quotas:** the foreground app's group gets a large share of CPU when there's contention; a background group gets a small share or a hard quota.

iOS does this with QoS classes set by the app and the system; Android does it by moving apps between groups as they go foreground and background.

### In Linux

**uclamp** (utilization clamping) sets a floor and a ceiling on the utilization the scheduler *assumes* for a task, without changing how it actually runs:

- `uclamp.min` = "treat me as at least this busy": schedutil picks a higher frequency, EAS picks a bigger core. Used to boost the foreground app, the UI thread, or the touch-handling path.
- `uclamp.max` = "treat me as at most this busy": keeps background work on little cores at low frequency.
- Set per task with `sched_setattr()`, or per group with `cpu.uclamp.min` / `cpu.uclamp.max` (in percent).

cgroup v2 CPU files ([docs](https://docs.kernel.org/admin-guide/cgroup-v2.html)):

- `cpu.weight` (1–10000, default 100): proportional share when CPUs are contended. Free when idle.
- `cpu.max` ("quota period", default `max 100000`): hard cap, e.g. `50000 100000` = half a CPU. Gotcha: a multi-threaded group can burn its quota early in the period and then sit **throttled** for the rest, a latency spike that looks like a hang.
- `cpu.pressure`: CPU PSI for the group (time runnable but waiting for a CPU).

**Device pattern:** foreground app group gets high `cpu.weight` and a `uclamp.min` boost; background group gets low weight and a `uclamp.max` cap. Android does this through its **task profiles** (`task_profiles.json`): named profiles that move a process between cgroups and set attributes such as `cpu.uclamp.min`, `cpu.uclamp.max` and the Android-only `cpu.uclamp.latency_sensitive` as apps change state.

## 6.11 Idle states

When a CPU has nothing to run, the idle governor (Linux: **cpuidle**) picks the deepest idle state whose exit latency and break-even time fit the predicted idle period; with **NO_HZ** an idle CPU also stops its tick. Chapter 7 covers this.

## 6.12 Worked example: a glitch-free audio thread

An audio callback that runs every 10 ms and misses once is an audible click. The checklist (the concepts apply to any OS; the Linux calls are in brackets):

1. Run it with a real-time policy (`SCHED_FIFO`) at a moderate priority, below critical kernel threads.
2. Lock and pre-fault its memory (`mlockall()`), so it never takes a page fault (Chapter 1).
3. Inside the callback: no allocation, no blocking I/O, no lock shared with a normal-priority thread.
4. Where a lock is unavoidable, use a priority-inheritance mutex.
5. Keep heavy interrupt load off its CPU (IRQ affinity).
6. On the kernel side, a fully preemptible kernel (PREEMPT_RT) bounds how long the kernel can delay it.
7. Measure worst-case wakeup latency under load (`cyclictest`), not the average.

How to talk about this as a VMM engineer: "I've tuned vCPU and I/O threads: pinning, isolating CPUs, priorities for the device thread, and halt-polling versus wakeup latency. A phone has the same problem with the UI and audio threads, plus two extra knobs servers don't use much: frequency (schedutil and uclamp) and core type (EAS)."

## Self-test

1. Cooperative vs. preemptive scheduling: what's the difference, and what does kernel preemption add?
   <details><summary>Answer</summary>Cooperative switches only when a thread blocks or yields; preemptive can take the CPU away on a tick or a higher-priority wakeup. Kernel preemption also allows switching while a thread is executing kernel code, not just at return to user space, which bounds latency.</details>
2. On which four occasions does the scheduler run?
   <details><summary>Answer</summary>The current thread blocks; a wakeup should preempt it; the tick finds its slice used up; it changes priority/affinity or yields. In the preemption cases the switch happens at the next preemption point after the need-resched flag (TIF_NEED_RESCHED in Linux) is set.</details>
3. What is a preemption point? Name three.
   <details><summary>Answer</summary>A place where the kernel checks the need-resched flag and may switch: return to user space, exit from an interrupt, preempt_enable() (and cond_resched() in voluntary mode).</details>
4. One global run queue or one per CPU? Trade-offs.
   <details><summary>Answer</summary>Global: perfect balance, but one contended lock and threads lose cache warmth. Per-CPU: no shared lock and good locality, but needs wakeup placement and load balancing to stay even.</details>
5. Why does MLFQ favour interactive threads, and what's its weakness?
   <details><summary>Answer</summary>Threads that block before using their slice stay at high priority; CPU hogs sink. It's heuristic: a thread can game it by yielding just before its slice ends, and it guesses rather than being told what's latency-sensitive.</details>
6. List the Linux scheduling classes in priority order.
   <details><summary>Answer</summary>stop, deadline, real-time (FIFO/RR), fair (EEVDF), ext (BPF), idle.</details>
7. Which task does EEVDF pick?
   <details><summary>Answer</summary>Among eligible tasks (lag ≥ 0, i.e. vruntime ≤ the average V), the one with the earliest virtual deadline (vruntime + slice/weight).</details>
8. How does a task get lower latency without more CPU?
   <details><summary>Answer</summary>Request a shorter slice (sched_setattr, sched_runtime): earlier deadline so it's picked sooner, but each turn is shorter so its share is unchanged.</details>
9. Walk the path from an eventfd write to the waiting thread running.
   <details><summary>Answer</summary>eventfd write → try_to_wake_up → select_task_rq picks a CPU → enqueue (IPI if remote) → wakeup-preemption check sets TIF_NEED_RESCHED → next preemption point on that CPU → schedule() switches to it.</details>
10. Explain priority inversion, and compare inheritance with a priority ceiling.
    <details><summary>Answer</summary>High waits on a lock held by Low; Medium preempts Low, so High waits on Medium indefinitely. Inheritance boosts Low to High's priority only while High is blocked on it (rt_mutex, PI futexes). A ceiling raises any holder to the lock's preset ceiling as soon as it takes the lock: simpler to analyse, but needs every user known in advance.</details>
11. Why does schedutil multiply by 1.25?
    <details><summary>Answer</summary>Headroom: the CPU ends up about 80% utilized at the chosen frequency, leaving room for load spikes before PELT catches up.</details>
12. Why does energy-aware placement switch off when the system is busy, and what takes over in Linux?
    <details><summary>Answer</summary>It assumes spare capacity exists; once any CPU is over-utilized (above ~80% of capacity) the priority is throughput, so normal load balancing and placement take over.</details>
13. What does `uclamp.min` change, and what doesn't it change?
    <details><summary>Answer</summary>It raises the utilization the scheduler assumes, so schedutil picks a higher frequency and EAS a bigger core. It doesn't give the task more CPU time or a higher priority.</details>
14. `cpu.max` is `50000 100000` and the app stutters every 100 ms. Why?
    <details><summary>Answer</summary>Its threads burn the 50 ms quota early in each 100 ms period, then the whole group is throttled until the next period: CFS bandwidth throttling. Raise the quota, or use cpu.weight instead.</details>
15. A `SCHED_FIFO` thread spins forever. What happens?
    <details><summary>Answer</summary>Fair tasks still get about 50 ms per second: RT throttling on older kernels, the fair server on newer ones. Other RT tasks of lower priority on that CPU starve.</details>
