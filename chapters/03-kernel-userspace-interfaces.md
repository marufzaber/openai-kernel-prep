# Chapter 3: Kernel/userspace interfaces

> **Why it matters:** Both postings ask for experience designing interfaces across the kernel/userspace boundary. You already live on one side of a big one, the KVM ioctl API. Expect "what happens when you call X" in the kernel deep-dive and "design an interface for Y" in the design round.

## At a glance

**The story of this chapter, in plain words.**

The processor runs ordinary programs at a low **privilege level**, called **user mode**, where they can't touch hardware or other programs' memory. The kernel runs at a high privilege level, **kernel mode**, where it can do anything. This chapter is about the doorway between the two: how a program asks the kernel for something, how data crosses, and how to design that doorway so it stays safe and keeps working for years.

The basic doorway is the **system call** (syscall). The program puts a number saying which service it wants ("write", "open", "ioctl") and its arguments into CPU registers, then runs a special **trap** instruction. The CPU raises the privilege level and jumps to one fixed entry point that the kernel chose at boot, so a program can ask for a service but can never choose where in the kernel it lands. The kernel looks the number up in a table, runs the handler on behalf of the calling thread (so the handler may wait for disk or network), and returns the result.

Many syscalls take **pointers** into the program's memory, such as "write these 100 bytes from this address". The kernel must never simply follow such a pointer: it might point into the kernel itself (an attack), or at nothing. So the kernel copies data across only with special **copy helpers** that check the address and turn a bad one into an error instead of a crash. And it copies each piece of user data **once**, because another thread of the same program can change that memory between two reads: the **double fetch** bug.

There are several kinds of doorway, and choosing one is a design decision: a new syscall for a feature of the whole system, an **ioctl** (a "device control" command sent through a **file descriptor**, the small integer a program uses to name an open file or device) for controlling one device, **shared memory** for high-rate data, a **pollable handle** for "wake me when something happens", and files in a **virtual filesystem** for simple settings.

Whatever you pick becomes a contract with programs you've never seen, compiled years apart. That contract is the **ABI** (application binary interface): the exact byte layout and meaning of everything that crosses. Design it to grow: fixed-size fields, **reject flags you don't understand** so they can be given a meaning later, and add new commands rather than change old ones.

At high rates (millions of packets or I/O requests a second), one syscall per item is too slow. Then both sides share a **ring buffer**, a circular array of slots in memory both can see, with one index written by the producer and one by the consumer. Syscalls are used only to sleep when there's nothing to do and to wake the other side. Finally, anything programs can observe becomes part of the ABI, so experiments go in places that are explicitly unstable.

### Key terms

- **Privilege level** — the CPU's mode, which decides what instructions and memory the running code may use. User mode is low; kernel mode is high.
- **System call (syscall)** — a request from a program to the kernel, made by trapping into the kernel at a fixed entry point.
- **Trap** — an instruction (or event) that switches the CPU to kernel mode and jumps to an address the kernel registered in advance.
- **File descriptor (fd)** — a small integer that names one open file, device, socket or other kernel object for a process.
- **User pointer** — an address in a program's memory, passed to the kernel as a syscall argument. Untrusted.
- **Copy helper** — a kernel function that copies data to or from a user pointer, checking the address and failing cleanly if it's bad.
- **Page fault** — the CPU stopping an access because the address has no valid mapping yet, and asking the kernel to fix it (Chapter 1). Fixing it may require waiting for disk.
- **Double fetch** — reading the same user memory twice, so the program can change it between the check and the use.
- **ioctl** — one generic syscall that sends a numbered command plus one argument to whatever driver sits behind a file descriptor.
- **ABI (application binary interface)** — the exact layout and meaning of everything that crosses between programs and the kernel. Once shipped, it can't change.
- **Shared memory** — memory mapped into two parties' address spaces, so writes by one are visible to the other without copying.
- **Ring buffer** — a circular array of slots plus a producer index and a consumer index, used to pass items through shared memory.
- **Release store / acquire load** — a paired write and read that guarantee "if you see my index update, you also see the data I wrote before it" (Chapter 2, section 2.10).
- **Pollable handle** — a file descriptor that a program can wait on, together with many others, in one call.
- **Virtual filesystem view** — kernel state presented as directories and small text files, which programs read and write like ordinary files.
- **Hotplug event** — a message the kernel broadcasts when a device appears or disappears.

## 3.1 System calls from zero

### The concept

**What it is.** A **system call** is how a user program asks the kernel to do something the program isn't allowed to do itself, such as read a file, send a packet, or map memory.

**Why it exists.** The CPU runs user code at a low privilege level so that a buggy or malicious program can't touch hardware, other programs' memory or the kernel. But programs still need those services. So the CPU provides one controlled way up: a **trap** instruction that switches to the high privilege level and jumps to an address the kernel registered at boot. A program can choose *which* service to ask for (a number), but never *where* in the kernel to jump. That is what makes the boundary safe.

**When it happens.** Every time a program does I/O, creates a thread or process, maps memory, waits for something, or asks the time (unless a shortcut exists, see below). A typical app makes thousands of syscalls a second. The C library (libc) wraps them, so `write()` in your code is a small libc function that performs the trap.

**How it works, following one example.** Your program calls `write(1, "hi\n", 3)` to print to standard output (fd 1):

1. libc's `write()` puts the syscall number for "write" into a designated register, and the three arguments (1, the address of `"hi\n"`, 3) into the argument registers. Then it executes the trap instruction.
2. The CPU switches to kernel mode, saves the user program's return address, and jumps to the kernel's single syscall entry point.
3. The entry code saves all of the user program's registers onto this thread's **kernel stack**. They must be saved because the kernel's own C code is about to use the same registers, and the program must find them unchanged when it resumes. (Each thread has a small private stack used only while it runs kernel code. The kernel can't use the user stack: the program controls it, so it may be invalid, too small, or modified by another thread while the kernel is using it.)
4. A dispatcher uses the syscall number as an index into a table of handler functions and calls the "write" handler.
5. The handler runs **on behalf of the calling thread**: it is the same thread, now executing kernel code. It finds the open file for fd 1, copies the 3 bytes from the user pointer with a copy helper (section 3.2), and hands them to the terminal driver. Because there is a real thread here, the handler may sleep, for example if the output buffer is full.
6. The handler returns 3 (bytes written), and the entry code places that in the return register.
7. Before going back, the kernel does its **exit work**. If a signal is pending for this thread, it arranges for the signal handler to run; this has to happen here, because a signal handler is user code, and the way back to user mode is the natural place to redirect the thread into it. If the scheduler wants to switch to another thread, it switches now, because this is a clean point: the syscall's work is done and it holds no kernel locks.
8. The kernel restores the saved registers and executes a "return from exception" instruction, which drops back to user mode right after the trap. libc returns 3 to your code.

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

