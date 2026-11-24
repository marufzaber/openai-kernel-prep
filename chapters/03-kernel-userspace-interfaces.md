# Chapter 3: Kernel/userspace interfaces

> **Why it matters:** Both postings ask for experience designing interfaces across the kernel/userspace boundary. You already live on one side of a big one, the KVM ioctl API. Expect "what happens when you call X" in the kernel deep-dive and "design an interface for Y" in the design round.

## At a glance

**The concepts (any OS):**

- **A system call is a controlled trap.** User code puts a call number and arguments in registers and executes a trap instruction. The CPU raises its privilege level and jumps to one entry point the kernel chose at boot, which dispatches through a table.
- **The handler runs on behalf of the calling thread,** so it may block. On the way out the kernel delivers pending signals and may reschedule, then drops back to user mode.
- **Never trust or directly dereference a user pointer.** Check that it points into user space, copy through helpers that turn a bad address into an error code, and hardware (Arm PAN, x86 SMAP) blocks any accidental direct access.
- **Copy once, validate the copy.** Reading user memory twice is a **double fetch**: another thread can change it between the check and the use.
- **Pick the mechanism by caller and rate:** a syscall for system-wide features, a command on a device handle for device control, shared memory for high-rate data, pollable handles for waiting, a filesystem view for simple attributes.
- **Design for evolution from day one:** fixed-width fields, no implicit padding, **reject unknown flags and non-zero reserved fields**, and add a new command rather than change an old one's meaning.
- **High-rate data goes through shared-memory rings:** entries plus a producer index and a consumer index, each written by one side. Publish with a release store, consume with an acquire load, and use syscalls only to sleep and wake.
- **Anything user space can observe becomes ABI.** Put experiments where nobody can depend on them.

**In Linux:**

- arm64 traps with `svc #0` (number in `x8`); x86-64 with `syscall` (number in `rax`). Errors come back as `-errno`.
- `ioctl()` is one syscall that forwards to the driver's `unlocked_ioctl` hook. Your `KVM_RUN` is `ioctl` → VFS → `kvm_vcpu_ioctl()`.
- User memory goes through `copy_from_user()` / `copy_to_user()`; a bad address becomes `-EFAULT` through the **exception table**.
- Unknown ioctl: `-ENOTTY`. Pointers in ioctl structs travel as `__u64`.
- Rings: io_uring, `kvm_run`, virtqueues, perf. Wakeups: eventfd + `epoll` (the glue under irqfd, ioeventfd and vhost).
- sysfs is one value per file; uevents announce devices; experiments go in debugfs. "We don't break user space."

## 3.1 System calls from zero

**The concept.** A **system call** is how a user program asks the kernel to do something it isn't allowed to do itself. The CPU runs user code at a low privilege level and the kernel at a high one. The only way up is a **trap**: an instruction that switches to the high level and jumps to an address the kernel registered at boot. User code can't choose where it lands, which is what makes the boundary safe.

Every OS follows the same round trip:

1. User code (normally the C library) loads a call number and arguments into registers and traps.
2. The CPU switches privilege level, saves the user return address, and jumps to the kernel's entry point.
3. Entry code saves the user registers on the thread's kernel stack.
4. A dispatcher indexes a table of handlers by the call number and calls one.
5. The handler runs **on behalf of the calling thread**, so it may block, sleep or take page faults.
6. The result goes back in a register.
7. Before returning, the kernel handles pending signals and lets the scheduler switch threads if this one should yield.
8. It restores registers and returns to user mode.

```mermaid
sequenceDiagram
    participant U as User thread (user mode)
    participant E as Kernel entry code
    participant H as Handler
    Note over U: call number + args in registers
    U->>E: trap instruction
    Note over E: save user registers on kernel stack
    E->>H: handler_table[number](args)
    Note over H: runs for this thread: may sleep, may fault
    H-->>E: result or error code
    Note over E: exit work: signals, reschedule?
    E-->>U: restore registers, return to user mode
```

**Figure 3.1: A system call is a trap into a fixed entry point, a table lookup, and a return through the same path. Everything between the trap and the return runs on the thread's own kernel stack.**

