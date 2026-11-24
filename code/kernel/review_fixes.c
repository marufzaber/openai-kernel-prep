// SPDX-License-Identifier: GPL-2.0
/*
 * Corrected versions of the "find the bug" snippets in Chapter 14, Group D.
 * Compile-check only: this proves every API the answers recommend exists with
 * the signature used. It registers nothing and is not meant to be loaded.
 */
#include <linux/clk.h>
#include <linux/fs.h>
#include <linux/idr.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#define MAX_ITEMS 64

/* D1: allocate before taking the spinlock. */
struct pending { struct list_head node; size_t len; };
struct d1_dev { spinlock_t lock; struct list_head pending; };

static int d1_queue(struct d1_dev *dev, size_t len)
{
	struct pending *buf = kmalloc(sizeof(*buf), GFP_KERNEL);	/* may sleep: no lock held */

	if (!buf)
		return -ENOMEM;
	buf->len = len;
	spin_lock(&dev->lock);
	list_add(&buf->node, &dev->pending);
	spin_unlock(&dev->lock);
	return 0;
}

/* D2: copy once, validate the copy, use only the copy. */
struct item { u32 a, b; };
struct req { u32 count; struct item __user *items; };

static long d2_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct req __user *u = (void __user *)arg;
	struct req r;
	struct item *items;

	if (copy_from_user(&r, u, sizeof(r)))
		return -EFAULT;
	if (r.count > MAX_ITEMS)
		return -EINVAL;
	items = memdup_array_user(r.items, r.count, sizeof(*items));	/* overflow-checked */
	if (IS_ERR(items))
		return PTR_ERR(items);
	/* ... use items[0 .. r.count) ... */
	kfree(items);
	return 0;
}

/* D3: take the reference inside the RCU section, only if the object is live. */
struct obj { struct kref ref; u32 id; struct rcu_head rcu; };
static DEFINE_IDR(objs);
static DEFINE_MUTEX(objs_lock);

static struct obj *d3_lookup(u32 id)
{
	struct obj *o;

	rcu_read_lock();
	o = idr_find(&objs, id);
	if (o && !kref_get_unless_zero(&o->ref))
		o = NULL;			/* release already in progress */
	rcu_read_unlock();
	return o;
}

static void d3_release(struct kref *ref)
{
	struct obj *o = container_of(ref, struct obj, ref);

	mutex_lock(&objs_lock);
	idr_remove(&objs, o->id);		/* new lookups can't find it ... */
	mutex_unlock(&objs_lock);
	kfree_rcu(o, rcu);			/* ... and current RCU readers finish first */
}

static void d3_put(struct obj *o)
{
	kref_put(&o->ref, d3_release);
}

/* D4: managed resources, IRQ requested last, errors checked. */
struct foo { void __iomem *regs; struct clk *clk; };

static irqreturn_t foo_irq(int irq, void *data)
{
	struct foo *f = data;

	return readl(f->regs) ? IRQ_HANDLED : IRQ_NONE;	/* regs is set before the IRQ exists */
}

static int d4_probe(struct platform_device *pdev)
{
	struct foo *f;
	int irq = platform_get_irq(pdev, 0);

	if (irq < 0)
		return irq;
	f = devm_kzalloc(&pdev->dev, sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->clk = devm_clk_get(&pdev->dev, NULL);
	if (IS_ERR(f->clk))
		return PTR_ERR(f->clk);
	f->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(f->regs))
		return PTR_ERR(f->regs);
	platform_set_drvdata(pdev, f);
	return devm_request_irq(&pdev->dev, irq, foo_irq, IRQF_SHARED, "foo", f);	/* last */
}

/* D5: publish with release, consume with acquire. */
struct ring { u32 head, tail, mask; u32 buf[64]; };

static void d5_produce(struct ring *r, u32 val)
{
	u32 head = r->head;

	r->buf[head & r->mask] = val;
	smp_store_release(&r->head, head + 1);	/* slot is visible before the new head */
}

static bool d5_consume(struct ring *r, u32 *val)
{
	u32 tail = r->tail;

	if (smp_load_acquire(&r->head) == tail)
		return false;
	*val = r->buf[tail & r->mask];		/* ordered after the head load */
	r->tail = tail + 1;
	return true;
}

/* D6: stop deferred work before the final put. */
struct d6 { struct kref ref; struct work_struct work; struct timer_list timer; };

static void d6_release(struct kref *ref)
{
	kfree(container_of(ref, struct d6, ref));
}

static void d6_teardown(struct d6 *f)
{
	cancel_work_sync(&f->work);		/* not from the work itself, not atomic */
	timer_shutdown_sync(&f->timer);		/* 6.2+: also refuses re-arming */
	kref_put(&f->ref, d6_release);
}

/* D8: respect len and *off, and never copy more than was formatted. */
struct d8_dev { char name[32]; };

static ssize_t d8_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	struct d8_dev *dev = f->private_data;
	char kbuf[64];
	int n = scnprintf(kbuf, sizeof(kbuf), "%s\n", dev->name);	/* bytes actually written */

	return simple_read_from_buffer(ubuf, len, off, kbuf, n);
}

/* Reference everything so the compiler checks it without unused warnings. */
static int __init review_fixes_init(void)
{
	void *fns[] = { d1_queue, d2_ioctl, d3_lookup, d3_put, d4_probe, d5_produce,
			d5_consume, d6_teardown, d8_read };

	return fns[0] ? -ENODEV : 0;		/* never load this module */
}
module_init(review_fixes_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Compile-checked answers to Chapter 14 Group D");
