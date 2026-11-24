# Chapter 3: Kernel/userspace interfaces

Both postings ask for experience designing interfaces across the kernel/userspace boundary. You consume one every day, the KVM ioctl API. Be ready to design one from scratch and defend its ABI.

## 3.1 Choosing a mechanism

| Mechanism | Good for | Watch out for |
| --- | --- | --- |
| System call | System-wide features not tied to a device | Permanent ABI; the highest review bar |
| `ioctl` on an fd | Commands on a device or object (KVM, DRM, V4L2) | Struct layout, 32-bit compat |
| `read`/`write`/`poll` | Streams and events | One meaning per fd |
| `mmap` shared memory | High-rate data with no syscall per item (io\_uring, `kvm_run`, perf) | Memory ordering; the other side's writes are untrusted |
| eventfd, pidfd, timerfd | Wakeups that compose with `epoll` | — |
| netlink | Network configuration, multicast notifications | Message parsing complexity |
| sysfs | State of a kernel object, one value per file | It's ABI once shipped; no atomic multi-value updates |
| debugfs, tracefs | Debugging only, no stability promise | Must never be required in production |
| configfs | Objects that user space creates (USB gadgets) | — |

The kernel's own [ioctl guide](https://docs.kernel.org/driver-api/ioctl.html) lists the same alternatives and when each beats an ioctl.

## 3.2 Crossing the boundary

- **Entry:** on x86-64 the `syscall` instruction lands in `entry_SYSCALL_64`. On arm64, `svc #0` traps to `el0_svc`. The number travels in `rax` or `x8`; up to six arguments travel in registers.
- **Cost:** a trivial syscall is a mode switch of roughly tens to hundreds of nanoseconds, more with speculation mitigations. That's why hot paths use shared memory, and why `clock_gettime()` runs from the vDSO without entering the kernel at all.
- **User memory:** only touch it through `copy_from_user()`, `copy_to_user()`, `get_user()` and `put_user()`. A direct dereference traps (SMAP on x86, PAN on arm64).
- These helpers can fault and sleep. Never call them under a spinlock or in IRQ context.
- **Double fetch:** copy a user struct once and validate the copy. Reading user memory twice lets another thread change it between the check and the use.

## 3.3 ioctl ABI rules

1. Define command numbers with `_IO`, `_IOR`, `_IOW`, `_IOWR`. Pass the type name, not `sizeof(type)`.
2. Use fixed-width types only (`__u32`, `__u64`). No `long`, no raw pointers, no enums or bitfields.
3. Carry pointers as `__u64` and convert with `u64_to_user_ptr()`. The struct then has one layout for 32-bit and 64-bit callers.
4. Leave no implicit padding. Order members by alignment or add explicit reserved fields, and check with `pahole`. On 32-bit x86 a `__u64` is only 4-byte aligned, so padding differs.
5. Return `-ENOTTY` for an unknown command.
6. Never copy uninitialized kernel memory to user space. Zero the buffer first; leaks help defeat KASLR.
7. Prefer a new command number over a version field. Keep the old command as a wrapper.
8. For times, use a `__u64` of nanoseconds on `CLOCK_MONOTONIC`.

One more habit that isn't in that guide but is standard practice: reject non-zero `flags` and reserved fields today, so those bits are free to mean something later.

Compilable version: [`code/kernel/demo_ioctl.c`](../code/kernel/demo_ioctl.c)

```c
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
```

