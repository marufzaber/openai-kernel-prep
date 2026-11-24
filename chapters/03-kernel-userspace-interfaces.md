# Chapter 3: Kernel/userspace interfaces

> **Why it matters:** Both postings ask for experience designing interfaces across the kernel/userspace boundary. You already live on one side of a big one, the KVM ioctl API. Expect "what happens when you call X" in the kernel deep-dive and "design an interface for Y" in the design round.

## At a glance

- **A system call is a controlled trap.** User code puts a number and up to six arguments in registers and executes `svc #0` (arm64) or `syscall` (x86-64). The CPU jumps to a fixed kernel entry point, which saves registers, looks up the handler in a table and calls it.
- **The handler runs in process context** on the calling thread's kernel stack, so it may sleep. On return the kernel checks for pending signals and rescheduling, then drops back to user mode. Errors come back as `-errno`.
- **`ioctl()` is just one system call** that forwards to the driver's `unlocked_ioctl` hook. Your `KVM_RUN` is syscall `ioctl` → VFS → `kvm_vcpu_ioctl()`.
- **Never dereference a user pointer.** Use `copy_from_user()` / `copy_to_user()`. They check the range, may fault and sleep, and use the **exception table** to turn a bad address into `-EFAULT` instead of a kernel crash.
- **Copy once, validate the copy.** Reading user memory twice is a **double fetch**: another thread can change it between the check and the use.
- **ioctl ABI rules:** fixed-width types, pointers carried as `__u64`, no implicit padding, `-ENOTTY` for unknown commands, and **reject unknown flags and non-zero reserved fields** so they can mean something later.
- **High-rate data goes through shared-memory rings** (io_uring, `kvm_run`, virtqueues, perf): entries plus a producer index and a consumer index, each written by one side only. Syscalls are only for sleeping and waking.
- **Ring ordering:** the producer writes the entry, then release-stores its index; the consumer acquire-loads the index, then reads the entry. The kernel reads user-written indices once and bounds-checks them.
- **eventfd is a counter behind an fd,** and it works with `epoll`. Multiple signals coalesce into one wakeup. It's the glue under irqfd, ioeventfd and vhost.
- **sysfs is one value per file; uevents announce devices; anything user space can see is ABI forever.** Experiments go in debugfs.
- **Interface design in an interview:** callers and rate → object model (an fd) → control vs. data path → blocking/`poll` → evolution → security → failure modes → tests.

## 3.1 System calls from zero

A **system call** is how a user program asks the kernel to do something it isn't allowed to do itself. The CPU runs user code at a low privilege level (EL0 on arm64, ring 3 on x86) and the kernel at a high one (EL1, ring 0). The only way up is a **trap**: an instruction that switches to the high level and jumps to an address the kernel chose at boot. User code can't choose where it lands.

The round trip on arm64:

1. libc puts the syscall number in register `x8` and up to six arguments in `x0`–`x5`, then executes `svc #0`.
2. The CPU switches to EL1, saves the user return address and flags in system registers, and jumps to the kernel's exception vector.
3. Entry code saves every user register into a `struct pt_regs` (the saved user register set, kept at the top of the thread's kernel stack, roughly 16 KB) and calls `el0_svc()` (the arm64 C entry point for system calls).
4. The dispatcher looks up `x8` in `sys_call_table` (the array of handler functions, indexed by syscall number) and calls the handler. Handlers are defined with `SYSCALL_DEFINEn()` (the macro that declares a syscall taking n arguments).
5. The handler runs in **process context** on behalf of the calling thread: it may block, sleep or take page faults.
6. The return value goes in `x0`; failures are a negative errno such as `-EFAULT`.
7. Before returning, the kernel runs exit work: deliver pending signals, and call the scheduler if this thread should yield.
8. It restores the registers and executes `eret` back to EL0. libc turns `-errno` into `-1` plus `errno`.

x86-64 is the same shape: `syscall` instruction, number in `rax`, entry at `entry_SYSCALL_64`, return with `sysret`.

```mermaid
sequenceDiagram
    participant U as User thread (EL0)
    participant E as Entry code (EL1)
    participant H as Handler
    Note over U: x8 = number, x0-x5 = args
    U->>E: trap: svc instruction
    Note over E: save registers to pt_regs
    E->>H: sys_call_table[x8](args)
    Note over H: process context: may sleep, may fault
    H-->>E: return value or -errno in x0
    Note over E: exit work: signals, reschedule?
    E-->>U: restore registers, eret
```

**Figure 3.1: A system call is a trap into a fixed entry point, a table lookup, and a return through the same path. Everything between `svc` and `eret` runs on the thread's own kernel stack.**

**Bridge from the VMM side.** When your VMM calls `ioctl(vcpu_fd, KVM_RUN, 0)`, step 4 calls the `ioctl` syscall handler. It finds the `struct file` for `vcpu_fd`, and calls that file's `unlocked_ioctl` hook (the driver's ioctl function in `struct file_operations`, the table of methods every open file has), which for a vCPU fd is `kvm_vcpu_ioctl()`. That is where the vCPU run loop lives (Chapter 4). A pending signal makes `KVM_RUN` return `-EINTR` at step 7: the mechanism your VMM uses to kick a vCPU thread out of the guest.

**Cost.** A trivial syscall costs roughly a hundred nanoseconds to a few hundred, more with speculation mitigations. That's why hot paths avoid syscalls with shared memory (3.5), and why `clock_gettime()` runs entirely in user space through the **vDSO** (a small kernel-provided library mapped into every process, reading a kernel-updated time page under a seqlock, Chapter 2).

## 3.2 Touching user memory safely

A syscall's pointer arguments are user virtual addresses. The kernel must not dereference them directly, for three reasons:

- **They may be malicious.** A pointer into kernel memory would let a caller read or overwrite the kernel.
- **They may be unmapped or not yet faulted in.** The access may need a page fault (and therefore sleep) or may simply be invalid.
- **Hardware blocks it.** arm64 **PAN** (Privileged Access Never) and x86 **SMAP** make a plain kernel access to user memory fault, so exploits can't trick the kernel into using user-controlled data.

So all user access goes through a handful of helpers:

- `copy_from_user(dst, src, n)` / `copy_to_user(dst, src, n)` (copy a buffer; return the number of bytes **not** copied, 0 on success).
- `get_user(x, ptr)` / `put_user(x, ptr)` (move a single scalar; return 0 or `-EFAULT`).
- `access_ok(ptr, n)` (check that the range is entirely in user space; the copy helpers already call it).

**How a bad pointer becomes `-EFAULT`.** The few instructions inside these helpers that touch user memory are listed in the **exception table** (a kernel table of "if this instruction faults, jump to this fix-up address" pairs). The page-fault handler consults it when nothing else can resolve the fault:

```mermaid
flowchart TD
    A["copy_from_user(dst, usrc, n)"] --> B["access_ok: range in user space?"]
    B -->|no| F(["return n: nothing copied"])
    B -->|yes| C["load from user address"]
    C --> D["page present?"]
    D -->|yes| OK(["copy completes, return 0"])
    D -->|no| V["page fault in kernel mode:<br/>valid VMA with right permissions?"]
    V -->|yes| FIX["fault the page in (may sleep)"]
    FIX -->|retry| C
    V -->|no| X["faulting instruction in<br/>the exception table?"]
    X -->|yes| R(["jump to fix-up:<br/>return bytes not copied"])
    X -->|no| OOPS(["kernel oops: a real bug"])
    classDef q fill:#fff4d6,stroke:#b08900
    classDef bad fill:#fdecea,stroke:#c62828
    class B,D,V,X q
    class OOPS bad
```

**Figure 3.2: Yellow boxes are checks. A user copy either succeeds (possibly after sleeping on a page fault) or fails cleanly through the exception table. Only a raw dereference of a user pointer can crash the kernel. On any non-zero return the driver returns `-EFAULT`.**

