# Chapter 7: Power management and boot

> **Why it matters:** a consumer device lives or dies by battery life, heat and how fast it wakes. Both postings expect you to reason about "why won't it stay asleep", how a driver powers a device down, and what happens between power-on and the first process. Expect it in the systems/kernel round and in device design questions (Chapter 12).

## At a glance

- **Power = switching + leakage.** Switching power ∝ C·V²·f, so lowering voltage together with frequency wins big; leakage flows whenever a block is powered, so switching blocks off wins bigger.
- **Five mechanisms, by scope:** cpufreq (CPU speed while busy), cpuidle (CPU sleep depth while idle), runtime PM (one device at a time), system sleep (everything), thermal (caps all of the above when hot).
- **cpuidle** picks an idle state for an idle CPU: deeper states save more but cost more to leave. The governor picks the deepest state whose *target residency* fits the predicted idle time and whose *exit latency* the system can tolerate.
- **cpufreq** picks a voltage/frequency pair (an OPP) per cluster. `schedutil` sets it from the scheduler's utilization estimate, roughly 1.25 × current load, so there's headroom.
- **Thermal** zones have trip points; crossing one makes a governor engage cooling devices, usually by capping CPU/GPU frequency. On a fanless device, sustained performance is limited by skin temperature, not battery.
- **s2idle vs. deep:** suspend-to-idle freezes user space, suspends devices and idles every CPU (software only, fast wake). Suspend-to-RAM also powers off CPUs through firmware, keeping only RAM in self-refresh (saves more, slower wake).
- **Suspend order:** freeze tasks → device `suspend` callbacks children-first → disable non-wake IRQs → `noirq` callbacks → CPUs off or idle. Resume runs it backwards. One slow driver delays everyone.
- **Wakeup sources close the "event lost at suspend" race.** A driver holds one (`pm_stay_awake()`) from the moment an event arrives until user space consumes it; suspend refuses to proceed while any is active. User space closes its side with the `/sys/power/wakeup_count` handshake.
- **`enable_irq_wake()` vs. `IRQF_NO_SUSPEND`:** the first makes an interrupt wake the system; the second only keeps its handler running during suspend.
- **Runtime PM is a refcount per device.** `pm_runtime_resume_and_get()` before touching hardware, `pm_runtime_put_autosuspend()` after. Count 0 + idle for the delay → `runtime_suspend()` gates clocks. A leaked reference = a device that never sleeps = battery drain.
- **Boot chain (arm64):** Boot ROM → firmware/bootloaders (each verifying the next) → kernel `Image` + device tree → `start_kernel()` → initcalls (built-in drivers probe) → mount root → `/init`. It's what your VMM does for a guest in "direct kernel boot".
- **Boot-time tools:** `initcall_debug` + `printk.time=1` per initcall, async probing, cutting probe deferrals, a quiet console. Resume latency usually matters more to users than cold boot.

```mermaid
flowchart LR
  T["Thermal framework<br/>caps everything when hot"] -.-> F
  T -.-> I
  subgraph CPU["CPUs"]
    F["cpufreq<br/>speed while busy"]
    I["cpuidle<br/>depth while idle"]
  end
  subgraph DEV["Devices"]
    R["Runtime PM<br/>one device at a time"]
  end
  S["System sleep<br/>s2idle / deep"] --> CPU
  S --> DEV
```

*Figure 7.1: the power stack. Runtime PM and the CPU mechanisms run all the time while the system is awake; system sleep takes everything down together.*

## 7.1 Where the power goes

A chip burns power in two ways. **Dynamic (switching) power** is spent charging and discharging transistors on every clock edge: roughly proportional to capacitance × voltage² × frequency. **Leakage (static) power** flows through any powered transistor, even when the clock is stopped.

Two consequences drive every mechanism in this chapter:

1. **Lower V with f.** A CPU needs a higher voltage to run at a higher frequency. Halving frequency lets you also drop voltage, so power falls much faster than performance. This pairing is **DVFS** (dynamic voltage and frequency scaling).
2. **Off beats slow.** Clock gating stops dynamic power; only cutting the supply (power gating) stops leakage. That's why idle states, runtime PM and system sleep all aim to turn blocks *off*.