**What differs between OSes is the ABI.** On Linux the syscall numbers themselves are the stable contract, so Go and other runtimes trap directly. On Windows and macOS the numbers change between releases; the stable ABI is a library (`ntdll.dll`, `libSystem`), and programs must call through it.

**Cost.** A trivial syscall costs roughly a hundred nanoseconds to a few hundred, more with speculation mitigations. That's why hot paths avoid syscalls with shared memory (section 3.5), and why reading the clock usually needs no syscall at all.

**In Linux** (arm64):

- libc puts the number in `x8` and up to six arguments in `x0`–`x5`, then executes `svc #0`. The CPU moves from EL0 to EL1.
- Entry code saves the user registers into a `struct pt_regs` (the saved user register set, at the top of the thread's kernel stack, roughly 16 KB) and calls `el0_svc()` (the arm64 C entry point for system calls).
- The dispatcher indexes `sys_call_table` (the array of handler functions). Handlers are defined with `SYSCALL_DEFINEn()` (the macro that declares a syscall taking n arguments).
- Failures return a negative errno such as `-EFAULT` in `x0`; libc turns it into `-1` plus `errno`. The return is `eret`.
- x86-64 is the same shape: `syscall` instruction, number in `rax`, entry at `entry_SYSCALL_64`, return with `sysret`.
- `clock_gettime()` runs entirely in user space through the **vDSO** (a small kernel-provided library mapped into every process, reading a kernel-updated time page under a seqlock, Chapter 2).

**Bridge from the VMM side.** When your VMM calls `ioctl(vcpu_fd, KVM_RUN, 0)`, the dispatcher calls the `ioctl` handler. It finds the `struct file` for `vcpu_fd` and calls that file's `unlocked_ioctl` hook (the driver's ioctl function in `struct file_operations`, the table of methods every open file has). For a vCPU fd that is `kvm_vcpu_ioctl()`, where the vCPU run loop lives (Chapter 4). A pending signal makes `KVM_RUN` return `-EINTR` at the exit-work step: the mechanism your VMM uses to kick a vCPU thread out of the guest.

## 3.2 Touching user memory safely

**The concept.** A syscall's pointer arguments are user virtual addresses. The kernel must not dereference them directly, for three reasons:

- **They may be malicious.** A pointer into kernel memory would let a caller read or overwrite the kernel.
- **They may be unmapped or not yet faulted in.** The access may need a page fault (and therefore sleep), or may simply be invalid.
- **Hardware blocks it.** Arm **PAN** (Privileged Access Never) and x86 **SMAP** make a plain kernel access to user memory fault, so an exploit can't trick the kernel into using user-controlled data by accident.

So every kernel funnels user access through a few copy helpers that (1) check the range lies in user space, (2) briefly lift the PAN/SMAP block, and (3) recover cleanly if the access faults. Windows drivers do the same with `ProbeForRead` inside a structured-exception `__try` block.

Two rules follow, in any OS:

- **User copies may sleep**, because the page fault may need to read from disk or allocate memory. Never copy while holding a spinlock or in interrupt context.
- **Copy once, validate the copy.** If you read a length from user memory, check it, then read it again to use it, another thread can change it in between: a **double fetch** (a TOCTOU bug, "time of check to time of use"). Copy the whole struct into kernel memory and work only on the copy.

**In Linux.**

- `copy_from_user(dst, src, n)` / `copy_to_user(dst, src, n)` (copy a buffer; return the number of bytes **not** copied, 0 on success).
- `get_user(x, ptr)` / `put_user(x, ptr)` (move a single scalar; return 0 or `-EFAULT`).
- `access_ok(ptr, n)` (check the range is entirely in user space; the copy helpers already call it).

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

