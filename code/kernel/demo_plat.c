// SPDX-License-Identifier: GPL-2.0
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