Two rules fall out of Figure 3.2:

- **User copies may sleep**, because the page fault may need to read from disk or allocate memory. Never call them while holding a spinlock or in interrupt context.
- **Copy once, validate the copy.** If you read a length from user memory, check it, then read it again to use it, another thread can change it in between: a **double fetch** (a TOCTOU bug, "time of check to time of use"). Copy the whole struct into kernel memory and work only on the copy.

**Bridge:** when KVM emulates an MMIO access or reads a guest page table, it reads guest RAM through your VMM's mapping with the same user-copy helpers. If the guest page hasn't been touched yet, that copy takes the "fault the page in" branch of Figure 3.2. That's the same path that makes your migration code's dirty tracking and userfaultfd work (Chapter 1).

## 3.3 Choosing a mechanism

| Mechanism | Good for | Watch out for |
| --- | --- | --- |
| New system call | System-wide features not tied to a device | Permanent ABI; the highest review bar |
| `ioctl` on an fd | Commands on a device or object (KVM, DRM, V4L2) | Struct layout, 32-bit compat |
| `read` / `write` / `poll` | Streams and events | One meaning per fd |
| `mmap` shared memory | High-rate data with no syscall per item | Memory ordering; the other side is untrusted |
| eventfd, timerfd, pidfd | Wakeups that compose with `epoll` | Carry no data, only "look now" |
| netlink | Network config, multicast notifications | Message parsing complexity |
| sysfs | One attribute of a kernel object, one value per file | ABI once shipped; no atomic multi-value updates |
| debugfs, tracefs | Debugging only | Never required in production |

The kernel's [ioctl guide](https://docs.kernel.org/driver-api/ioctl.html) lists the same alternatives and when each beats an ioctl.

The pattern that wins most device questions is **"an fd per object, ioctls for control, a ring or `read()` for data, `poll` for waiting"**. KVM is exactly that: a VM fd, a vCPU fd per vCPU, ioctls for setup, the mmapped `kvm_run` page for exit data, and eventfds for interrupts.

## 3.4 ioctl ABI design

An **ioctl** (I/O control) is a catch-all syscall: `ioctl(fd, cmd, arg)` hands a command number and one argument (usually a pointer to a struct) to the driver behind `fd`. Because it's a free-form channel, all the ABI discipline is on you.

