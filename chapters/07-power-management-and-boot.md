# Chapter 7: Power management and boot

> **Why it matters:** a consumer device lives or dies by battery life, heat and how fast it wakes. Both postings expect you to reason about "why won't it stay asleep?", how a driver powers its device down, and what happens between pressing the power button and the first program running. Expect it in the systems/kernel round and in device design questions (Chapter 12).

## At a glance

**The story of this chapter, in plain words.**

A chip spends energy in two ways. Every time a transistor switches, it charges or empties a tiny capacitor, and that costs energy; this is **switching power**, and it grows with the clock speed and with the *square* of the supply voltage. Separately, a powered transistor always lets a small current trickle through even when idle; this is **leakage**, and it only stops when you cut the power. So there are two big levers: run slower at a lower voltage, and switch whole blocks off.

An OS pulls those levers with five mechanisms:

1. **Frequency scaling** sets how fast a CPU runs while it has work. Lower speed allows lower voltage, which saves far more than proportionally.
2. **CPU idle states** decide how deeply a CPU sleeps when it has no work. Deeper sleep saves more but takes longer to wake from, so the OS predicts how long the CPU will stay idle and picks accordingly.
3. **Per-device power management** turns off one device (a camera, a touch controller) when nobody uses it. It works like a reference count: each user takes a reference, and when the count hits zero, the device powers down.
4. **System sleep** (suspend) takes the whole device down at once: programs stop, devices power off, and only memory stays alive. A phone does this many times a minute when its screen is off.
5. **Thermal management** watches temperature and caps the CPU and GPU speed when the device gets too hot. On a fanless device, heat, not battery, usually limits sustained performance.

The tricky part of system sleep is a race: an event, like a button press, can arrive just as the system decides to sleep, and get stuck unhandled until something else wakes the device. The fix is a "keep me awake" flag that the driver holds from the moment the event arrives until a program has read it, plus a check-and-sleep handshake for programs. Android's **wakelocks** are this flag offered to apps; a forgotten wakelock is the classic battery-drain bug.

**Boot** is the other end of the power story. At power-on nothing is set up: no main memory, no drivers. A tiny program burned into the chip loads and checks the next stage, which loads and checks the next, until the kernel runs and starts the first program. Each stage verifies the next one's signature, so you can trust what ends up running. This is exactly what your VMM does when it loads a guest kernel directly. Users feel resume-from-sleep time more than cold boot time, because a phone resumes hundreds of times a day.

```mermaid
flowchart LR
  T["Thermal management<br/>caps everything when hot"] -.-> F
  T -.-> I
  subgraph CPU["CPUs"]
    F["Frequency scaling<br/>speed while busy"]
    I["Idle states<br/>depth while idle"]
  end
  subgraph DEV["Devices"]
    R["Per-device power<br/>one device at a time"]
  end
  S["System sleep<br/>light / deep"] --> CPU
  S --> DEV
```

*Figure 7.1: the power stack. Per-device power and the two CPU mechanisms run all the time while the system is awake; system sleep takes everything down together; thermal management caps the others when the device is hot.*

### Key terms

- **Switching (dynamic) power** — energy spent charging and discharging transistors on every clock tick. Grows with frequency and with voltage squared.
- **Leakage (static) power** — current that flows through any powered transistor, even when nothing switches. Only removing power stops it.
- **Clock gating** — stopping the clock to a block. Stops switching power instantly, but the block still leaks.
- **Power gating** — cutting a block's supply. Stops leakage too, but the block loses its contents and takes longer to restart.
- **DVFS (dynamic voltage and frequency scaling)** — changing a CPU's speed and voltage together while it runs, to match the work.
- **Operating point** — one allowed (frequency, voltage) pair.
- **Governor** — the policy code that picks a setting (an idle state, an operating point) from a prediction of demand.
- **Idle state** — a low-power mode a CPU enters when it has nothing to run. Deeper ones save more and wake slower.
- **Exit latency** — how long a CPU takes to wake from an idle state.
- **Target residency** — how long a CPU must stay in an idle state for the state to save energy overall.
- **Tick** — a periodic timer interrupt the OS uses for time-keeping and time-slicing. Stopping it on idle CPUs (**tickless idle**) lets them sleep longer.
- **Thermal zone / trip point / cooling device** — a temperature sensor's area, a temperature threshold, and something that can reduce heat (usually a CPU or GPU speed cap).
- **System sleep / suspend** — taking the whole device into a low-power state while keeping memory, so it can resume where it left off.
- **Self-refresh** — a memory mode in which the RAM chips keep their own contents alive while the rest of the system is off.
- **Wakeup interrupt** — an interrupt that is allowed to bring the system out of sleep, such as the power button.
- **Lost-wakeup race** — an event arriving just as the system goes to sleep, so nobody handles it until something else wakes the device.
- **Wakelock / wakeup source** — a "keep the system awake" flag. Android calls it a wakelock; the Linux kernel calls it a wakeup source.
- **Per-device (runtime) power management** — powering down one idle device while the rest of the system runs. Driven by a usage count.
- **Autosuspend delay** — a short wait after a device becomes idle before powering it down, so bursts of work don't toggle power constantly.
- **Power domain** — a group of blocks sharing one power switch. It can be turned off only when all of them are idle.
- **Root of trust / chain of trust** — the unchangeable first code in the chip, and the sequence of signature checks extending trust from it to everything that runs later.
- **Device tree** — a data structure describing the hardware (which devices, at which addresses, with which interrupts), handed to the kernel at boot.
- **cpufreq, cpuidle, runtime PM, wakeup source, initcalls** — the Linux names for frequency scaling, idle-state selection, per-device power management, the keep-awake flag, and the ordered list of driver start-up functions run at boot. Each is explained where it appears.

## 7.1 Where the power goes

### The concept

**What it is.** A chip's power draw is the sum of switching power and leakage power.

**Switching power, and why voltage matters so much.** A logic gate's output wire behaves like a tiny capacitor. To flip it from 0 to 1, the supply charges it up to the supply voltage V, and storing charge C·V on a capacitor at voltage V takes energy proportional to C·V². To flip it back, that charge is dumped to ground and the energy becomes heat. A clock at frequency f does this up to f times a second, so:

> switching power ∝ C × V² × f   (C: how much capacitance switches; V: supply voltage; f: clock frequency)