A trade-off to say out loud: **race to idle** (run fast, finish, sleep deep) versus **run slow** (low voltage, stay busy longer). Which wins depends on how much leakage the deep idle state saves versus the voltage premium of the fast OPP. Modern governors lean on measured energy models instead of guessing.

## 7.2 CPU idle states (cpuidle)

When a CPU's run queue is empty, the scheduler runs the **idle task**, which asks **cpuidle** (the subsystem that chooses how deeply an idle CPU sleeps) for a state. x86 calls these C-states; on Arm they're described in the device tree and entered through PSCI (the firmware interface for CPU power operations, running at EL3).

Each idle state has two numbers that matter ([docs](https://docs.kernel.org/admin-guide/pm/cpuidle.html)):

- **Exit latency:** how long it takes to wake from the state.
- **Target residency:** the minimum time you must stay in the state for it to save energy, since entering and leaving costs energy too.

| Typical Arm state | What's off | Exit latency (rough) | Saves |
| --- | --- | --- | --- |
| WFI | Core clock gated; state kept | ~1 µs | A little |
| Core power-down | Core powered off; registers and L1 lost | ~100s of µs | Leakage of one core |
| Cluster power-down | Whole cluster incl. shared L2/L3 | ~1 ms or more | Leakage of the cluster |

**The governor's job** is prediction. When a CPU goes idle, the governor (`menu` or `teo`) estimates how long it will stay idle, from the next timer event and recent wake-up history, and picks the deepest state whose target residency fits that estimate and whose exit latency is within the current latency limit (PM QoS, set by drivers or user space that can't tolerate slow wakeups).

Two supporting ideas:

- **Tickless idle** (`NO_HZ`): an idle CPU stops its periodic scheduler tick, otherwise it would wake every few milliseconds and never reach deep states.
- **Wrong predictions cost both ways:** too shallow wastes leakage; too deep adds wake latency (a dropped frame or a slow touch response).

Bridge from the VMM side: KVM's halt polling (section 4.3) is the same trade-off. Spinning briefly instead of sleeping costs power but saves wake-up latency. When a guest executes `WFI`, KVM blocks the vCPU thread, and if nothing else is runnable the host CPU itself goes through cpuidle.

To see it: `/sys/devices/system/cpu/cpu0/cpuidle/state*/` has each state's `name`, `latency`, `residency`, `usage` and `time`.

## 7.3 CPU frequency (cpufreq) and thermal limits

**cpufreq** sets each CPU's clock speed. CPUs that share a clock and voltage rail (usually a cluster) form one **policy** and always change together. The allowed pairs are **OPPs** (operating performance points: a frequency with the voltage it needs), listed in the device tree.

A **governor** chooses the OPP:

- **schedutil** (the default on most Arm devices): the scheduler already tracks each CPU's utilization, so it calls cpufreq directly on every update. It requests roughly 1.25 × the frequency needed for the current load, leaving headroom to notice growth ([docs](https://docs.kernel.org/scheduler/schedutil.html)).
- **performance / powersave:** pin to max or min. Useful for experiments.
- **ondemand / conservative:** older, sample load on a timer. Slower to react.

On phones the CPUs are heterogeneous (big and little cores). **Energy-aware scheduling** (EAS) uses an energy model of each cluster to place a task on the core that can run it for the least energy, and **uclamp** lets user space hint that a task (say, the UI thread) needs at least a certain performance level.

**Thermal.** The thermal framework groups temperature sensors into **thermal zones**. Each zone has **trip points** (passive, hot, critical). Crossing a passive trip makes a thermal governor (`step_wise`, or `power_allocator`, which budgets watts across CPU and GPU) throttle **cooling devices**, which on a phone means capping cpufreq/GPU OPPs. Critical means shutdown.

Why it matters for an AI device: a fanless handheld can shed only a few watts continuously, so sustained on-device inference is limited by heat before battery. "Peak" numbers from a cold device last seconds.

Battery state lives in the `power_supply` class (`/sys/class/power_supply/battery/`: capacity, current now, voltage), fed by a fuel-gauge driver. Measure drain as current over time, ideally per power rail.

## 7.4 System sleep and wakeup sources

**System sleep** takes the whole device down when nothing needs to run. Writing to `/sys/power/state` enters it, and `/sys/power/mem_sleep` selects what `mem` means ([docs](https://docs.kernel.org/admin-guide/pm/sleep-states.html)).

| State | Write | What's powered | Wake latency |
| --- | --- | --- | --- |
| Suspend-to-idle (`s2idle`) | `freeze` (or `mem` when `mem_sleep` = s2idle) | User space frozen, devices suspended, CPUs in their deepest idle state | Lowest |
| Suspend-to-RAM (`deep`) | `mem` | Only RAM, in self-refresh; firmware brings CPUs back | Higher |
| Hibernation | `disk` | Nothing; memory image on storage | Highest (rare on phones) |

Phones suspend **opportunistically**: whenever nothing holds the system awake, user space requests suspend, often many times a minute.

### The suspend sequence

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

- **Children before parents** on suspend (an I2C sensor before its I2C controller), parents first on resume.
- **The `noirq` phase** runs after device interrupts are off, for work that must not race with the device's own handler.
- **Budget:** total resume time is the sum of every driver's callbacks. `/sys/power/pm_print_times` logs each callback's duration, and `/sys/power/pm_test` runs the sequence only partway (freezer, devices, platform…) to isolate a failing stage.

### Wakeup sources and the suspend race

A **wakeup interrupt** is one allowed to wake the system from sleep. A driver marks its device wakeup-capable once in probe with `device_init_wakeup()` (registers the device as a wakeup source and enables it), and arms its interrupt in the suspend callback with `enable_irq_wake()` (tells the interrupt controller to keep this line able to wake the system). Wakeups should come from a dedicated pin when the device's main interrupt can't work in sleep; `dev_pm_set_wake_irq()` (attaches a separate wake interrupt to a device) handles that case.

Don't confuse it with **`IRQF_NO_SUSPEND`**: that flag keeps a handler running through suspend (timers, IPIs) but doesn't wake anything ([docs](https://docs.kernel.org/power/suspend-and-interrupts.html)).

**The race.** A button press arrives just as the system decides to suspend. The interrupt handler queues the event, but the system goes to sleep before user space reads it, and the press is "lost" until something else wakes the device. Fix it on both sides:

1. **Kernel side, wakeup sources.** A **wakeup source** is a "keep the system awake" flag owned by one driver. The driver calls `pm_stay_awake()` (marks its wakeup source active) when the event arrives and `pm_relax()` (marks it inactive) once user space has consumed it. Suspend refuses to proceed, or aborts at its next checkpoint, while any source is active.
2. **User-space side, `wakeup_count`.** Read `/sys/power/wakeup_count` (the read blocks while any wakeup event is in progress), finish handling events, write the same number back, then request suspend. The write fails if a wakeup event was registered or started in between, so you go back and handle it. Android's wakelocks and suspend service are built on exactly this.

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
/* probe: this device may wake the system */
device_init_wakeup(dev, true);

/* threaded IRQ handler: hold the system awake until user space reads */
static irqreturn_t btn_thread(int irq, void *data)
{
	struct btn *b = data;

	pm_stay_awake(b->dev);
	kfifo_put(&b->events, read_event(b));
	wake_up_interruptible(&b->wq);
	return IRQ_HANDLED;
}

/* read(): once the queue drains, let the system sleep again */
if (kfifo_is_empty(&b->events))
	pm_relax(b->dev);

/* system suspend callback: arm the wake IRQ if user space allowed it */
static int btn_suspend(struct device *dev)
{
	struct btn *b = dev_get_drvdata(dev);

	if (device_may_wakeup(dev))
		enable_irq_wake(b->irq);
	return 0;
}
```

### "Why won't it stay asleep?"

A device losing 15% overnight is the classic interview prompt. Work down the stack:

1. **Did it suspend at all?** `/sys/power/suspend_stats/` (success, fail, last failed device). Failures point at a driver's suspend callback.
2. **What kept it awake?** `/sys/kernel/debug/wakeup_sources` lists active time and event counts per source. A source with hours of active time is a leaked `pm_stay_awake()` or a user-space wakelock.
3. **What woke it?** `/sys/power/pm_wakeup_irq` gives the last wake IRQ; per-IRQ counts in `/proc/interrupts`. A modem or Wi-Fi waking every few seconds is a classic.
4. **Is anything on while awake?** Devices stuck in `power/runtime_status` = `active` (section 7.5), CPUs not reaching deep idle states (`cpuidle/state*/usage`).
5. **Measure.** Per-rail current from the PMIC or a power monitor ties the software story to milliamps.

## 7.5 Runtime PM: powering one device down

**Runtime PM** powers down an individual idle device while the rest of the system keeps running: a touch controller when the screen is off, a camera when no app uses it ([docs](https://docs.kernel.org/power/runtime_pm.html)).

The core idea is a **usage counter** per device, like a refcount:

- Anyone about to touch the hardware takes a reference; the device is resumed first if needed.
- When the count drops to zero (and no child device is active), the device becomes idle. With **autosuspend**, the PM core waits a set delay (say 100 ms) before suspending, so bursts of I/O don't thrash power on and off.
- Suspending calls the driver's `runtime_suspend()` callback (usually gate clocks, save registers, maybe cut the power domain); resuming calls `runtime_resume()`.

```mermaid
stateDiagram-v2
  direction LR
  SUSPENDED --> RESUMING: get (count 0→1)
  RESUMING --> ACTIVE: runtime_resume() ok
  ACTIVE --> SUSPENDING: count 0 + idle delay
  SUSPENDING --> SUSPENDED: runtime_suspend() ok
  SUSPENDING --> ACTIVE: -EBUSY or new get
```

*Figure 7.4: runtime PM states. A device starts SUSPENDED until the driver enables runtime PM; after that the usage counter, not the driver, decides when it may leave ACTIVE.*

A parent (an I2C controller) can't runtime-suspend while a child (the sensor on it) is active. A **power domain** (a shared supply rail for several blocks) is switched off only when every device in it is suspended.

The pattern every I/O path follows; the same calls appear in the driver of section 9.2:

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

| Call | Effect |
| --- | --- |
| `pm_runtime_resume_and_get(dev)` | Resume synchronously; keep the reference only if that succeeded |
| `pm_runtime_get_sync(dev)` | Older form: leaves the count raised even on failure, a common leak |
| `pm_runtime_put_autosuspend(dev)` | Drop the reference; suspend once idle for the delay |
| `devm_pm_runtime_enable(dev)` | Turn runtime PM on in probe; undone automatically on unbind |

The classic bugs:

- **Unbalanced get/put.** One leaked reference keeps the device on forever (battery drain, step 4 above). An extra put suspends it mid-transfer.
- **Touching registers while suspended.** With the clock gated, an MMIO read on arm64 often hangs the bus or raises an external abort.
- **An interrupt for a suspended device.** The handler can't sleep to resume it; it must defer to a thread that takes a reference.

Debugging: `/sys/devices/.../power/runtime_status` shows the state; writing `on` to `power/control` forbids runtime suspend (handy to test whether PM causes a bug), `auto` re-allows it.

Interview line: "Runtime PM is a refcount on the hardware's power. I treat a get/put imbalance like a leaked lock: it doesn't crash, it just drains the battery, so I check it with `runtime_status` and the wakeup-source stats."

## 7.6 Boot chain and boot time

Bridge first: in your VMM's direct kernel boot, you load the kernel `Image` and a device tree into guest RAM, point a register at the device tree, set the PC to the kernel entry and run. On real hardware, a chain of firmware stages does exactly that, each verifying the next before handing off (Chapter 8 covers verified boot).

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

What each stage does:

1. **Boot ROM:** code burned into the chip. It loads the first firmware stage from storage and checks its signature against a key fused into the SoC. This is the root of trust.
2. **Firmware and bootloader:** bring up DRAM and storage, install the EL3 secure monitor (which later services PSCI calls like CPU on/off and system suspend), then load the kernel, device tree and initramfs.
3. **Kernel entry** ([arm64 booting](https://docs.kernel.org/arch/arm64/booting.html)): the MMU is off, `x0` holds the device tree's physical address, and the CPU should be at EL2 so KVM or pKVM can use it (section 4.6). arm64 has no self-decompressor: if the image is `Image.gz`, the bootloader decompresses it.
4. **`start_kernel()`** (the first C function of the kernel proper): sets up memory management, the scheduler, interrupts and timers, parses the command line, then starts the other CPUs through PSCI.
5. **Initcalls:** every built-in subsystem and driver registers an init function at a level (`early`, `core`, `postcore`, `arch`, `subsys`, `fs`, `device`, `late`), and the kernel calls them in that order. A driver's `module_init()` becomes a `device` level initcall when built in. This is where most built-in drivers probe (Chapter 9).
6. **Root and `/init`:** mount the initramfs or root filesystem and exec `/init` as PID 1, which starts services up to the first usable screen.

### Measuring and cutting boot time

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
2. How does the cpuidle governor choose a state?
   <details><summary>Answer</summary>It predicts the idle duration (next timer, recent history) and picks the deepest state whose target residency fits that prediction and whose exit latency is within the PM QoS limit.</details>
3. What does schedutil base its decision on?
   <details><summary>Answer</summary>The scheduler's per-CPU utilization, scaled up by about 1.25 for headroom, applied per cpufreq policy (cluster).</details>
4. `s2idle` vs. `deep`?
   <details><summary>Answer</summary>s2idle is software-only: frozen tasks, suspended devices, CPUs in deepest idle; wakes fast. Deep also powers off CPUs via firmware (PSCI), leaving only RAM in self-refresh; saves more, wakes slower.</details>
5. In what order are device suspend callbacks called, and why?
   <details><summary>Answer</summary>Children before parents (resume: parents first), because a child needs its parent bus or controller to talk to its hardware while it suspends.</details>
6. What stops a wake event from being lost as suspend begins?
   <details><summary>Answer</summary>The driver holds a wakeup source (`pm_stay_awake()`) until user space consumes the event, which blocks or aborts suspend; user space uses the `wakeup_count` read/write-back handshake to catch events that arrive before it requests suspend.</details>
7. `IRQF_NO_SUSPEND` or `enable_irq_wake()`?
   <details><summary>Answer</summary>`IRQF_NO_SUSPEND` keeps a handler running through suspend without waking the system. `enable_irq_wake()` makes the interrupt a system wakeup source.</details>
8. Why prefer `pm_runtime_resume_and_get()` over `pm_runtime_get_sync()`?
   <details><summary>Answer</summary>On failure it drops the reference itself, so a failed resume can't leak a usage count and keep the device on forever.</details>
9. A device loses 15% overnight. Where do you look?
   <details><summary>Answer</summary>Suspend stats (did it sleep?), wakeup-source active times and counts, the last wake IRQ and per-IRQ counts, devices stuck active in runtime PM, CPU idle-state residency, then per-rail current.</details>
10. What does the kernel expect at entry on arm64?
    <details><summary>Answer</summary>MMU off, `x0` = physical address of the device tree, CPU at EL2 (preferred) or EL1, and an already decompressed `Image`.</details>
11. Kernel boot is 4 s and the target is 1.5 s. First steps?
    <details><summary>Answer</summary>Measure per initcall (`initcall_debug`, `printk.time`), drop or modularize unneeded drivers, make slow probes asynchronous, fix deferral chains, quiet the console.</details>
