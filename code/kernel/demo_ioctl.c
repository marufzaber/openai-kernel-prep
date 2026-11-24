// SPDX-License-Identifier: GPL-2.0
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

/* ---- UAPI: would live in include/uapi/linux/demo.h ---- */
struct demo_xfer {
	__u64 buf;      /* user pointer carried as u64: same layout for 32/64-bit */
	__u32 len;      /* in: buffer size, out: bytes written */
	__u32 flags;    /* must be 0 today; unknown bits are rejected */
};
#define DEMO_IOC_MAGIC  'D'
#define DEMO_IOC_READ   _IOWR(DEMO_IOC_MAGIC, 1, struct demo_xfer)

#define DEMO_MAX_LEN    4096

static long demo_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	struct demo_xfer x;
	char *kbuf;
	long ret = 0;

	switch (cmd) {
	case DEMO_IOC_READ:
		if (copy_from_user(&x, uarg, sizeof(x)))
			return -EFAULT;
		if (x.flags)                    /* keeps the bits free for later */
			return -EINVAL;
		if (!x.len || x.len > DEMO_MAX_LEN)
			return -EINVAL;         /* never trust a user length */

		kbuf = kzalloc(x.len, GFP_KERNEL);      /* zeroed: no info leak */
		if (!kbuf)
			return -ENOMEM;
		x.len = scnprintf(kbuf, x.len, "hello from the kernel\n");

		if (copy_to_user(u64_to_user_ptr(x.buf), kbuf, x.len) ||
		    copy_to_user(uarg, &x, sizeof(x)))
			ret = -EFAULT;
		kfree(kbuf);
		return ret;
	default:
		return -ENOTTY;                 /* unknown command */
	}
}

static const struct file_operations demo_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = demo_ioctl,
	.compat_ioctl   = compat_ptr_ioctl,     /* 32-bit callers, same structs */
};

static struct miscdevice demo_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = "demo",
	.fops  = &demo_fops,
};
module_misc_device(demo_misc);
MODULE_LICENSE("GPL");
