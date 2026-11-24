# Chapter 9: Device and driver model

The OS Engineer posting asks for meaningful kernel work in drivers, core subsystems or platform enablement, and lists hardware bring-up and device trees as nice-to-haves. You don't need to be a driver author. You need to read a driver fluently and reason about probe ordering, interrupts and DMA.

## 9.1 Devices, drivers and buses

- The driver core keeps a list of devices and a list of drivers per **bus** (platform, I2C, SPI, USB, PCI). When a device and driver match, it calls the driver's `probe()`.
- PCI and USB devices announce themselves. Peripherals inside a system-on-chip can't be discovered, so firmware describes them: a **device tree** on Arm, ACPI tables on PCs.
- The result is visible in sysfs under `/sys/devices` and `/sys/bus/*/devices`.

A device-tree node describes hardware, never policy:

```dts
sensor@4a000000 {
	compatible = "acme,demo-sensor";            /* matched against drivers */
	reg = <0x4a000000 0x1000>;                  /* register base and size */
	interrupts = <GIC_SPI 57 IRQ_TYPE_LEVEL_HIGH>;
	clocks = <&clk_periph 12>;
	power-domains = <&pd_sensors>;
};
```

## 9.2 Anatomy of a driver

This driver compiles against real kernel headers. It shows the four things almost every platform driver does: map registers, get resources, handle an interrupt in two halves, and manage power.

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

Points an interviewer will probe:

- **`devm_*`:** device-managed resources are released automatically, in reverse order, when probe fails or the driver unbinds. No error-path `goto` ladder and no leaks.
- **Order in probe:** set up all state first and request the interrupt late. The handler can run the instant it's registered.
- **`-EPROBE_DEFER`:** if a supplier (clock, regulator, GPIO controller) isn't registered yet, return this and the core retries the probe later. Deferral chains are a common cause of slow boots.
- **Review comment to expect:** this sketch reads the device in its interrupt handlers without taking a runtime-PM reference. A production driver must guarantee the device is powered whenever its interrupt can fire.

## 9.3 Interrupts

Path on arm64: the device raises a line, the GIC interrupt controller signals a CPU, the CPU takes an IRQ exception, and the generic IRQ layer looks up the `irq_desc` and runs its flow handler, which calls your handler ([docs](https://docs.kernel.org/core-api/genericirq.html)).

| Where the work runs | Can sleep | Use for |
| --- | --- | --- |
| Primary (hard IRQ) handler | No | Check the source, acknowledge, return `IRQ_WAKE_THREAD` |
| Threaded handler | Yes | The default home for real work |
| Workqueue | Yes | Work not tied to one interrupt; can be delayed |
| Softirq, tasklet | No | High-rate paths in networking and block; avoid in new drivers |

- **Shared lines:** return `IRQ_NONE` when your device didn't raise the interrupt, so other handlers on the line run.
- **`IRQF_ONESHOT`:** keeps the line masked until the threaded handler finishes. It's required when there's no primary handler to quiet the device.
- **Level vs. edge:** a level interrupt stays asserted until you clear its cause in the device; forget, and it fires forever. An edge interrupt fires once per transition, so the handler must drain every pending event.
- **"irq N: nobody cared":** many interrupts arrived and no handler claimed them. The kernel disables the line. It's usually a wrong trigger type or a missed acknowledge.
- `/proc/interrupts` shows counts per CPU. `/proc/irq/N/smp_affinity` steers an interrupt to chosen CPUs.

## 9.4 Talking to hardware

- **Registers:** map with `ioremap()` (or the `devm_platform_ioremap_resource()` helper) and access with `readl()` and `writel()`. Never dereference the pointer directly; the accessors handle ordering and endianness.
- **Provider frameworks:** clocks, regulators, resets, GPIOs and pin control each have a provider side (the SoC driver) and a consumer API. A driver asks for "my clock" by name and the device tree supplies the wiring.
- **regmap** gives one cached register API over I2C, SPI or MMIO.

## 9.5 DMA and the IOMMU

A device doing DMA reads or writes memory on its own, using **bus addresses** that may differ from physical addresses. Drivers must get those addresses from the DMA API as a `dma_addr_t` ([docs](https://docs.kernel.org/core-api/dma-api-howto.html)).

|  | Coherent mapping | Streaming mapping |
| --- | --- | --- |
| Call | `dma_alloc_coherent()` | `dma_map_single()`, `dma_map_sg()` |
| Lifetime | Long: the driver's lifetime | One transfer |
| Typical use | Descriptor rings, shared control blocks | Packet and block I/O buffers |
| Ownership | Shared; both sides see updates | Passes to the device at map, back at unmap |

Compilable version: [`code/kernel/demo_dma.c`](../code/kernel/demo_dma.c)

```c
static int demo_setup_dma(struct device *dev)
{
	/* Declare what the device can address. Fall back to 32 bits. */
	if (dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64)) &&
	    dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32)))
		return -ENODEV;         /* no usable DMA: don't use it at all */
	return 0;
}

/* Streaming mapping: one buffer, one transfer, one direction. */
static int demo_tx(struct device *dev, void *buf, size_t len)
{
	dma_addr_t handle;

	handle = dma_map_single(dev, buf, len, DMA_TO_DEVICE);
	if (dma_mapping_error(dev, handle))
		return -ENOMEM;

	/*
	 * The device owns the buffer now. Program `handle` (not a virtual or
	 * physical address) into the hardware, start the transfer, and wait
	 * for its completion interrupt. The CPU must not touch buf meanwhile.
	 */

	dma_unmap_single(dev, handle, len, DMA_TO_DEVICE);      /* CPU owns it again */
	return 0;
}
```

Why the API exists:

- **Caches:** on many Arm systems devices aren't cache-coherent. Map and unmap flush or invalidate CPU caches so each side sees the other's data.
- **Reach:** if the device can't address the buffer, the kernel substitutes a bounce buffer.
- **IOMMU:** with an IOMMU (the SMMU on Arm), each device gets its own I/O page table and can only reach memory mapped for it. That blocks DMA attacks from a compromised or malicious peripheral, and it's what makes device passthrough to a VM safe.
- **Not mappable:** `vmalloc()` memory, stack memory and the kernel image. Use page-allocator or `kmalloc()` memory.

## 9.6 Bring-up vocabulary

| Term | Meaning |
| --- | --- |
| BSP | Board support package: bootloader, device tree, kernel configuration and drivers for one board |
| `earlycon` | A minimal console that works before the real serial driver loads; the first thing you get working |
| Pin mux | Configuration that routes each physical pin to one of several internal functions |
| JTAG | A hardware debug port for halting the CPU and reading memory when nothing boots |

Useful debugfs files once the board boots: `devices_deferred` (probes still waiting), `clk/clk_summary`, `regulator/regulator_summary` and `gpio`.

## Self-test

1. **What makes the kernel call `probe()`?** A device and a driver on the same bus match, by `compatible` string or bus ID.
2. **Why request the interrupt late in probe?** The handler can run immediately and must find fully initialized state.
3. **What does `-EPROBE_DEFER` mean?** A resource provider isn't ready yet; the core will retry the probe.
4. **What goes in the hard handler vs. the thread?** Hard: identify and acknowledge. Thread: anything slow or that sleeps.
5. **A level interrupt fires continuously. Why?** Its cause was never cleared in the device, or the trigger type is misconfigured.
6. **Why not hand a device `virt_to_phys(buf)`?** An IOMMU or bounce buffer may change the address, and caches need syncing. Only the DMA API accounts for all three.
7. **What does `devm_` buy you?** Automatic cleanup in reverse order on probe failure and unbind.
