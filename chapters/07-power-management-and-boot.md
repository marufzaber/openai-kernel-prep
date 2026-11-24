# Chapter 7: Power management and boot

A VMM engineer rarely thinks in milliwatts. A device engineer does every day, and this is the area where you have the least hands-on experience. Learn the vocabulary and three mechanisms: runtime PM for individual devices, system sleep with wakeup sources, and the boot chain.

## 7.1 The power stack

Dynamic power scales with capacitance × voltage² × frequency, and leakage flows whenever a block is powered. So the big wins come from lowering voltage along with frequency, and from switching things off entirely.

| Layer | Mechanism | Scope |
| --- | --- | --- |
| CPU while running | cpufreq (schedutil) picks voltage and frequency | Per group of CPUs |
| CPU while idle | cpuidle picks an idle state | Per CPU or cluster |
| A device not in use | Runtime PM, clock gating, power domains | Per device |
| Nothing to do at all | System sleep: suspend-to-idle or suspend-to-RAM | Whole system |
| Too hot | Thermal framework throttles | Per thermal zone |

## 7.2 Runtime PM

Runtime PM powers down an individual device while the rest of the system keeps running ([docs](https://docs.kernel.org/power/runtime_pm.html)).

- Each device has a **usage counter**. While it's above zero the device stays active.
- A driver supplies `runtime_suspend()` and `runtime_resume()` callbacks, which typically gate clocks and save or restore registers.
- With **autosuspend**, the device suspends only after it has been idle for a set delay, which avoids thrashing.
- A parent can't suspend while a child is active. A **power domain** turns off a supply rail when every device in it is suspended.
- Devices start out disabled for runtime PM and marked suspended, until the driver calls `pm_runtime_enable()`.

| Call | Effect |
| --- | --- |
| `pm_runtime_resume_and_get(dev)` | Resume now; take a usage reference only if that succeeded |
| `pm_runtime_get_sync(dev)` | Older form; leaves the counter raised even on failure, a common leak |
| `pm_runtime_mark_last_busy(dev)` | Restart the autosuspend timer |
| `pm_runtime_put_autosuspend(dev)` | Drop the reference; suspend after the delay |
| `devm_pm_runtime_enable(dev)` | Start managing the device; undone automatically on unbind |

The driver in Chapter 9 uses exactly this pattern. For debugging, each device exposes `power/runtime_status` and `power/control` in sysfs. Writing `on` to `control` forbids suspend; `auto` allows it.

The classic bugs:

- **Unbalanced get/put.** A leaked reference keeps the device on and drains the battery. An extra put suspends it mid-use.
- **Touching registers while suspended.** With the clock off, a register read on arm64 often raises an external abort.
- **An interrupt arriving for a suspended device.** The handler must resume the device or defer the work.

## 7.3 System sleep

| State | What happens | Wake latency |
| --- | --- | --- |
| Suspend-to-idle (`s2idle`) | User space frozen, devices in low-power states, CPUs in their deepest idle state. Pure software. | Lowest |
| Standby (`shallow`) | Also takes non-boot CPUs offline | Low |
| Suspend-to-RAM (`deep`) | Everything but RAM is powered down; firmware brings the system back | Higher |
| Hibernation | Memory image written to storage, power off | Highest |

Writing `freeze`, `mem` or `disk` to `/sys/power/state` enters a state, and `/sys/power/mem_sleep` selects what `mem` means ([docs](https://docs.kernel.org/admin-guide/pm/sleep-states.html)). Phones mostly live in suspend-to-idle, entered opportunistically whenever nothing holds the system awake.

The suspend sequence, which resume runs in reverse:

1. Freeze user-space tasks.
2. Call each driver's `prepare()` and `suspend()`, children before parents.
3. Call `suspend_late()`.
4. Disable device interrupt lines, except wakeup interrupts and those marked `IRQF_NO_SUSPEND`.
5. Call `suspend_noirq()`.
6. For deep sleep, take the other CPUs offline and call firmware. For suspend-to-idle, idle every CPU.

One slow or failing driver callback delays or aborts the whole transition, so resume time is a budget split across every driver. `/sys/power/pm_test` runs the sequence partway (freezer, devices, platform) to isolate a faulty stage, and `pm_print_times` logs each callback's duration.

## 7.4 Wakeup sources and the suspend race

- A driver marks its device wakeup-capable with `device_init_wakeup()` and arms the interrupt with `enable_irq_wake()` in its suspend path.
- `IRQF_NO_SUSPEND` is a different thing. It keeps an interrupt handler running during suspend (timers, IPIs) and doesn't wake the system ([docs](https://docs.kernel.org/power/suspend-and-interrupts.html)).
- When a wakeup interrupt fires during suspend, the kernel marks it pending and aborts the suspend at the next checkpoint. So a wakeup either cancels a suspend in progress or wakes a sleeping system.

The subtle problem is the race: an event arrives just as the system decides to sleep, and nobody has processed it yet. The kernel's answer is **wakeup sources**. A driver calls `pm_stay_awake()` or `pm_wakeup_event()` when an event arrives and `pm_relax()` once user space has consumed it. Suspend won't proceed while any source is active.

User space closes its side of the race with `/sys/power/wakeup_count`: read the count, write it back, then request suspend. The write fails if any wakeup event occurred in between. Android's wakelocks are this mechanism under another name.

To find what keeps a device awake or wakes it too often, read `/sys/kernel/debug/wakeup_sources` (active time and counts per source), `/sys/power/suspend_stats` and `/sys/power/pm_wakeup_irq`.

## 7.5 Thermal

The thermal framework reads temperature sensors grouped into zones. When a zone crosses a trip point, a governor engages cooling devices, which usually means capping CPU or GPU frequency. A fanless handheld can only shed a few watts continuously, so sustained on-device inference is limited by heat before it's limited by the battery.

## 7.6 Boot chain and boot time

| Stage | What it does | How to measure and speed up |
| --- | --- | --- |
| Boot ROM | Immutable code in the chip; loads and verifies the next stage | Fixed |
| Bootloader | Initializes RAM and storage, verifies and loads the kernel and device tree | Timestamps on the serial port; skip hardware init the kernel repeats |
| Kernel | Decompresses, sets up memory, runs driver initcalls, mounts the root filesystem | `initcall_debug` with `printk.time=1`; `scripts/bootgraph.pl` |
| User space | init starts services up to the first usable screen | `systemd-analyze blame` and `critical-chain`, or the init system's equivalent |

Kernel-side techniques worth naming:

- Build only the drivers the device has. Load late-needed ones as modules after the UI is up.
- Mark slow drivers for asynchronous probing (`PROBE_PREFER_ASYNCHRONOUS`).
- Fix probe-deferral chains, where a driver retries because a clock or regulator it needs isn't registered yet.
- Boot with `quiet`. Printing to a 115200-baud serial console is slow.
- Choose image compression by measured decompress time, not size alone.

Most days a device resumes instead of cold-booting, so resume latency often matters more to users than boot time.

## Self-test

1. **Runtime PM vs. system suspend?** Runtime PM powers down one idle device while the system runs. System suspend puts everything to sleep and freezes user space.
2. **Why prefer `pm_runtime_resume_and_get()`?** On failure it doesn't leave the usage counter raised, so there's no reference to leak.
3. **What stops a wake event from being lost as suspend begins?** Active wakeup sources block suspend in the kernel, and the `wakeup_count` handshake covers user space.
4. **`IRQF_NO_SUSPEND` or `enable_irq_wake()`?** The first keeps a handler running through suspend without waking the system. The second makes the interrupt a system wakeup source.
5. **`s2idle` vs. `deep`?** s2idle is software-only with CPUs idling and wakes fast. Deep powers down all but RAM through firmware and saves more.
6. **A device loses 15% overnight. Where do you look?** Suspend statistics (did it sleep at all?), wakeup-source and wake-IRQ counts, devices stuck in `runtime_status` active, then per-rail current.
7. **Kernel boot is 4 s and the target is 1.5 s. First steps?** Measure per initcall, cut or modularize unused drivers, make slow probes asynchronous, fix deferrals, silence the console.