KVM is a good case study to cite, because you know it ([KVM API](https://docs.kernel.org/virt/kvm/api.html)):

- **Capabilities, not versions:** `KVM_CHECK_EXTENSION` and `KVM_ENABLE_CAP` let user space discover and opt in feature by feature.
- **Reserved space:** `kvm_userspace_memory_region2` ends in `pad2[14]`, and `kvm_create_guest_memfd` has `reserved[6]`.
- **New command over changed meaning:** guest\_memfd binding arrived as `KVM_SET_USER_MEMORY_REGION2`, leaving the original ioctl untouched.

## 3.4 Shared-memory rings

A syscall per event is too slow at high rates. The fix is always the same shape: map a ring into both sides, pass data with head and tail indices, and use a syscall only to sleep or wake.

| Interface | Producer → consumer |
| --- | --- |
| io\_uring submission queue | User → kernel |
| io\_uring completion queue | Kernel → user |
| `kvm_run` page (mmap of the vCPU fd at offset 0) | Both ways, one exit at a time |
| KVM dirty ring | Kernel → user |
| perf ring buffer | Kernel → user |
| virtqueue | Guest ↔ host |

Design rules:

- One producer and one consumer per ring. Each index has exactly one writer.
- Indices run freely and are masked by a power-of-two size, so full and empty are distinguishable.
- The producer writes the entry, then publishes the index with a release store. The consumer loads it with acquire (section 2.5).
- The kernel treats everything user space wrote as hostile: read each index once with `READ_ONCE()`, bounds-check it, and never read it again.

## 3.5 Event notification: eventfd and epoll

An eventfd is a 64-bit counter behind a file descriptor. A write adds to it, a read returns the count and zeroes it, and it works with `poll`. The kernel can signal one too, which is what makes it the glue of virtualization:

- **irqfd:** signaling an eventfd injects a guest interrupt, with no ioctl.
- **ioeventfd:** a guest write to a registered address signals an eventfd instead of exiting to user space.
- **vhost** uses both, so a virtio kick and its interrupt never touch the VMM.

File: [`code/c/eventfd_epoll.c`](../code/c/eventfd_epoll.c)

```c
/* eventfd + epoll: the wakeup primitive behind irqfd, ioeventfd and vhost. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

static void *kicker(void *arg)
{
	int efd = *(int *)arg;
	uint64_t one = 1;

	for (int i = 0; i < 3; i++)             /* three kicks, close together */
		if (write(efd, &one, sizeof(one)) != sizeof(one))
			perror("write");
	return NULL;
}

int main(void)
{
	int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	int ep = epoll_create1(EPOLL_CLOEXEC);
	struct epoll_event ev = { .events = EPOLLIN, .data.fd = efd };
	pthread_t t;
	uint64_t count;

	epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);
	pthread_create(&t, NULL, kicker, &efd);
	pthread_join(t, NULL);

	if (epoll_wait(ep, &ev, 1, 1000) == 1 &&
	    read(efd, &count, sizeof(count)) == sizeof(count))
		printf("woke once, counter = %llu\n", (unsigned long long)count);
	return 0;
}
```

Output: `woke once, counter = 3`. Three kicks coalesced into one wakeup. That's the property you want from a notification: it says "look at the ring", not "here is one item".

Related descriptors: a **pidfd** is a race-free handle to a process (no PID reuse), and a **timerfd** makes timers pollable.

## 3.6 sysfs, uevents and the stability rule

- **sysfs:** one text value per file, written with `sysfs_emit()`. Each attribute is documented under `Documentation/ABI`.
- **uevents:** when a device appears or goes away, the kernel sends a netlink message that `udev` (or a device's own discovery daemon) acts on.
- **The rule:** anything user space can observe and come to depend on is ABI, and regressions are reverted. So experiments go in debugfs, and a new interface gets the minimum surface that solves the problem.

## 3.7 Designing an interface in an interview

Work through these out loud:

1. **Callers:** who calls it, how often, at what privilege? That picks the mechanism.
2. **Object model:** what does the fd represent? Tie kernel state to the fd so `close()` or a crash cleans up.
3. **Control vs. data:** ioctls for setup, a ring or `read()` for the hot path.
4. **Blocking:** how does a caller wait? Support `poll`.
5. **Evolution:** flags, reserved fields, and a way to query capabilities.
6. **Security:** check permission at `open()` or per call, validate every field, leak nothing.
7. **Failure:** which errno, what a partial success looks like, behaviour for 32-bit callers.
8. **Testing:** a selftest under `tools/testing/selftests`, and fuzzing with syzkaller.

## Self-test

1. **Why carry pointers as `__u64` in an ioctl struct?** So the layout is identical for 32-bit and 64-bit callers and no compat translation is needed.
2. **What does an unknown ioctl return?** `-ENOTTY`.
3. **How do you add a field to a shipped ioctl struct?** Use a reserved field you already rejected when non-zero, or add a new command number.
4. **What is a double fetch?** Reading the same user memory twice, so its value can change between validation and use. Copy once.
5. **How does ioeventfd save an exit to user space?** KVM matches the guest's write in the kernel and signals the eventfd; a vhost worker or another thread handles it.
6. **Why is `kvm_run` mapped, not copied?** Exit details are exchanged on every exit; shared memory avoids copying them through each `KVM_RUN` call.
7. **Why can't `copy_from_user()` run under a spinlock?** It can take a page fault and sleep.
