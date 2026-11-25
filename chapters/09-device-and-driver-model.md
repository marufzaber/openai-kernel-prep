# Chapter 9: Device and driver model

> **Why it matters:** the OS Engineer posting asks for kernel work on drivers or on bringing up new hardware, and the Kernel posting lists high-speed peripherals. You don't need to have written a driver. You need to read one fluently and reason about the order things start in, interrupts, device registers and devices writing to memory on their own. That is the hardware side of everything your VMM emulates.

## At a glance

A **device** is any piece of hardware outside the CPU and RAM: a camera sensor, a Wi-Fi chip, a storage chip, a USB port. The CPU talks to a device through exactly three channels:

- **Registers:** a small set of device-internal memory cells, each at an address. The CPU reads them to ask "what's your status?" and writes them to command "start".
- **Interrupts:** a signal from the device that makes the CPU stop what it's doing and run a handler, so the CPU doesn't have to keep asking "are you done yet?".
- **DMA (direct memory access):** the device reads or writes RAM by itself, so the CPU doesn't have to copy every byte of a photo or a network packet.

A **driver** is the kernel code that speaks one device's language over those three channels and presents it to the rest of the OS as something standard, such as a network interface or a disk. You've written the other side of that contract: a VMM device model owns registers, raises interrupts and reads guest memory.

The chapter tells the story in this order:

