# Chapter 7: Power management and boot

> **Why it matters:** a consumer device lives or dies by battery life, heat and how fast it wakes. Both postings expect you to reason about "why won't it stay asleep", how a driver powers a device down, and what happens between power-on and the first process. Expect it in the systems/kernel round and in device design questions (Chapter 12).

## At a glance

**The concepts (any OS):**

- **Power = switching + leakage.** Switching power ∝ C·V²·f, so lowering voltage together with frequency wins big; leakage flows whenever a block is powered, so switching blocks off wins bigger.
- **Five mechanisms, by scope:** frequency scaling (CPU speed while busy), CPU idle states (sleep depth while idle), per-device power management, system sleep (everything), thermal management (caps all of the above when hot).
- **Idle-state choice is a prediction:** deeper states save more but cost more to enter and leave. Pick the deepest state that pays off for the predicted idle time and still wakes fast enough.
- **Frequency scaling (DVFS)** picks a voltage/frequency pair per cluster from a demand estimate, with headroom so a load spike doesn't miss a frame.
- **Thermal:** a fanless device can shed only a few watts, so sustained performance is limited by skin temperature, not battery. Crossing a temperature threshold caps CPU/GPU frequency.
- **System sleep:** freeze user space, power down devices children-first, then idle or power off the CPUs. Light sleep wakes fast; deep sleep (RAM only in self-refresh) saves more. Phones sleep opportunistically, many times a minute.
- **The lost-wakeup race:** an event arrives just as the system decides to sleep. Fix: a "keep awake" flag held from the moment the event arrives until user space consumes it (Android's wakelocks), plus a handshake so user space can't miss an event that arrived just before it asked to sleep.
- **Per-device power is a reference count:** take a reference before touching hardware, drop it after; at zero (plus a short delay) the device powers down. A leaked reference = a device that never sleeps = battery drain.
- **Boot is a chain of trust:** immutable ROM → firmware stages (each verifying the next) → kernel + hardware description → drivers → first user process. It's what your VMM does for a guest in direct kernel boot.
- **Users feel resume time more than cold boot.** A phone resumes from sleep hundreds of times a day.

**In Linux:** frequency is **cpufreq** (governor `schedutil`), idle is **cpuidle**, thermal is the **thermal framework**, system sleep is `/sys/power/state` (`s2idle` or `deep`), the keep-awake flag is a **wakeup source** (`pm_stay_awake()`), the handshake is `/sys/power/wakeup_count`, per-device power is **runtime PM** (`pm_runtime_resume_and_get()` / `pm_runtime_put_autosuspend()`), boot runs `start_kernel()` then **initcalls**.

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

*Figure 7.1: the power stack. Per-device power and the CPU mechanisms run all the time while the system is awake; system sleep takes everything down together.*

## 7.1 Where the power goes

### The concept

A chip burns power in two ways. **Dynamic (switching) power** is spent charging and discharging transistors on every clock edge: roughly proportional to capacitance × voltage² × frequency. **Leakage (static) power** flows through any powered transistor, even when the clock is stopped.

Two consequences drive every mechanism in this chapter:

1. **Lower V with f.** A CPU needs a higher voltage to run at a higher frequency. Halving frequency lets you also drop voltage, so power falls much faster than performance. This pairing is **DVFS** (dynamic voltage and frequency scaling).
2. **Off beats slow.** **Clock gating** (stop the clock to a block) stops dynamic power; only **power gating** (cut its supply) stops leakage. That's why idle states, per-device power management and system sleep all aim to turn blocks *off*.

A trade-off to say out loud: **race to idle** (run fast, finish, sleep deep) versus **run slow** (low voltage, stay busy longer). Which wins depends on how much leakage the deep idle state saves versus the voltage premium of the fast operating point. Modern OSes lean on measured energy models instead of guessing.

## 7.2 CPU idle states

### The concept

When a CPU has nothing to run, the OS puts it into an **idle state**. States range from "stop the clock, keep everything" to "power off the core and its caches". Each has two numbers:

- **Exit latency:** how long it takes to wake from the state.
- **Target residency:** the minimum time you must stay in the state for it to save energy, since entering and leaving costs energy too.

| Typical Arm state | What's off | Exit latency (Snapdragon 865 example) | Saves |
| --- | --- | --- | --- |
| WFI | Core clock gated; state kept | Around a microsecond | A little |
| Core power-down | Core powered off; registers and L1 lost | ~0.5 ms (little) to ~1 ms (big); pays off after ~4 ms | Leakage of one core |
| Cluster power-down | Whole cluster incl. shared L3 | ~6.5 ms; pays off after ~10 ms | Leakage of the cluster |

The example numbers are the `exit-latency-us` and `min-residency-us` values in the mainline device tree for that SoC (`sm8250.dtsi`); other chips differ, but the orders of magnitude (µs, ~1 ms, several ms) are typical.

**Choosing a state is prediction.** When a CPU goes idle, the OS estimates how long it will stay idle (from the next timer and recent wakeup history) and picks the deepest state whose target residency fits that estimate and whose exit latency the system can tolerate right now. Wrong guesses cost both ways: too shallow wastes leakage; too deep adds wake latency (a dropped frame or a slow touch response).

**Don't wake up for nothing.** A periodic timer tick wakes every CPU every few milliseconds, so it never reaches deep states. Modern OSes stop the tick on idle CPUs (**tickless idle**), and batch timers so CPUs sleep in long stretches. x86 calls idle states **C-states**; on Arm they're described by firmware tables or the device tree.

### In Linux

- **cpuidle** (the subsystem that chooses how deeply an idle CPU sleeps) runs from the scheduler's **idle task**. Its governor is `menu` or `teo` ([docs](https://docs.kernel.org/admin-guide/pm/cpuidle.html)).
- On Arm, states are entered through **PSCI** (the standard firmware interface for CPU power operations, running at EL3).
- **PM QoS** is the current latency limit: drivers or user space that can't tolerate slow wakeups lower it, and cpuidle skips states that are too slow.
- **Tickless idle** is `NO_HZ`.
- To see it: `/sys/devices/system/cpu/cpu0/cpuidle/state*/` has each state's `name`, `latency`, `residency`, `usage` and `time`.

**The VMM bridge.** KVM's halt polling (section 4.3) is the same trade-off. Spinning briefly instead of sleeping costs power but saves wake-up latency. When a guest executes `WFI`, KVM blocks the vCPU thread, and if nothing else is runnable the host CPU itself goes through cpuidle.

## 7.3 CPU frequency and thermal limits

### The concept

**Frequency scaling.** CPUs that share a clock and voltage rail (usually a cluster) change frequency together. The allowed settings are **operating points**: a frequency with the voltage it needs. A **governor** picks one from an estimate of demand:

- **Demand-driven from the scheduler** (modern): the scheduler knows how busy each CPU is and which threads just arrived, so it can raise frequency the moment work lands.
- **Sampling** (older): measure load on a timer and react. Slower, and blind to which thread caused it.
- Either way, leave **headroom** so a load spike doesn't miss a deadline before the governor reacts.

On phones the CPUs are heterogeneous (big and little cores), so "which core" and "what frequency" are one decision. Chapter 6 covers how the scheduler makes it.

**Thermal management.** Temperature sensors are grouped into zones, each with thresholds. Crossing a threshold makes a policy throttle **cooling devices**, which on a phone almost always means capping CPU/GPU frequency (there's no fan). The last threshold means shutdown.

Why it matters for an AI device: a fanless handheld can shed only a few watts continuously, so sustained on-device inference is limited by heat before battery. "Peak" numbers from a cold device last seconds. Android exposes this to apps through its thermal API; iOS through thermal-state notifications.

### In Linux

- **cpufreq** sets each CPU's clock. CPUs sharing a clock form one **policy**. Operating points are **OPPs**, listed in the device tree.
- Governors: **schedutil** (the default on most Arm devices) is called by the scheduler on every utilization update and requests roughly 1.25 × the frequency needed for the current load ([docs](https://docs.kernel.org/scheduler/schedutil.html)). **performance / powersave** pin to max or min (useful for experiments). **ondemand / conservative** are the older sampling governors.
- **Thermal framework:** **thermal zones** with **trip points** (passive, hot, critical). Crossing a passive trip makes a thermal governor (`step_wise`, or `power_allocator`, which budgets watts across CPU and GPU) throttle cooling devices; critical means shutdown.
- Battery state lives in the `power_supply` class (`/sys/class/power_supply/battery/`: capacity, current now, voltage), fed by a fuel-gauge driver. Measure drain as current over time, ideally per power rail.

## 7.4 System sleep and wakeup sources

### The concept

**System sleep** takes the whole device down when nothing needs to run. The general ladder, from light to deep:

1. **Suspend-to-idle:** freeze user space, power down devices, put every CPU in its deepest idle state. Software only, wakes fastest.
2. **Suspend-to-RAM:** also power off the CPUs through firmware; only RAM stays powered, in self-refresh. Saves more, wakes slower.
3. **Hibernate:** write memory to storage and power off. Rare on phones.

PCs name these ACPI S0ix (Windows "Modern Standby"), S3 and S4. A phone **suspends opportunistically**: whenever nothing holds it awake, it suspends, often many times a minute, and a wakeup interrupt (modem, button, timer) brings it back.

**Order matters.** Devices are suspended **children before parents** (a sensor before the bus controller it sits on, because the sensor needs the bus to save its state) and resumed parents first. Total resume time is the sum of every driver's callbacks, so one slow driver delays everyone.

**The lost-wakeup race.** A button press arrives just as the system decides to suspend. The driver queues the event, but the system goes to sleep before user space reads it, and the press is "lost" until something else wakes the device. Fix it on both sides:

1. **Kernel side:** a driver holds a "keep the system awake" flag from the moment an event arrives until user space has consumed it. Suspend refuses to proceed while any flag is held.
2. **User-space side:** a handshake. Read an event counter, finish handling events, then ask to suspend "only if the counter is still N". If an event slipped in, the request fails and you go back and handle it.

Android's **wakelocks** are this mechanism exposed to apps and system services: an app holding a wakelock keeps the device out of suspend. A leaked wakelock is the classic battery-drain bug.

**Freezing processes without suspending.** Suspend freezes all of user space; an OS can also freeze just the apps the user isn't using. Android's **cached apps freezer** (Android 11+) keeps background apps in RAM but stops all their threads with the Linux cgroup v2 freezer, so they burn no CPU yet resume instantly instead of cold-starting ([AOSP](https://source.android.com/docs/core/perf/cached-apps-freezer)). iOS suspends background apps in a similar way.

### In Linux

Writing to `/sys/power/state` enters sleep ([docs](https://docs.kernel.org/admin-guide/pm/sleep-states.html)): `freeze` is suspend-to-idle (**s2idle**), `disk` is hibernation, and `mem` means whatever `/sys/power/mem_sleep` selects: `s2idle` or `deep` (suspend-to-RAM, where firmware powers the CPUs off and back on through PSCI).

#### The suspend sequence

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

*Figure 7.2: suspend runs device callbacks children-before-parents in stages; resume mirrors it. Any callback that fails aborts and unwinds the whole transition.*

- **The `noirq` phase** runs after device interrupts are off, for work that must not race with the device's own handler.
- `/sys/power/pm_print_times` logs each callback's duration, and `/sys/power/pm_test` runs the sequence only partway (freezer, devices, platform…) to isolate a failing stage.

#### Wakeup interrupts and wakeup sources

A **wakeup interrupt** is one allowed to wake the system from sleep. A driver marks its device wakeup-capable once in probe with `device_init_wakeup()` (registers the device as a wakeup source and enables it), and arms its interrupt in the suspend callback with `enable_irq_wake()` (tells the interrupt controller to keep this line able to wake the system). When the device's main interrupt can't work in sleep, a dedicated wake pin is attached with `dev_pm_set_wake_irq()`.

Don't confuse it with **`IRQF_NO_SUSPEND`**: that flag keeps a handler running through suspend (timers, IPIs) but doesn't wake anything ([docs](https://docs.kernel.org/power/suspend-and-interrupts.html)).

The two halves of the race fix:

1. **Wakeup sources** are the kernel's keep-awake flags. The driver calls `pm_stay_awake()` (marks its wakeup source active) when the event arrives and `pm_relax()` (marks it inactive) once user space has consumed it. Suspend refuses to proceed, or aborts at its next checkpoint, while any source is active.
2. **`/sys/power/wakeup_count`** is the handshake. Read it (the read blocks while any wakeup event is in progress), finish handling events, write the same number back, then request suspend. The write fails if a wakeup event was registered or started in between. Android's wakelocks and suspend service are built on exactly this.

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

*Figure 7.3: an in-progress event makes the write-back fail; the count only moves on once the driver relaxes, so neither the kernel nor user space can suspend past an unhandled event.*

The driver side, as real API usage:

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

#### "Why won't it stay asleep?"

A device losing 15% overnight is the classic interview prompt. The method is the same on any OS (did it sleep, what held it awake, what woke it, what's on while awake, measure); the Linux places to look:

1. **Did it suspend at all?** `/sys/power/suspend_stats/` (success, fail, last failed device). Failures point at a driver's suspend callback.
2. **What kept it awake?** `/sys/kernel/debug/wakeup_sources` lists active time and event counts per source. A source with hours of active time is a leaked `pm_stay_awake()` or a user-space wakelock.
3. **What woke it?** `/sys/power/pm_wakeup_irq` gives the last wake IRQ; per-IRQ counts in `/proc/interrupts`. A modem or Wi-Fi waking every few seconds is a classic (section 19.10 covers Wi-Fi wake and packet filtering while asleep).
4. **Is anything on while awake?** Devices stuck in `power/runtime_status` = `active` (section 7.5), CPUs not reaching deep idle states (`cpuidle/state*/usage`).
5. **Measure.** Per-rail current from the PMIC (power management IC) or a power monitor ties the software story to milliamps.

## 7.5 Runtime PM: powering one device down

### The concept

**Per-device power management** powers down an individual idle device while the rest of the system keeps running: a touch controller when the screen is off, a camera when no app uses it. PCs describe the levels as ACPI device states D0 (on) to D3 (off).

The clean design is a **usage count** per device, like a refcount:

- Anyone about to touch the hardware takes a reference; the device is powered up first if needed.
- When the count drops to zero (and no child device is in use), the device is idle. After a short **autosuspend** delay (say 100 ms), so bursts of I/O don't thrash power on and off, the driver's "power down" hook runs: gate clocks, save registers, maybe cut the power domain.
- **Hierarchy:** a parent (a bus controller) can't power down while a child (a sensor on it) is active. A **power domain** (a supply rail shared by several blocks) is switched off only when every device in it is down.

```mermaid
stateDiagram-v2
  direction LR
  SUSPENDED --> RESUMING: get (count 0→1)
  RESUMING --> ACTIVE: resume hook ok
  ACTIVE --> SUSPENDING: count 0 + idle delay
  SUSPENDING --> SUSPENDED: suspend hook ok
  SUSPENDING --> ACTIVE: busy, or new get
```

*Figure 7.4: per-device power states. Once enabled, the usage counter, not the driver, decides when the device may leave ACTIVE.*

The classic bugs, on any OS:

- **Unbalanced get/put.** One leaked reference keeps the device on forever (battery drain). An extra put powers it down mid-transfer.
- **Touching registers while powered down.** With the clock gated, a register read on arm64 often hangs the bus or raises an external abort.
- **An interrupt for a powered-down device.** The handler can't sleep to power it up; it must defer to a thread that takes a reference.

### In Linux

This is **runtime PM** ([docs](https://docs.kernel.org/power/runtime_pm.html)). The driver supplies `runtime_suspend()` and `runtime_resume()` callbacks; the PM core owns the counter. The pattern every I/O path follows (section 9.2 shows the probe-side setup):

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

- `pm_runtime_resume_and_get()` keeps the reference only if the resume succeeded. The older `pm_runtime_get_sync()` leaves the count raised even on failure: a classic leak.
- `devm_pm_runtime_enable()` turns runtime PM on in probe and undoes it automatically on unbind.
- A device starts SUSPENDED until the driver enables runtime PM.
- A suspend callback returning `-EBUSY` keeps the device ACTIVE.
- Debugging: `/sys/devices/.../power/runtime_status` shows the state; writing `on` to `power/control` forbids runtime suspend (handy to test whether PM causes a bug), `auto` re-allows it.

Interview line: "Runtime PM is a refcount on the hardware's power. I treat a get/put imbalance like a leaked lock: it doesn't crash, it just drains the battery, so I check it with `runtime_status` and the wakeup-source stats."

## 7.6 Boot chain and boot time

### The concept

At power-on, nothing is set up: no DRAM controller, no MMU, no drivers. Boot is a sequence of ever-more-capable stages, each loading and handing off to the next:

1. **Boot ROM:** code burned into the chip, the only thing that can't be changed. It loads the first firmware stage from storage and checks its signature against a key fused into the chip. This is the **root of trust**.
2. **Firmware and bootloader stages:** bring up DRAM and storage, set up the secure-world firmware, then load the kernel, a description of the hardware, and an initial filesystem. Each stage verifies the next before running it, forming a **chain of trust** (Chapter 8 covers verified boot).
3. **Kernel early init:** set up memory management, the scheduler, interrupts and timers, then start the other CPUs.
4. **Driver initialization:** bring up the subsystems and drivers built into the kernel.
5. **First user process:** mount the root filesystem and start the init process, which starts services up to the first usable screen.

PCs do the same with UEFI firmware and ACPI tables describing the hardware; Arm devices usually use a device tree. Phones follow this shape whether they run Android or iOS.

**Bridge first:** in your VMM's direct kernel boot, you load the kernel `Image` and a device tree into guest RAM, point a register at the device tree, set the PC to the kernel entry and run. On real hardware the firmware chain does exactly that.

### In Linux

On arm64:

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

*Figure 7.5: the arm64 boot chain. Everything above the kernel entry is firmware; everything from `start_kernel()` on is the kernel.*

- **Secure firmware:** the EL3 secure monitor (often TF-A, Trusted Firmware-A) stays resident and later services PSCI calls such as CPU on/off and system suspend.
- **Kernel entry** ([arm64 booting](https://docs.kernel.org/arch/arm64/booting.html)): the MMU is off, `x0` holds the device tree's physical address, and the CPU should be at EL2 so KVM or pKVM can use it (section 4.6). arm64 has no self-decompressor: if the image is `Image.gz`, the bootloader decompresses it.
- `start_kernel()` (the first C function of the kernel proper): sets up memory management, the scheduler, interrupts and timers, parses the command line, then starts the other CPUs through PSCI.
- **Initcalls:** every built-in subsystem and driver registers an init function at a level (`early`, `core`, `postcore`, `arch`, `subsys`, `fs`, `device`, `late`), and the kernel calls them in that order. A driver's `module_init()` becomes a `device` level initcall when built in. This is where most built-in drivers probe (Chapter 9).
- **Root and `/init`:** mount the initramfs or root filesystem and exec `/init` as PID 1.

#### Measuring and cutting boot time

| Stage | Measure with | Typical fixes |
| --- | --- | --- |
| Firmware / bootloader | Timestamps on the serial console; bootloader's own timers | Skip hardware init the kernel repeats; don't probe unused storage |
| Kernel | `printk.time=1 initcall_debug` on the command line; `scripts/bootgraph.pl` draws it | Drop unused drivers, async probing, fix deferrals, quiet console |
| User space | `systemd-analyze blame` / `critical-chain`, or the init system's equivalent | Parallelize services, start non-critical ones after the first frame |

Kernel-side techniques worth naming:

- **Build only what the device has.** Load late-needed drivers as modules after the UI is up.
- **Async probing.** A slow driver sets `.probe_type = PROBE_PREFER_ASYNCHRONOUS` (lets its probe run in parallel instead of blocking the boot thread).
- **Fix probe deferral.** A driver whose clock, regulator or GPIO isn't ready returns `-EPROBE_DEFER` and is retried later; long chains of retries waste boot time. `/sys/kernel/debug/devices_deferred` lists who's waiting.
- **Quiet console.** Printing at 115200 baud is about 11 KB/s; a chatty boot spends real time there.
- **Compression by measurement.** Pick image compression by load + decompress time on your storage, not size alone.

Most days a device resumes from suspend rather than cold-booting, so resume latency (section 7.4) usually matters more to users than boot time.

## Self-test

1. Why does lowering frequency save more than proportionally?
   <details><summary>Answer</summary>Switching power ∝ C·V²·f, and a lower frequency allows a lower voltage, so power drops with V² as well as f (DVFS).</details>
2. Race to idle or run slow: what decides which saves more energy?
   <details><summary>Answer</summary>How much leakage the deep idle state saves versus the extra voltage (V²) cost of the fast operating point. Measure with an energy model; neither always wins.</details>
3. How does the OS choose an idle state, and why is a wrong guess costly both ways?
   <details><summary>Answer</summary>It predicts the idle duration (next timer, recent history) and picks the deepest state whose target residency fits and whose exit latency is within the latency limit (PM QoS in Linux). Too shallow wastes leakage; too deep adds wake latency and can cost more energy than it saves.</details>
4. What does schedutil base its decision on?
   <details><summary>Answer</summary>The scheduler's per-CPU utilization, scaled up by about 1.25 for headroom, applied per cpufreq policy (cluster).</details>
5. Why is sustained performance on a fanless device limited by heat rather than battery?
   <details><summary>Answer</summary>It can only shed a few watts continuously; once temperature crosses a threshold, thermal management caps CPU/GPU frequency. Peak performance lasts seconds.</details>
6. Suspend-to-idle vs. suspend-to-RAM?
   <details><summary>Answer</summary>Suspend-to-idle (s2idle) is software-only: frozen tasks, suspended devices, CPUs in deepest idle; wakes fast. Suspend-to-RAM (deep) also powers off CPUs via firmware (PSCI), leaving only RAM in self-refresh; saves more, wakes slower.</details>
7. In what order are devices suspended, and why?
   <details><summary>Answer</summary>Children before parents (resume: parents first), because a child needs its parent bus or controller to talk to its hardware while it suspends.</details>
8. What stops a wake event from being lost as suspend begins?
   <details><summary>Answer</summary>The driver holds a keep-awake flag (a wakeup source, `pm_stay_awake()`) until user space consumes the event, which blocks or aborts suspend; user space uses the `wakeup_count` read/write-back handshake to catch events that arrive before it requests suspend.</details>
9. `IRQF_NO_SUSPEND` or `enable_irq_wake()`?
   <details><summary>Answer</summary>`IRQF_NO_SUSPEND` keeps a handler running through suspend without waking the system. `enable_irq_wake()` makes the interrupt a system wakeup source.</details>
10. Why is per-device power a reference count, and what does a leaked reference cost?
    <details><summary>Answer</summary>Many paths may use the device at once; it may power down only when none do. A leaked reference doesn't crash anything; the device just never powers down, draining the battery.</details>
11. Why prefer `pm_runtime_resume_and_get()` over `pm_runtime_get_sync()`?
    <details><summary>Answer</summary>On failure it drops the reference itself, so a failed resume can't leak a usage count and keep the device on forever.</details>
12. A device loses 15% overnight. Where do you look?
    <details><summary>Answer</summary>Suspend stats (did it sleep?), wakeup-source active times and counts, the last wake IRQ and per-IRQ counts, devices stuck active in runtime PM, CPU idle-state residency, then per-rail current.</details>
13. What is the root of trust in a boot chain, and why must each stage verify the next?
    <details><summary>Answer</summary>Immutable Boot ROM code plus a key fused into the chip. If any stage ran unverified code, everything after it could be compromised, so trust only extends as far as the unbroken chain of signature checks.</details>
14. What does the kernel expect at entry on arm64?
    <details><summary>Answer</summary>MMU off, `x0` = physical address of the device tree, CPU at EL2 (preferred) or EL1, and an already decompressed `Image`.</details>
15. Kernel boot is 4 s and the target is 1.5 s. First steps?
    <details><summary>Answer</summary>Measure per initcall (`initcall_debug`, `printk.time`), drop or modularize unneeded drivers, make slow probes asynchronous, fix deferral chains, quiet the console.</details>