**Why higher frequency needs higher voltage.** Transistors switch faster when driven with a higher voltage. A higher clock frequency gives each signal less time to settle before the next clock edge, so above some frequency the chip only works reliably if V goes up too. That's why the allowed settings come in **operating points**: pairs like (1.0 GHz, 0.65 V) and (2.0 GHz, 0.9 V).

**A worked example of DVFS.** Halve the frequency, and suppose that lets you drop the voltage from 1.0 V to 0.8 V:

- Power: 0.5 (for f) × 0.8² (for V²) = 0.5 × 0.64 = 0.32 of the original. Performance halved, power cut by two thirds.
- Energy for a fixed job: the job now takes twice as long, so switching energy = 0.32 × 2 = 0.64 of the original, a 36% saving for the same work.

Changing voltage and frequency together like this is **DVFS** (dynamic voltage and frequency scaling).

**Leakage, and why "off beats slow".** Transistors aren't perfect switches: a small current flows through every powered transistor all the time. This **leakage** doesn't depend on the clock. There are two ways to stop a block:

- **Clock gating** stops the block's clock. Nothing switches, so switching power drops to zero, but the block still leaks. It takes effect within a cycle and loses nothing.
- **Power gating** cuts the block's supply. Leakage stops too, but the block's registers and caches lose their contents, so they must be saved first and restored later, which costs time and energy.

That's why idle states, per-device power management and system sleep all aim to switch blocks fully *off* when the pause is long enough to repay the save/restore cost.

**Race to idle vs run slow.** Should a phone finish a job fast at high voltage and then power-gate (race to idle), or run slowly at low voltage the whole time?

- Running slowly saves switching energy (the 36% above). But the CPU stays powered for twice as long, so it leaks for twice as long.
- Racing costs more switching energy, but then the CPU can be power-gated and stop leaking.

Which wins depends on how much the chip leaks compared with the V² premium of the fast operating point, so neither answer is always right. Modern OSes use a measured **energy model** (watts at each operating point for each CPU type) instead of guessing; Chapter 6 shows how the scheduler uses it.

**How you'd notice.** Battery drain is measured as current over time. The best tool is per-**power rail** measurement: a rail is one supply line feeding one part of the chip (the CPUs, the GPU, memory), and measuring each rail tells you *which part* draws the current.

## 7.2 CPU idle states

### The concept

**What it is.** An idle state is a low-power mode a CPU enters when it has nothing to run. States range from "stop the clock, keep everything" to "power off the core and its caches".

**Why it exists.** A phone CPU is idle most of the time, even while the screen is on: between frames, between taps, waiting for network data. Leakage during those gaps would dominate the battery if the CPU stayed fully powered.

**Why deeper states cost more to use.** Powering a core off means its registers and cache contents are lost. So before entering, the core must write its dirty cache lines back to memory and save its registers. On wake, it must restore power, wait for the supply to settle, reload its state, and refill its cache from memory as it runs. That work costs both time and energy, which gives each state two numbers:

- **Exit latency:** how long it takes to wake from the state.
- **Target residency:** the minimum time you must stay in the state for it to save energy overall. Below that, the energy spent entering and leaving exceeds what the state saves.

| Typical Arm state | What's off | Exit latency (Snapdragon 865 example) | Saves |
| --- | --- | --- | --- |
| WFI ("wait for interrupt") | Core clock gated; all state kept | Around a microsecond | A little |
| Core power-down | Core powered off; registers and L1 cache lost | ~0.5 ms (little core) to ~1 ms (big core); pays off after ~4 ms | Leakage of one core |
| Cluster power-down | The whole group of cores, including their shared L3 cache | ~6.5 ms; pays off after ~10 ms | Leakage of the cluster |

The example numbers are the `exit-latency-us` and `min-residency-us` values in the mainline device tree for that chip (`sm8250.dtsi`). Other chips differ, but the orders of magnitude (µs, ~1 ms, several ms) are typical. A **cluster** is a group of cores that share a cache and usually one clock and power supply.

**When it happens.** Every time a CPU's run queue empties: the last runnable thread blocks or finishes, and the scheduler has nothing else to put on that CPU.

**How the OS chooses, following one example.** A big core finishes rendering a frame. The next frame starts in 16 ms (60 frames a second), and a network packet may arrive at any moment.

1. The OS asks: when is the next timer due? Here, in 16 ms. That's an upper bound on how long the CPU will sleep, since a timer will wake it then.
2. It checks recent history. If this CPU has recently been woken by other interrupts after about 2 ms, the real idle time is probably shorter than the timer says, so it predicts something closer to 2 ms.
3. It checks the current latency limit. If some driver or app has said "I can't tolerate more than 1 ms of wake-up delay right now", states with a longer exit latency are ruled out.
4. It picks the deepest state whose target residency fits the prediction and whose exit latency fits the limit. With a 2 ms prediction, core power-down (pays off after ~4 ms) doesn't fit, so it picks WFI. With a 16 ms prediction and no latency limit, it could pick cluster power-down, provided the other cores in the cluster are idle too.

```mermaid
flowchart TB
  A["CPU has nothing to run"] --> B["Predict idle time:<br/>next timer, recent wakeups"]
  B --> C["Drop states whose exit latency<br/>exceeds the current limit"]
  C --> D["Of the rest, pick the deepest whose<br/>target residency ≤ predicted idle time"]
  D --> E["Enter the state"]
  E --> F["Interrupt wakes the CPU"]
  F --> G["Record how long it actually slept,<br/>to improve the next prediction"]
```
*Figure 7.2: choosing an idle state is a prediction. Each wake-up feeds back into the next prediction.*

**What a wrong guess costs.** Too shallow wastes leakage for the whole idle period. Too deep costs more energy to enter and leave than it saved, and adds wake latency: a 6.5 ms cluster wake-up can make a frame late or a touch feel sluggish.

**Don't wake up for nothing.** The OS's periodic timer interrupt, the **tick**, fires every 1 to 10 ms depending on configuration, so it drives time-slicing between running threads. On an idle CPU it would wake the CPU every few milliseconds for no reason, which would cut every sleep short of the 10 ms the deepest states need. So modern OSes stop the tick on idle CPUs (**tickless idle**). They also batch timers from different programs to fire together, so CPUs sleep in fewer, longer stretches. On x86, idle states are called **C-states**. On Arm, firmware tables or the device tree describe them.

### In Linux

