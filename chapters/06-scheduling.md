# Chapter 6: Scheduling

On a device the scheduler decides two things users notice: whether a frame or audio buffer makes its deadline, and how long the battery lasts. Know EEVDF at whiteboard level, the scheduling classes, how utilization drives CPU frequency, and energy-aware placement.

## 6.1 Scheduling classes

The scheduler asks each class in order for a task and runs the first one offered.

| Class | Policies | Used for |
| --- | --- | --- |
| Stop | none | Internal: CPU hotplug, forced migration |
| Deadline | `SCHED_DEADLINE` | Earliest deadline first, with a declared runtime, deadline and period |
| Real-time | `SCHED_FIFO`, `SCHED_RR` | Fixed priorities 1–99; audio and other hard-latency threads |
| Fair | `SCHED_NORMAL`, `SCHED_BATCH`, `SCHED_IDLE` | Everything else; EEVDF since 6.6 |
| Ext | `SCHED_EXT` | A policy loaded as a BPF program (6.12) |
| Idle | none | The per-CPU idle task |

A runaway real-time thread can't lock up the machine: by default RT tasks may use at most 950 ms of every second (`sched_rt_runtime_us`).

## 6.2 EEVDF

EEVDF ("earliest eligible virtual deadline first") replaced CFS as the fair-class algorithm starting in 6.6 ([docs](https://docs.kernel.org/scheduler/sched-eevdf.html)).

- Each task has a **weight** from its nice value. Nice 0 is weight 1024, and each nice step changes CPU share by about 10%.
- **Lag** is the CPU time a task is owed minus what it received. Positive lag means it's owed time.
- A task is **eligible** when its lag is zero or positive.
- Each task has a **virtual deadline**: its eligible time plus its slice, scaled by weight.
- The scheduler runs the eligible task with the earliest virtual deadline.

The point of the design is a clean latency knob. A task that asks for a shorter slice (through `sched_setattr()`) gets an earlier deadline, so it runs sooner. It doesn't get more CPU overall, because a short slice also ends sooner. CFS had to approximate this with wakeup heuristics.

Example: tasks A and B have equal weight and both become eligible at the same moment. A's slice is 3 ms and B's is 1 ms. B has the earlier deadline and runs first, for 1 ms. Over time both get 50% of the CPU, but B never waits more than a few milliseconds.

Lag also survives sleep. A task that sleeps with negative lag can't shed its debt by napping briefly; the lag decays instead.

## 6.3 From wakeup to running

```text
try_to_wake_up(p)
├─ select_task_rq()       choose a CPU: previous one, an idle one, or the EAS choice
├─ enqueue on that CPU's run queue
├─ wakeup preemption      should p preempt what is running there?
│  └─ yes: set TIF_NEED_RESCHED on the running task (IPI if another CPU)
└─ the target CPU calls schedule() at its next preemption point:
   return to user space, interrupt exit, or preempt_enable()
```

**Scheduling latency** is the time from wakeup to running. Measure it with `perf sched latency`, `runqlat`, or the `sched_wakeup` and `sched_switch` events.

How soon a preemption point arrives depends on the preemption model:

| Model | Kernel code is preempted | Typical use |
| --- | --- | --- |
| None | Only when it yields or returns to user space | Throughput servers |
| Voluntary | Also at explicit `might_sleep()` points | Older desktop default |
| Full | Anywhere outside spinlocks and preempt-off sections | Desktop, mobile |
| Lazy (6.13) | Fair tasks at the next tick; RT and deadline tasks immediately | A simpler middle ground |
| RT (6.12) | Almost anywhere; most spinlocks sleep, IRQ handlers are threads | Bounded worst-case latency |

Per-group control comes from cgroup v2: `cpu.weight` for shares, `cpu.max` for a hard quota, and `cpu.uclamp.min` and `cpu.uclamp.max` to raise or cap the utilization the scheduler assumes for a group. A device uses uclamp to boost the foreground app's frequency request and cap background work.

## 6.4 Load tracking and CPU frequency

- **PELT** (per-entity load tracking) keeps a decaying average of how much each task runs, with a half-life of about 32 ms. Utilization is on a 0–1024 scale relative to the fastest CPU at its top frequency.
- **schedutil** is the cpufreq governor that reads those numbers directly from the scheduler. For fair tasks it requests `f = 1.25 × f_max × util / max`. For RT and deadline tasks it requests the maximum ([docs](https://docs.kernel.org/admin-guide/pm/cpufreq.html)).
- The 1.25 factor leaves 25% headroom, so a CPU settles at about 80% busy at its chosen frequency.
- It also applies an **I/O-wait boost** for tasks that just woke from I/O.

The weakness to name: PELT ramps over tens of milliseconds, so the first frames after a touch can run at a low frequency. Devices compensate with uclamp boosts on input.

## 6.5 Energy-aware scheduling

Phone-class chips mix big and little cores. Energy-aware scheduling (EAS) uses an **energy model**, a table of power cost at each frequency for each group of CPUs that share a frequency (a performance domain), to place tasks where they cost the least energy ([docs](https://docs.kernel.org/scheduler/sched-energy.html)).

- On each wakeup, `find_energy_efficient_cpu()` takes the CPU with the most spare capacity in each performance domain and estimates total system energy for placing the task there.
- It picks the cheapest option, compared against leaving the task on its previous CPU.
- The kernel doc's worked example: moving a task to CPU1 costs 1364 units, staying on CPU0 costs 1437, moving to a big core costs 1485. CPU1 wins.
- EAS only runs while no CPU is **over-utilized** (above 80% of capacity). Past that point it's disabled for the root domain and ordinary load balancing takes over, because spare capacity can no longer be assumed.
- Requirements: asymmetric CPU capacities, an energy model, the schedutil governor, and frequency-invariant load tracking. It isn't supported on SMT.

## 6.6 Idle states

- When a CPU has nothing to run, the **cpuidle** governor picks an idle state by comparing the predicted idle time with each state's exit latency and break-even residency.
- Deeper states save more power and take longer to wake from. A wrong guess wastes energy either way.
- **PM QoS** lets a driver or app cap the acceptable exit latency while it needs fast response.
- With `NO_HZ`, an idle CPU stops its periodic tick, so it can stay in a deep state.
- Every wakeup costs energy. Batch timers and align periodic work so the CPU sleeps in long stretches.

## 6.7 Worked example: a glitch-free audio thread

An audio callback that runs every 10 ms and misses once is an audible click. The checklist:

1. Run it as `SCHED_FIFO` at a moderate priority, below critical kernel threads.
2. Call `mlockall()` and pre-fault its memory, so it never takes a page fault.
3. Inside the callback: no allocation, no blocking I/O, no lock shared with a normal-priority thread.
4. Where a lock is unavoidable, use a priority-inheritance mutex.
5. Keep heavy interrupt load off its CPU with IRQ affinity.
6. On the kernel side, PREEMPT\_RT bounds how long the kernel can delay it.
7. Measure worst-case wakeup latency with `cyclictest` under load, not the average.

## Self-test

1. **Which task does EEVDF pick?** Among eligible tasks (lag ≥ 0), the one with the earliest virtual deadline.
2. **How does a task get lower latency without more CPU?** It requests a shorter slice, which pulls its deadline earlier.
3. **Why does schedutil multiply by 1.25?** For headroom: the CPU ends up about 80% utilized at the selected frequency.
4. **When does EAS switch off?** When any CPU in the root domain exceeds 80% utilization.
5. **A `SCHED_FIFO` thread spins forever. What happens?** RT throttling stops it after 950 ms of each second, so fair tasks still run.
6. **What sits between a wakeup and the task running?** CPU selection, enqueue, a preemption check, then the next preemption point on the target CPU.
7. **What is uclamp for?** Telling the scheduler to treat a group as at least, or at most, a given utilization, which steers frequency and core choice.