**What differs between OSes is the ABI.** The ABI here is "which number means which syscall, and which registers carry what". On Linux the syscall numbers themselves are the stable contract (Linux treats anything programs can observe as unchangeable, section 3.7), so Go and other language runtimes trap directly without libc. Windows and macOS keep the freedom to renumber syscalls between releases, so the numbers there change; the stable contract is a library (`ntdll.dll`, `libSystem`), and programs must call through it.

**What it costs and how you'd notice.** A trivial syscall costs roughly a hundred nanoseconds to a few hundred, because of the mode switch, saving and restoring registers, and the exit checks. CPU-vulnerability mitigations add more, because some of them flush or switch hardware state on every kernel entry or exit. That's negligible for a file open and significant for a million packets a second. To see a program's syscalls, run it under `strace` (prints every syscall with arguments and results) or `strace -c` (counts them and the time spent). If a hot loop makes one syscall per item, that's a sign it should batch or use shared memory (section 3.5). This cost is also why reading the clock usually needs no syscall at all.

### In Linux

**On arm64.** Arm calls its privilege levels **exception levels**: EL0 is user mode, EL1 is the kernel (EL2 is the hypervisor level, Chapter 4).

- libc puts the syscall number in register `x8` and up to six arguments in `x0`–`x5`, then executes `svc #0` (the "supervisor call" trap instruction). The CPU moves from EL0 to EL1. For the example above, `x8` = 64 (arm64's number for `write`), `x0` = 1, `x1` = the string's address, `x2` = 3.
- The entry code saves the user registers into a `struct pt_regs`, the kernel's record of a thread's saved user registers, kept at the top of the thread's kernel stack. That stack is small, roughly 16 KB on arm64, because every thread needs one: a phone with 2,000 threads already spends 2,000 × 16 KB ≈ 32 MB on kernel stacks. It then calls `el0_svc()`, the arm64 C function that handles a syscall from EL0.
- The dispatcher indexes `sys_call_table`, the array of handler function pointers, with the number from `x8`. Handlers are defined with the `SYSCALL_DEFINEn()` macros, where `n` is the argument count; for example `SYSCALL_DEFINE3(write, ...)` defines the `write` handler. Grep for `SYSCALL_DEFINE3(write` to find it.
- Results go back in `x0`. A failure is returned as a negative error number, such as `-EFAULT` (bad address) or `-EINTR` (interrupted by a signal). Negative numbers work as an error signal because successful results are never negative (byte counts, fds, zero), so one register can carry either. libc turns a negative value into a return of `-1` and stores the positive number in the `errno` variable, which is what POSIX requires. The return to EL0 is the `eret` ("exception return") instruction.
- x86-64 has the same shape: the `syscall` instruction, number in `rax` (`write` is 1 there), entry at `entry_SYSCALL_64`, return with `sysret`.

**The vDSO shortcut.** The **vDSO** (virtual dynamic shared object) is a tiny library the kernel maps into every process at startup; `ldd` on any program lists it as `linux-vdso.so.1`. It contains user-mode versions of a few calls that only need to read kernel data. `clock_gettime()` is the main one: the kernel keeps the current time on a page that every process can read, protected by a seqlock (Chapter 2, section 2.6), and the vDSO function reads it directly. No trap, so reading the clock costs tens of nanoseconds instead of hundreds. This is safe without a syscall because the time page is read-only for the program and contains nothing secret; the kernel only needs to keep it updated.

**Bridge from the VMM side: what `KVM_RUN` really is.** Your VMM calls `ioctl(vcpu_fd, KVM_RUN, 0)`. From the kernel's point of view this is just the `ioctl` syscall (number 29 on arm64) with three arguments. Two kernel structures matter:

- **`struct file`** is the kernel object behind every open file descriptor. It records the open mode, the current position and, crucially, which driver owns it.
- **`struct file_operations`** is a table of function pointers (read, write, mmap, poll, ioctl, …) that a driver fills in. Every `struct file` points to one, and the kernel calls through it to reach the driver. The ioctl entry in it is called `unlocked_ioctl`.

```mermaid
flowchart TD
    A["VMM: ioctl(vcpu_fd, KVM_RUN, 0)"] --> B["trap: svc #0, x8 = ioctl"]
    B --> C["ioctl handler: look up vcpu_fd<br/>in the process's fd table"]
    C --> D["struct file for the vCPU"]
    D --> E["file->f_op->unlocked_ioctl"]
    E --> F["kvm_vcpu_ioctl(): case KVM_RUN"]
    F --> G["vCPU run loop: enter guest,<br/>handle exits (Chapter 4)"]
```

**Figure 3.2: The path of `KVM_RUN`. The generic `ioctl` syscall finds the file behind your fd and calls the driver's ioctl function through its operations table.**

For a vCPU fd, `unlocked_ioctl` is `kvm_vcpu_ioctl()`, the function where KVM's per-vCPU commands start; the `KVM_RUN` case enters the guest-run loop (Chapter 4). Signals connect to step 7 above: when your VMM sends a signal to a vCPU thread, the run loop notices the pending signal, leaves the guest and returns `-EINTR`, and the exit work delivers the signal. That is the mechanism your VMM uses to kick a vCPU thread out of the guest.

## 3.2 Touching user memory safely

### The concept

**What it is.** A **user pointer** is an address in the calling program's memory that arrives as a syscall argument, like the `"hi\n"` buffer in section 3.1. Kernel code must treat it as untrusted input, not as a pointer it can follow.

**Why it exists: three reasons not to dereference it directly.**

- **It may be malicious.** If a program passed an address inside the kernel, a naive `write()` handler would happily copy kernel memory (passwords, keys) out to the terminal, and a naive `read()` handler would overwrite kernel memory with data the attacker chose.
- **It may be invalid or not yet in memory.** The address may be unmapped, or mapped but not yet backed by RAM, so touching it causes a **page fault** (the CPU stopping the access so the kernel can map the page; Chapter 1). Fixing the fault may need to read from disk, which means sleeping.
- **Hardware forbids it.** Modern CPUs can make any plain kernel access to user memory fault. Arm calls this **PAN** (Privileged Access Never); x86 calls it **SMAP** (Supervisor Mode Access Prevention). It exists so that a kernel bug, such as a corrupted pointer an attacker aimed at memory they control, crashes instead of quietly using attacker-supplied data.

**How it works.** Every kernel funnels user access through a few **copy helpers**. Each one:

1. Checks that the whole range lies in the user part of the address space. If not, it fails immediately. This is a cheap comparison, because user and kernel addresses live in separate halves of the address space: on arm64, user addresses are at the bottom of the 64-bit range and kernel addresses at the top.
2. Accesses the memory in a way the hardware allows (on x86 it briefly lifts SMAP; on arm64 it uses special load and store instructions that run with user-mode permissions, which PAN allows).
3. If the access faults, either fixes the fault (maps the page, possibly sleeping) and continues, or, if the address is truly bad, stops and reports how much it couldn't copy. It never crashes the kernel.

Windows drivers do the same with `ProbeForRead` inside a structured-exception `__try` block.

**Following one example.** A program calls `write(fd, buf, 4096)` with `buf` pointing to a 4 KB buffer it allocated but has never touched:

1. The handler calls the copy helper for 4096 bytes from `buf`.
2. The range check passes: `buf` is a user address.
3. The first load faults: the page isn't backed by RAM yet.
4. The kernel's page-fault handler sees that `buf` belongs to a valid, writable region of the program's memory, allocates a page, fills it with zeros (so the program can't see whatever the page held before), maps it, and the load is retried. This may sleep, which is fine: the syscall runs in the calling thread.
5. The copy completes and the helper reports success.

If instead `buf` had been `0x1` (an unmapped address), step 4 would find no region containing it, and the fault handler would make the helper return "4096 bytes not copied". The driver then returns an error, and the program sees `-1` with `errno` = `EFAULT` ("Bad address").

**Two rules follow, in any OS.**

- **User copies may sleep**, because the page fault may need to allocate memory or read from disk. Never copy to or from user memory while holding a spinlock or in interrupt context (Chapter 2, section 2.2).
- **Copy once, validate the copy.** This prevents the double fetch, explained next.

**The double fetch, following one example.** A driver's ioctl receives a pointer to a user struct containing a length and a buffer. The buggy driver reads `len` from user memory, checks `len <= 64`, then reads `len` from user memory again to decide how much to copy into a 64-byte kernel buffer.

1. Thread 1 of the attacking program calls the ioctl with `len` = 16.
2. The driver reads `len` = 16 and the check passes.
3. Thread 2 of the same program, running on another core, overwrites `len` with 4096 in their shared memory.
4. The driver reads `len` again, gets 4096, and copies 4096 bytes into its 64-byte buffer: a kernel buffer overflow the attacker controls.

```mermaid
sequenceDiagram
    participant T1 as Attacker thread 1
    participant M as User memory (len)
    participant K as Kernel driver
    participant T2 as Attacker thread 2
    T1->>K: ioctl(fd, CMD, &req) with len = 16
    K->>M: fetch len: 16, check len <= 64: OK
    T2->>M: len = 4096
    K->>M: fetch len again: 4096
    Note over K: copies 4096 bytes into<br/>a 64-byte buffer: overflow
    Note over K,M: Fix: copy the struct into kernel memory once,<br/>check and use only that copy
```

**Figure 3.3: A double fetch. The value was checked in one read and used from another, and another thread changed it in between.**

This is a kind of **TOCTOU** bug ("time of check to time of use"). The fix is mechanical: copy the whole user struct into a kernel variable with one copy, then check and use only the kernel copy. User space can't change kernel memory.

**How you'd notice.** Callers see `EFAULT` for bad pointers. A double fetch is invisible in normal use; it is found by review, by static checkers that look for two reads of the same user address, and by fuzzers.

### In Linux

- `copy_from_user(dst, src, n)` copies `n` bytes from user address `src` into kernel buffer `dst`. `copy_to_user(dst, src, n)` copies the other way. Both return the number of bytes **not** copied: 0 means success, anything else means part of the range was bad. The caller normally turns non-zero into `-EFAULT`.
- `get_user(x, ptr)` and `put_user(x, ptr)` move a single integer-sized value, and return 0 or `-EFAULT` directly.
- `access_ok(ptr, n)` checks that the range lies entirely in user space. The copy helpers already call it; you rarely need it yourself.
- `__user` is a marker on pointer types (`void __user *buf`) meaning "this is a user address". The kernel's static checker, sparse, warns if such a pointer is dereferenced directly.

**How a bad pointer becomes `-EFAULT`.** The few instructions inside the copy helpers that touch user memory are listed in the **exception table**, a kernel table of pairs: "if the instruction at address X faults, jump to address Y instead of crashing". The page-fault handler consults it when it can't fix a fault. A table of specific instructions is needed because a fault in kernel code is normally a kernel bug; the table marks the few places where a fault is expected and has a planned recovery, so every other kernel fault is still reported as the bug it is. In this flowchart, a **VMA** (virtual memory area) is the kernel's record of one contiguous region of a process's memory with the same permissions, such as "the heap" or "this mmap" (Chapter 1).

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

**Figure 3.4: Yellow boxes are checks. A user copy either succeeds (possibly after sleeping on a page fault) or fails cleanly through the exception table. Only a raw dereference of a user pointer can crash the kernel (an "oops", the kernel's crash report). On any non-zero return the driver returns `-EFAULT`.**

**Bridge:** when KVM emulates an MMIO access (a guest load or store to a device register, which KVM must decode) or reads a guest page table, it reads guest RAM through your VMM's mapping of guest memory with the same user-copy helpers. If the guest page hasn't been touched yet, that copy takes the "fault the page in" branch of Figure 3.4, exactly as if your VMM had touched the page itself.

## 3.3 Choosing a mechanism

### The concept

**What it is.** An OS offers several channels across the user/kernel boundary, and choosing among them is the first decision in any interface design.

**Why it matters.** Each channel has a different cost per call, a different review bar, and different ways to evolve. Picking wrong means either slow data paths (a syscall per packet) or an interface that is awkward forever (a config knob buried in an ioctl nobody can script).

**How to choose.** Ask who calls it, how often, and what flows:

- **A new system call** for a feature of the whole system that isn't tied to one device, such as a new way to create processes. It's permanent and gets the most scrutiny.
- **A command on a device handle** for controlling one device or kernel object: open the device, get a file descriptor, send it numbered commands. Unix calls this `ioctl`; Windows has `DeviceIoControl`; macOS has IOKit user-client methods.
- **Stream reads and writes** on a handle, for byte streams and event records (a serial port, an input device's stream of key presses).
- **Shared memory** for high-rate data, so items move without a syscall each (section 3.5).
- **Pollable wakeup handles** for "tell me when something happened", which compose with one wait-for-many call (section 3.6).
- **A filesystem view** of kernel objects for simple attributes that admins and scripts read and write, like a battery's charge level.

**Following one example: a new fingerprint sensor.** Its driver needs: a way to start and stop scanning (control: ioctls on the device's fd), a way to deliver scan images at 30 per second (data: `read()` or a shared-memory buffer), a way for the daemon to sleep until a finger is detected (a pollable fd), and a way for a debug script to read the sensor's temperature (one attribute file). One device, four mechanisms, each for what it's good at.

### In Linux

| Mechanism | What it is | Good for | Watch out for |
| --- | --- | --- | --- |
| New system call | A new entry in the syscall table | System-wide features not tied to a device | Permanent ABI; the highest review bar |
| `ioctl` on an fd | One generic syscall that passes a command number and an argument to the driver behind an fd | Commands on a device or object (KVM, graphics, cameras) | Struct layout, 32-bit callers (section 3.4) |
| `read` / `write` / `poll` | The ordinary file calls, implemented by the driver | Streams and events | One meaning per fd |
| `mmap` shared memory | A driver lets the program map kernel-owned memory into its address space | High-rate data with no syscall per item | Memory ordering; the other side is untrusted |
| eventfd, timerfd, pidfd | Special fds that exist only to be waited on (a counter, a timer, a process) | Wakeups that compose with `epoll` (section 3.6) | They carry no data, only "look now" |
| netlink | A socket type for structured messages between kernel and programs | Network configuration, broadcast notifications | Message parsing is more work |
| sysfs | A virtual filesystem at `/sys` with one file per attribute of a kernel object | One attribute, one value per file | ABI once shipped; no atomic multi-value updates |
| debugfs, tracefs | Virtual filesystems for debugging and tracing (`/sys/kernel/debug`, `/sys/kernel/tracing`) | Debugging only | Must never be required in production |

The kernel's [ioctl guide](https://docs.kernel.org/driver-api/ioctl.html) lists the same alternatives and when each beats an ioctl.

The pattern that wins most device questions is **"an fd per object, ioctls for control, a ring or `read()` for data, `poll` for waiting"**. KVM is exactly that: a VM fd, one vCPU fd per vCPU, ioctls for setup, the mmapped `kvm_run` page for exit data, and eventfds for interrupts.

## 3.4 ioctl ABI design

### The concept

**What it is.** A device-control command (an **ioctl** on Unix) passes a command number and one argument, usually a pointer to a struct, to the driver behind a file descriptor. The struct's layout is part of the ABI: the exact bytes both sides agree on.

**Why it needs discipline.** The kernel and the program are compiled separately, often years apart, and possibly for different word sizes: a 32-bit program can run on a 64-bit kernel, which then has to read the 32-bit program's structs. The ioctl channel itself enforces nothing, so if the struct layout differs between the two builds, or can't grow, the interface is broken forever. All the discipline falls on the designer.

**The rules, true for any OS, each with its reason:**

1. **Fixed-width types only.** `long` is 4 bytes in a 32-bit program and 8 in a 64-bit one, so a struct containing it has two layouts. Also avoid raw pointers (same problem), enums (size is up to the compiler) and bitfields (bit order is up to the compiler). Use 8-, 16-, 32- and 64-bit unsigned integers.
2. **Carry pointers as 64-bit integers.** Then the struct has one layout for every caller, and the kernel converts the integer back into a user pointer.
3. **No implicit padding.** The compiler inserts invisible gap bytes to align fields, and the rules differ between ABIs. Example: `struct { u32 a; u64 b; }` has 4 gap bytes after `a` on 64-bit x86, but none on 32-bit x86, where a `u64` only needs 4-byte alignment. So the two builds disagree about where `b` is. Order fields from largest to smallest, or add explicit `reserved` fields to fill gaps. A second reason: if the kernel copies a struct out with uninitialized padding, those gap bytes leak whatever kernel data was there before.
4. **Fail unknown commands with a distinct error**, so a program can tell "this kernel doesn't know this command" from "you passed bad arguments".
5. **Never copy uninitialized kernel memory out.** Zero buffers before filling them. Leaked bytes often contain kernel addresses, which help an attacker defeat **KASLR** (kernel address space layout randomization: loading the kernel at a random address at each boot so exploits can't hard-code addresses).
6. **Reject non-zero unknown flags and reserved fields today**, so those bits are free to mean something tomorrow.
7. **To change meaning, add a new command** and keep the old one working exactly as before.

**Rule 6, following one example.** This is the one interviewers probe. Version 1 of a driver has a `flags` field that must be 0. Version 2 defines bit 0 as "non-blocking".

1. An old program on the v2 kernel passes `flags` = 0. v2 treats that as "no new features" and behaves like v1. It works.
2. A new program on a v1 kernel passes `flags` = 1. v1 rejects it with `EINVAL` ("invalid argument"). The program sees that, knows the kernel is too old for non-blocking mode, and falls back. It works.
3. Now suppose v1 had **ignored** `flags`. The new program on the v1 kernel passes `flags` = 1; v1 silently drops it and blocks. The program, which asked for non-blocking mode and got no error, hangs where it expected an immediate return. There's no way for it to detect this.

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

**Figure 3.5: Evolving an interface. Because v1 rejected unknown flags, every combination of old and new app and kernel either works or fails loudly. A v1 that ignored flags would make the new app silently misbehave on old kernels.**

**What it costs to get wrong.** You can't fix a shipped ABI mistake; you can only add a second, correct version and support both forever. The symptoms are programs that break only on 32-bit builds, only on older kernels, or only with a newer library, which are hard to reproduce.

### In Linux

**Command numbers.** A Linux ioctl command number isn't arbitrary: it is a 32-bit value packed by the macros `_IO`, `_IOR`, `_IOW` and `_IOWR`. The packing records the direction of data transfer, the size of the argument struct, a "type" byte that identifies the driver family, and a command number within that family.

![Figure 3.6: Bit layout of a Linux ioctl command number on arm64 and x86](../figures/fig-3-6-ioctl-number.svg)

**Figure 3.6: An ioctl number packs four fields. The direction and size let generic code and tools know how much data an ioctl moves without knowing the driver. Because the argument's size is inside the number, growing the struct silently changes the command number, so an old program's command no longer matches. `_IOR` means the kernel writes data for the program to read; `_IOW` means the program writes data for the kernel.**

`KVM_RUN` is `_IO(KVMIO, 0x80)` with `KVMIO = 0xAE`: no data transfer, size 0, so its number is `0xAE80`. Windows' `CTL_CODE` macro packs similar fields.

**Types.** UAPI headers (the kernel headers that programs include, under `include/uapi/`) use `__u32`, `__u64` and friends, the fixed-width types of rule 1. Pointers travel as `__u64`, and the driver converts one back with `u64_to_user_ptr()`, which turns a `__u64` into a `void __user *`. `pahole` is a tool that prints a compiled struct's layout including every padding hole; run it on both 32- and 64-bit builds.

**Unknown commands return `-ENOTTY`**, which programs see as `errno` = `ENOTTY` ("Inappropriate ioctl for device"). The odd name is historical: ioctls began as terminal controls.

**A complete example.** This ioctl copies a greeting into a user buffer. Notice four things: the single `copy_from_user()` of the whole struct (no double fetch), the `flags` check (rule 6), the bounded length (never trust a user length), and `kzalloc()`, the kernel's zeroing allocator (rule 5). `scnprintf()` is a bounded `sprintf` that returns how many characters it actually wrote. Compilable version: [`code/kernel/demo_ioctl.c`](../code/kernel/demo_ioctl.c)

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
/* ...registered as /dev/demo with a struct miscdevice + module_misc_device() */
```

The last lines wire it up. `.owner = THIS_MODULE` keeps the driver's module from being unloaded while a file using it is open. `compat_ioctl` is the entry the kernel calls when a 32-bit program issues the ioctl on a 64-bit kernel. `compat_ptr_ioctl` is a ready-made version that only converts the 32-bit pointer argument and then calls the normal handler; that's enough only because `struct demo_xfer` follows rules 1–3 and has one layout everywhere. A `struct miscdevice` is the simplest way to create a device node such as `/dev/demo` for a driver that needs just one.

**Extensible structs.** Newer syscalls such as `clone3()` (create a process or thread) and `openat2()` (open a file with extra options) take a struct *and its size*. The kernel reads it with `copy_struct_from_user()`, which handles both mismatches. If the program's struct is older and smaller, the missing tail is zero-filled, meaning "no new features requested". If the program's struct is newer and larger, the extra bytes must all be zero, or the call fails with `-E2BIG`: the program asked for something this kernel doesn't know. That lets a struct grow without a new command.

**KVM as a case study** (worth citing because you know it; [KVM API](https://docs.kernel.org/virt/kvm/api.html)):

- **Capabilities, not versions.** `KVM_CHECK_EXTENSION` asks "does this kernel support feature X?", and `KVM_ENABLE_CAP` turns a feature on for this VM or vCPU. Programs discover and opt in feature by feature, instead of guessing from a kernel version number.
- **Reserved space.** `struct kvm_userspace_memory_region2` ends in `pad2[14]`, and `struct kvm_create_guest_memfd` has `reserved[6]`, both required to be zero today.
- **New command over changed meaning.** guest_memfd binding (backing guest memory with a special file the VMM can't map) arrived as `KVM_SET_USER_MEMORY_REGION2`, leaving the original `KVM_SET_USER_MEMORY_REGION` untouched.

**How to talk about this as a VMM engineer:** "I've consumed this ABI from user space for years, including probing capabilities and handling an ioctl that doesn't exist on an older host kernel. From the kernel side the job is to make that probing possible: reject what you don't understand, never reuse a field's meaning, and add a capability bit for every new behaviour."

## 3.5 Shared-memory rings

### The concept

**What it is.** A **shared-memory ring** is a circular array of slots in memory that both the kernel and a program can see, plus two counters: a **producer index** (how many items have been put in) and a **consumer index** (how many have been taken out).

**Why it exists.** A syscall per event is too slow at high rates: at a million items a second, a few hundred nanoseconds of trap overhead per item eats a large share of a core. With a ring, the producer writes items directly into memory the consumer can read, and the two sides only make a syscall when one of them has nothing to do and needs to sleep.

**When it's used.** Fast I/O submission, network packets, profiling samples, video frames, and, across a VM boundary, virtio queues.

**How it works.** The memory is mapped into both sides with `mmap` (the call that maps a file or device memory into a process's address space). Each index has exactly **one writer**: the producer only writes the producer index, the consumer only writes the consumer index. That is what lets the ring work without a lock.

![Figure 3.7: A shared ring with free-running indices](../figures/fig-3-4-shared-ring.svg)

**Figure 3.7: An 8-slot ring. Here the producer index is called `head` and the consumer index `tail`. Each index has exactly one writer. Indices count up forever and are reduced to a slot number with `index & (size − 1)`, so "used = head − tail" works even after wrap-around, and full (8) is distinguishable from empty (0).**

**Following one example.** An 8-slot ring where `tail` = 10 and `head` = 13, as in Figure 3.7. Items 10, 11 and 12 are waiting.

1. **Producer adds item 13.** It checks `head − tail` = 3, which is less than 8, so there's room. It writes the item into `slot[13 & 7]` = slot 5. Then it publishes by storing `head` = 14 with a **release store**: a store that guarantees everything written before it (the item in slot 5) is visible to any core that sees the new `head` (Chapter 2, section 2.10).
2. **Consumer drains.** It reads `head` with an **acquire load** (the matching read: nothing after it can be performed before it), getting 14. While `tail` ≠ `head`, it reads `slot[tail & 7]` (slot 2 for item 10), processes it, and release-stores `tail` + 1 to hand the slot back. After four items, `tail` = 14 = `head`: empty.
3. **Wakeups.** Finding the ring empty, the consumer sleeps on a pollable handle (section 3.6). The next time the producer adds an item to an *empty* ring, it signals that handle. It doesn't signal for items added while the ring was already non-empty, since the consumer is awake and will see them, so a burst of 1,000 items costs one wakeup, not 1,000.

Why "free-running" indices: if the indices wrapped at 8, then `head == tail` could mean empty (0 items) or full (8 items). Letting them count up keeps the two cases apart without wasting a slot, since `head − tail` is 0 when empty and 8 when full.

Why the size must be a power of two: `index & (size − 1)` equals `index mod size` only then. For size 8, `size − 1` = 7 = binary `111`, so the AND keeps exactly the low 3 bits, which is the remainder after dividing by 8: 13 = `1101`, and `1101 & 0111` = `101` = 5. A single AND is also much cheaper than a division. And when a 32-bit index eventually overflows from 4,294,967,295 back to 0, nothing breaks: unsigned subtraction wraps the same way, so `head − tail` is still the true count, and 2^32 is a multiple of 8, so the slot numbers continue in sequence.

**Security rule for the kernel side.** Everything the user program wrote into the ring is hostile and may change at any moment, because another thread can write the shared memory while the kernel is reading it. So the kernel reads each user-written index or field **exactly once** into a local variable, bounds-checks that local copy, and never reads the shared copy again: the double-fetch rule from section 3.2, applied to shared memory.

**What it costs and how you'd notice.** Shared memory removes the per-item syscall but adds two risks: ordering bugs (a missing release/acquire, which shows up only on Arm, Chapter 2), and a larger attack surface, since the kernel now parses data that can change under it. If a ring-based path is slow, check whether it is waking the consumer per item instead of per burst; `strace -c` will show far more wakeup syscalls than expected.

Naming varies: the kernel's circular-buffer doc calls the producer's index `head`, while io_uring calls it `tail`. Say "producer index" and "consumer index" in an interview to avoid confusion.

### In Linux

Producer and consumer use `smp_store_release()` (a release store) and `smp_load_acquire()` (an acquire load). Where the kernel reads an index the user program writes, it reads it once with `READ_ONCE()`, which forces the compiler to perform exactly one load (Chapter 2). Rings you know or will be asked about:

- **io_uring** is Linux's ring-based asynchronous I/O interface. A program puts I/O requests (read this file, send on this socket) into a **submission ring** that the kernel consumes, and the kernel puts results into a **completion ring** that the program consumes. One syscall, or none in a polling mode, can submit hundreds of requests. Windows 11 added a similar interface, IoRing. The device-security angle: Google reported in 2023 that 60% of the kernel exploits submitted to its bug bounty used io_uring. So Android blocks it for apps using seccomp (a per-process filter that limits which syscalls a program may make), ChromeOS turns it off, and mainline has a `kernel.io_uring_disabled` sysctl, a runtime kernel setting ([Google](https://security.googleblog.com/2023/06/learnings-from-kctf-vrps-42-linux.html)). A fast new interface is also new attack surface.
- **`kvm_run`** is one shared page per vCPU (the result of `mmap` on the vCPU fd at offset 0) that carries exit details both ways, one exit at a time. It isn't a ring, but it uses the same idea: shared memory instead of copying through each `KVM_RUN` call.
- **virtqueue** is the same pattern across a VM boundary. The guest driver produces requests into the *available* ring, the device (your VMM or vhost) produces completions into the *used* ring.
- **The perf ring buffer** carries profiling samples from the kernel to a tool like `perf` (Chapter 5).

## 3.6 Event notification: eventfd and epoll

### The concept

**What it is.** An **event notification** mechanism lets one thread sleep until *any* of many things becomes ready (a socket has data, a device has an event, a timer expired, another thread poked it), using a single call.

**Why it exists.** A server, or your VMM's I/O thread, watches dozens of sources. One thread per source wastes memory (each thread needs its own stacks) and adds context switches. Checking each source in a loop wastes CPU while nothing is happening. What you want is "sleep, and wake me when at least one of these is ready, and tell me which".

**How it works.** The OS gives each source a waitable handle and a readiness mechanism:

1. Each kernel object (a socket, a device, a timer) keeps a **list of waiters**: callbacks to run when its state changes.
2. A wait-for-many facility, when asked to watch an object, adds its own callback to that object's waiter list.
3. When the object becomes ready, it runs its waiters. The facility's callback puts the object on a ready list and wakes the thread sleeping in the wait-for-many call.
4. The thread wakes up and gets back just the ready objects, not all of them.

A tiny **counter object** lets one thread, or the kernel, poke another through the same mechanism: writing adds to the counter and makes it ready; reading returns the total and resets it. Several pokes before the reader wakes merge into one wakeup.

Linux has `epoll`, BSD and macOS have `kqueue`, and Windows has I/O completion ports, which deliver "this operation completed" rather than "this source is ready".

### In Linux

- An **eventfd** is a 64-bit counter behind a file descriptor, created with `eventfd()`. `write(efd, &n, 8)` adds `n` to the counter. `read(efd, &v, 8)` returns the counter's value and resets it to 0; if the counter is 0, the read blocks, or fails with `EAGAIN` if the fd is non-blocking ([eventfd(2)](https://man7.org/linux/man-pages/man2/eventfd.2.html)). Inside the kernel, `eventfd_signal()` does the equivalent of writing 1, so kernel code can poke a program.
- A **wait queue** is Linux's waiter list from step 1: every file that can be waited on has one.
- **epoll** is the wait-for-many facility. It is the successor to `select()` and `poll()`, which take the whole list of fds on every call, so the kernel must re-register and re-scan all of them each time; with thousands of fds that cost dominates. epoll registers each fd once and keeps a ready list, so a wakeup costs work proportional to the number of *ready* fds. `epoll_create1()` creates an epoll instance (itself an fd), `epoll_ctl(EPOLL_CTL_ADD, fd)` adds a watched fd, which hooks epoll's callback into that file's wait queue, and `epoll_wait()` sleeps until something is on the ready list. It returns events such as `EPOLLIN`, which means "readable now".

**Bridge from the VMM side.** You've used three KVM features built on these:

- **ioeventfd**: you tell KVM "when the guest writes to this doorbell address, signal this eventfd". KVM handles the guest's write in the kernel and resumes the guest immediately, with no exit to your VMM's vCPU thread.
- **irqfd**: the reverse direction. You tell KVM "when this eventfd is signaled, inject this interrupt into the guest".
- **vhost**: a kernel worker thread that waits on the ioeventfd, processes the virtqueue itself, and signals the irqfd, so a virtio request and its completion interrupt never pass through your VMM (section 4.5).

Here is what happens underneath an ioeventfd kick, when your VMM's I/O thread handles the queue:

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

**Figure 3.8: An ioeventfd kick. KVM matches the guest's doorbell write in the kernel and signals the eventfd; the vCPU goes straight back into the guest while your I/O thread wakes through epoll.**

**The coalescing, in code.** Three quick writes produce one wakeup with a count of 3. File: [`code/c/eventfd_epoll.c`](../code/c/eventfd_epoll.c)

```c
int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
int ep  = epoll_create1(EPOLL_CLOEXEC);
struct epoll_event ev = { .events = EPOLLIN, .data.fd = efd };
epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);

/* another thread: three quick kicks */
uint64_t one = 1;
for (int i = 0; i < 3; i++)
	write(efd, &one, sizeof(one));

/* this thread: one wakeup, and read() returns the summed count */
uint64_t count;
if (epoll_wait(ep, &ev, 1, 1000) == 1 && read(efd, &count, sizeof(count)) == 8)
	printf("woke once, counter = %llu\n", (unsigned long long)count);   /* 3 */
```

That coalescing is the point: a notification means "look at the ring", not "here is one item". Code that assumes one wakeup per item will lose items.

Two related fds: a **timerfd** is a timer that becomes readable when it expires, so it can sit in the same `epoll` set as everything else. A **pidfd** is a file descriptor that refers to one specific process; unlike a numeric process ID, it can't accidentally refer to a different, later process that reused the same number.

## 3.7 Exposing kernel objects, and the stability rule

### The concept

**What it is.** Besides syscalls and device commands, an OS publishes a browsable view of its own objects (devices, drivers, their properties), announces changes as they happen, and promises which parts of all this stay stable.

**Why it exists.** Programs need to discover what hardware exists, read simple attributes (battery level, screen brightness), and react when a device is plugged in or removed. Each driver inventing its own ioctl for "what's your battery level" would be chaos, and scripts couldn't use it.

OSes do it with three pieces:

- **A browsable tree of kernel objects** with their properties. macOS has the I/O Registry (`ioreg`); Linux has sysfs.
- **Hotplug events** broadcast when a device appears, changes or goes away, so a user-space daemon can create device files, load firmware and set permissions.
- **A stability promise.** Once an app depends on something it can observe, changing it breaks the app. So debugging interfaces live somewhere explicitly marked unstable.

**Following one example: plugging in a USB keyboard.**

1. The USB controller interrupts; the USB core reads the new device's descriptors and creates a kernel object for it.
2. The kernel adds a directory for the device to the browsable tree, with attribute files like its vendor ID.
3. The kernel broadcasts a hotplug event: "add, device at this path, of this type".
4. A user-space device manager daemon receives the event, looks up rules for this kind of device, creates the device file (for example an input device under `/dev/input/`), and sets its permissions.
5. The input stack, which also watches for new devices, opens that device file and starts reading key presses.

```mermaid
sequenceDiagram
    participant HW as USB keyboard
    participant K as Kernel
    participant FS as Object tree
    participant D as Device manager daemon
    participant A as Input stack
    HW->>K: plugged in: controller interrupt
    K->>FS: add directory with attribute files
    K->>D: hotplug event: "add" + device path
    D->>D: match rules, create device file,<br/>set permissions
    D->>A: new input device available
    A->>K: open device file, read key presses
```

**Figure 3.9: Hotplug. The kernel creates the object and announces it; user space decides names, permissions and who uses the device.**

**What it costs.** Every file you add here is a promise. If a script in the field reads it, renaming or reformatting it breaks that script, so the kernel can't take it back.

### In Linux

- **sysfs** is a virtual filesystem mounted at `/sys`. It shows kernel objects (devices, drivers, buses) as directories, with one text value per attribute file. For example, a phone's battery charge typically appears as `/sys/class/power_supply/battery/capacity` (the directory name depends on the driver), and `cat` on it prints a number. A driver produces an attribute's text in a "show" function using `sysfs_emit()`, a bounded `printf` made for this purpose. Each stable attribute is documented under `Documentation/ABI` in the kernel source.
- **uevents** are Linux's hotplug events, broadcast to user space over a netlink socket. **udev** (or `ueventd` on Android) is the daemon that listens and creates device files. `udevadm monitor` prints uevents as they arrive, which is the quickest way to see what the kernel announces when you plug something in.
- **netlink** is a socket family for structured, message-based communication between the kernel and programs. Networking configuration (`ip addr`, `ip route`) uses it, and it supports broadcasting to many listeners. It's richer than sysfs and more work to parse.
- **debugfs** is a virtual filesystem (at `/sys/kernel/debug`) where drivers can expose anything for debugging, with no stability promise. It is often not mounted on production devices.
- **The rule:** anything user space can observe and come to depend on is ABI, and the kernel reverts changes that break it ("we don't break user space"). Experiments go in debugfs, and a new interface exposes the minimum surface that solves the problem.

## 3.8 Designing an interface in an interview

### The concept

Work through these out loud. None of them is Linux-specific:

1. **Callers:** who calls it, how often, with what privilege? That picks the mechanism (section 3.3).
2. **Object model:** what does the handle represent: a device, a session, a buffer? Tie kernel state to the handle, so closing it, or the process crashing (which closes all its handles), cleans everything up.
3. **Control vs. data:** commands for setup, a ring or `read()` for the hot path.
4. **Blocking:** how does a caller wait? Make the handle pollable so it composes with the wait-for-many call (section 3.6).
5. **Evolution:** flags, reserved fields, size-versioned structs, and a capability query (section 3.4).
6. **Security:** check permission when the handle is opened and on each privileged command; validate every field; copy once; leak nothing.
7. **Failure:** which error for each case, what a partial success looks like, what 32-bit callers see.
8. **Testing:** functional tests plus fuzzing of the command surface.

### In Linux

Permission is checked when the program `open()`s the device file (file permissions set by udev, plus SELinux, the security module Android uses to enforce a fixed policy of which programs may open which device files) and, for privileged commands, on each call. Tests go under `tools/testing/selftests`, the kernel's own test suite. **syzkaller** is Google's kernel fuzzer: it generates random sequences of syscalls and ioctls, guided by which kernel code they reach, and it finds a large share of the bugs in new interfaces.

**Worked example: "Stream frames from a camera sensor to an app."**

1. **Mechanism and object:** a character device (a device file you read and write as a stream, such as `/dev/demo`); each `open()` returns an fd that represents one capture session.
2. **Control:** a `SET_FORMAT` ioctl with a fixed-width, flags-checked struct (resolution, pixel format, frame rate).
3. **Data:** the app `mmap`s a pool of frame buffers plus a ring of filled-buffer indices, so frames are never copied.
4. **Producing:** the sensor writes each frame into a buffer by **DMA** (direct memory access: the device writes RAM itself, without the CPU). When a frame is complete, the device interrupts. The driver's interrupt handler pushes that buffer's index into the ring with a release store and wakes the fd's wait queue, so the app's `poll` or `epoll_wait` returns.
5. **Consuming:** the app processes the frame and returns the buffer by advancing the consumer index.
6. **Teardown:** `close()` stops DMA and waits for it to finish before freeing buffers. This is Chapter 2's "cancel async work first": otherwise the device could write into memory that has been freed and reused.

V4L2 (Video4Linux2, Linux's camera and video-capture API) and DRM (the Direct Rendering Manager, Linux's graphics and display API) are the real-world versions; name them as prior art.

## Linux names in one place

A quick review sheet; every name here was explained in its section.

- Syscall path: `svc #0` with the number in `x8`; `struct pt_regs`; `el0_svc()`; `sys_call_table`; `SYSCALL_DEFINEn()`; `-errno` returns; `eret`; the vDSO.
- Files: `struct file`, `struct file_operations`, `unlocked_ioctl`, `compat_ioctl`.
- User memory: `copy_from_user()`, `copy_to_user()`, `get_user()`, `put_user()`, `access_ok()`, `__user`, the exception table; `-EFAULT`.
- ioctl ABI: `_IO` / `_IOR` / `_IOW` / `_IOWR`, `__u64` pointers with `u64_to_user_ptr()`, `-ENOTTY`, `copy_struct_from_user()`; `KVM_CHECK_EXTENSION`.
- Rings and events: io_uring, `kvm_run`, virtqueues; eventfd, epoll, wait queues, timerfd, pidfd.
- Object views: sysfs and `sysfs_emit()`, uevents and udev, netlink, debugfs.

## Self-test

1. Why can't user code just jump into the kernel's syscall handler?
   <details><summary>Answer</summary>The only way to raise privilege is a trap instruction, and the CPU then jumps to an entry point the kernel registered at boot. User code chooses the call number, never the address.</details>
2. Why may a syscall handler sleep, while an interrupt handler may not?
   <details><summary>Answer</summary>A syscall handler runs as the calling thread, so there is a thread to put to sleep. An interrupt handler borrowed whatever thread was running.</details>
3. Why do Go programs trap directly into Linux but call through `libSystem` on macOS?
   <details><summary>Answer</summary>Linux keeps syscall numbers stable as its ABI. macOS (and Windows, through <code>ntdll</code>) only promise a stable library; the raw numbers may change between releases.</details>
4. Walk through what happens between `svc #0` and the return to user space on Linux arm64.
   <details><summary>Answer</summary>Trap from EL0 to EL1, save registers to <code>pt_regs</code> on the kernel stack, look up the handler in <code>sys_call_table</code> by the number in <code>x8</code>, run it in the calling thread's context, put the result (or <code>-errno</code>) in <code>x0</code>, handle pending signals and rescheduling, restore registers, <code>eret</code>.</details>
5. How does `clock_gettime()` avoid a syscall?
   <details><summary>Answer</summary>The vDSO, a small library the kernel maps into every process, reads the time from a kernel-updated page under a seqlock, entirely in user mode.</details>
6. Why does `KVM_RUN` return `-EINTR` when your VMM sends a signal to the vCPU thread?
   <details><summary>Answer</summary>The run loop checks for pending signals and leaves the guest; the syscall exit path then delivers the signal. KVM reports the early exit as <code>-EINTR</code>.</details>
7. Give three reasons the kernel must not dereference a user pointer directly.
   <details><summary>Answer</summary>It may point into the kernel (an attack); it may be unmapped or need a page fault; and PAN/SMAP make a plain kernel access to user memory fault anyway.</details>
8. Why can't `copy_from_user()` run under a spinlock?
   <details><summary>Answer</summary>It can take a page fault, and faulting the page in may sleep.</details>
9. What stops a bad user pointer passed to `copy_from_user()` from crashing the kernel?
   <details><summary>Answer</summary><code>access_ok()</code> rejects kernel addresses, and if the user address is unmapped, the fault handler finds the faulting instruction in the exception table and jumps to a fix-up that returns "bytes not copied". The driver then returns <code>-EFAULT</code>.</details>
10. What is a double fetch, and how do you avoid it?
    <details><summary>Answer</summary>Reading the same user memory twice, so another thread can change it between the check and the use. Copy it once into kernel memory and use only the copy; for shared rings, read each index once.</details>
11. Why carry pointers as 64-bit integers in an ioctl struct?
    <details><summary>Answer</summary>So the layout is identical for 32-bit and 64-bit callers and no compat translation is needed.</details>
12. Why is `struct { u32 a; u64 b; }` a bad ioctl struct?
    <details><summary>Answer</summary>It has implicit padding after <code>a</code> on 64-bit x86 but not on 32-bit x86, so the two builds disagree about the layout, and uninitialized padding can leak kernel memory.</details>
13. Why must v1 of an interface reject non-zero flags?
    <details><summary>Answer</summary>So a newer app using a new flag on an old kernel gets an error and can fall back, instead of the flag being silently ignored. It's what makes the bits safe to assign later.</details>
14. What does an unknown ioctl return on Linux, and why does a bigger struct change the command number?
    <details><summary>Answer</summary><code>-ENOTTY</code>. The <code>_IOR</code>/<code>_IOW</code> macros encode the argument's size into the number.</details>
15. In a shared ring, why do the indices run freely instead of wrapping at the ring size?
    <details><summary>Answer</summary>With a power-of-two size you mask on access, and <code>head − tail</code> gives the fill level directly, so full and empty are distinguishable without wasting a slot.</details>
16. Why does the producer signal only when the ring goes from empty to non-empty?
    <details><summary>Answer</summary>A consumer that is awake will see new items anyway; only a sleeping consumer needs a wakeup. A burst costs one wakeup instead of one per item.</details>
17. How does ioeventfd save an exit to user space?
    <details><summary>Answer</summary>KVM matches the guest's doorbell write in the kernel, signals the eventfd, and resumes the guest. A vhost worker or a VMM I/O thread sleeping in <code>epoll</code> handles it.</details>
18. Why is `kvm_run` mapped rather than copied?
    <details><summary>Answer</summary>Exit details are exchanged on every exit; shared memory avoids copying them through each <code>KVM_RUN</code> call.</details>
19. Where do you put a new debugging knob, and why not sysfs?
    <details><summary>Answer</summary>debugfs. Anything in sysfs that programs come to depend on is ABI and can never be removed or changed.</details>