- **cpuidle** is the kernel subsystem that picks and enters idle states ([docs](https://docs.kernel.org/admin-guide/pm/cpuidle.html)). It runs from the **idle task**: a special per-CPU thread the scheduler runs when nothing else is runnable. Each iteration of its loop asks a cpuidle *governor* to choose a state and a cpuidle *driver* to enter it.
- **Governors.** `menu` predicts the idle time from the time to the next timer, corrected by how accurate past predictions were, and from the pattern of the last eight idle periods. `teo` ("timer events oriented") starts from the observation that timer interrupts vastly outnumber other wake-ups, so the next timer is usually a good predictor. It then checks how often recent sleeps were cut short by other interrupts.
- **PSCI** (Power State Coordination Interface) is the standard Arm interface the kernel calls to power cores off and on. Powering a core off involves the chip's power controller and the secure firmware, which runs at **EL3**, the most privileged level on Arm, above the kernel (EL1) and hypervisor (EL2). So the kernel can't do it directly; it makes a firmware call, and PSCI makes that call the same on every Arm chip.
- **PM QoS** ("power management quality of service") holds the current latency limit from step 3 above. A driver or program that can't tolerate slow wake-ups (an audio driver, for instance) registers a limit, and cpuidle skips states whose exit latency exceeds it.
- **Tickless idle** is the `NO_HZ_IDLE` build option (`CONFIG_NO_HZ_IDLE`).
- **To see it:** `/sys/devices/system/cpu/cpu0/cpuidle/state*/` has, for each state, its `name`, `latency` (exit latency, µs), `residency` (target residency, µs), `usage` (times entered) and `time` (total µs spent in it). If `usage` of the deepest state barely moves while the device is idle, something keeps waking the CPU.

**The VMM bridge.** When a guest's vCPU has nothing to do, it executes `WFI` (Arm) or `HLT` (x86). KVM then blocks the vCPU thread, and if nothing else is runnable on that host CPU, the host CPU goes through cpuidle. KVM's **halt polling** (section 4.3) is the same trade-off in miniature. Waking a blocked thread and switching to it costs time. So KVM first spins briefly (up to a limit set by its `halt_poll_ns` parameter) checking for a guest interrupt: if one arrives during the spin, it saves that wake-up latency, and if not, it wasted power spinning.

## 7.3 CPU frequency and thermal limits

### The concept: frequency scaling

**What it is.** Frequency scaling is the OS changing a CPU's clock speed (and with it the voltage) while it runs, to match how much work there is.

**Why it exists.** Section 7.1's arithmetic: running at half speed when half speed is enough can cut power by about two thirds.

**Who shares a setting.** CPUs that share a clock and voltage supply, usually a cluster, must change frequency together. If one core in the cluster is busy, the whole cluster runs fast.

**How a governor decides.** The **governor** picks an operating point from an estimate of demand. There are two styles:

- **Demand-driven from the scheduler** (modern): the scheduler knows how busy each CPU has been recently and which threads just woke up on it. So it can request a higher frequency the moment work lands, instead of waiting to notice.
- **Sampling** (older): measure the load on a timer, every few tens of milliseconds, and react. That's slower, so a burst may be over before the frequency rises, and it can't tell which thread caused the load.

**Headroom.** Either way, the governor aims a bit above the current demand, because the demand estimate lags reality. If it ran the CPU exactly 100% busy, any extra work would miss its deadline before the governor noticed.

**Big and little cores.** Phones have heterogeneous CPUs: small efficient cores and big fast ones. "Which core should this thread run on?" and "at what frequency?" are therefore one decision; Chapter 6 covers how the scheduler makes it.

### The concept: thermal management

**What it is.** Software that keeps the device below temperature limits by reducing how much power it uses.

**Why it exists.** All the power a chip uses becomes heat, and a fanless phone can only shed heat through its surface into the air. A small surface sheds only a few watts continuously without the outside getting uncomfortably hot to hold. A modern phone chip can draw well over that at full speed. So full speed can only last until the chip and case heat up, typically seconds to minutes, after which power must come down to what the case can shed.

**How it works, following one example.** You run on-device speech recognition for five minutes.

1. Temperature sensors on the chip and near the case are grouped into **thermal zones**. Each zone has thresholds called **trip points**, say 45 °C ("start limiting") and 95 °C ("critical").
2. The CPU zone crosses its first trip point after about a minute.
3. A thermal policy reacts by throttling a **cooling device**. On a phone, that almost always means capping the maximum CPU or GPU frequency, because there's no fan.
4. The cap lowers power, so the temperature levels off. Your inference now runs at, say, 60% of its peak speed, and stays there.
5. If temperature still climbs to the critical trip point, the system shuts down to protect the hardware.

**Why it matters for an AI device.** Sustained on-device inference is limited by heat before battery. "Peak" benchmark numbers from a cold device last seconds. Android exposes the device's thermal state to apps through its thermal API, and iOS through thermal-state notifications, so apps can lower their own workload before the OS throttles them.

```mermaid
flowchart LR
  W["Workload<br/>uses power"] --> H["Heat:<br/>temperature rises"]
  H --> S["Sensor in a<br/>thermal zone"]
  S --> Q{"Above a<br/>trip point?"}
  Q -- "no" --> W
  Q -- "yes" --> G["Thermal governor<br/>decides how hard to limit"]
  G --> C["Cooling device:<br/>cap CPU/GPU frequency"]
  C --> W
```
*Figure 7.3: thermal management is a feedback loop. The cap lowers power, which lowers temperature, which lets the governor relax the cap.*

### In Linux

- **cpufreq** is the kernel subsystem that sets each CPU's clock. CPUs that share a clock form one **policy**, so a policy is cpufreq's word for "a cluster". The operating points are listed in the device tree as **OPPs** (operating performance points), each a frequency with its voltage.
- **Governors:**
  - **schedutil** is the default on most Arm devices ([docs](https://docs.kernel.org/scheduler/schedutil.html)). The scheduler calls it whenever it updates its load tracking (a thread wakes, moves between CPUs, or time passes). It requests `1.25 × utilization × max frequency`, where utilization is the CPU's recent busy fraction measured at full speed. Example: a CPU that would be 40% busy at its 2.0 GHz maximum gets 1.25 × 0.4 × 2.0 = 1.0 GHz. At 1.0 GHz that same work keeps the CPU 80% busy, so the 1.25 factor is what leaves 20% headroom.
  - **performance** and **powersave** pin the frequency to the maximum or the minimum. They're useful in experiments, to rule frequency changes in or out as a cause.
  - **ondemand** and **conservative** are the older sampling governors.
- **The thermal framework** implements the zones and trip points. Trip types include *passive* (start throttling), *hot* (notify), and *critical* (shut down). When a passive trip is crossed, a thermal governor throttles the cooling devices:
  - `step_wise` lowers the cooling device one step at a time while the temperature keeps rising, and raises it again as it falls.
  - `power_allocator` treats the problem as a power budget ([docs](https://docs.kernel.org/driver-api/thermal/power_allocator.html)). From the gap between the current and target temperature, a control loop (a PID controller) computes how many watts the zone may use, then splits that budget between the CPU clusters and the GPU according to what each requests and per-device weights.
- **Battery state** lives in the `power_supply` class: `/sys/class/power_supply/battery/` shows capacity, current now and voltage. It's fed by the **fuel gauge** driver; a fuel gauge is a chip that measures current flowing in and out of the battery and estimates its charge.

## 7.4 System sleep and wakeup sources

### The concept: sleep states

**What it is.** System sleep takes the whole device into a low-power state while keeping the contents of memory, so it can resume exactly where it left off.

**Why it exists.** Idle states save power per CPU, but devices, memory controllers and the chip's interconnect stay powered. When nothing at all needs to run (screen off, phone in a pocket), taking everything down saves far more.

**The ladder, from light to deep:**

1. **Suspend-to-idle:** freeze all programs, power down devices, and put every CPU in its deepest idle state. It's pure software and works on any hardware, so it wakes fastest.
2. **Suspend-to-RAM:** additionally ask firmware to power off the CPUs and most of the chip. Only RAM stays powered, in **self-refresh**. DRAM stores bits as charge that leaks away, so each cell must be re-read and rewritten every few tens of milliseconds or it forgets. In self-refresh, the RAM chips do this themselves with an internal timer, so the memory controller and CPUs can be off. This saves more but wakes slower, because the CPUs and firmware have to restart.
3. **Hibernate:** write memory to storage and power off completely. Rare on phones, because resuming means reading gigabytes back from storage.

PCs name these ACPI S0ix (Windows "Modern Standby"), S3 and S4.

**When it happens.** A laptop suspends when you close the lid. A phone **suspends opportunistically**: whenever nothing holds it awake, it suspends, often many times a minute with the screen off. A **wakeup interrupt** (the modem receiving a call, a button, an alarm timer) brings it back. Each wake is short, and every second suspended saves battery.

**How suspend proceeds.**

1. **Freeze user space.** Every program is stopped at a safe point. That way, no program touches a device while it's being powered down, and none is mid-request when the hardware disappears.
2. **Suspend devices, children before parents.** A sensor sits on a bus controller, and the sensor's driver needs the bus to save the sensor's settings. So the sensor goes first, then the bus. Resume runs in the opposite order, parents first, for the same reason.
3. **Take the CPUs down**, then idle or power off the chip.

The total time to resume is the sum of every driver's resume work, so one slow driver delays everyone.

### The concept: the lost-wakeup race

**What it is.** An event that arrives just as the system decides to sleep can be "lost": it's queued but not handled, and the device sleeps until something unrelated wakes it.

**Following one example.** You press the power button to wake the screen at the very moment the phone is starting to suspend.

1. The button's interrupt fires. The driver queues a "button pressed" event for the program that manages the screen.
2. Before that program gets to run and read the event, the suspend path freezes all programs and powers down.
3. The press sits in the queue. The screen stays dark until a later interrupt (a notification, a second press) wakes the device. To the user, the button "didn't work".

```mermaid
sequenceDiagram
  participant B as Button + driver
  participant P as Program that reads events
  participant S as Suspend path
  S->>S: decides: nothing to do, suspend
  B->>B: press: event queued
  S->>P: freeze all programs
  Note over P: frozen before reading the event
  S->>S: power down, sleep
  Note over B,S: event sits unread until<br/>something else wakes the device
```
*Figure 7.4: the race without a fix. The event arrived after the decision to sleep but before any program could read it.*

**The fix has two halves.**

1. **Kernel side:** the driver holds a "keep the system awake" flag from the moment the event arrives until a program has read it. Suspend refuses to start, or aborts if it has started, while any such flag is held. In the example, the button driver sets the flag in step 1, so suspend backs out.
2. **Program side:** a check-and-sleep handshake. A program can't just check "any events?" and then ask to sleep, because an event could arrive between the check and the request. So the kernel keeps a counter of wakeup events. The program reads the counter, handles all pending events, then asks to suspend "only if the counter is still N". If an event slipped in, the counter moved, so the request fails and the program goes back and handles it.

Android's **wakelocks** are this "keep awake" flag offered to apps and system services: while any wakelock is held, the device stays out of suspend. A wakelock that's taken and never released, for example in an error path, is the classic battery-drain bug.

**Freezing apps without suspending.** Suspend freezes all programs. An OS can also freeze just the apps the user isn't using. Android's **cached apps freezer** (Android 11+) keeps background apps in RAM but stops all their threads, so they use no CPU, yet they resume instantly instead of cold-starting ([AOSP](https://source.android.com/docs/core/perf/cached-apps-freezer)). It uses Linux **cgroups** (control groups, which put processes into groups the kernel can manage together), specifically the cgroup v2 freezer, which stops every thread in a group at once. iOS suspends background apps in a similar way.

### In Linux: entering sleep

Writing a word to `/sys/power/state` enters sleep ([docs](https://docs.kernel.org/admin-guide/pm/sleep-states.html)):

- `freeze` means suspend-to-idle, which Linux calls **s2idle**.
- `disk` means hibernation.
- `mem` means whatever `/sys/power/mem_sleep` selects. That file lists the modes the platform supports: `s2idle` (always present), `deep` (suspend-to-RAM, where firmware powers the CPUs off and back on through PSCI) and, on some platforms, `shallow` (a light standby mode). The selected one is shown in brackets.

**The suspend sequence.** The **PM core** (the kernel's central power-management code) drives the whole sequence. Each driver supplies callbacks that the PM core calls in phases. The phases exist so that drivers whose work depends on other devices can choose a later or earlier slot:

- `prepare()` gets ready (for example, stops accepting new requests).
- `suspend()` saves the device's state and powers it down.
- `suspend_late()` runs after every device's `suspend()`, for work that must come after other devices are quiet.
- The kernel then disables device interrupts, except those armed to wake the system. (Kernel code and logs call an interrupt line an **IRQ**, for "interrupt request".)
- `suspend_noirq()` runs with device interrupts off, for final steps that must not race with the device's own interrupt handler.

Resume calls the mirror images in reverse: `resume_noirq()`, `resume_early()`, `resume()`.

```mermaid
sequenceDiagram
  participant U as User space
  participant PM as PM core
  participant D as Drivers (children first)
  participant C as CPUs / firmware
  U->>PM: write "mem" to /sys/power/state
  PM->>U: freeze all tasks
  PM->>D: prepare(), suspend()
  PM->>D: suspend_late()
  Note over PM: disable IRQs except wake IRQs
  PM->>D: suspend_noirq()
  PM->>C: CPUs off (deep) or idle (s2idle)
  Note over C: asleep until a wake IRQ
  C->>PM: wake IRQ fires
  PM->>D: resume_noirq(), resume_early(), resume()
  PM->>U: thaw tasks
```

*Figure 7.5: suspend runs device callbacks children-before-parents in phases; resume mirrors it. If any callback fails, the PM core undoes the steps already done and the system stays awake.*

Two debugging aids:

- Writing `1` to `/sys/power/pm_print_times` logs how long each device's suspend and resume callbacks took, which is how you find the one slow driver.
- `/sys/power/pm_test` runs the sequence only partway (stop after freezing, after devices, after the platform step…) and then resumes. If suspend hangs or fails, this tells you which stage is at fault.

### In Linux: wakeup interrupts

**Why a wake interrupt must be marked.** During suspend the kernel disables device interrupts, so drivers' handlers can't run against powered-down hardware. In deep sleep, the main interrupt controller may be off as well, and a small always-on block of the chip watches the few lines that may wake it. So a driver must explicitly say "this line may wake the system", or the press of a button simply won't register.

- A driver marks its device wakeup-capable once, in **probe** (the driver function that runs when the kernel matches it to a device), with `device_init_wakeup()`. This registers the device as able to wake the system and enables that by default.
- In its suspend callback, the driver arms its interrupt with `enable_irq_wake()`, which tells the interrupt controller to keep this line able to wake the system while asleep. It checks `device_may_wakeup()` first, because user space can switch wakeup off per device.
- When the device's main interrupt can't work during sleep, a separate dedicated wake pin is attached with `dev_pm_set_wake_irq()`.

Don't confuse this with **`IRQF_NO_SUSPEND`**. That flag keeps an interrupt's handler enabled through suspend, which is needed for things like timers and **IPIs** (inter-processor interrupts, which CPUs send each other). It doesn't make the interrupt wake anything ([docs](https://docs.kernel.org/power/suspend-and-interrupts.html)).

### In Linux: wakeup sources and the handshake

These are the two halves of the race fix:

1. **Wakeup sources** are the kernel's keep-awake flags. The driver calls `pm_stay_awake()` when the event arrives, which marks its wakeup source active. It calls `pm_relax()`, which marks it inactive, once user space has consumed the event. While any source is active, suspend refuses to start, or aborts at its next check.
2. **`/sys/power/wakeup_count`** is the handshake. Reading it returns the number of wakeup events so far, and the read *blocks* while any wakeup event is still being processed. User space reads N, finishes handling events, writes N back, and then requests suspend. The write fails if the count is no longer N. If the write succeeds, the kernel still aborts the coming suspend if a new wakeup event arrives. Android's wakelocks and its suspend service are built on exactly this.

```mermaid
sequenceDiagram
  participant H as Device + driver
  participant K as PM core
  participant U as User space
  U->>K: read wakeup_count (= 41)
  H->>K: IRQ: pm_stay_awake() (event in progress)
  U->>K: write 41 back
  K-->>U: fails: event in progress
  U->>H: read() the event
  H->>K: queue empty: pm_relax() (count 42)
  U->>K: read 42, write 42, write "mem"
  Note over K: no active sources: suspend
```

*Figure 7.6: an in-progress event makes the write-back fail. The count only moves on once the driver relaxes, so neither the kernel nor user space can suspend past an unhandled event.*

**The driver side, as real API usage.** Three pieces of background first:

- A **threaded interrupt handler** is an interrupt handler that runs in its own kernel thread rather than in the interrupt itself. It's allowed to sleep, which a normal handler is not.
- A **kfifo** is the kernel's simple first-in, first-out queue.
- `wake_up_interruptible()` wakes any program sleeping in `read()` on this device.

What to notice: the flag goes up in the handler and comes down only when the queue is empty.

```c
device_init_wakeup(dev, true);                 /* probe: may wake the system */

static irqreturn_t btn_thread(int irq, void *data)   /* threaded IRQ handler */
{
	struct btn *b = data;

	pm_stay_awake(b->dev);                 /* hold the system awake... */
	kfifo_put(&b->events, read_event(b));
	wake_up_interruptible(&b->wq);
	return IRQ_HANDLED;
}

if (kfifo_is_empty(&b->events))                /* in read(): ...until user space drains it */
	pm_relax(b->dev);

if (device_may_wakeup(dev))                    /* in the suspend callback */
	enable_irq_wake(b->irq);               /* keep this IRQ able to wake us */
```

### "Why won't it stay asleep?"

A device losing 15% overnight is the classic interview prompt. The method is the same on any OS: did it sleep, what held it awake, what woke it, what's on while it's awake, and measure. **debugfs** (`/sys/kernel/debug`) is a pseudo-filesystem of kernel debugging files, usually available on development builds. The Linux places to look:

1. **Did it suspend at all?** `/sys/power/suspend_stats/` counts successful and failed suspends and names the last device that failed. Failures point at a driver's suspend callback returning an error.
2. **What kept it awake?** `/sys/kernel/debug/wakeup_sources` lists, per wakeup source, its total active time and event count. A source with hours of active time is a missing `pm_relax()` in a driver or a user-space wakelock that's never released.
3. **What woke it?** `/sys/power/pm_wakeup_irq` gives the first wakeup interrupt of the last suspend/resume cycle, and `/proc/interrupts` gives counts per interrupt line. A modem or Wi-Fi chip waking the system every few seconds is a classic: each wake costs not just its own handling but also the full resume and re-suspend (section 19.10 covers Wi-Fi wake-ups and packet filtering while asleep).
4. **Is anything on while awake?** Look for devices stuck at `active` in `power/runtime_status` (section 7.5), and CPUs not reaching deep idle states (`cpuidle/state*/usage`, section 7.2).
5. **Measure.** Per-rail current from the **PMIC** (power management IC, the chip that supplies and measures the power rails), or from an external power monitor, ties the software story to milliamps.

## 7.5 Runtime PM: powering one device down

### The concept

**What it is.** Per-device power management powers down an individual idle device while the rest of the system keeps running: a touch controller when the screen is off, a camera when no app uses it. PCs describe the levels as ACPI device states D0 (on) to D3 (off).

**Why it exists.** System sleep only happens when *everything* is idle. During normal use, the screen is on but the camera, GPS and fingerprint sensor are each idle most of the time, and each leaks power while powered.

**Why a usage count.** Several code paths may use a device at once: a read from one app, an interrupt, a configuration change. None of them alone knows whether the others still need the device. A shared count answers "is anybody using it?", exactly like a reference count on an object:

- Anyone about to touch the hardware takes a reference. If the count goes from 0 to 1, the device is powered up first, and the caller waits until it's ready.
- When the count drops back to zero, the device is idle.

**Why an autosuspend delay.** Powering a device down and up has a cost: saving and restoring its registers, waiting for its supply voltage and clock to settle. Suppose a sensor is read every 10 ms during a gesture and takes 2 ms to power up. Powering it down between every read would add 2 ms of latency and extra energy to every read. So after the count reaches zero, the system waits a short **autosuspend** delay (say 100 ms) before powering down. A new request within the delay simply cancels the power-down.

**Hierarchy.**

- A parent (a bus controller) can't power down while a child (a sensor on that bus) is active, because the child needs the bus to work.
- A **power domain** is a group of blocks that share one power switch. It can be cut only when every device in it is down.

**Following one example.** An app reads one sample from a sensor that's been idle for a minute.

1. The read path takes a reference: count 0 → 1. The device is SUSPENDED, so the driver's power-up hook runs: enable its clock, restore its registers. The device is now ACTIVE.
2. The driver reads the sample from the device's registers.
3. The read path drops its reference: count 1 → 0, and the 100 ms autosuspend timer starts.
4. No new request arrives within 100 ms, so the driver's power-down hook runs: save registers, gate the clock, maybe let the power domain turn off. The device is SUSPENDED again.

```mermaid
stateDiagram-v2
  direction LR
  SUSPENDED --> RESUMING: get (count 0→1)
  RESUMING --> ACTIVE: resume hook ok
  ACTIVE --> SUSPENDING: count 0 + idle delay
  SUSPENDING --> SUSPENDED: suspend hook ok
  SUSPENDING --> ACTIVE: busy, or new get
```

*Figure 7.7: per-device power states. Once per-device power management is enabled, the usage count, not the driver, decides when the device may leave ACTIVE.*

**The classic bugs, on any OS:**

- **Unbalanced get/put.** One leaked reference keeps the device on forever, which drains the battery but crashes nothing, so it's easy to miss. An extra put powers the device down in the middle of a transfer.
- **Touching registers while powered down.** A register read is a request on the chip's internal bus that the device must answer. With its clock gated or power cut, the device can't answer, so the bus either waits forever (a hang) or returns an error, which arm64 reports as an **external abort**, a crash.
- **An interrupt for a powered-down device.** A normal interrupt handler runs in **atomic context**: it borrows whatever thread was running, so it must not sleep, because there's no thread of its own to put to sleep. Powering a device up usually means waiting (for clocks and supplies to settle), which means sleeping. So the handler must hand the work to a thread that can take a reference and wait.

### In Linux

This is **runtime PM** ([docs](https://docs.kernel.org/power/runtime_pm.html)). The driver supplies `runtime_suspend()` and `runtime_resume()` callbacks (the power-down and power-up hooks), and the PM core owns the usage count. The callbacks run in process context with interrupts enabled, so they may sleep.

The pattern every I/O path follows (section 9.2 shows the probe-side setup). What to notice: the get comes before the first register access, and the put comes after the last.

```c
static int demo_read_sample(struct demo_dev *d, u32 *val)
{
	/* Resume if needed; take a reference only on success. */
	int ret = pm_runtime_resume_and_get(d->dev);

	if (ret < 0)
		return ret;
	*val = readl(d->regs + REG_DATA);        /* safe: clocks are on */
	pm_runtime_mark_last_busy(d->dev);       /* restart the autosuspend timer */
	pm_runtime_put_autosuspend(d->dev);      /* drop the ref; suspend after the delay */
	return 0;
}
```

- `pm_runtime_resume_and_get()` powers the device up if needed and takes a reference, but only if the power-up succeeded; on failure the count is left unchanged. The older `pm_runtime_get_sync()` leaves the count raised even when it returns an error. Callers that just returned the error without a matching put leaked a reference, and the device then never powers down: a classic leak.
- `pm_runtime_mark_last_busy()` records "used just now", so the autosuspend delay counts from this moment.
- `pm_runtime_put_autosuspend()` drops the reference. If the count reaches zero, the power-down is scheduled after the delay rather than done immediately.
- `devm_pm_runtime_enable()` turns runtime PM on in probe and turns it off automatically when the driver is removed. ("devm" functions are undone automatically when the driver detaches, so error paths can't forget them.)
- **Initial state.** Runtime PM starts disabled for every device, with its status recorded as SUSPENDED. If the hardware is actually on at probe, the driver must say so (`pm_runtime_set_active()`) before enabling, or the PM core will believe it's off.
- A runtime suspend callback that returns `-EBUSY` (or `-EAGAIN`) keeps the device ACTIVE. That's how a driver says "not now, I still have work in flight".
- **Debugging.** `/sys/devices/.../power/runtime_status` shows the state. Writing `on` to `power/control` forbids runtime suspend, and `auto` allows it again. Forcing `on` is the quickest test of whether runtime PM is causing a bug: if the bug disappears, look at the suspend/resume callbacks.

Interview line: "Runtime PM is a refcount on the hardware's power. I treat a get/put imbalance like a leaked lock: it doesn't crash, it just drains the battery, so I check it with `runtime_status` and the wakeup-source stats."

## 7.6 Boot chain and boot time

### The concept

**What it is.** Boot is the sequence of programs that takes a chip from power-on to a running OS, each stage loading and handing off to the next.

**Why it takes several stages.** At power-on almost nothing works. The main memory, DRAM, needs its controller configured and calibrated for the specific memory chips before it can be used at all. Until then the only memory is a small on-chip SRAM, typically a few hundred KB. So the first program must be tiny and run from SRAM, and its main job is to bring up DRAM. Only then can a bigger program, which knows about storage, file formats and displays, be loaded. Each stage can do more than the one before, so it can set up the next.

**Why each stage verifies the next.** If any stage ran code an attacker had modified, that code could tamper with everything after it, including the OS's security checks. So each stage checks the next stage's cryptographic signature before running it. Trust then extends only as far as an unbroken chain of checks. The chain needs a starting point that can't itself be tampered with: code in read-only memory on the chip and a public key burned into the chip's fuses. That starting point is the **root of trust**, and the sequence of checks is the **chain of trust** (Chapter 8 covers verified boot).

**The stages, in order:**

1. **Boot ROM:** code burned into the chip at the factory, so it can never be changed. It loads the first firmware stage from storage into SRAM and checks its signature against the key fused into the chip.
2. **Firmware and bootloader stages:** bring up DRAM and storage, start the secure-world firmware (which stays resident to handle privileged requests later, such as powering CPUs on and off), then load three things: the kernel, a **device tree** describing the hardware, and an **initramfs**. An initramfs is a small filesystem loaded into RAM with the kernel, which holds the tools needed to find and mount the real root filesystem.
3. **Kernel early init:** set up its own memory management, the scheduler, interrupts and timers, then start the other CPUs.
4. **Driver initialization:** start the subsystems and drivers built into the kernel, which find and set up the hardware.
5. **First user process:** mount the root filesystem and start the **init** process (process ID 1), the ancestor of every other program, which starts system services up to the first usable screen.

PCs follow the same shape with UEFI firmware and ACPI tables describing the hardware. Arm devices usually use a device tree. Phones follow this shape whether they run Android or iOS.

**The VMM bridge.** In your VMM's direct kernel boot, you load the kernel `Image` and a device tree into guest RAM, point a register at the device tree, set the program counter to the kernel's entry point and run the vCPU. You are playing the role of the firmware chain. On real hardware, the stages above do exactly that.

### In Linux

On arm64, the stages have these names:

- **SoC** (system on chip) is the single chip that holds the CPUs, GPU, memory controller and most devices of a phone.
- **Secure firmware.** On Arm, the most privileged level, EL3, runs a small **secure monitor**, often **TF-A** (Trusted Firmware-A, the reference implementation). It stays resident after boot and later handles PSCI calls such as "power this CPU off" and "suspend the system" (section 7.2).
- **Bootloader.** U-Boot (common on embedded boards) or Android's bootloader (ABL on Qualcomm phones) loads the kernel `Image` and the **DTB** (device tree blob, the compiled device tree) into RAM.
- **Kernel entry** ([arm64 booting](https://docs.kernel.org/arch/arm64/booting.html)). The rules exist so the kernel starts from a known state:
  - The MMU (the unit that translates virtual to physical addresses) must be off. The kernel builds its own page tables, and the bootloader's mappings would mean nothing to it.
  - Register `x0` holds the device tree's physical address, because the kernel learns the hardware from the device tree before it can do anything else.
  - The CPU should enter at EL2 (the hypervisor level), so that KVM or pKVM (protected KVM, the hypervisor Android uses) can use the virtualization features (section 4.6). Entering at EL1 is allowed, but then the kernel can't run VMs.
  - arm64 has no built-in decompressor, so if the image is compressed (`Image.gz`), the bootloader must decompress it first.
- **`start_kernel()`** is the first C function of the kernel proper. It sets up memory management, the scheduler, interrupts and timers, parses the kernel command line (boot options the bootloader passes as a text string), and then starts the other CPUs through PSCI.
- **Initcalls.** Every built-in subsystem and driver registers an init function at a level: `early`, `core`, `postcore`, `arch`, `subsys`, `fs`, `device`, `late`. The kernel calls all functions of one level before moving to the next. Levels exist because of dependencies: a driver can't register on a bus until the bus type exists, and the bus type needs the core driver model first. A driver's `module_init()` becomes a `device`-level initcall when it's built into the kernel. This is where most built-in drivers probe (Chapter 9).
- **Root and `/init`.** The kernel mounts the initramfs or the root filesystem and runs `/init` as PID 1.

```mermaid
flowchart TB
  subgraph FW["Firmware (before the kernel)"]
    direction LR
    A["Boot ROM<br/>in the SoC, immutable;<br/>verifies next stage"] --> B["Early firmware<br/>initializes DRAM"]
    B --> C["Secure firmware, EL3<br/>(e.g. TF-A): PSCI"]
    C --> D["Bootloader<br/>(U-Boot, Android ABL)<br/>loads Image, DTB"]
  end
  subgraph KR["Kernel"]
    direction LR
    E["Entry at EL2<br/>MMU off,<br/>x0 = DTB address"] --> F["start_kernel()<br/>memory, scheduler,<br/>IRQs, timers"]
    F --> G["initcalls<br/>built-in drivers<br/>probe"]
    G --> H["mount root<br/>or initramfs"]
    H --> I["/init (PID 1)<br/>services,<br/>first frame"]
  end
  FW --> KR
```

*Figure 7.8: the arm64 boot chain. Everything up to the kernel entry is firmware; everything from `start_kernel()` on is the kernel.*

#### Measuring and cutting boot time

**Why measure per stage.** Boot time is the sum of every stage. Each stage is owned by different code, often by different teams, so first find which stage dominates.

| Stage | Measure with | Typical fixes |
| --- | --- | --- |
| Firmware / bootloader | Timestamps on the serial console; the bootloader's own timers | Skip hardware set-up the kernel repeats anyway; don't probe storage you won't boot from |
| Kernel | `printk.time=1 initcall_debug` on the kernel command line (timestamps every log line and logs how long each initcall took); `scripts/bootgraph.pl` draws it | Drop unused drivers, probe asynchronously, fix deferrals, quiet the console |
| User space | `systemd-analyze blame` / `critical-chain`, or the init system's equivalent | Start services in parallel; start non-critical ones after the first frame |

Kernel-side techniques worth naming, each with its reason:

- **Build only what the device has.** Every built-in driver's initcall runs at boot, even if its hardware is absent. Build drivers needed only later (say, for a rarely used accessory) as **modules**, files of kernel code loaded at run time, and load them after the UI is up.
- **Async probing.** By default, built-in drivers probe one after another on the boot thread, so a driver that waits 100 ms for a sensor to power up delays everything behind it by 100 ms. Setting `.probe_type = PROBE_PREFER_ASYNCHRONOUS` in the driver lets its probe run in parallel on another thread.
- **Fix probe deferral.** A driver whose dependency isn't ready yet (its clock, its power regulator, or a **GPIO**, a general-purpose input/output pin, owned by another controller) returns `-EPROBE_DEFER`, and the kernel retries it later, after other drivers have probed. Long chains of retries waste boot time. `/sys/kernel/debug/devices_deferred` lists who's still waiting and why.
- **Quiet console.** A serial console at 115,200 baud sends 10 bits per byte (8 data bits plus start and stop bits), so 11,520 bytes a second. A boot that prints 50 KB of log to it spends about 4 seconds just printing, if the printing isn't deferred. Use `quiet` or a lower log level on production builds.
- **Choose compression by measurement.** A compressed kernel is smaller, so it reads from storage faster, but it costs CPU time to decompress. On slow storage compression wins; on fast flash, decompression can cost more than the read it saves. Measure load + decompress time on your actual device.

**Resume matters more.** Most days a phone resumes from suspend rather than cold-booting, often hundreds of times. So resume latency (section 7.4, measured with `pm_print_times`) usually matters more to users than boot time.

## Self-test

1. Why does lowering frequency save more than proportionally?
   <details><summary>Answer</summary>Switching power ∝ C·V²·f, and a lower frequency lets the chip run reliably at a lower voltage, so power falls with V² as well as with f. Halving f and going from 1.0 V to 0.8 V gives 0.5 × 0.64 = 0.32 of the power.</details>
2. What is the difference between clock gating and power gating, and why does it matter?
   <details><summary>Answer</summary>Clock gating stops the clock: switching power stops, state is kept, wake-up is instant, but the block still leaks. Power gating cuts the supply: leakage stops too, but state is lost and must be saved and restored, so it only pays off for longer idle periods.</details>
3. Race to idle or run slow: what decides which saves more energy?
   <details><summary>Answer</summary>How much leakage running longer costs, versus the extra V² switching cost of the fast operating point. Use a measured energy model; neither always wins.</details>
4. How does the OS choose an idle state, and why is a wrong guess costly both ways?
   <details><summary>Answer</summary>It predicts the idle duration (next timer, recent wake-up history) and picks the deepest state whose target residency fits the prediction and whose exit latency fits the current latency limit (PM QoS in Linux). Too shallow wastes leakage; too deep adds wake latency and can cost more energy to enter and leave than it saves.</details>
5. Why must the periodic tick stop on idle CPUs?
   <details><summary>Answer</summary>It fires every 1–10 ms, which would wake the CPU before deep states (which pay off only after several ms) could save anything.</details>
6. What does schedutil base its decision on, and where does its headroom come from?
   <details><summary>Answer</summary>The scheduler's recent utilization for the CPU (measured against full speed), per cpufreq policy (cluster). It requests 1.25 × utilization × max frequency, so at the chosen frequency the CPU is about 80% busy, leaving 20% headroom.</details>
7. Why is sustained performance on a fanless device limited by heat rather than battery?
   <details><summary>Answer</summary>It can only shed a few watts continuously through its surface. Once temperature crosses a trip point, thermal management caps CPU/GPU frequency. Peak performance lasts seconds to minutes.</details>
8. Suspend-to-idle vs. suspend-to-RAM?
   <details><summary>Answer</summary>Suspend-to-idle (s2idle) is pure software: programs frozen, devices suspended, CPUs in their deepest idle state; it wakes fast. Suspend-to-RAM (deep) also powers off the CPUs through firmware (PSCI), leaving only RAM in self-refresh; it saves more and wakes slower.</details>
9. In what order are devices suspended, and why?
   <details><summary>Answer</summary>Children before parents (and resumed parents first), because a child needs its parent bus or controller to talk to its hardware while it saves its state.</details>
10. Explain the lost-wakeup race and both halves of its fix.
    <details><summary>Answer</summary>An event arrives after the system decides to sleep but before any program reads it, so it sits unhandled. Kernel half: the driver holds a wakeup source (`pm_stay_awake()`) until the event is consumed (`pm_relax()`), which blocks or aborts suspend. Program half: the `wakeup_count` handshake (read N, handle events, write N back, then suspend) fails if a new event arrived in between.</details>
11. `IRQF_NO_SUSPEND` or `enable_irq_wake()`?
    <details><summary>Answer</summary>`IRQF_NO_SUSPEND` keeps a handler enabled through suspend without waking the system. `enable_irq_wake()` arms the interrupt line so it can wake the system from sleep.</details>
12. Why is per-device power a reference count, and what does a leaked reference cost?
    <details><summary>Answer</summary>Several paths may use the device at once, and it may power down only when none do. A leaked reference doesn't crash anything; the device just never powers down, which drains the battery.</details>
13. Why does runtime PM wait an autosuspend delay before powering down?
    <details><summary>Answer</summary>Powering up costs time and energy. If requests come in bursts, powering down between them would add that cost to every request. The delay lets a burst finish first.</details>
14. Why prefer `pm_runtime_resume_and_get()` over `pm_runtime_get_sync()`?
    <details><summary>Answer</summary>On failure it leaves the usage count unchanged, so a failed resume can't leak a reference and keep the device on forever. `pm_runtime_get_sync()` raises the count even when it fails.</details>
15. A device loses 15% overnight. Where do you look?
    <details><summary>Answer</summary>Suspend stats (did it sleep?), wakeup-source active times and counts (what held it awake?), the last wake IRQ and per-IRQ counts (what woke it?), devices stuck active in runtime PM, CPU idle-state usage, then per-rail current.</details>
16. Why does boot need several stages, and what is the root of trust?
    <details><summary>Answer</summary>At power-on DRAM isn't usable, so a tiny first stage running from on-chip SRAM must bring up DRAM before bigger stages can load. The root of trust is the immutable Boot ROM plus a key fused into the chip; each stage verifies the next stage's signature, so trust extends only along an unbroken chain of checks.</details>
17. What does the kernel expect at entry on arm64, and why?
    <details><summary>Answer</summary>MMU off (the kernel builds its own page tables), `x0` = physical address of the device tree (so it can learn the hardware), CPU at EL2 preferably (so KVM can use virtualization), and an already decompressed `Image` (arm64 has no self-decompressor).</details>
18. Kernel boot is 4 s and the target is 1.5 s. First steps?
    <details><summary>Answer</summary>Measure per initcall (`initcall_debug`, `printk.time`), drop or modularize unneeded drivers, make slow probes asynchronous, fix deferral chains, quiet the console.</details>