**Command numbers.** Build them with `_IO`, `_IOR`, `_IOW`, `_IOWR` (macros that pack a direction, the argument's size, a "magic" type byte and a command number into 32 bits). `KVM_RUN` is `_IO(KVMIO, 0x80)` with `KVMIO = 0xAE`. Because the size is encoded, growing a struct silently changes the command number.

**The rules** (from the [ioctl guide](https://docs.kernel.org/driver-api/ioctl.html) plus standard practice):

1. Fixed-width types only (`__u32`, `__u64`). No `long`, no raw pointers, no enums, no bitfields.
2. Carry pointers as `__u64` and convert with `u64_to_user_ptr()` (turn a `__u64` into a `void __user *`). The struct then has one layout for 32-bit and 64-bit callers.
3. No implicit padding. Order members by size or add explicit reserved fields; check with `pahole`. (On 32-bit x86 a `__u64` is only 4-byte aligned, so padding differs.)
4. Return `-ENOTTY` for an unknown command.
5. Never copy uninitialized kernel memory to user space: zero the buffer first. Leaked stack or heap bytes help defeat KASLR.
6. **Reject non-zero unknown flags and reserved fields today**, so those bits are free to mean something tomorrow.
7. To change meaning, add a new command number and keep the old one working.

Rule 6 is the one interviewers probe. Here's why it matters:

```mermaid
flowchart LR
    S["v1 kernel: flags must be 0, else -EINVAL<br/>v2 kernel: flags bit 0 = DEMO_F_NONBLOCK"]
    A["Old app on v2 kernel:<br/>passes flags = 0"] -->|"behaves like v1"| G1["works"]
    B["New app on v1 kernel:<br/>passes flags = 1"] -->|"-EINVAL"| G2["app detects it,<br/>falls back"]
    C["If v1 had ignored flags:<br/>new app on v1 kernel"] -->|"flag silently dropped"| BAD["blocks when app<br/>expected non-blocking"]
    classDef good fill:#e8f5e9,stroke:#2e7d32
    classDef bad fill:#fdecea,stroke:#c62828
    class G1,G2 good
    class BAD bad
```

**Figure 3.3: Evolving an ioctl. Because v1 rejected unknown flags, every combination of old and new app and kernel either works or fails loudly. A v1 that ignored flags would make the new app silently misbehave on old kernels.**

Compilable version: [`code/kernel/demo_ioctl.c`](../code/kernel/demo_ioctl.c). Notice the single `copy_from_user()`, the flag check, the bounded length and the zeroed buffer.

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

`compat_ptr_ioctl` (a ready-made compat handler that just converts the 32-bit pointer argument) works only because the struct follows rules 1–3.

**Extensible structs.** Newer syscalls (`clone3()`, `openat2()`) pass a struct *and its size*. The kernel reads it with `copy_struct_from_user()` (copy a user struct of possibly different size: zero-fill the tail if user space's struct is older and smaller; fail with `-E2BIG` if user space's is newer and its extra bytes aren't zero). That lets a struct grow without a new command.

**KVM as a case study** (worth citing because you know it; [KVM API](https://docs.kernel.org/virt/kvm/api.html)):

- **Capabilities, not versions:** `KVM_CHECK_EXTENSION` and `KVM_ENABLE_CAP` let user space discover and opt in feature by feature.
- **Reserved space:** `struct kvm_userspace_memory_region2` ends in `pad2[14]`, and `struct kvm_create_guest_memfd` has `reserved[6]`.
- **New command over changed meaning:** guest_memfd binding arrived as `KVM_SET_USER_MEMORY_REGION2`, leaving the original ioctl untouched.

**How to talk about this as a VMM engineer:** "I've consumed this ABI from user space for years, including probing capabilities and handling an ioctl that doesn't exist on an older host kernel. From the kernel side the job is to make that probing possible: reject what you don't understand, never reuse a field's meaning, and add a capability bit for every new behaviour."

## 3.5 Shared-memory rings

A syscall per event is too slow at high rates (millions of packets, frames or I/O requests a second). The fix always has the same shape: map one region into both sides, pass items through a ring with two indices, and use a syscall only to sleep or wake.

![Figure 3.4: A shared ring with free-running indices](../figures/fig-3-4-shared-ring.svg)

**Figure 3.4: An 8-slot ring. Each index has exactly one writer. Indices run freely and are masked by `size − 1`, so "used = head − tail" works even after wrap-around, and full (8) is distinguishable from empty (0).**

How it works:

1. **Producer:** if `head − tail < size`, write the entry into `slot[head & (size − 1)]`, then publish with `smp_store_release(&head, head + 1)`.
2. **Consumer:** `h = smp_load_acquire(&head)`; while `tail != h`, read `slot[tail & (size − 1)]`, then `smp_store_release(&tail, tail + 1)` to hand the slot back.
3. **Wakeups:** if the consumer finds the ring empty it sleeps on an fd (eventfd, `poll`). The producer signals only when the ring goes from empty to non-empty, so a burst costs one wakeup.

Naming varies: the kernel's circular-buffer doc calls the producer's index `head`, while io_uring calls it `tail`. Say "producer index" and "consumer index" in an interview to avoid confusion.

Rings you know:

- **io_uring:** a submission ring (user → kernel) and a completion ring (kernel → user).
- **`kvm_run`:** one shared page per vCPU (mmap of the vCPU fd at offset 0) that carries exit details both ways, one exit at a time.
- **KVM dirty ring:** kernel → user, one per vCPU, with acquire/release on the entry flags.
- **virtqueue:** guest ↔ host, the same pattern across a VM boundary.
- **perf ring buffer:** kernel → user sampling data.

**Security rule for the kernel side:** everything user space wrote is hostile and may change at any moment. Read each user-written index once with `READ_ONCE()`, bounds-check it, and never read it again (the double-fetch rule from 3.2, applied to shared memory).

## 3.6 Event notification: eventfd and epoll

An **eventfd** is a 64-bit counter behind a file descriptor. `write(efd, &n, 8)` adds `n`; `read(efd, &v, 8)` returns the count and resets it to 0 (or blocks if it's 0). It works with `poll` / `epoll`, and the kernel can signal one directly with `eventfd_signal()` (the in-kernel equivalent of writing 1).

**epoll** lets one thread wait on many fds. Underneath, every pollable file has a **wait queue** (a list of sleepers to wake when the file's state changes). `epoll` hooks a callback into each watched file's wait queue; when it fires, the file goes on epoll's ready list and the thread in `epoll_wait()` wakes.

You've used both from the VMM side. Here is what happens underneath an ioeventfd kick:

```mermaid
sequenceDiagram
    participant G as Guest vCPU
    participant K as KVM (kernel)
    participant EF as eventfd
    participant EP as epoll
    participant IO as VMM I/O thread
    IO->>EP: epoll_wait() sleeps
    G->>K: write to virtio doorbell (traps)
    K->>EF: ioeventfd match: eventfd_signal(), count += 1
    EF->>EP: wait-queue callback: put fd on ready list
    EP->>IO: wake: epoll_wait returns EPOLLIN
    K-->>G: resume guest, no exit to VMM
    IO->>EF: read() returns count, resets to 0
    Note over IO: process the virtqueue
```

**Figure 3.5: An ioeventfd kick. KVM matches the guest's doorbell write in the kernel and signals the eventfd; the vCPU goes straight back into the guest while your I/O thread wakes through epoll.**

The related mechanisms, in one line each:

- **ioeventfd:** a guest write to a registered address signals an eventfd instead of exiting to user space (Figure 3.5).
- **irqfd:** writing an eventfd injects a guest interrupt. KVM hooks the eventfd's wait queue directly, so no ioctl is needed.
- **vhost:** a kernel worker thread waits on the ioeventfd and signals the irqfd, so a virtio kick and its interrupt never touch the VMM.

File: [`code/c/eventfd_epoll.c`](../code/c/eventfd_epoll.c). Three quick writes produce one wakeup with a count of 3.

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

Output: `woke once, counter = 3`. That coalescing is the point: a notification means "look at the ring", not "here is one item".

Two related fds: a **timerfd** makes a timer pollable, and a **pidfd** is a race-free handle to a process (it can't be confused with a later process that reuses the same PID).

## 3.7 sysfs, uevents and the stability rule

- **sysfs** (`/sys`) exposes kernel objects (devices, drivers, buses) as directories, with one text value per attribute file. A driver fills an attribute with `sysfs_emit()` (the bounded printf for sysfs show functions). Each attribute is documented under `Documentation/ABI`.
- **uevents** are netlink messages the kernel broadcasts when a device appears, changes or goes away. `udev` (or a device's own hotplug daemon) listens and creates `/dev` nodes, loads firmware, or sets permissions.
- **netlink** is a socket-based, message-oriented interface used for networking config and multicast notifications. It's richer than sysfs and more work to parse.
- **The rule:** anything user space can observe and come to depend on is ABI, and the kernel reverts changes that break it ("we don't break user space"). So experiments go in debugfs, and a new interface exposes the minimum surface that solves the problem.

## 3.8 Designing an interface in an interview

Work through these out loud:

1. **Callers:** who calls it, how often, at what privilege? That picks the mechanism (3.3).
2. **Object model:** what does the fd represent? Tie kernel state to the fd so `close()` or a crash cleans up.
3. **Control vs. data:** ioctls for setup, a ring or `read()` for the hot path.
4. **Blocking:** how does a caller wait? Support `poll` so it composes with `epoll`.
5. **Evolution:** flags, reserved fields, size-versioned structs, and a capability query.
6. **Security:** check permission at `open()` (who may open the device node) and per call; validate every field; copy once; leak nothing.
7. **Failure:** which errno for each case, what a partial success looks like, 32-bit callers.
8. **Testing:** a selftest under `tools/testing/selftests`, and syzkaller fuzzing of the ioctl surface.

**Worked example: "Stream frames from a camera sensor to an app."** A char device; `open()` returns an fd per session. A `SET_FORMAT` ioctl with a flags-checked struct configures it. The app `mmap`s a pool of frame buffers plus a ring of filled-buffer indices; the driver's IRQ handler fills a buffer via DMA, pushes its index with a release store, and wakes the fd's wait queue, so `poll` / `epoll` returns. The app returns buffers through the consumer index. `close()` stops DMA before freeing buffers (Chapter 2's "cancel async work first"). V4L2 and DRM are the real-world versions; name them as prior art.

## Self-test

1. Walk through what happens between `svc #0` and the return to user space.
   <details><summary>Answer</summary>Trap to EL1, save registers to <code>pt_regs</code>, look up the handler in <code>sys_call_table</code> by the number in <code>x8</code>, run it in process context, put the result (or <code>-errno</code>) in <code>x0</code>, handle pending signals and rescheduling, restore registers, <code>eret</code>.</details>
2. Why does `KVM_RUN` return `-EINTR` when your VMM sends a signal to the vCPU thread?
   <details><summary>Answer</summary>The run loop checks for pending signals and leaves the guest; the syscall exit path then delivers the signal. KVM reports the early exit as <code>-EINTR</code>.</details>
3. Why can't `copy_from_user()` run under a spinlock?
   <details><summary>Answer</summary>It can take a page fault, and faulting the page in may sleep.</details>
4. What stops a bad user pointer passed to `copy_from_user()` from crashing the kernel?
   <details><summary>Answer</summary><code>access_ok()</code> rejects kernel addresses, and if the user address is unmapped, the fault handler finds the faulting instruction in the exception table and jumps to a fix-up that returns "bytes not copied". The driver then returns <code>-EFAULT</code>.</details>
5. What is a double fetch, and how do you avoid it?
   <details><summary>Answer</summary>Reading the same user memory twice, so it can change between the check and the use. Copy it once into kernel memory and use only the copy; for shared rings, <code>READ_ONCE()</code> each index once.</details>
6. Why carry pointers as `__u64` in an ioctl struct?
   <details><summary>Answer</summary>So the layout is identical for 32-bit and 64-bit callers and no compat translation is needed.</details>
7. Why must v1 of an ioctl reject non-zero flags?
   <details><summary>Answer</summary>So a newer app using a new flag on an old kernel gets <code>-EINVAL</code> and can fall back, instead of the flag being silently ignored. It's what makes the bits safe to assign later.</details>
8. What does an unknown ioctl return?
   <details><summary>Answer</summary><code>-ENOTTY</code>.</details>
9. In a shared ring, why do the indices run freely instead of wrapping at the ring size?
   <details><summary>Answer</summary>With a power-of-two size you mask on access, and <code>head − tail</code> gives the fill level directly, so full and empty are distinguishable without wasting a slot.</details>
10. How does ioeventfd save an exit to user space?
    <details><summary>Answer</summary>KVM matches the guest's doorbell write in the kernel, signals the eventfd, and resumes the guest. A vhost worker or a VMM I/O thread sleeping in <code>epoll</code> handles it.</details>
11. Why is `kvm_run` mapped rather than copied?
    <details><summary>Answer</summary>Exit details are exchanged on every exit; shared memory avoids copying them through each <code>KVM_RUN</code> call.</details>