**Figure 3.2: Yellow boxes are checks. A user copy either succeeds (possibly after sleeping on a page fault) or fails cleanly through the exception table. Only a raw dereference of a user pointer can crash the kernel. On any non-zero return the driver returns `-EFAULT`.** (A VMA is one mapped range of the process's address space; Chapter 1.)

**Bridge:** when KVM emulates an MMIO access or reads a guest page table, it reads guest RAM through your VMM's mapping with the same user-copy helpers. If the guest page hasn't been touched yet, that copy takes the "fault the page in" branch of Figure 3.2, exactly as if your VMM had touched the page itself.

## 3.3 Choosing a mechanism

**The concept.** An OS offers several channels across the boundary. Pick by who calls, how often, and what flows:

- **A new system call** for a system-wide feature not tied to any device. It's permanent and has the highest review bar.
- **A command on a device handle** for controlling one device or object. Windows calls it `DeviceIoControl`, macOS uses IOKit user-client methods, Unix calls it `ioctl`.
- **Stream reads and writes** on a handle for byte streams and events.
- **Shared memory** for high-rate data with no syscall per item. The other side is untrusted, and memory ordering is your problem.
- **Pollable wakeup handles** for "something changed, go look", composable with one wait-for-many call (`epoll`, `kqueue`, Windows I/O completion ports).
- **A filesystem view of kernel objects** for simple attributes, one value per file.

**In Linux.**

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

**The concept.** A device-control command hands a command number and one argument (usually a pointer to a struct) to the driver behind a handle. Because it's a free-form channel, all the ABI discipline is on the interface designer. The struct crosses a boundary between programs built at different times, possibly for 32-bit and 64-bit, so its layout must be identical for all of them, and it must be able to grow.

The rules, true for any OS:

1. **Fixed-width types only.** No `long` (its size differs between 32- and 64-bit), no raw pointers, no enums, no bitfields.
2. **Carry pointers as 64-bit integers,** so the struct has one layout for every caller.
3. **No implicit padding.** Order members by size or add explicit reserved fields. Padding differs between ABIs, and uninitialized padding leaks kernel memory.
4. **Fail unknown commands with a distinct error.**
5. **Never copy uninitialized kernel memory out.** Zero the buffer first: leaked stack or heap bytes help defeat address-space randomization (KASLR).
6. **Reject non-zero unknown flags and reserved fields today**, so those bits are free to mean something tomorrow.
7. **To change meaning, add a new command** and keep the old one working.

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

**Figure 3.3: Evolving an interface. Because v1 rejected unknown flags, every combination of old and new app and kernel either works or fails loudly. A v1 that ignored flags would make the new app silently misbehave on old kernels.**

**In Linux.**

- **Command numbers** are built with `_IO`, `_IOR`, `_IOW`, `_IOWR` (macros that pack a direction, the argument's size, a "magic" type byte and a command number into 32 bits). `KVM_RUN` is `_IO(KVMIO, 0x80)` with `KVMIO = 0xAE`. Because the size is encoded, growing a struct silently changes the command number. (Windows' `CTL_CODE` macro packs similar fields.)
- Types are `__u32`, `__u64`. Pointers travel as `__u64` and are converted with `u64_to_user_ptr()` (turn a `__u64` into a `void __user *`). Check padding with `pahole`; on 32-bit x86 a `__u64` is only 4-byte aligned, so padding differs.
- Unknown commands return `-ENOTTY`.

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

**The concept.** A syscall per event is too slow at high rates (millions of packets, frames or I/O requests a second). The fix always has the same shape: map one region into both sides, pass items through a ring with two indices, and use a syscall only to sleep or wake.

![Figure 3.4: A shared ring with free-running indices](../figures/fig-3-4-shared-ring.svg)

**Figure 3.4: An 8-slot ring. Each index has exactly one writer. Indices run freely and are masked by `size − 1`, so "used = head − tail" works even after wrap-around, and full (8) is distinguishable from empty (0).**

How it works:

1. **Producer:** if `head − tail < size`, write the entry into `slot[head & (size − 1)]`, then publish with a **release store** of `head + 1` (Chapter 2: everything written before it becomes visible first).
2. **Consumer:** **acquire-load** `head`; while `tail != head`, read `slot[tail & (size − 1)]`, then release-store `tail + 1` to hand the slot back.
3. **Wakeups:** if the consumer finds the ring empty, it sleeps on a pollable handle. The producer signals only when the ring goes from empty to non-empty, so a burst costs one wakeup.

**Security rule for the kernel side:** everything user space wrote is hostile and may change at any moment. Read each user-written index exactly once, bounds-check it, and never read it again (the double-fetch rule from section 3.2, applied to shared memory).

Naming varies: the kernel's circular-buffer doc calls the producer's index `head`, while io_uring calls it `tail`. Say "producer index" and "consumer index" in an interview to avoid confusion.

**In Linux.** Producer and consumer use `smp_store_release()` / `smp_load_acquire()`; the kernel reads a user-written index once with `READ_ONCE()`. Rings you know:

- **io_uring:** a submission ring (user → kernel) and a completion ring (kernel → user). Windows 11 added a similar interface, IoRing.
- **`kvm_run`:** one shared page per vCPU (mmap of the vCPU fd at offset 0) that carries exit details both ways, one exit at a time.
- **virtqueue:** guest ↔ host, the same pattern across a VM boundary. The driver produces into the *available* ring, the device into the *used* ring.
- **perf ring buffer:** kernel → user sampling data.

## 3.6 Event notification: eventfd and epoll

**The concept.** A process that serves many sources (sockets, devices, timers, other threads) needs **one call that sleeps until any of them is ready**. The OS gives each source a waitable handle and a readiness mechanism:

- Each kernel object keeps a **list of waiters** to wake when its state changes.
- A wait-for-many facility registers a callback on every watched object; when one fires, the object goes on a ready list and the sleeping thread wakes.
- A tiny **counter object** lets one thread (or the kernel) poke another through the same mechanism. Multiple pokes coalesce into one wakeup.

Linux has `epoll`, BSD and macOS have `kqueue`, Windows has I/O completion ports (which deliver completions rather than readiness).

**In Linux.**

- An **eventfd** is a 64-bit counter behind a file descriptor. `write(efd, &n, 8)` adds `n`; `read(efd, &v, 8)` returns the count and resets it to 0 (or blocks if it's 0). The kernel can signal one directly with `eventfd_signal()` (the in-kernel equivalent of writing 1).
- **epoll** hooks a callback into each watched file's **wait queue** (the list of sleepers to wake when the file's state changes). When it fires, the file goes on epoll's ready list and the thread in `epoll_wait()` wakes.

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

## 3.7 Exposing kernel objects, and the stability rule

**The concept.** User space needs to discover devices, read their attributes and hear about hotplug. OSes do it with three pieces:

- **A browsable tree of kernel objects** with their properties. macOS has the I/O Registry (`ioreg`); Linux has sysfs.
- **Hotplug events** broadcast when a device appears, changes or goes away, so a user-space daemon can create device nodes, load firmware and set permissions.
- **A stability promise.** Once an app depends on something it can observe, changing it breaks the app. So debugging interfaces live somewhere explicitly unstable.

**In Linux.**

- **sysfs** (`/sys`) exposes kernel objects (devices, drivers, buses) as directories, with one text value per attribute file. A driver fills an attribute with `sysfs_emit()` (the bounded printf for sysfs show functions). Each attribute is documented under `Documentation/ABI`.
- **uevents** are netlink messages the kernel broadcasts on hotplug. `udev` (or a device's own hotplug daemon) listens and acts on them.
- **netlink** is a socket-based, message-oriented interface used for networking config and multicast notifications. It's richer than sysfs and more work to parse.
- **The rule:** anything user space can observe and come to depend on is ABI, and the kernel reverts changes that break it ("we don't break user space"). Experiments go in debugfs, and a new interface exposes the minimum surface that solves the problem.

## 3.8 Designing an interface in an interview

**The concept.** Work through these out loud. None of them is Linux-specific:

1. **Callers:** who calls it, how often, at what privilege? That picks the mechanism (section 3.3).
2. **Object model:** what does the handle represent? Tie kernel state to the handle so closing it, or the process crashing, cleans up.
3. **Control vs. data:** commands for setup, a ring or `read()` for the hot path.
4. **Blocking:** how does a caller wait? Make it pollable so it composes with the wait-for-many call.
5. **Evolution:** flags, reserved fields, size-versioned structs, and a capability query.
6. **Security:** check permission when the handle is opened and on each call; validate every field; copy once; leak nothing.
7. **Failure:** which error for each case, what a partial success looks like, 32-bit callers.
8. **Testing:** functional tests plus fuzzing of the command surface.

**In Linux.** Permission is checked at `open()` of the device node and per call; tests go under `tools/testing/selftests`, and syzkaller fuzzes the ioctl surface.

**Worked example: "Stream frames from a camera sensor to an app."**

- A char device; `open()` returns an fd per session.
- A `SET_FORMAT` ioctl with a flags-checked struct configures it.
- The app `mmap`s a pool of frame buffers plus a ring of filled-buffer indices.
- The driver's IRQ handler fills a buffer via DMA, pushes its index with a release store, and wakes the fd's wait queue, so `poll` / `epoll` returns. The app returns buffers through the consumer index.
- `close()` stops DMA before freeing buffers (Chapter 2's "cancel async work first").

V4L2 and DRM are the real-world versions; name them as prior art.

## Self-test

1. Why can't user code just jump into the kernel's syscall handler?
   <details><summary>Answer</summary>The only way to raise privilege is a trap instruction, and the CPU then jumps to an entry point the kernel registered at boot. User code chooses the call number, never the address.</details>
2. Why do Go programs trap directly into Linux but call through `libSystem` on macOS?
   <details><summary>Answer</summary>Linux keeps syscall numbers stable as its ABI. macOS (and Windows, through <code>ntdll</code>) only promise a stable library; the raw numbers may change between releases.</details>
3. Walk through what happens between `svc #0` and the return to user space on Linux arm64.
   <details><summary>Answer</summary>Trap to EL1, save registers to <code>pt_regs</code>, look up the handler in <code>sys_call_table</code> by the number in <code>x8</code>, run it in process context, put the result (or <code>-errno</code>) in <code>x0</code>, handle pending signals and rescheduling, restore registers, <code>eret</code>.</details>
4. Why does `KVM_RUN` return `-EINTR` when your VMM sends a signal to the vCPU thread?
   <details><summary>Answer</summary>The run loop checks for pending signals and leaves the guest; the syscall exit path then delivers the signal. KVM reports the early exit as <code>-EINTR</code>.</details>
5. Why can't `copy_from_user()` run under a spinlock?
   <details><summary>Answer</summary>It can take a page fault, and faulting the page in may sleep.</details>
6. What stops a bad user pointer passed to `copy_from_user()` from crashing the kernel?
   <details><summary>Answer</summary><code>access_ok()</code> rejects kernel addresses, and if the user address is unmapped, the fault handler finds the faulting instruction in the exception table and jumps to a fix-up that returns "bytes not copied". The driver then returns <code>-EFAULT</code>.</details>
7. What is a double fetch, and how do you avoid it?
   <details><summary>Answer</summary>Reading the same user memory twice, so it can change between the check and the use. Copy it once into kernel memory and use only the copy; for shared rings, read each index once.</details>
8. Why carry pointers as 64-bit integers in an ioctl struct?
   <details><summary>Answer</summary>So the layout is identical for 32-bit and 64-bit callers and no compat translation is needed.</details>
9. Why must v1 of an interface reject non-zero flags?
   <details><summary>Answer</summary>So a newer app using a new flag on an old kernel gets an error and can fall back, instead of the flag being silently ignored. It's what makes the bits safe to assign later.</details>
10. What does an unknown ioctl return on Linux?
    <details><summary>Answer</summary><code>-ENOTTY</code>.</details>
11. In a shared ring, why do the indices run freely instead of wrapping at the ring size?
    <details><summary>Answer</summary>With a power-of-two size you mask on access, and <code>head − tail</code> gives the fill level directly, so full and empty are distinguishable without wasting a slot.</details>
12. How does ioeventfd save an exit to user space?
    <details><summary>Answer</summary>KVM matches the guest's doorbell write in the kernel, signals the eventfd, and resumes the guest. A vhost worker or a VMM I/O thread sleeping in <code>epoll</code> handles it.</details>
13. Why is `kvm_run` mapped rather than copied?
    <details><summary>Answer</summary>Exit details are exchanged on every exit; shared memory avoids copying them through each <code>KVM_RUN</code> call.</details>