- **Finding devices and matching drivers.** Before any driver runs, the OS must learn which devices exist, pick the right driver for each, start them in a workable order, and power them. This bookkeeping is the **driver model**. Some hardware announces itself with ID numbers (PCI and USB devices). Blocks built into the main chip can't, so a description file, the **device tree**, lists them.
- **A driver's life.** When a device and a driver match, the OS calls the driver's **probe** function to take ownership: map the registers, switch on its clock (the pulse signal that drives the hardware's logic) and its power, and only then enable the interrupt. When the device goes away, the driver undoes everything in reverse.
- **Interrupts in two halves.** An interrupt handler borrows the CPU from whatever was running, so it must finish in microseconds and must never wait (it can't "sleep"). It just acknowledges the device and hands the real work to an ordinary thread.
- **Registers are not memory.** Register accesses must not be cached, must happen exactly once, and must reach the device in the order the driver wrote them. Otherwise a "go" command could arrive before the data it refers to.
- **DMA has three traps.** The address the device uses may differ from the CPU's, the device may not reach all of RAM, and on many phone chips the device can't see data still sitting in the CPU's caches. The kernel's DMA functions handle all three.
- **The IOMMU** gives each device its own page table, so a device can only reach memory deliberately mapped for it. It's what makes giving a physical device to a VM safe.
- **PCIe and USB** are the high-speed buses: how devices are found, how they get their register windows, and how they interrupt and sleep.

### Key terms

- **Device** — hardware outside the CPU and RAM that the CPU controls through registers, interrupts and DMA.
- **Register** — a small storage cell inside a device, reached at an address. Reading or writing it talks to the device's logic, and may make the device act.
- **Interrupt** — a signal from a device that makes a CPU pause its current work and run a handler function.
- **DMA (direct memory access)** — a device reading or writing RAM itself, without the CPU copying the data.
- **Driver** — kernel code that operates one kind of device and presents it to the rest of the OS.
- **Bus** — the connection a device sits on (PCIe, USB, I2C, or the main chip's internal wiring). It also defines how devices on it are found and identified.
- **SoC (system on chip)** — the single main chip of a phone or small device, containing the CPUs plus many devices (display engine, camera interface, USB controller).
- **Device tree** — a data file, handed to the kernel at boot, that lists hardware that can't announce itself: where each block's registers are, which interrupt it uses, which clocks feed it.
- **Clock** — the steady pulse signal that drives a hardware block's logic. A block whose clock is off doesn't respond, so drivers switch clocks on before touching registers and off to save power.
- **Probe / remove** — the driver functions the OS calls when a device and driver are paired, and when they're separated.
- **Interrupt controller** — the hardware that collects interrupt signals from all devices and delivers each one to a CPU.
- **Atomic context** — code running where it isn't allowed to sleep, such as an interrupt handler. **Sleeping** means pausing the current thread until something happens, letting other threads use the CPU meanwhile.
- **Top half / bottom half** — the quick part of interrupt handling that runs immediately, and the slower part deferred to a thread that may sleep.
- **MMIO (memory-mapped I/O)** — reaching device registers with ordinary memory load and store instructions at special physical addresses.
- **Cache** — a small, fast copy of recently used RAM inside the CPU. Devices on many phone chips can't see it, which is why DMA needs care.
- **Barrier** — an instruction that forces earlier memory accesses to complete (or become visible) before later ones.
- **IOMMU** — a translation unit between devices and RAM that gives each device its own page table, as the CPU's MMU does for each process.
- **PCIe / USB** — the two common high-speed buses: PCIe for chips inside the device (storage, Wi-Fi, modem), USB for things plugged in from outside.

## 9.1 Devices, drivers, buses and the device tree

### The concept

**What a driver is.** A driver is the code that discovers one device, maps its registers into memory the kernel can reach, and drives it on behalf of the rest of the OS. A network driver turns "send this packet" into the register writes and DMA descriptors that particular Wi-Fi chip understands, and turns its interrupts back into "packet received".

**Why every OS needs a driver model.** A phone has hundreds of devices and the kernel ships thousands of drivers. Something has to keep track of which devices exist, which driver handles which device, in what order they start, and when each is powered. That central bookkeeping is the **driver model**, and it answers four questions for every device:

1. **Discovery: what hardware exists?** Some buses let the OS ask. On PCI and USB, every device has standard registers holding a vendor ID and a device ID, so the OS can walk the bus, read them, and build a list. This walk is called **enumeration**. Blocks inside the SoC are wired at fixed addresses and have no such ID registers, so they can't be discovered by asking; something has to describe them (the device tree, below).
2. **Matching: which driver runs it?** Each driver declares the IDs it supports. When a device's ID appears in a driver's list, the OS hands the device to that driver.
3. **Ordering: what must start first?** A sensor can't work before the clock that drives its logic is running, and it must be put to sleep before the bus it sits on. The model records these dependencies.
4. **Power: when is it on?** The model tracks each device's power state so idle devices can be switched off (section 7.5).

**Other OSes:** Windows' Plug and Play manager matches hardware IDs against driver description files (INF files). macOS's IOKit matches "personality" dictionaries. Linux matches ID tables per bus.

**As a VMM engineer:** you're on the far side of every one of these. Your VMM *creates* the devices the guest kernel discovers (it fills in a virtio-pci device's vendor ID, or writes a device-tree node for an arm64 guest), and the guest's driver model then matches and probes them.

### In Linux

The kernel models this with three objects:

- **`struct device`** is the kernel's record of one piece of hardware it knows about. It has a parent (the bus controller it hangs off), a bus type and a power state. Every `struct device` appears as a directory in **sysfs**, a virtual filesystem mounted at `/sys` in which the kernel shows its internal objects as files, so `ls /sys/devices/` shows the hardware tree.
- **`struct device_driver`** is the record of one driver: code that can operate a kind of device. Each bus wraps it in its own type (`struct platform_driver` for SoC blocks, `struct pci_driver` for PCI), and it carries a table of the device IDs it supports.
- A **bus type** (platform, PCI, USB, I2C, SPI; I2C and SPI are simple, slow two- and four-wire buses for small chips such as sensors) supplies a `match()` function that compares a device's ID with a driver's table. The **platform bus** is the pseudo-bus Linux uses for SoC blocks that sit at fixed addresses, the ones the device tree describes.

**Matching, following one example.** A camera sensor sits on the SoC, described in the device tree. Its driver is a loadable **module** (a `.ko` file of kernel code that can be loaded into the running kernel after boot, instead of being built in).

1. Early in boot, the kernel reads the device tree and creates a platform device for the sensor node. No driver has registered yet, so nothing matches and the device just waits on the bus's list.
2. The kernel announces the new device to user space. **udev**, the user-space daemon that reacts to these announcements, sees the device's `compatible` string, finds which module lists it (each module's ID table is exported for exactly this lookup), and loads that module.
3. The module registers its driver. The kernel calls the bus's `match()` for every waiting device; the sensor's string is in the driver's table.
4. The kernel calls the driver's `probe()` with the device. If probe returns 0, the device is **bound**: from now on this driver owns it.

The order of registration doesn't matter, because matching is attempted whenever either side appears. That is what lets drivers be modules loaded long after the devices were found.

```mermaid
flowchart LR
  DT["Device tree node<br/>compatible =<br/>acme,demo-sensor"] --> PD["platform device<br/>registered at boot"]
  PCI["PCI enumeration<br/>vendor:device ID"] --> PDEV["PCI device"]
  PD --> M{"Bus match():<br/>ID in driver's<br/>table?"}
  PDEV --> M
  DRV["Driver registers<br/>(built in or module load)"] --> M
  M -- yes --> P["driver's probe()"]
  P -- "returns 0" --> B["Bound: device usable"]
  P -- "returns -EPROBE_DEFER<br/>(supplier not ready)" --> R["Retry after another<br/>driver binds"]
  R --> M
```
*Figure 9.1: devices and drivers can register in either order; the bus matches them and calls `probe()`. A probe that finds a supplier missing asks to be retried (section 9.2).*

#### The device tree from zero

**What it is.** The device tree is a data structure, handed to the kernel at boot, that describes the hardware that can't be discovered: a tree of **nodes**, one per hardware block, each with named **properties** (its register address, its interrupt, its clocks).

**Why it exists.** On a PC, firmware tables (ACPI) and PCI enumeration tell the kernel what exists. On an Arm SoC, most blocks (I2C controllers, a sensor hub, the display engine) sit at fixed addresses with no ID registers to read. The alternative would be hard-coding each board's layout into the kernel, which is how Arm Linux used to work: one board file per product compiled into the kernel, so every new phone needed kernel changes. With a device tree, one kernel binary boots many boards, because the per-board facts live in a data file.

**How it reaches the kernel.**

1. A developer writes the tree as text (a `.dts` file, below).
2. The device tree compiler (`dtc`) turns it into a compact binary, the **DTB** (device tree blob).
3. The bootloader loads the DTB into RAM and, on arm64, passes its physical address in register `x0` when it jumps to the kernel ([arm64 boot protocol](https://docs.kernel.org/arch/arm64/booting.html)); section 7.6 covers boot.
4. The kernel parses it, and for each node that describes a device it creates a platform device, which then gets matched as above.

Bridge: it's the same thing your VMM generates for an arm64 guest. When you build an FDT ("flattened device tree", the same DTB format) with a virtio-mmio device node, an interrupt-controller node and a memory node, you're writing a device tree.

```dts
sensor@4a000000 {
	compatible = "acme,demo-sensor";            /* which driver: matched against the driver's table */
	reg = <0x4a000000 0x1000>;                  /* register window: base address, size (4 KB) */
	interrupts = <GIC_SPI 57 IRQ_TYPE_LEVEL_HIGH>;  /* interrupt 57 on Arm's interrupt controller (GIC), level-triggered */
	clocks = <&clk_periph 12>;                  /* reference: clock 12 of the clock controller */
	power-domains = <&pd_sensors>;              /* reference: the power island it lives in */
};
```

What each property means and why it's there:

- **`compatible`** chooses the driver. It's written "vendor,model" so that two companies' "sensor" drivers never collide. It may list several strings, most specific first (for example `"acme,demo-sensor-v2", "acme,demo-sensor"`), so a newer chip can still be driven by the older chip's driver if no driver for the newer model exists.
- **`reg`** gives the register window: base physical address `0x4a000000`, size `0x1000` = 4096 bytes. The driver will map exactly this range (section 9.4).
- **`interrupts`** says which interrupt line the block uses. **GIC** is Arm's standard interrupt controller (section 9.3); "SPI" here means a *shared peripheral interrupt*, a line from a device that can be delivered to any CPU, and the trigger type is explained in section 9.3.
- **`clocks`** and **`power-domains`** are references (called **phandles**) to other nodes: here, clock number 12 of the clock-controller node, and a **power domain** (a region of the chip whose power can be switched off as a unit). A **clock** is the steady pulse signal that drives a block's logic; with its clock stopped, a block doesn't respond to register accesses at all. These references create start-up dependencies: the sensor can't be probed until the clock controller's driver has been.
- **The tree describes hardware, never policy.** "This sensor exists at this address" belongs in it, because it's true for every OS and every use of the board. "Sample at 100 Hz" doesn't, because that's a choice software makes and may change.

## 9.2 Anatomy of a platform driver

### The concept

Almost every driver, on any OS, follows the same lifecycle:

1. **Probe:** allocate per-device state, map the register window, and switch on what the device needs (its clock, its power). Enable the interrupt **last**, because the handler can run the instant the interrupt is enabled, possibly on another CPU, and it will read the state and registers you set up. If it fired before the state existed, it would read garbage or crash.
2. **Operate:** serve requests from the rest of the OS, handle interrupts, power the device down when idle.
3. **Remove:** undo the probe in **reverse order**. Reverse, because later steps depend on earlier ones: the interrupt handler uses the registers and needs the clock on, so the interrupt must be disabled before the clock is stopped and the registers unmapped.

Probe can fail at any step, and every failure must undo exactly the steps that succeeded. Getting every one of these error paths right is where most driver bugs live.

**What if a supplier isn't ready?** The sensor needs a clock from the clock controller, but the clock controller's driver hasn't probed yet (drivers start in no guaranteed order). Waiting inside probe would stall boot and could wait forever if that driver never loads. So the probe gives up cleanly and asks the OS to try it again later.

### In Linux

A **platform driver** handles a platform device, one that the device tree described. The listing below compiles against real kernel headers and shows the four things almost every driver does: map registers, acquire resources, handle an interrupt in two halves, and manage power.

**Runtime PM** (runtime power management, section 7.5) is the kernel's per-device "power it down when nobody is using it" mechanism. The driver supplies two callbacks, suspend (turn the clock off) and resume (turn it back on). Every code path that touches the hardware first calls a "get" (count one more user; resume the device if it was off) and afterwards a "put" (count one fewer; when the count reaches zero, suspend the device after an **autosuspend delay**). The delay exists because resuming costs time: without it, a burst of back-to-back requests would power the device off and on between each one.

Excerpt; the full compilable version is [`code/kernel/demo_plat.c`](../code/kernel/demo_plat.c). Notice the order inside `demo_probe()`: state, registers, clock, interrupt, and power management last.

```c
#define REG_STATUS      0x00
#define REG_DATA        0x04
#define STATUS_READY    BIT(0)

struct demo_dev {
	struct device *dev;
	void __iomem *regs;
	struct clk *clk;
	struct mutex lock;
	u32 last_sample;
};

/* Hard IRQ context: no sleeping. Check, ack, and defer the real work. */
static irqreturn_t demo_hardirq(int irq, void *data)
{
	struct demo_dev *d = data;
	u32 status = readl(d->regs + REG_STATUS);

	if (!(status & STATUS_READY))
		return IRQ_NONE;                /* shared line: not our device */
	writel(status, d->regs + REG_STATUS);   /* ack so the line drops */
	return IRQ_WAKE_THREAD;
}

/* Kernel thread context: may sleep, take mutexes, talk to slow buses. */
static irqreturn_t demo_thread(int irq, void *data)
{
	struct demo_dev *d = data;

	mutex_lock(&d->lock);
	d->last_sample = readl(d->regs + REG_DATA);
	mutex_unlock(&d->lock);
	return IRQ_HANDLED;
}

/* Any path that touches the hardware brackets it with runtime PM calls. */
static int demo_read_sample(struct demo_dev *d, u32 *val)
{
	int ret = pm_runtime_resume_and_get(d->dev);    /* powers up if needed */

	if (ret < 0)
		return ret;
	mutex_lock(&d->lock);
	*val = d->last_sample;
	mutex_unlock(&d->lock);
	pm_runtime_mark_last_busy(d->dev);
	pm_runtime_put_autosuspend(d->dev);             /* suspend after the delay */
	return 0;
}

static int demo_runtime_suspend(struct device *dev)
{
	struct demo_dev *d = dev_get_drvdata(dev);

	clk_disable_unprepare(d->clk);
	return 0;
}

static int demo_runtime_resume(struct device *dev)
{
	struct demo_dev *d = dev_get_drvdata(dev);

	return clk_prepare_enable(d->clk);
}

static DEFINE_RUNTIME_DEV_PM_OPS(demo_pm_ops, demo_runtime_suspend,
				 demo_runtime_resume, NULL);

static int demo_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct demo_dev *d;
	int irq, ret;

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);  /* freed on unbind */
	if (!d)
		return -ENOMEM;
	d->dev = dev;
	mutex_init(&d->lock);
	platform_set_drvdata(pdev, d);

	d->regs = devm_platform_ioremap_resource(pdev, 0);      /* "reg" in DT */
	if (IS_ERR(d->regs))
		return PTR_ERR(d->regs);

	d->clk = devm_clk_get(dev, NULL);
	if (IS_ERR(d->clk))     /* -EPROBE_DEFER if the clock driver isn't up yet */
		return dev_err_probe(dev, PTR_ERR(d->clk), "no clock\n");

	irq = platform_get_irq(pdev, 0);                        /* "interrupts" */
	if (irq < 0)
		return irq;
	ret = devm_request_threaded_irq(dev, irq, demo_hardirq, demo_thread,
					IRQF_SHARED, dev_name(dev), d);
	if (ret)
		return ret;

	/* Device starts runtime-suspended; first use resumes it. */
	pm_runtime_set_autosuspend_delay(dev, 100);             /* ms */
	pm_runtime_use_autosuspend(dev);
	return devm_pm_runtime_enable(dev);
}

static const struct of_device_id demo_of_match[] = {
	{ .compatible = "acme,demo-sensor" },
	{ }
};
MODULE_DEVICE_TABLE(of, demo_of_match);

static struct platform_driver demo_driver = {
	.probe  = demo_probe,
	.driver = {
		.name           = "demo-sensor",
		.of_match_table = demo_of_match,
		.pm             = pm_ptr(&demo_pm_ops),
	},
};
module_platform_driver(demo_driver);
MODULE_LICENSE("GPL");
```

How to read it, and what an interviewer will probe:

- **The match table.** `of_device_id` is the array of device-tree `compatible` strings this driver handles ("of" stands for Open Firmware, where the device tree format came from). `MODULE_DEVICE_TABLE` copies that table into the module file's metadata, which is how udev knows which module to load for a device it has never seen before (step 2 of the matching example).
- **`devm_*` (device-managed resources).** Every `devm_` call does its job and also records the matching cleanup on the device. If probe fails, or the device is later unbound, the kernel runs those cleanups in reverse order, which is exactly the "undo in reverse" rule from the concept. So there's no error-path cleanup code and no `remove()` function at all. The one thing to watch: cleanups run *after* `remove()` would have, so anything not managed (a work item, say) must be stopped explicitly before the managed resources it uses disappear.
- **`GFP_KERNEL`** is the allocation flag meaning "you may sleep while finding memory". That's allowed here because probe runs in an ordinary thread.
- **Order in probe.** All state is set up before `devm_request_threaded_irq()`, the call that installs the interrupt handlers and enables the line. The handler can run the instant that call returns.
- **`-EPROBE_DEFER`.** `devm_clk_get()` returns this error code when the clock exists in the device tree but the clock controller's driver hasn't probed yet. `dev_err_probe()` passes it up quietly (deferral isn't an error worth logging loudly). The driver core puts the device on a **deferred list** and retries everything on it whenever any other driver binds successfully, because that new driver might be the missing supplier. `/sys/kernel/debug/devices_deferred` lists who's still waiting. Nice to know: **fw_devlink** reads the device-tree references (`clocks`, `power-domains`…) up front and records **device links** (supplier → consumer), so the core can hold a consumer back until its suppliers are bound, instead of probing and failing repeatedly. The same links make the kernel suspend consumers before their suppliers.
- **Review comment to expect:** this sketch reads the device in its interrupt handlers without holding a runtime-PM reference. A production driver must guarantee the device is powered whenever its interrupt can fire, because a register read with the clock off returns garbage or hangs the bus.

```mermaid
flowchart TB
  subgraph PROBE["probe(): each step records its own undo"]
    direction LR
    S1["1. allocate<br/>state"] --> S2["2. map<br/>registers"] --> S3["3. get clock<br/>(may defer)"] --> S4["4. install<br/>interrupt handler"] --> S5["5. enable<br/>runtime PM"]
  end
  subgraph UNDO["on unbind: undo in reverse"]
    direction LR
    U5["disable<br/>runtime PM"] --> U4["free interrupt:<br/>no handler can run"] --> U3["release<br/>clock"] --> U2["unmap<br/>registers"] --> U1["free<br/>state"]
  end
  PROBE --> UNDO
```
*Figure 9.2: devm cleanups run in reverse order, so the interrupt is gone before the registers and state it uses disappear. If probe fails at step 3, only steps 2 and 1 are undone.*

## 9.3 Interrupts: top and bottom halves

### The concept

**What it is.** An interrupt is a hardware signal that makes a CPU stop what it's doing, save just enough state to come back, and run a handler function.

**Why it exists.** The alternative is **polling**: the CPU repeatedly reads a device's status register asking "anything new?". Polling wastes CPU time when nothing happens, and it prevents the CPU from entering a low-power sleep, which matters on a battery. Polling less often saves power but adds latency, because an event waits until the next check. Interrupts give both: the CPU does other work (or sleeps), and the device taps it on the shoulder the moment something happens.

**Why an interrupt controller.** A SoC has hundreds of devices but each CPU has only a couple of interrupt inputs. An **interrupt controller** sits in between. It receives every device's line, lets software enable or disable (mask) each one, prioritises them, chooses which CPU to deliver each to, and tells the CPU which line fired.

**How it works, following one example.** The camera sensor from section 9.1 has a new sample ready.

1. The sensor raises its interrupt line (line 57).
2. The interrupt controller sees line 57 is enabled, picks a CPU (say CPU 2), marks the line as being handled, and signals CPU 2.
3. CPU 2 finishes its current instruction, saves the interrupted code's position, switches into the kernel and jumps to the kernel's interrupt entry code. Whatever thread was running on CPU 2, perhaps a game, is now paused mid-instruction stream without knowing it.
4. The kernel asks the controller which line fired (57) and calls each handler registered for line 57.
5. The handler reads the sensor's status register to confirm the sensor raised it, writes the register to **acknowledge** the event so the sensor lowers its line, and returns.
6. The kernel tells the controller handling is finished, and CPU 2 resumes the game exactly where it was.

**Why the handler can't sleep (atomic context).** Ordinary kernel code runs on behalf of a thread. When it must wait (for a lock, for slow hardware, for memory to be freed), it **sleeps**: the scheduler marks the thread as waiting and runs another thread until the first is woken. An interrupt handler isn't a thread. It is running *on top of* whichever thread it interrupted, borrowing that thread's CPU. If it tried to sleep, the scheduler would put the *interrupted* thread to sleep, a thread that has nothing to do with this device. Worse, the thing the handler waits for might need this CPU, or this very interrupt line, which is masked while the handler runs, so it would never arrive: a deadlock. Code in this situation is said to run in **atomic context**: it must run start to finish without blocking.

**Why the handler must be short.** While it runs, the interrupted thread is frozen, and further interrupts on that line are held off. A handler that takes a millisecond adds a millisecond of latency to whatever it interrupted (a frame being drawn, audio being mixed).

**So the work splits in two.**

- **Top half:** runs immediately in atomic context, for microseconds. Check that your device raised the interrupt, acknowledge it so the line drops, and hand off.
- **Bottom half:** the real work (reading data, talking to slow buses, waking up the program waiting for it), run shortly afterwards in a context that may sleep.

Windows calls these the ISR (interrupt service routine) and DPC (deferred procedure call); RTOSes typically signal a task from the ISR.

### In Linux

On arm64 the interrupt controller is the **GIC** (Generic Interrupt Controller). The kernel's generic interrupt layer keeps one descriptor per interrupt number listing its registered handlers, and calls every handler registered on it ([docs](https://docs.kernel.org/core-api/genericirq.html)).

What a hard (top-half) handler must not do, each because it could sleep:

- Take a **mutex** (a lock whose waiters sleep). It may take a **spinlock** (a lock whose waiters spin on the CPU), because spinning never hands the CPU to the scheduler.
- Allocate memory with `GFP_KERNEL`. Finding memory may require freeing some, which may mean writing data to storage and waiting. In atomic context you use `GFP_ATOMIC`, which never waits and fails instead.

It returns one of three values: `IRQ_NONE` (not my device), `IRQ_HANDLED` (done) or `IRQ_WAKE_THREAD` (run my bottom-half thread).

```mermaid
sequenceDiagram
  participant Dev as Device
  participant GIC as Interrupt controller (GIC)
  participant H as Hard handler<br/>(atomic: can't sleep)
  participant T as Interrupt thread<br/>(can sleep)
  Dev->>GIC: raise line 57
  GIC->>H: interrupt delivered to one CPU
  H->>Dev: read STATUS: did you raise it?
  H->>Dev: write STATUS: acknowledge, line drops
  H-->>T: return IRQ_WAKE_THREAD
  Note over H: CPU returns to the interrupted thread
  T->>Dev: read data, talk to slow buses
  T-->>T: return IRQ_HANDLED
```
*Figure 9.3: the hard handler only identifies and acknowledges; the threaded handler, an ordinary schedulable kernel thread, does the work.*

**Bottom halves in Linux.** There are three, and choosing one is a common interview question:

| Bottom half | Where it runs | Can sleep | Use for |
| --- | --- | --- | --- |
| Threaded interrupt handler | A dedicated kernel thread per interrupt | Yes | The default for drivers: work tied to one interrupt |
| Workqueue | Shared pools of kernel worker threads | Yes | Work from any context, possibly delayed |
| Softirq / tasklet | Right after the hard handler, still atomic | No | High-rate networking and storage paths; avoid in new drivers |

- **Threaded handler.** `devm_request_threaded_irq()` creates a kernel thread for the interrupt; it shows up in `ps` as `irq/<N>-demo-sensor`, where N is the Linux interrupt number (a kernel-assigned number, not necessarily the 57 the device tree used). Because it's an ordinary thread, the scheduler treats it like any other: it can sleep, and it can be given a priority.
- **Workqueue.** You queue a function, and one of the kernel's shared worker threads runs it soon. It's the tool when the work isn't tied to one interrupt, or must happen after a delay.
- **Softirqs and tasklets** run with interrupts enabled but still in atomic context, right as the hard handler finishes and before any thread gets the CPU back (under heavy load the kernel moves the backlog to a per-CPU thread, `ksoftirqd`). That makes them fast for networking, but a heavy softirq load delays every thread on that CPU, so new drivers shouldn't add them.

Network drivers use a fourth pattern, **NAPI**. At high packet rates, one interrupt per packet costs more CPU than the packet itself. So the first interrupt disables further receive interrupts and schedules a poll function, which drains the receive ring until it's empty, then re-enables the interrupt (section 19.2).

A workqueue in code. `schedule_work()` is safe to call from a hard handler because it only links the item onto a list and wakes a worker; it never waits.

```c
INIT_WORK(&d->work, demo_work_fn);     /* probe: demo_work_fn(struct work_struct *w) runs in a worker thread */
schedule_work(&d->work);               /* from any context, including a hard IRQ */
cancel_work_sync(&d->work);            /* teardown: wait for it before freeing d */
```

Inside `demo_work_fn()`, `container_of(w, struct demo_dev, work)` gets back from the embedded work item to the device structure that contains it, and the code may sleep, take mutexes and allocate with `GFP_KERNEL`. `cancel_work_sync()` matters at teardown: if `d` were freed while the work item was still queued, the worker would later run on freed memory.

Bridge: your VMM's backend threads woken by an ioeventfd are the user-space version of this split. KVM's handling of the guest's doorbell write just signals the eventfd (top half); your thread does the work (bottom half). vhost does the same with kernel worker threads.

**Rules worth stating, with the reasons:**

- **Shared lines:** when there are fewer lines than devices (common with older PCI interrupt wires), several devices share one line, and the kernel calls *every* handler on it. Each handler must check its own device and return `IRQ_NONE` if it wasn't the cause, so the kernel can tell a handled interrupt from a stray one.
- **`IRQF_ONESHOT`:** keep the line masked until the threaded handler finishes. It's required when you pass no hard handler at all: with a level-triggered line (next bullet), the line stays raised until the thread clears the cause, and if it weren't masked, the interrupt would fire again the instant the CPU returned, before the thread ever got to run.
- **Level vs. edge.** A **level-triggered** interrupt means "interrupt as long as the line is high": the device holds the line up until the driver clears the cause in the device. Forget to clear it, and the moment the handler returns the interrupt fires again, forever. An **edge-triggered** interrupt means "interrupt when the line goes from low to high": one transition, one interrupt. If a second event arrives while the line is still high there's no new edge, so one interrupt can stand for several events, and the handler must loop until the device reports nothing pending.

![Figure 9.4: level-triggered vs edge-triggered interrupts](../figures/fig-9-4-level-vs-edge.svg)
*Figure 9.4: a level interrupt repeats until its cause is cleared; an edge interrupt fires once per rising edge, so several events can hide behind one interrupt.*

- **"irq N: nobody cared".** The kernel counts interrupts no handler claimed. If more than 99,900 of a run of 100,000 interrupts on a line go unclaimed, it prints this message and disables the line ([source](https://github.com/torvalds/linux/blob/master/kernel/irq/spurious.c)), because a line firing with no owner would otherwise eat the CPU. Usual causes: a wrong trigger type in the device tree, or a handler that forgets to acknowledge.
- **Observing:** `/proc/interrupts` shows a count per interrupt per CPU; a count racing upward is a storm. `/proc/irq/N/smp_affinity` is a CPU bitmask that steers interrupt N to chosen CPUs, for example away from the CPU running the UI.

## 9.4 Talking to registers: MMIO and barriers

### The concept

**What MMIO is.** With memory-mapped I/O, a device's registers appear at physical addresses, alongside RAM. A normal load or store instruction to one of those addresses doesn't touch RAM: the chip's interconnect routes it to the device, which answers or acts.

**Why it's done this way.** The CPU already has load and store instructions, an address bus and page tables to control access. Giving devices address ranges reuses all of that: no special instructions are needed, and the kernel controls access to a device the same way it controls access to memory, by mapping or not mapping its addresses. (x86 also has separate "I/O port" instructions, a legacy that modern devices rarely use.)

![Figure 9.5: physical address map with RAM and device registers](../figures/fig-9-5-mmio-address-map.svg)
*Figure 9.5: device register windows sit in the same physical address space as RAM. The address decides whether a load goes to memory or to a device.*

**Registers are not memory, so three rules apply on every OS:**

- **No caching and no merging.** A read may have side effects (reading a status register can clear it), and the value changes because the *hardware* changed it, not because the CPU wrote it. A cache would return an old copy, or skip the read entirely. And the CPU's write buffers normally merge neighbouring stores into one bigger write; for a device, two writes must stay two writes, because each may be a command. So register windows are mapped with a special memory type, **device memory**, that forbids caching, merging and speculative reads. For the same reason each access must happen **exactly once at the right width**: a 32-bit register written as four 1-byte writes would see four separate writes.
- **Ordering.** CPUs and compilers reorder memory accesses that look independent, because it's faster (a store can wait in a buffer while later loads go ahead). Usually nobody can tell. But a driver that writes a request into RAM and then writes the device's "go" register (a **doorbell**) needs the device to see the request first. If the doorbell overtook the request, the device would read stale memory. Preventing that takes a **barrier**: an instruction that makes earlier accesses visible before later ones.
- **Posted writes.** To let the CPU continue quickly, the interconnect may acknowledge a register write before it actually reaches the device; the write is "posted" and still travelling. If you must know it arrived (before a timed delay, or before assuming an interrupt is really disabled), read back any register of the same device. Bus ordering rules don't let a read overtake earlier writes to the same device, so when the read returns, the writes have landed.

**Following one example: posting a request to a device.** The driver wants the device to send a buffer.

1. The driver writes a **descriptor** (a small record: "buffer at address X, length L") into a ring of descriptors in RAM that the device knows about.
2. A barrier makes sure the descriptor's contents are visible in memory.
3. The driver writes the ring's new tail index to the device's doorbell register.
4. The device, woken by the doorbell, reads the descriptor from RAM and fetches the buffer by DMA (section 9.5).

Without step 2, step 3 could reach the device while step 1 is still in a CPU write buffer, and the device would read an old descriptor.

```mermaid
sequenceDiagram
  participant CPU as Driver on CPU
  participant RAM as Descriptor ring (RAM)
  participant Dev as Device
  CPU->>RAM: 1. write descriptor: address, length
  Note over CPU: 2. barrier: descriptor visible<br/>before anything after it
  CPU->>Dev: 3. write doorbell register (new tail)
  Dev->>RAM: 4. read descriptor
  Dev->>RAM: 5. fetch the buffer it points to (DMA)
```
*Figure 9.6: the publish protocol. Write the payload, barrier, then ring the doorbell. Swap 1 and 3 and the device reads a stale descriptor.*

### In Linux

**Mapping the registers.** The kernel, like every program, uses virtual addresses, so the driver must first map the physical register window into the kernel's address space. `ioremap()` does that: it creates page-table entries for the physical range, marked as device memory (uncached, no merging), and returns a pointer of type `void __iomem *`. The `__iomem` tag marks the pointer as "I/O memory"; the kernel's static checker warns if code dereferences it directly instead of going through the accessors below. Drivers usually call it through `devm_platform_ioremap_resource()`, which also reads the window from the `reg` property and unmaps it automatically.

Bridge: every guest `readl()`/`writel()` to an emulated device is one of your `KVM_EXIT_MMIO` exits. The guest's page table maps the window as device memory; your VMM simply has no RAM behind it, so the access traps to you.

**Accessors.** Access registers only through these functions, never `*ptr`. They guarantee the access happens exactly once at the right width, convert byte order where needed, and add ordering ([docs](https://docs.kernel.org/driver-api/device-io.html)):

- **`readl()` / `writel()`** read and write a 32-bit register ("l" for long). Accesses to the same device happen in program order. `writel()` also makes all earlier ordinary memory writes visible before the register write, which is exactly the barrier in step 2 above: a device woken by the write sees the descriptors you wrote. `readl()` completes before later ordinary memory reads, so after reading "DMA done" from a register you see the data the device wrote.
- **`readl_relaxed()` / `writel_relaxed()`** keep the same-device ordering but drop the ordering against ordinary memory. On arm64 that saves a barrier instruction per access, and a barrier stalls the CPU until earlier writes drain. Use them in hot loops that don't hand over DMA buffers.
- **Posted writes:** if you must know a `writel()` reached the device, follow it with a `readl()` of a register on the same device, for the reason given in the concept.
- **`dma_wmb()` / `dma_rmb()`** order accesses to *coherent DMA memory* among themselves (memory shared with the device, section 9.5): for example, a descriptor's address and length fields before its "owned by hardware" bit.

The classic ring doorbell, using both kinds of ordering:

```c
struct demo_desc {                 /* lives in dma_alloc_coherent() memory */
	__le64 addr;
	__le32 len;
	__le32 flags;
};
#define DESC_HW_OWNED   BIT(31)

static void demo_ring_post(struct demo_ring *r, dma_addr_t buf, u32 len)
{
	struct demo_desc *d = &r->desc[r->tail];

	d->addr = cpu_to_le64(buf);
	d->len  = cpu_to_le32(len);
	dma_wmb();                      /* fields visible before the device may see OWNED */
	d->flags = cpu_to_le32(DESC_HW_OWNED);

	r->tail = (r->tail + 1) & (r->size - 1);
	writel(r->tail, r->regs + REG_TAIL);   /* implies wmb: descriptor before doorbell */
}
```

Three details to notice:

- **Why `dma_wmb()` here:** some devices poll the ring instead of waiting for the doorbell. Such a device could see `DESC_HW_OWNED` set and read `addr` before the CPU's write of `addr` became visible. The barrier guarantees the fields land first.
- **Why `cpu_to_le64()`:** the device defines its descriptor fields as little-endian (lowest byte first). On a little-endian CPU, which is how arm64 Linux almost always runs, the conversion does nothing; on a big-endian CPU it swaps the bytes. The `__le64` type lets the static checker catch a missed conversion.
- **Why `& (r->size - 1)`:** the ring size is a power of two (say 256), so `size - 1` is 255 = binary `11111111`, and AND-ing with it wraps 256 back to 0 without a division.

This is the same publish protocol as a virtio available or used ring: write the payload, barrier, then update the flag or index the other side polls.

**Beyond raw registers.** A device also depends on resources owned by *other* drivers, and Linux has a framework for each, with a provider side (the SoC's driver for that resource) and a consumer side (your driver asks for "my clock"; the device tree says which one):

- **Clocks** (the pulse signals that drive each block) via `clk_get()` and `clk_prepare_enable()`.
- **Regulators** (outputs of the power-supply chip, each providing one voltage) via `regulator_get()` and `regulator_enable()`.
- **Resets** (lines that hold a block in its reset state) and **GPIOs** (general-purpose pins software can drive high or low, or read, for example a sensor's "power-down" pin).
- **Pin control:** most physical pins of a SoC can serve one of several internal functions (an I2C wire, a GPIO, a serial port), and the pin controller selects which.

**regmap** is a helper that gives one API for registers whether they're reached by MMIO or over a slow serial bus such as I2C or SPI, and can keep a cached copy of registers so it doesn't have to read slow ones back.

## 9.5 DMA and the IOMMU

### The concept

**What it is.** DMA (direct memory access) means a device reads or writes RAM itself, while the CPU does something else.

**Why it exists.** A camera producing 4K video at 30 frames per second delivers roughly 3840 × 2160 × 1.5 bytes ≈ 12 MB per frame in a common camera pixel format that uses 1.5 bytes per pixel, so about 370 MB per second. If the CPU had to copy that through device registers, 4 bytes at a time, it would spend a large fraction of a core doing nothing but copying. With DMA, the CPU tells the device "put frames here" once and gets an interrupt per frame.

**When it happens.** Whenever bulk data moves: network packets, storage blocks, camera frames, audio buffers, GPU commands.

**Following one example: receiving a network packet.**

1. At start-up, the driver allocates receive buffers in RAM and writes their addresses into the card's descriptor ring (section 9.4).
2. A packet arrives on the wire. The card picks the next free descriptor, writes the packet into that buffer **by DMA**, and marks the descriptor "done".
3. The card raises an interrupt.
4. The driver's bottom half sees the done descriptor, hands the buffer up to the network stack, and puts a fresh buffer in the ring.

The CPU never touched the packet's bytes until the network stack read them.

**The three problems an OS must hide from drivers:**

1. **Address translation.** The device puts addresses on its bus, and these **bus addresses** need not equal the CPU's physical addresses. An IOMMU (below) may translate them, or the bus may add a fixed offset. So the driver needs "the address *this device* should use for this buffer", not the CPU's address.
2. **Reach.** A device whose address registers are 32 bits wide can only form addresses up to 2^32 = 4 GB. On a phone with 8 GB of RAM, a buffer above 4 GB is unreachable. The OS then uses a **bounce buffer**: a buffer below 4 GB that it copies data through, costing an extra copy.
3. **Caches.** The CPU keeps recently used memory in its caches, in chunks called **cache lines** (typically 64 bytes), and its writes may sit in the cache for a long time before reaching RAM. On many Arm SoCs, devices are **not cache-coherent**: they read and write RAM directly and don't see, or update, the CPU's cached copies. (Making devices snoop the CPU caches costs chip area and power, so cheaper peripherals skip it.) Two operations fix this. **Clean** writes dirty cache lines back to RAM, so the device reads current data. **Invalidate** discards cached copies, so the CPU's next read fetches what the device wrote to RAM.

**Why the order of clean and invalidate matters, for a device-to-memory transfer** (the device writes, the CPU then reads):

- *Clean before the device writes.* If the buffer had a dirty line in the cache, the cache could write that line back to RAM at any moment, for example when it needs room, on top of the data the device just wrote. Cleaning first means there's nothing left to write back.
- *Invalidate before the CPU reads.* The cache may still hold a copy from before the transfer, or the CPU may have loaded one speculatively while the device was working. Invalidating forces the next read to go to RAM.

**Two usage patterns follow:**

- A **coherent** buffer is shared for a long time, like a descriptor ring that both sides read and write constantly. On non-coherent hardware it's mapped uncached, so both sides always see each other's writes with no maintenance; the price is that every CPU access goes to RAM, which is slow.
- A **streaming** buffer is used for one transfer and changes owner. The CPU fills it (or not), hands it to the device, and gets it back only when the device is done. It stays cached for fast CPU access, and the OS does the clean and invalidate at each handover.

### In Linux

A driver never hands a device the CPU's physical address of a buffer. It asks the **DMA API** for a `dma_addr_t`, which is the address *this device* should use ([docs](https://docs.kernel.org/core-api/dma-api-howto.html)). Behind that one call:

- With an IOMMU, it's an I/O virtual address the API just mapped for this device (problem 1).
- If the memory is out of the device's reach, the API copies through **swiotlb**, the kernel's pool of bounce buffers (problem 2).
- On non-coherent hardware, it does the cache maintenance (problem 3).

|  | Coherent mapping | Streaming mapping |
| --- | --- | --- |
| Call | `dma_alloc_coherent()` | `dma_map_single()`, `dma_map_sg()` |
| Lifetime | Long: the driver's lifetime | One transfer |
| Typical use | Descriptor rings, shared control blocks | Packet, block and camera buffers |
| On non-coherent arm64 | Mapped uncached: no maintenance, slower CPU access | Cached; maintenance at map, unmap and sync |
| Ownership | Shared; both sides see updates | Passes to the device at map, back at unmap/sync |

(`dma_map_sg()` maps a **scatter-gather list**: one transfer made of several separate pieces of memory, such as a large buffer whose pages aren't next to each other.)

#### Streaming DMA on a non-coherent arm64 SoC

```mermaid
sequenceDiagram
  participant CPU as CPU + caches
  participant API as DMA API
  participant Dev as Device
  CPU->>API: dma_map_single(buf, DMA_FROM_DEVICE)
  API->>CPU: clean (write back) buf's cache lines
  API-->>CPU: dma_addr_t handle
  CPU->>Dev: program handle, start
  Note over CPU: CPU must not touch buf:<br/>the device owns it
  Dev->>Dev: DMA writes into RAM
  Dev->>CPU: completion interrupt
  CPU->>API: dma_sync_single_for_cpu() or unmap
  API->>CPU: invalidate buf's cache lines
  Note over CPU: CPU reads buf: fresh data from RAM
```
*Figure 9.7: ownership ping-pongs. Clean before the device writes (so no dirty line is later written back over its data); invalidate before the CPU reads (so no stale or speculatively loaded line hides it).*

The receive path in code, reusing one buffer. `DMA_FROM_DEVICE` tells the API the direction, which decides which maintenance is needed:

```c
/* setup: declare what the device can address (fall back to 32 bits), then map */
if (dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64)) &&
    dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32)))
	return -ENODEV;
handle = dma_map_single(dev, buf, len, DMA_FROM_DEVICE);   /* clean caches; device owns buf */
if (dma_mapping_error(dev, handle))
	return -ENOMEM;
/* ...program handle into the device... */

/* each completion (threaded IRQ handler): */
dma_sync_single_for_cpu(dev, handle, len, DMA_FROM_DEVICE);    /* invalidate; CPU owns buf */
/* ...CPU reads buf... */
dma_sync_single_for_device(dev, handle, len, DMA_FROM_DEVICE); /* device owns it again; re-arm */
```

- **`dma_set_mask_and_coherent()`** tells the kernel how many address bits the device can drive. This is how the API knows when a buffer is out of reach and needs bouncing (problem 2). It fails if the platform can't satisfy the mask, hence the fallback to 32 bits.
- **`dma_mapping_error()`** must be checked, because mapping can fail (the IOMMU's address space or the bounce pool can run out).

A transmit-side version: [`code/kernel/demo_dma.c`](../code/kernel/demo_dma.c). Some memory can't be mapped for DMA: the stack, `vmalloc()` memory and the kernel image. The reason: `dma_map_single()` needs to find the buffer's physical pages from its address, and works only for memory where virtual and physical addresses are related by a simple offset. `vmalloc()` memory is stitched together from scattered pages, and stacks are allocated that way too on most configurations. Use page-allocator or `kmalloc()` memory instead.

#### The IOMMU in Linux

An **IOMMU** is an MMU for devices: it translates every DMA address a device issues through a page table chosen for that device. On Arm it's called the **SMMU** (System MMU); on PCs it's Intel VT-d or AMD-Vi. Strictly, the page table is per **group** of devices: devices the IOMMU can't tell apart (because their DMA reaches it through a shared bridge, for example) must share one.

![Figure 9.8: MMU for the CPU, IOMMU for devices](../figures/fig-9-8-iommu.svg)
*Figure 9.8: without an IOMMU a device can DMA anywhere in RAM. With one, it reaches only the pages mapped into its own I/O page table.*

What it buys, and what it costs:

- **Isolation.** Without an IOMMU, a device can write anywhere in RAM, because DMA bypasses the CPU's page tables. A buggy or compromised peripheral (Wi-Fi firmware hit by a malicious packet, a malicious Thunderbolt device) could then read keys or overwrite kernel code. With one, the device can reach only buffers the driver mapped for it.
- **Scatter-gather for free.** Physically scattered pages can be mapped at consecutive I/O virtual addresses, so a simple device that only understands "one contiguous buffer" can still use them.
- **Cost.** Each map and unmap edits the I/O page table, and each unmap must also flush the IOMMU's **IOTLB** (its cache of recent translations, like the CPU's TLB), or the device could keep using a stale translation to a page that's been handed to someone else. At millions of packets per second this shows up in profiles, which is why high-rate drivers reuse mappings.

Bridge to your VMM: **VFIO** is the Linux interface that hands a whole device, including its IOMMU page table, to a user-space program. For passthrough, the VMM maps guest RAM into the device's IOMMU page table at guest-physical addresses (`VFIO_IOMMU_MAP_DMA`). The guest driver programs guest-physical addresses into the device, the IOMMU translates them to the host pages backing guest RAM, and the device can't reach anything outside the guest. **pKVM** (Android's protected KVM, section 4.6) goes further: it runs the SMMU driver at EL2, the Arm privilege level of the hypervisor, so that even the host kernel can't point a device at a protected VM's memory.

**How to talk about this as a VMM engineer:** "I've been on the receiving end of guest DMA: with virtio the device model reads guest memory through my mmap; with VFIO the IOMMU does the translation instead. Inside a driver, the DMA API is what produces those addresses and keeps non-coherent caches honest."

## 9.6 High-speed peripherals: PCIe and USB primer

### The concept

PCIe and USB are hardware standards, so these concepts are the same on every OS.

**PCIe (PCI Express)** connects the chips inside a device that need high bandwidth: the storage chip (an NVMe SSD), Wi-Fi, a cellular modem. It's a set of **point-to-point serial links** carrying packets, unlike old parallel PCI, where all devices shared one set of wires. The CPU side is the **root complex**; it connects through **root ports** (and optional **switches**, which fan one link out to several) to **endpoints**, the actual devices. Each endpoint can contain several **functions**, each acting as a separate device to software.

**Enumeration, step by step.** Every function has a **config space**: 4 KB of standard registers (the first 256 bytes are compatible with old PCI) holding its IDs, its class ("storage controller", "network controller"), and its resource needs.

1. The kernel reads the vendor ID at each possible bus/device/function address. An empty slot answers all-ones (`0xFFFF`), meaning nothing is there.
2. For each function it finds, it reads the device ID and class, which is what drivers will match on.
3. If the function is a bridge to further links, the kernel numbers the buses behind it and walks those too.
4. It sizes and assigns each **BAR** (next bullet), so every device gets its register windows.
5. It registers each function as a device, and matching and probing proceed as in section 9.1.

**BARs (Base Address Registers)** are config-space registers through which a device says "I need an MMIO window of this size" and the OS answers "it's at this address". Sizing uses a trick, following one example:

1. The kernel writes all ones (`0xFFFFFFFF`) to the BAR.
2. The device ignores writes to the address bits it doesn't decode, so they read back as zero. Say it reads back `0xFFFFC000` (after masking off the low 4 bits, which hold flags such as "this is memory, not I/O").
3. The lowest set bit is bit 14, so the size is 2^14 = 16 KB. (Equivalently: invert to `0x00003FFF` and add 1 = `0x4000` = 16,384.)
4. The kernel picks a free, 16 KB-aligned physical address, writes it into the BAR, and the driver later maps that window with `ioremap()` like any MMIO region.

This works because a window of size 2^n must be aligned to 2^n, so the device simply hard-wires the low n address bits to zero.

**Bus mastering.** A PCIe device may start DMA ("master the bus") only after software sets an enable bit in its config space. Until then, a device fresh from reset can't write into memory before its driver has set up buffers and the IOMMU.

**MSI and MSI-X** replace interrupt wires with memory writes. The OS programs the device with an address (which belongs to the interrupt controller) and a value; to interrupt, the device writes that value to that address, and the interrupt controller turns the write into an interrupt. Why that's better than a wire:

- **Ordering for free.** The interrupt write travels the same path as the device's DMA writes, after them, so when the interrupt arrives the data is already in memory. With a wire, the interrupt could overtake the data, and the driver had to do an extra register read to flush it ([docs](https://docs.kernel.org/PCI/msi-howto.html)).
- **Many vectors.** MSI allows up to 32 interrupts per function, and MSI-X up to 2048, each with its own address, so each can target a different CPU. A storage chip or network card with one queue per CPU then gets one interrupt per queue, and completions are handled on the CPU that submitted the work, keeping its caches warm.
- **No sharing.** The legacy wire, **INTx**, is shared between devices, and every interrupt costs a status read from each sharer to find the owner. Avoid it.

```mermaid
flowchart LR
  CPU["CPU + memory"] --- RC["Root complex"]
  RC --- RP1["Root port"] --- WIFI["Endpoint: Wi-Fi<br/>registers in BAR 0"]
  RC --- RP2["Root port"] --- SW["Switch"]
  SW --- NVME["Endpoint: storage (NVMe)<br/>BAR 0 + MSI-X table"]
  SW --- MODEM["Endpoint: modem"]
  NVME -. "MSI-X: a memory write<br/>to the interrupt controller" .-> RC
```
*Figure 9.9: PCIe is a tree of links. Interrupts are just memory writes travelling up the same tree. This is where the BARs and MSI-X vectors described above live.*

**Power.** **ASPM** (Active State Power Management) lets an idle link drop into low-power states on its own: L0s (quick to exit, small saving) or L1 (more saving, slower to exit), with even deeper substates L1.1 and L1.2. Separately, the device itself has power states from **D0** (fully on) to **D3hot** and **D3cold** (off, with or without power still applied), which runtime PM drives. On a battery device, a link that never reaches L1 because some driver keeps touching it is a classic drain.

**USB** connects things from outside (and some internal parts). In six points:

- **Host controller.** The computer side is a host controller, on modern systems **xHCI** (the standard USB 3 host controller interface), attached over PCIe or built into the SoC. A phone can also run its port in **device (gadget) mode**, appearing *as* a USB device to a PC, which is how file transfer and debugging over USB work.
- **Topology.** A tree of hubs and devices, all managed by the host: devices speak only when the host asks, which is why even USB "interrupt" transfers are really the host polling on a schedule.
- **Descriptors.** Every device describes itself with a hierarchy of descriptors: one device descriptor, one or more **configurations**, each with **interfaces** (one function of the device), each with **endpoints** (one data channel, in one direction). Endpoints come in four types: **control** (setup and commands), **bulk** (large data with no timing guarantee, such as storage), **interrupt** (small, regularly polled data, such as a keyboard) and **isochronous** (reserved bandwidth with no retries, such as audio, where late data is useless).
- **Drivers bind to interfaces, not devices.** A headset might expose an audio interface and a button interface (HID, human interface device), each handled by a different driver.
- **I/O is asynchronous.** A driver submits a request for one transfer on one endpoint and gets a callback when it completes.
- **Selective suspend.** After an idle delay the host suspends an individual device; **remote wakeup** lets the device signal "I have something" to be resumed. A device that never suspends keeps the controller and the link awake.

```mermaid
flowchart TB
  D["Device: USB headset<br/>vendor and product ID"] --> C["Configuration 1"]
  C --> I0["Interface 0: audio<br/>(bound by the audio driver)"]
  C --> I1["Interface 1: buttons, HID<br/>(bound by the input driver)"]
  I0 --> E1["Endpoint: isochronous OUT<br/>speaker samples"]
  I0 --> E2["Endpoint: isochronous IN<br/>microphone samples"]
  I1 --> E3["Endpoint: interrupt IN<br/>button presses, polled"]
```
*Figure 9.10: one USB device, two interfaces, two drivers. Each endpoint is a one-way channel of one transfer type.*

### In Linux

The probe of a PCI driver, as real API usage. Names starting `pcim_` are the PCI flavour of device-managed resources (section 9.2), undone automatically on unbind. `pcim_iomap_region()` is the current call (since 6.12); older drivers use the now-deprecated `pcim_iomap_regions()` + `pcim_iomap_table()`:

```c
static int demo_pci_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	void __iomem *regs;
	int ret, nvec, i;

	ret = pcim_enable_device(pdev);         /* power to D0, enable BARs; managed */
	if (ret)
		return ret;
	regs = pcim_iomap_region(pdev, 0, KBUILD_MODNAME);   /* claim + map BAR 0; managed */
	if (IS_ERR(regs))
		return PTR_ERR(regs);
	pci_set_master(pdev);                   /* allow the device to DMA */

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret)
		return ret;

	/* 1..8 vectors, MSI-X preferred; freed on unbind because the device is pcim-managed. */
	nvec = pci_alloc_irq_vectors(pdev, 1, 8, PCI_IRQ_MSIX | PCI_IRQ_MSI);
	if (nvec < 0)
		return nvec;
	for (i = 0; i < nvec; i++) {
		ret = devm_request_irq(&pdev->dev, pci_irq_vector(pdev, i),
				       demo_queue_irq, 0, KBUILD_MODNAME, regs);
		if (ret)
			return ret;
	}
	return 0;
}

static const struct pci_device_id demo_pci_ids[] = {
	{ PCI_DEVICE(0x1234, 0x5678) },         /* vendor, device */
	{ }
};
MODULE_DEVICE_TABLE(pci, demo_pci_ids);
```

- **`pci_set_master()`** sets the bus-mastering bit, and it comes after the register mapping and before any buffers are given to the device, for the reason given above.
- **`pci_alloc_irq_vectors(pdev, 1, 8, ...)`** asks for between 1 and 8 interrupt vectors, preferring MSI-X, and returns how many it got. A driver must cope with fewer than it asked for, because the platform may have run out of vectors; here it simply registers a handler on each one it got.
- **`pci_irq_vector(pdev, i)`** turns "vector i of this device" into the Linux interrupt number to pass to `devm_request_irq()`.

Bridge: a virtio-pci device in your VMM is exactly this from the other side. You emulate config space, expose BARs (holding the common config, notify and ISR regions) and an MSI-X table, and the guest's probe above is what reads them.

**USB in Linux.** A driver submits a **URB** (USB request block: the kernel's record of one transfer on one endpoint) with `usb_submit_urb()` and gets a completion callback. Selective suspend is runtime PM: a USB driver brackets device use with `usb_autopm_get_interface()` and `usb_autopm_put_interface()`, the USB wrappers around runtime PM's get and put, and the USB core suspends the device when the count reaches zero.

#### Bring-up vocabulary

**Bring-up** is getting a new board to boot and its devices working for the first time. Words you'll hear:

- **BSP** (board support package): the bootloader, device tree, kernel configuration and drivers for one board.
- **`earlycon`**: a minimal console that writes to the serial port's registers directly, before the real serial driver has loaded. It's the first thing you get working, because without output you can't see why anything else fails.
- **Pin mux**: the configuration that routes each physical pin to one of its possible internal functions. Wrong muxing is the classic "driver probes fine but nothing happens", because the driver is talking to a block whose signals never reach the pins.
- **Useful debugfs files once it boots** (debugfs is the kernel's debugging filesystem at `/sys/kernel/debug`): `devices_deferred` (probes still waiting for suppliers), `clk/clk_summary` (every clock, its rate and whether it's on), `regulator/regulator_summary`, `gpio`.

## Self-test

1. What four questions does every OS's driver model answer?
   <details><summary>Answer</summary>What hardware exists (discovery), which driver runs it (matching IDs), in what order things start (dependencies such as clocks and power supplies), and when each device is powered.</details>
2. Why do interrupts exist, instead of the CPU just checking devices?
   <details><summary>Answer</summary>Polling wastes CPU time and keeps the CPU from sleeping, and polling less often adds latency. An interrupt lets the CPU work or sleep until the device signals.</details>
3. Why can't an interrupt handler sleep, on any OS?
   <details><summary>Answer</summary>It isn't a thread: it borrowed the CPU from whatever was running. Sleeping would put the unrelated interrupted thread to sleep, and could deadlock if what it waits for needs this CPU or this (masked) line. So it acknowledges and defers the work to a thread (bottom half / DPC).</details>
4. Name the three problems DMA support hides from a driver.
   <details><summary>Answer</summary>Address translation (the device's address may differ, e.g. through an IOMMU), reach (bounce buffers for devices that can't address all RAM) and cache coherence (clean before the device reads or writes, invalidate before the CPU reads).</details>
5. What makes the kernel call `probe()`?
   <details><summary>Answer</summary>A device and a driver on the same bus match, by device-tree `compatible` string or bus ID (PCI vendor:device, USB IDs). Either can register first; the bus tries matching whenever one appears.</details>
6. What does the device tree describe, why do Arm SoCs need it, and how does it reach the kernel?
   <details><summary>Answer</summary>Non-discoverable hardware: register addresses, interrupts, clocks, power domains, and the `compatible` string that selects a driver. SoC blocks sit at fixed addresses with no ID registers, so they can't be enumerated like PCI. The bootloader passes the compiled blob (DTB) to the kernel; on arm64, its address in register x0.</details>
7. Why request the interrupt late in probe, and why undo in reverse?
   <details><summary>Answer</summary>The handler can run the instant it's registered, so all state and registers it touches must already exist. Reverse undo removes the handler before the registers, clock and state it depends on.</details>
8. What does `-EPROBE_DEFER` mean, and why not just wait inside probe?
   <details><summary>Answer</summary>A supplier (clock, regulator, GPIO controller) isn't registered yet; the core retries this probe after another driver binds. Waiting would stall boot, and the supplier might never appear.</details>
9. What goes in the hard handler vs. the thread, and why?
   <details><summary>Answer</summary>Hard: identify and acknowledge, because it runs in atomic context and can't sleep, and every microsecond delays the interrupted thread. Thread: anything slow or that sleeps (mutexes, I2C, `GFP_KERNEL` allocation).</details>
10. A level interrupt fires continuously. Why? And what's the edge-triggered pitfall?
    <details><summary>Answer</summary>Its cause was never cleared in the device (or the trigger type is misconfigured), so the line stays high. With edge triggering, several events can arrive behind one edge, so the handler must loop until nothing is pending or it loses events.</details>
11. Why must device registers be mapped uncached, and what's a posted write?
    <details><summary>Answer</summary>Register values change by hardware and reads can have side effects, so a cached copy would be stale and merged or skipped accesses would change behaviour. A posted write is one the interconnect acknowledged before it reached the device; reading back a register of the same device forces it to arrive.</details>
12. Why does `writel()` to a doorbell need no explicit barrier after writing descriptors, and when do you need `dma_wmb()`?
    <details><summary>Answer</summary>`writel()` orders all earlier ordinary memory writes before the register write. `dma_wmb()` is for ordering writes within coherent DMA memory itself, e.g. descriptor fields before the ownership bit a polling device checks.</details>
13. Why not hand a device the CPU's physical address of a buffer?
    <details><summary>Answer</summary>An IOMMU or bounce buffer may change the address the device must use, and non-coherent caches need cleaning and invalidating. Only the DMA API handles all three.</details>
14. On a non-coherent arm64 SoC, what does the DMA API do for a device-to-memory transfer, and why in that order?
    <details><summary>Answer</summary>At map: clean the buffer's cache lines, so no dirty line is later written back over the device's data. At unmap or `dma_sync_single_for_cpu()`: invalidate them, so the CPU reads RAM rather than stale or speculatively loaded lines. The CPU must not touch the buffer in between.</details>
15. What does an IOMMU buy you, what does it cost, and how does VFIO use it?
    <details><summary>Answer</summary>Per-device address translation, so a device can only DMA into memory mapped for it. Cost: page-table updates and IOTLB flushes on every map/unmap. VFIO hands the device's IOMMU page table to the VMM, which maps guest RAM at guest-physical addresses so passthrough DMA works and stays inside the guest.</details>
16. How does the kernel find the size of a PCIe BAR?
    <details><summary>Answer</summary>Write all ones, read back: the device hard-wires the low address bits it doesn't decode to zero. The lowest set bit (after masking the flag bits) gives the size; e.g. `0xFFFFC000` means 16 KB.</details>
17. Why is MSI-X better than an interrupt wire?
    <details><summary>Answer</summary>The interrupt is a memory write that arrives after the device's data writes, so no flushing read is needed; there can be up to 2048 vectors, one per queue per CPU; and nothing is shared, so no handler has to check whether the interrupt was its own.</details>
18. What does a USB driver bind to, and how does a USB device save power when idle?
    <details><summary>Answer</summary>To an interface, not the whole device. Through runtime PM autosuspend: after an idle delay the device is suspended, and remote wakeup brings it back.</details>
