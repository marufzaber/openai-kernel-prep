# Chapter 9: Device and driver model

> **Why it matters:** the OS Engineer posting asks for kernel work in drivers or platform enablement, and the Kernel posting lists high-speed peripherals. You don't need to have written a driver. You need to read one fluently and reason about probe ordering, interrupts, register access and DMA, which is the hardware side of everything your VMM emulates.

## At a glance

**The concepts (any OS):**

- **A driver** turns a device's registers, interrupts and DMA into something the rest of the OS can use. You've written the other side of that contract: a VMM device model.
- **The driver model** answers four questions for every device: what hardware exists (discovery), which driver runs it (matching), in what order things start (dependencies), and when it's powered.
- **Discovery:** PCI and USB devices announce themselves with IDs. Blocks inside a system-on-chip can't, so the firmware or a hardware description (device tree on Arm, ACPI on PCs) lists them.
- **Driver lifecycle:** probe (acquire resources, set up state, enable interrupts *last*), run, remove (release in reverse). A driver whose supplier (a clock, a regulator) isn't ready asks to be retried later.
- **Interrupts run in two halves.** The handler runs in **atomic context**, borrowing the CPU from whatever was running, so it can't sleep: it checks, acknowledges and defers. A thread does the real work later. Windows calls the halves ISR and DPC.
- **Level vs. edge:** a level interrupt fires until you clear its cause in the device; an edge fires once per transition, so drain everything pending.
- **MMIO:** device registers live at physical addresses. Accesses must be uncached, happen exactly once at the right width, and be ordered with memory, so a doorbell write can't overtake the descriptor it announces.
- **DMA addresses aren't CPU physical addresses,** and on many Arm SoCs devices don't see the CPU caches. The OS translates addresses, bounces buffers the device can't reach, and cleans/invalidates caches.
- **Ownership of a DMA buffer ping-pongs:** long-lived shared structures (descriptor rings) vs. one-shot buffers handed to the device and back. Touching a buffer the device owns is the bug.
- **IOMMU:** a page table per device, so a device can only DMA into memory mapped for it. It makes device passthrough to a VM safe.

**In Linux:**

- `struct device`, `struct device_driver` and a bus `match()` call the driver's `probe()`; `devm_*` resources are released automatically; `-EPROBE_DEFER` means "retry me later".
- Threaded IRQs (`IRQ_WAKE_THREAD`) and workqueues are the bottom halves; `readl()`/`writel()` are the ordered register accessors.
- The DMA API returns a `dma_addr_t`: `dma_alloc_coherent()` for rings, `dma_map_single()` for one transfer. The Arm IOMMU is the SMMU; VFIO hands it to a VMM.

## 9.1 Devices, drivers, buses and the device tree

### The concept

You've written device models in a VMM: something that owns a register window, raises interrupts and DMAs into guest memory. A **driver** is the other side of that contract: code that discovers the device, maps its registers and drives it.

Every OS needs a **driver model**: a registry of the devices that exist, the drivers that are available, and a rule for pairing them. Devices are found on **buses** (PCI, USB, I2C, or the SoC's internal interconnect); each driver declares which device IDs it supports; when a device and a driver match, the OS calls the driver to take ownership. Windows' Plug and Play manager matches hardware IDs against driver INF files; macOS's IOKit matches "personality" dictionaries; Linux matches ID tables per bus.

The model also tracks **dependencies**: a sensor can't start before the clock that feeds it, and a device must be suspended before the bus it sits on.

### In Linux

The kernel organizes this with three objects:

- **`struct device`** (one piece of hardware the kernel knows about; has a parent, a bus, and power state). Every device appears in sysfs under `/sys/devices/`.
- **`struct device_driver`** (code that can operate a kind of device; each bus wraps it, e.g. `struct platform_driver`, `struct pci_driver`). It carries a table of IDs it supports.
- A **bus** (platform, PCI, USB, I2C, SPI) with a `match()` rule. Whenever a device or a driver is registered, the core tries to match the new one against everything on that bus.

```mermaid
flowchart LR
  DT["Device tree node<br/>compatible = acme,demo-sensor"] --> PD["platform device<br/>registered at boot"]
  PCI["PCI enumeration<br/>vendor:device ID"] --> PDEV["pci device"]
  PD --> M{"Bus match():<br/>ID in driver's<br/>table?"}
  PDEV --> M
  DRV["Driver registers<br/>(built in or module load)"] --> M
  M -- yes --> P["driver probe()"]
  P -- "0" --> B["Bound: device usable"]
  P -- "-EPROBE_DEFER" --> R["Retry after another<br/>driver binds"]
  R --> M
```

*Figure 9.1: devices and drivers can register in either order; the bus matches them and calls `probe()`. Deferral puts the device back in the queue.*

### The device tree from zero

**The concept.** Hardware that can't announce itself must be described to the OS. On a PC, firmware tables (ACPI) and PCI enumeration tell the kernel what hardware exists. On an Arm SoC, most blocks (I2C controllers, a sensor hub, the display engine) sit at fixed addresses and can't be discovered by probing. Linux on Arm uses the **device tree**: a data structure the bootloader hands the kernel (section 7.6) that describes this hardware: a tree of nodes, each with properties.

Bridge: it's the same thing your VMM generates for an arm64 guest. When you build an FDT with a virtio-mmio node, a GIC node and a memory node, you're writing a device tree.

```dts
sensor@4a000000 {
	compatible = "acme,demo-sensor";            /* which driver: matched against of_device_id */
	reg = <0x4a000000 0x1000>;                  /* register window: base, size */
	interrupts = <GIC_SPI 57 IRQ_TYPE_LEVEL_HIGH>;  /* GIC interrupt 57, level-triggered */
	clocks = <&clk_periph 12>;                  /* phandle: clock 12 of the clock controller */
	power-domains = <&pd_sensors>;
};
```

- **`compatible`** chooses the driver. The kernel turns this node into a platform device, and a driver whose `of_device_id` table lists the same string gets probed.
- **`reg`** and **`interrupts`** become the device's resources; the driver fetches them by index.
- **`clocks`, `power-domains`, `*-gpios`** are references (phandles) to other nodes. They create probe-order dependencies: the sensor can't probe until the clock controller has.
- The tree describes hardware, never policy. "This sensor exists at this address" belongs in it; "sample at 100 Hz" doesn't.

## 9.2 Anatomy of a platform driver

### The concept

Almost every driver, on any OS, follows the same lifecycle:

1. **Probe:** allocate per-device state, map the register window, acquire supporting resources (clocks, power), and only then enable the interrupt, because the handler can run the instant it's enabled.
2. **Operate:** serve requests from the rest of the OS, handle interrupts, power the device down when idle.
3. **Remove:** undo the probe in reverse order. Getting every error path of step 1 to unwind correctly is where most driver bugs live.

### In Linux

A **platform driver** handles a device described by the device tree. This one compiles against real kernel headers and shows the four things almost every driver does: map registers, get resources, handle an interrupt in two halves, and manage power (runtime PM is section 7.5).

Compilable version: [`code/kernel/demo_plat.c`](../code/kernel/demo_plat.c)

```c
#include <linux/clk.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>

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

- **The match table.** `of_device_id` (the list of device-tree `compatible` strings this driver handles) plus `MODULE_DEVICE_TABLE` (exports it so udev can auto-load the module when a matching device appears).
- **`devm_*` (device-managed resources).** Each `devm_` call records a cleanup action on the device; on probe failure or unbind they run in reverse order. No error-path `goto` ladder, no leaks, and no `remove()` needed here.
- **Order in probe.** Set up all state first and request the interrupt late: the handler can run the instant it's registered, and must find initialized state.
- **`-EPROBE_DEFER`.** `devm_clk_get()` returns it when the clock controller hasn't probed yet. Returning it tells the core to retry this probe after some other driver binds. `/sys/kernel/debug/devices_deferred` lists who's still waiting.
- **Review comment to expect:** this sketch reads the device in its interrupt handlers without a runtime-PM reference. A production driver must guarantee the device is powered whenever its interrupt can fire.

## 9.3 Interrupts: top and bottom halves

### The concept

An **interrupt** is a hardware signal that makes a CPU stop what it's doing and run a handler. The path is the same everywhere: the device asserts a signal → an **interrupt controller** picks a target CPU → the CPU takes an exception → the OS looks up which handlers are registered for that interrupt and calls them.

The handler runs in **atomic context**: it borrowed the CPU from whatever was running, it has no thread of its own to put to sleep, and further interrupts on that line are held off. So it must not block, take a sleeping lock, or wait for a slow bus. That splits the work in two:

- **Top half:** microseconds. Check that your device raised it, acknowledge it so the signal drops, and hand off.
- **Bottom half:** the real work, later, in a context that can sleep.

Windows calls these the ISR (interrupt service routine) and DPC (deferred procedure call); RTOSes typically signal a task from the ISR.

### In Linux

On arm64 the interrupt controller is the **GIC**; the kernel's generic IRQ layer looks up the interrupt's descriptor and calls every handler registered on it ([docs](https://docs.kernel.org/core-api/genericirq.html)). The hard handler must not take a mutex or allocate with `GFP_KERNEL` (the allocation flag that may sleep to reclaim memory). It returns `IRQ_NONE` (not mine), `IRQ_HANDLED` (done) or `IRQ_WAKE_THREAD` (run my thread).

```mermaid
sequenceDiagram
  participant Dev as Device
  participant GIC as GIC
  participant H as Hard IRQ handler<br/>(atomic)
  participant T as IRQ thread<br/>(can sleep)
  Dev->>GIC: assert line 57
  GIC->>H: IRQ exception on a CPU
  H->>Dev: readl(STATUS): mine?
  H->>Dev: writel(STATUS): ack, line drops
  H-->>T: return IRQ_WAKE_THREAD
  Note over H: CPU returns to what it was doing
  T->>Dev: read data, talk to slow buses
  T-->>T: return IRQ_HANDLED
```

*Figure 9.2: the hard handler only identifies and acknowledges; the threaded handler, a normal schedulable kernel thread, does the work.*

| Bottom half | Context | Can sleep | Use for |
| --- | --- | --- | --- |
| Threaded IRQ handler | Dedicated kernel thread per IRQ | Yes | Default for drivers: work tied to one interrupt |
| Workqueue | Shared kernel worker threads | Yes | Work from any context, possibly delayed |
| Softirq / tasklet | Runs right after the hard IRQ, still atomic | No | High-rate networking and block paths; avoid in new drivers |

A **workqueue** queues a function to run later in a kernel worker thread. It's the tool when work isn't tied to one interrupt or must be delayed:

```c
struct demo_dev {
	struct work_struct work;
	/* ... */
};

static void demo_work_fn(struct work_struct *w)
{
	struct demo_dev *d = container_of(w, struct demo_dev, work);
	/* Process context: may sleep, take mutexes, allocate with GFP_KERNEL. */
}

/* probe:            INIT_WORK(&d->work, demo_work_fn);          */
/* any context:      schedule_work(&d->work);                    */
/* remove/teardown:  cancel_work_sync(&d->work);                 */
```

Bridge: your VMM's backend threads woken by an ioeventfd are the user-space version of this split. KVM's handler just signals the eventfd (top half); your thread does the work (bottom half). vhost does the same with kernel worker threads.

Rules worth stating:

- **Shared lines:** return `IRQ_NONE` when your device didn't raise it, so other handlers on the line run.
- **`IRQF_ONESHOT`:** keep the line masked until the threaded handler finishes. Required when you pass no hard handler, since nothing else would quiet a level interrupt.
- **Level vs. edge:** a level interrupt stays asserted until you clear its cause in the device; forget, and it fires forever. An edge interrupt fires once per transition, so the handler must drain every pending event or it loses some.
- **"irq N: nobody cared":** many interrupts arrived and no handler claimed them, so the kernel disabled the line. Usually a wrong trigger type or a missed acknowledge.
- **Observing:** `/proc/interrupts` shows counts per CPU; `/proc/irq/N/smp_affinity` steers an interrupt to chosen CPUs.

## 9.4 Talking to registers: MMIO and barriers

### The concept

**MMIO** (memory-mapped I/O) means a device's registers appear at physical addresses; loads and stores to them talk to the device instead of RAM. Registers are not memory, so three rules apply on every OS:

- **No caching or merging:** a read may have side effects (clearing a status bit), so it must reach the device exactly once, at the right width. Register windows are mapped as uncached device memory.
- **Ordering:** the CPU and compiler may reorder normal memory accesses. A driver that writes a descriptor to RAM and then rings a doorbell register must make sure the device sees the descriptor first. That needs a **barrier**.
- **Posted writes:** a register write may still be in flight when the CPU moves on; reading back a register from the same device forces it to arrive.

### In Linux

The driver maps the registers into kernel virtual address space with `ioremap()` (maps a physical register window as uncached device memory and returns a `void __iomem *`), usually through `devm_platform_ioremap_resource()`.

Bridge: every guest `readl()`/`writel()` to an emulated device is one of your `KVM_EXIT_MMIO` exits.

Access registers only through accessors, never by dereferencing the pointer. They guarantee the access happens exactly once at the right width, handle endianness, and add ordering ([docs](https://docs.kernel.org/driver-api/device-io.html)):

- **`readl()` / `writel()`** (32-bit register read/write, ordered): accesses to the same device happen in program order. `writel()` also orders all earlier normal-memory writes before it, so a device woken by the write sees the descriptors you wrote. `readl()` completes before later normal-memory reads, so after reading "DMA done" you see the DMA'd data.
- **`readl_relaxed()` / `writel_relaxed()`**: still ordered against the same device, but not against normal memory. Cheaper on arm64; use in hot loops that don't involve DMA buffers.
- **Posted writes:** if you must know a `writel()` reached the device (say, before a delay or after disabling interrupts), read back a register from the same device.
- **`dma_wmb()` / `dma_rmb()`** order accesses to *coherent DMA memory* among themselves, e.g. a descriptor's fields before its ownership bit.

The classic ring doorbell, using both:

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

This is the same publish protocol as a virtio available or used ring: write the payload, barrier, then flip the flag or index the other side polls.

Beyond raw registers, drivers use **provider frameworks**: clocks, regulators, resets, GPIOs and pin control each have a provider (the SoC's driver) and a consumer API. A driver asks for "my clock" and the device tree supplies the wiring. **regmap** wraps register access over MMIO, I2C or SPI with one cached API.

## 9.5 DMA and the IOMMU

### The concept

**DMA** (direct memory access) lets a device read or write RAM itself, without the CPU copying data. The device uses **bus addresses**, which may differ from CPU physical addresses. Every OS has to hide three problems from drivers:

1. **Address translation:** an IOMMU may sit between the device and RAM, so the device needs an I/O virtual address mapped for it.
2. **Reach:** a device that can address only 32 bits can't reach high memory; the OS substitutes a **bounce buffer** below the limit and copies.
3. **Caches:** on many Arm SoCs, devices are **not cache-coherent**: they read RAM directly and don't see data sitting dirty in the CPU's caches. Someone must write back (clean) or discard (invalidate) cache lines at the right moments.

Two usage patterns follow. A **coherent** buffer is shared for a long time (a descriptor ring) and mapped so both sides always see each other's writes (uncached, on non-coherent hardware), so it needs no maintenance. A **streaming** buffer is used for one transfer and changes owner: the CPU fills it, hands it to the device, and gets it back only when the device is done.

### In Linux

A driver never hands a device `virt_to_phys(buf)`; it asks the DMA API for a `dma_addr_t` ([docs](https://docs.kernel.org/core-api/dma-api-howto.html)). With an IOMMU that's an I/O virtual address mapped for this device; for unreachable memory the API bounces through swiotlb (the kernel's bounce-buffer pool); on non-coherent hardware it does the cache maintenance.

|  | Coherent mapping | Streaming mapping |
| --- | --- | --- |
| Call | `dma_alloc_coherent()` | `dma_map_single()`, `dma_map_sg()` |
| Lifetime | Long: the driver's lifetime | One transfer |
| Typical use | Descriptor rings, shared control blocks | Packet, block and camera buffers |
| On non-coherent arm64 | Mapped uncached: no maintenance, slower CPU access | Cached; maintenance at map, unmap and sync |
| Ownership | Shared; both sides see updates | Passes to the device at map, back at unmap/sync |

### Streaming DMA on a non-coherent arm64 SoC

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
  Dev->>CPU: completion IRQ
  CPU->>API: dma_sync_single_for_cpu() or unmap
  API->>CPU: invalidate buf's cache lines
  Note over CPU: CPU reads buf: fresh data from RAM
```

*Figure 9.3: ownership ping-pongs. Clean before the device writes (so no dirty line is later evicted over its data); invalidate before the CPU reads (so no stale or speculatively loaded line hides it).*

The receive path in code, reusing one buffer:

```c
static int demo_rx_setup(struct device *dev, void *buf, size_t len,
			 dma_addr_t *handle)
{
	/* Declare what the device can address; fall back to 32 bits. */
	if (dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64)) &&
	    dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32)))
		return -ENODEV;

	*handle = dma_map_single(dev, buf, len, DMA_FROM_DEVICE);
	if (dma_mapping_error(dev, *handle))
		return -ENOMEM;
	return 0;               /* program *handle into the device */
}

/* Completion interrupt (threaded part): hand the buffer to the CPU and back. */
static void demo_rx_complete(struct device *dev, void *buf, size_t len,
			     dma_addr_t handle)
{
	dma_sync_single_for_cpu(dev, handle, len, DMA_FROM_DEVICE);
	/* ... CPU reads buf ... */
	dma_sync_single_for_device(dev, handle, len, DMA_FROM_DEVICE);
	/* ... re-arm the device with the same handle ... */
}
```

A transmit-side version: [`code/kernel/demo_dma.c`](../code/kernel/demo_dma.c). Not mappable for DMA: stack memory, `vmalloc()` memory and the kernel image; use page-allocator or `kmalloc()` memory.

### The IOMMU

An **IOMMU** (the **SMMU** on Arm; Intel VT-d and AMD-Vi on PCs) is an MMU for devices: it translates every DMA address through a page table chosen per device (strictly, per group of devices it can't tell apart).

![Figure 9.4: MMU for the CPU, IOMMU for devices](../figures/fig-9-4-iommu.svg)

*Figure 9.4: without an IOMMU a device can DMA anywhere in RAM. With one, it reaches only the pages mapped into its own I/O page table.*

- **Isolation:** a buggy or malicious peripheral (a compromised Wi-Fi chip, a Thunderbolt device) can't read kernel memory or other devices' buffers.
- **Scatter-gather for free:** physically scattered pages can look contiguous in I/O virtual address space.
- **Cost:** mapping and unmapping update the I/O page table and invalidate the IOTLB, which shows up in high-rate drivers.

Bridge to your VMM: **VFIO** device passthrough gives a device's IOMMU domain to user space. The VMM maps guest RAM into it at guest-physical addresses (`VFIO_IOMMU_MAP_DMA`), so the guest driver's DMA addresses work unchanged and can't escape the guest. **pKVM** goes further and runs the SMMU driver at EL2 so the host can't point a device at a protected VM's memory (section 4.6).

**How to talk about this as a VMM engineer:** "I've been on the receiving end of guest DMA: with virtio the device model reads guest memory through my mmap; with VFIO the IOMMU does the translation instead. Inside a driver, the DMA API is what produces those addresses and keeps non-coherent caches honest."

## 9.6 High-speed peripherals: PCIe and USB primer

PCIe and USB are hardware standards, so the concepts below are the same on every OS; only the probe code at the end of each part is Linux.

### PCIe

**PCIe** is a packet-switched, point-to-point link: the CPU's **root complex** connects through root ports (and optional switches) to **endpoints** such as an NVMe SSD, a Wi-Fi chip or a modem. Every function has a **config space** (4 KB of standard registers) that the kernel reads during enumeration.

```mermaid
flowchart LR
  CPU["CPU + memory"] --- RC["Root complex"]
  RC --- RP1["Root port"] --- WIFI["Endpoint: Wi-Fi<br/>BAR0 registers"]
  RC --- RP2["Root port"] --- SW["Switch"]
  SW --- NVME["Endpoint: NVMe<br/>BAR0 + MSI-X table"]
  SW --- MODEM["Endpoint: modem"]
  NVME -. "MSI-X: memory write<br/>to interrupt controller" .-> RC
```

*Figure 9.5: PCIe is a tree of links. Interrupts are just writes travelling up the same tree.*

- **BARs** (Base Address Registers) in config space describe the device's register windows. The kernel sizes each one (write all-ones, read back the mask), assigns it an address, and the driver maps it like any MMIO region.
- **Bus mastering:** a device may issue DMA only after the driver calls `pci_set_master()`.
- **MSI-X:** instead of an interrupt wire, the device signals by writing a value to an address the kernel programmed (on Arm, the GIC ITS). Each vector can target a different CPU, so a multi-queue NVMe or NIC gets one interrupt per queue per CPU. A plain wire (INTx) is shared and slow; avoid it.
- **Power:** ASPM (Active State Power Management) drops an idle link into L0s or L1 (with deeper L1.1/L1.2 substates) automatically; device power states D0 (on) to D3hot/D3cold (off) are driven by runtime PM. On a battery device, a link that never enters L1 is a classic drain.

**In Linux,** the probe of a PCI driver, as real API usage (6.8):

```c
static int demo_pci_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	void __iomem *regs;
	int ret, nvec, i;

	ret = pcim_enable_device(pdev);         /* power to D0, enable BARs; managed */
	if (ret)
		return ret;
	ret = pcim_iomap_regions(pdev, BIT(0), KBUILD_MODNAME);  /* claim + map BAR 0 */
	if (ret)
		return ret;
	regs = pcim_iomap_table(pdev)[0];
	pci_set_master(pdev);                   /* allow the device to DMA */

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret)
		return ret;

	/* 1..8 vectors, MSI-X preferred; freed automatically on a managed device. */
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

Bridge: a virtio-pci device in your VMM is exactly this from the other side. You emulate config space, expose BARs (common config, notify, ISR) and an MSI-X table, and the guest's probe above is what reads them.

### USB

- **Host controller:** on modern systems it's **xHCI** (the standard USB 3 host controller interface); the kernel's xHCI driver talks to it over PCIe or as a platform device. Phones also run the port in **device (gadget) mode** to appear as a USB device to a PC.
- **Topology:** a tree of hubs and devices. Each device has descriptors: device → configuration → **interfaces** → **endpoints** (control, bulk, interrupt, isochronous).
- **Drivers bind to interfaces**, not devices: a headset might expose an audio interface and a HID interface handled by two drivers.
- **I/O** is asynchronous: a Linux driver submits a **URB** (USB request block: one transfer to one endpoint) and gets a completion callback.
- **Autosuspend:** USB uses runtime PM. After an idle delay the kernel suspends the device (selective suspend); remote wakeup lets it signal activity. Drivers bracket I/O with `usb_autopm_get_interface()` / `usb_autopm_put_interface()` (the USB wrappers around runtime PM get/put). A device that never autosuspends keeps the controller and link awake.

### Bring-up vocabulary

- **BSP** (board support package): the bootloader, device tree, kernel config and drivers for one board.
- **`earlycon`**: a minimal console that works before the real serial driver loads; the first thing you get working.
- **Pin mux**: configuration that routes each physical pin to one of several internal functions; wrong muxing is a classic "driver probes but nothing happens".
- **Useful debugfs once it boots:** `devices_deferred` (probes still waiting), `clk/clk_summary`, `regulator/regulator_summary`, `gpio`.

## Self-test

1. What four questions does every OS's driver model answer?
   <details><summary>Answer</summary>What hardware exists (discovery), which driver runs it (matching IDs), in what order things start (dependencies such as clocks and regulators), and when each device is powered.</details>
2. Why can't an interrupt handler sleep, on any OS?
   <details><summary>Answer</summary>It borrowed the CPU from whatever was running and has no thread of its own to block; sleeping would block an unrelated task or deadlock. So it acknowledges and defers the work to a thread (bottom half / DPC).</details>
3. Name the three problems DMA support hides from a driver.
   <details><summary>Answer</summary>Address translation (IOMMU), reach (bounce buffers for devices that can't address all RAM) and cache coherence (clean before the device reads or writes, invalidate before the CPU reads).</details>
4. What makes the kernel call `probe()`?
   <details><summary>Answer</summary>A device and a driver on the same bus match, by device-tree `compatible` string or bus ID (PCI vendor:device, USB IDs). Either can register first; the bus tries matching whenever one appears.</details>
5. What does the device tree describe, and why do Arm SoCs need it?
   <details><summary>Answer</summary>Non-discoverable hardware: register addresses, interrupts, clocks, power domains, and the `compatible` string that selects a driver. SoC blocks sit at fixed addresses and can't be enumerated like PCI.</details>
6. Why request the interrupt late in probe?
   <details><summary>Answer</summary>The handler can run the instant it's registered, so all state it touches must already be initialized.</details>
7. What does `-EPROBE_DEFER` mean?
   <details><summary>Answer</summary>A supplier (clock, regulator, GPIO controller) isn't registered yet; the core retries this probe after another driver binds.</details>
8. What goes in the hard handler vs. the thread, and why?
   <details><summary>Answer</summary>Hard: identify and acknowledge, because it runs in atomic context and can't sleep. Thread: anything slow or that sleeps (mutexes, I2C, allocation).</details>
9. A level interrupt fires continuously. Why?
   <details><summary>Answer</summary>Its cause was never cleared in the device, or the trigger type is misconfigured.</details>
10. Why does `writel()` to a doorbell need no explicit barrier after writing descriptors, and when do you need `dma_wmb()`?
    <details><summary>Answer</summary>`writel()` orders all earlier normal-memory writes before the MMIO write. `dma_wmb()` is for ordering writes within coherent DMA memory itself, e.g. descriptor fields before the ownership bit the device polls.</details>
11. Why not hand a device `virt_to_phys(buf)`?
    <details><summary>Answer</summary>An IOMMU or bounce buffer may change the address the device must use, and non-coherent caches need cleaning and invalidating. Only the DMA API handles all three.</details>
12. On a non-coherent arm64 SoC, what does the DMA API do for a device-to-memory transfer?
    <details><summary>Answer</summary>At map: clean the buffer's cache lines so no dirty line is later written over the device's data. At unmap or `dma_sync_single_for_cpu()`: invalidate them so the CPU reads RAM, not stale lines. The CPU must not touch the buffer in between.</details>
13. What does an IOMMU buy you, and how does VFIO use it?
    <details><summary>Answer</summary>Per-device address translation, so a device can only DMA into memory mapped for it. VFIO hands the device's IOMMU domain to the VMM, which maps guest RAM at guest-physical addresses so passthrough DMA works and stays inside the guest.</details>
14. What are BARs and MSI-X?
    <details><summary>Answer</summary>BARs are config-space registers describing a PCIe device's MMIO windows, assigned addresses at enumeration. MSI-X delivers interrupts as memory writes, with many vectors so each queue can interrupt its own CPU.</details>
15. What does a USB driver bind to, and how does a USB device save power when idle?
    <details><summary>Answer</summary>To an interface, not the whole device. Through runtime PM autosuspend: after an idle delay the device is suspended, and remote wakeup brings it back.</details>
