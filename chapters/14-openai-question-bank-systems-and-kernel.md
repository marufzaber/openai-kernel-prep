# Chapter 14: OpenAI question bank: systems and kernel

> **Why it matters:** These are the short-answer questions of the technical conversations and the kernel deep dive: both roles, every systems round. Drill them out loud in under two minutes each, then open the answer and compare.

## At a glance

**What this chapter is.** A bank of questions an interviewer can ask in a few sentences and expects you to answer in two minutes. Each answer gives the version that holds for any operating system first, then the Linux names an interviewer for the Kernel role will push into. Every answer either explains its terms on the spot or points to the section that teaches them. If you only have time for ten, drill these:

- **Q12. What happens when a program calls `read()`?** The program can't touch the disk or the OS's memory itself. It executes a special instruction that switches the CPU into the privileged mode the OS runs in, the OS finds the open file behind the number the program passed, gets the data (from a copy it keeps in memory, or from storage if it has none), copies it into the program's buffer, and switches back.
- **Q13. A program allocates 1 GB, then touches it.** Allocating only reserves a range of addresses. Real memory arrives a 4 KB page at a time, the first time each page is touched. If memory runs short, the OS frees what it can and, as a last resort, kills a process. Your VMM's guest RAM behaves exactly like this.
- **Q15. Why can't you sleep while holding a spinlock?** A spinlock is a lock whose waiters spin in a loop instead of sleeping. If the holder goes to sleep, the waiters burn CPU for nothing, and the holder may never get to run again to release it: the system locks up.
- **Q1. What may an interrupt handler do?** An interrupt handler is code the CPU runs the instant a device signals it, in the middle of whatever was running. It has no thread of its own that could wait, so it must not wait for anything: acknowledge the device, record what happened, and hand the rest to a thread.
- **Q5. How do you protect shared data?** Prefer not sharing it. Otherwise, in order: a single atomic instruction, a lock whose waiters spin (for tiny sections or interrupt code), a lock whose waiters sleep (if the holder may wait), or a scheme where readers take no lock at all (for data read far more than written).
- **Q16. A program passes the kernel a bad pointer.** The kernel checks the address belongs to the program, and if touching it faults anyway, it returns an error instead of crashing. It copies the program's data once and checks the copy, because the program can change the original at any moment.
- **Q27. What must happen before `fsync()` returns?** The file's data reaches its place on storage, then the record of where that data lives is committed, then the drive's own cache is flushed, in that order.
- **Q37. The device hangs after about three days.** First make the hang visible (a watchdog that resets and dumps state, a log that survives reboot). Then suspect counters that overflow and wrap around, slow leaks, and counters that stop at their maximum.
- **Q33. Model inference runs and the UI stutters.** Measure first. Then give the UI priority and a fast core, cap the background work, and check whether the UI waits on a lock the background work holds.
- **D3 / D6. Lifetime bugs.** An object freed while someone still uses it is the classic kernel bug. Take your reference to an object while the lookup is still protected, and stop timers and queued work *before* freeing what they use.

### Key terms

- **Kernel / kernel mode** — the core of the OS, running with full hardware privileges. Programs run in **user mode** and must ask the kernel to do anything privileged.
- **System call** — a program's request to the kernel (`read`, `write`, `open`), made with a special trap instruction that switches the CPU to kernel mode.
- **File descriptor** — the small integer a program gets from `open()`, an index into a per-process table of open files.
- **Page / page fault** — memory is managed in 4 KB pages. A page fault is the CPU stopping a program because it touched an address with no translation yet, so the kernel can supply a page (or kill the program if the address is invalid). Section 1.6.
- **Interrupt** — a hardware signal that makes the CPU drop what it's doing and run a short handler immediately. Section 9.3.
- **Lock** — something only one thread can hold at a time. A **spinlock**'s waiters loop until it's free; a **mutex**'s waiters sleep. Sections 2.4–2.5.
- **Atomic operation** — a single read-modify-write the hardware guarantees no other CPU can interrupt halfway, such as an increment. Section 2.3.
- **Sleeping / blocking** — a thread giving up the CPU until something happens (data arrives, a lock frees). Only code running as a thread can do it.
- **Journal** — a log a filesystem writes its metadata changes to first, so a crash mid-update can be repaired. Section 17.3.
- **Watchdog** — a hardware timer that resets the device unless software "pets" it regularly, so a hang becomes a reboot instead of a brick. Section 5.8.
- **Priority inversion** — a high-priority task waiting on a lock held by a low-priority task that can't run. Q6.
- **Reference count** — a counter of how many users an object has; the last to let go frees it. Section 2.9.
- **Use-after-free** — touching memory after it has been freed; the worst common kernel bug, because the memory may now hold something else.

## How to drill

Answer out loud, timed; open the answer and note what you *missed*; start the next session with those. Give the any-OS answer first: the **In Linux** part is the follow-up a kernel interviewer pushes into. Section references point to the chapter that teaches the topic in depth.

## Group A: embedded fundamentals

Questions marked **(Reported)** are listed in a prep site's OpenAI embedded guide ([Dataford](https://dataford.io/interview-guides/openai/embedded-engineer), aggregated, not first-hand); the rest are close variants. All are any-OS concepts; the Linux line is the follow-up.

**1. Process, thread, interrupt handler: what's the difference, and what may an interrupt handler do?** (Reported.)

<details><summary>Answer</summary>

- A **process** is a running program with its own address space: its own private view of memory, which no other process can see.
- A **thread** is one line of execution inside a process. Threads of a process share its memory, and each has its own stack and registers, so the scheduler can pause and resume each one independently.
- An **interrupt handler** is neither. When a device raises an interrupt, the CPU stops whatever thread was running, mid-instruction-stream, and runs the handler on top of it. The handler has no thread of its own: it is borrowing the interrupted one.

**Why that limits the handler.** "Sleeping" means telling the scheduler "park me until X happens, run something else". The scheduler parks *threads*. A handler isn't one, so if it tried to wait, there would be nothing to park and resume, and the interrupted thread (which may hold locks the handler needs) is stuck underneath it. So a handler must not wait for anything: no locks whose waiters sleep, no memory allocation that may wait, no touching user-space memory (which can fault and need to wait for storage). It acknowledges the device (so it stops signalling), grabs the urgent data, and hands the rest to a thread.

**In Linux:** that "rest" runs as a **threaded IRQ handler** (a kernel thread the kernel creates for one interrupt, where sleeping is allowed), a **softirq** (deferred work the kernel runs right after interrupts, still unable to sleep), or a **workqueue** item (a function queued for a pool of kernel threads). Section 9.3 explains all three.

</details>

**2. How do you tell a memory leak from fragmentation from stack exhaustion?**

<details><summary>Answer</summary>

Three different failures that all end in "out of memory" or a crash:

- **Leak:** memory is allocated and never freed. Symptom: the allocated total grows steadily with uptime and never comes back down.
- **Fragmentation:** plenty of memory is free in total, but in small scattered pieces, so a request for one large contiguous block fails. Symptom: allocations fail while free memory still looks ample.
- **Stack exhaustion:** a thread's stack (the fixed-size region holding its function calls' local variables) runs past its end, usually through deep recursion or a big local array. Symptom: corruption or a crash with the fault address right at the edge of a stack.

**How to confirm:** trend the allocator's statistics over time (leak), record the largest free block (fragmentation), and check stack high-water marks (how deep each stack ever got) or put a **guard page** (a deliberately unmapped page that faults when touched, Q3) below each stack (stack exhaustion).

</details>

**3. How do you debug a stack overflow?**

<details><summary>Answer</summary>

Make the overflow fail loudly at the moment it happens, instead of silently corrupting whatever sits below the stack. Two ways:

- A **guard page**: one deliberately unmapped page below the stack. The first write past the end touches it and faults immediately.
- A **canary**: a known value written at the stack's limit and checked regularly. If it changed, something overflowed.

Then read the fault address and stack pointer from the crash log, and look for the deep call chain or the large local array.

**In Linux:** `CONFIG_VMAP_STACK` is a build option that allocates each kernel stack in a virtually mapped area with an unmapped guard page next to it, so a kernel stack overflow faults at once and is reported as such instead of corrupting a neighbour.

</details>

**4. Design an interrupt handler for a sensor that fires 1,000 times a second.**

<details><summary>Answer</summary>

At 1,000 interrupts a second, each handler gets well under a millisecond, and anything slow inside it steals time from everything else on that CPU.

1. The handler only reads the status register, acknowledges the interrupt, and copies the sample (with a timestamp) into a **pre-allocated ring buffer**: a fixed array used as a queue that wraps around (section 11.1). No allocation, no waiting.
2. A thread wakes up, drains the ring in batches, and does the filtering and processing.
3. State the worst-case time spent with interrupts off.
4. Say what happens when the ring is full: drop the oldest sample and count the drops, so the loss is visible.

</details>

**5. Which primitive protects shared state?**

<details><summary>Answer</summary>

In order of preference, cheapest and safest first:

1. **No sharing.** Give each CPU its own copy (per-CPU data, summed when read), or pass messages instead of sharing memory. No lock needed.
2. **An atomic operation** for a single counter or flag: one instruction that no other CPU can interleave with (section 2.3).
3. **A spinlock**: waiters loop until the lock is free. Use it when an interrupt handler is involved (it can't sleep, Q1) or the critical section is a few instructions long, so spinning is cheaper than sleeping and waking (section 2.4).
4. **A mutex**: waiters sleep. Use it when the holder may itself need to wait, for example for I/O or a memory allocation (section 2.5).
5. **RCU** (read-copy-update) for data read far more often than written, reached through a pointer. Readers take no lock at all. A writer makes a new copy, swaps the pointer, and frees the old copy only after every reader that might still be looking at it has finished (section 2.8).

</details>

**6. What is priority inversion and how is it fixed?** (Reported.)

<details><summary>Answer</summary>

**The problem, in one example.** Three threads: High (the audio thread), Medium (a background job), Low (a logger).

1. Low takes a lock.
2. High wakes up, needs the same lock, and waits.
3. Medium wakes up. It has higher priority than Low and doesn't need the lock, so the scheduler runs Medium instead of Low.
4. Low can't run, so it can't release the lock, so High waits for as long as Medium runs. The highest-priority thread is effectively waiting on the medium one: priority is *inverted*.

**The fix: priority inheritance.** While High waits on a lock Low holds, the system temporarily raises Low to High's priority. Medium can no longer preempt it, Low finishes its critical section quickly, releases the lock, and drops back to its own priority. Most real-time OSes offer it on mutexes.

**In Linux:** user space asks for it with the `PTHREAD_PRIO_INHERIT` mutex attribute, built on **PI futexes** (the kernel's priority-inheriting version of the futex, the primitive pthread mutexes are made of). Inside the kernel, **rt-mutexes** do the same. Section 6.7.

</details>

**7. How do you trade RAM, flash, CPU time, latency and energy?**

<details><summary>Answer</summary>

Name the scarce resource first, then show which other resource you spend to save it, with a number:

- A **lookup table** spends flash (storage for the table) to save CPU time.
- **Compression** spends CPU time to save RAM (Android compresses idle memory instead of writing it to flash).
- **Batching** (waking the radio once a minute instead of per message) spends latency to save energy.

</details>

**8. Explain caches, virtual memory and DMA to a new engineer.**

<details><summary>Answer</summary>

- **Caches** are small, fast memories next to the CPU that keep recently used data, because RAM is roughly a hundred times slower. Data is moved in 64-byte lines, so layout matters, and two CPUs writing different variables in the same line slow each other down ("false sharing").
- **Virtual memory** gives each process its own private map of addresses. The CPU's **MMU** (memory management unit) translates every address through page tables the OS fills in, so a process can't even name another's memory (Chapter 1).
- **DMA** (direct memory access) lets a device read and write RAM by itself, without the CPU copying each byte. That raises two problems: the device needs addresses it's allowed to use (an **IOMMU**, the device-side equivalent of the MMU, translates and restricts them), and the CPU's cache may hold data the device can't see (section 9.5, Q31).

</details>

**9. Write a filter that removes noise from a sensor stream in real time.** (Reported.)

<details><summary>Answer</summary>

An **exponential moving average** keeps one state variable `y` and nudges it towards each new sample `x`: `y += (x - y) >> k` in fixed-point integer arithmetic (no floating point needed on a small chip). Each step moves `y` by 1/2^k of the gap. Larger `k` smooths more and lags more.

A **median of the last few samples** (say 5) rejects single spikes better, because one wild value never reaches the middle of the sorted window. State which noise you're fighting: steady jitter (average) or occasional spikes (median).

</details>

**10. Explain Rust ownership and borrowing to a C++ programmer.** (Reported, if you claim Rust.)

<details><summary>Answer</summary>

Every value has exactly one owner, like a `unique_ptr` that the compiler enforces everywhere, and the value is freed when its owner goes out of scope. A **borrow** is a reference the compiler proves can't outlive the owner, so dangling pointers don't compile. You may have many read-only borrows or one mutable borrow at a time, never both, which rules out data races at compile time (Chapter 10).

</details>

**46. Design a driver framework for a family of sensors on different buses (I2C, SPI).** (Reported.)

<details><summary>Answer</summary>

**I2C** and **SPI** are the two common slow serial buses that connect small chips (sensors, power controllers) to the main processor. The same sensor chip is often sold in both versions.

Separate three things:

1. The **bus**: how bytes move (I2C or SPI).
2. The **device**: which register holds what, for this chip.
3. The **class interface** that user space sees: "a stream of samples with units and timestamps", the same for every accelerometer regardless of chip.

Each sensor driver describes its registers once against a register-access layer that hides the bus, so one driver serves the I2C and SPI variants. A board description (the **device tree** on Arm devices, a data file shipped with the board that lists which chip sits on which bus) tells the OS what's present, and the OS matches each entry to a driver and calls its setup function (Chapter 9). Samples are buffered in a ring with timestamps taken in the interrupt handler, where the time is most accurate.

**In Linux:** **regmap** is the register-access layer: a driver describes its registers once and regmap reads and writes them over I2C, SPI or memory-mapped I/O, with optional caching of register values. **IIO** (the "industrial I/O" subsystem) is the class interface for ADCs, accelerometers, gyroscopes and other sensors, with buffers and triggers.

</details>

**47. Design logging for a device with limited flash. How do you ensure no logs are lost in a crash?** (Reported.)

<details><summary>Answer</summary>

- **Hot path in RAM:** log into a fixed-size ring of records in memory that overwrites the oldest and counts drops (section 16.4). Writing flash on every line wears it out (flash cells survive a limited number of erase cycles) and adds latency.
- **Crash survival:** keep the ring, or its last part, in a reserved RAM region that survives a **warm reset** (a reboot without cutting power, which doesn't clear RAM). Copy it to flash on the next boot. On a kernel crash, flush synchronously before rebooting; on a hard hang, the watchdog reset (a hardware timer that reboots the device when software stops responding) still leaves the RAM region intact.
- **On flash:** append-only files, each record with a length, a sequence number and a checksum, so recovery stops cleanly at a half-written last record (section 16.3). Rotate files by size, rate-limit chatty sources, and batch writes so each flash page is written once.
- **Say the limit honestly:** a power cut loses whatever was only in RAM. Shrink that window with periodic flushes, or a small capacitor-backed write when the supply voltage starts to drop, where hardware allows.

**In Linux:** **printk** (the kernel's logging function) writes into an in-memory ring that user space reads through `/dev/kmsg`. **pstore/ramoops** keeps the kernel log in reserved RAM across a reboot and shows it under `/sys/fs/pstore/` on the next boot (section 5.9). User-space services log through a logger that writes size-capped files.

</details>

## Group B: likely from the job postings

### The concept

**11. What happens between power-on and the first user process?** (Reported.)

<details><summary>Answer</summary>

1. **Boot ROM:** code burned into the chip, which can't be modified, runs first and loads the next stage from flash.
2. **Bootloader:** sets up RAM and basic hardware, then loads the kernel.
3. **Kernel early setup:** memory management, interrupts, timers.
4. **Drivers initialise** the devices the board description lists.
5. **Root filesystem mounted:** the filesystem that holds `/`.
6. **The first user process** (`init`, process ID 1) starts every other service.

On a consumer device, each stage checks the cryptographic signature of the next before running it (**verified boot**), so tampered code never runs. The trust starts in the boot ROM, which can't be changed (sections 7.6 and 8.6).

</details>

**12. Trace a `read()` system call.**

<details><summary>Answer</summary>

**Any OS:**

1. The program calls the C library's `read(fd, buf, n)`. The library puts the system-call number and the three arguments in registers and executes a **trap instruction** (`svc` on arm64, `syscall` on x86-64), the one instruction that deliberately switches the CPU from user mode into kernel mode.
2. The CPU jumps to a fixed kernel entry point, which saves the program's registers and uses the call number to pick the kernel function to run.
3. The kernel looks up `fd` in the process's file-descriptor table to find the **open file** (the kernel object holding the file's current position and how to read it), and calls that filesystem's or driver's read function.
4. The data comes from the **file cache** (copies of file contents the kernel keeps in RAM), or, on a miss, from storage: the thread sleeps until the disk read completes. The kernel then copies it into the program's buffer, checking that `buf` really is the program's own memory.
5. The kernel returns to user mode with the byte count. On the way out it may switch to another thread if one has become more urgent, because the return path is a natural point where the kernel checks whether the scheduler asked for a switch.

**Why so many steps instead of reading the disk directly?** Because the program runs in user mode, the CPU itself refuses to let it touch device registers or kernel memory; that refusal is what stops one app from reading another's files. The trap is the only door, and it always lands at a kernel entry point the kernel chose, so a program can't jump into the middle of kernel code. The copy (instead of handing the program a pointer into the cache) exists because the cache page is shared with every other reader of that file.

```mermaid
sequenceDiagram
    participant P as Program (user mode)
    participant K as Kernel entry
    participant F as Open file + filesystem
    participant C as File cache (RAM)
    participant D as Storage
    P->>K: trap instruction (call number, fd, buf, n)
    K->>F: look up fd in the process's table
    F->>C: is this part of the file cached?
    C-->>D: miss only: read from storage (thread sleeps)
    D-->>C: data arrives, cached for next time
    C-->>K: data
    K->>P: copy into buf (checked), return byte count
```

*Figure 14.1: a `read()` crosses into the kernel once and comes back once. Storage is touched only on a cache miss, which is why a second read of the same file is fast.*

**In Linux:**

- `ksys_read()` is the common body of the `read` system call: it turns the fd into a file and calls the read operation.
- `struct file` is the kernel's open-file object: position, flags, and a table of function pointers for that file type.
- The file cache is the **page cache**: file contents cached in RAM in page-sized pieces, shared by every process reading that file.
- `copy_to_user()` copies from kernel memory to a user address, and returns an error instead of crashing if the address is bad (Q16).

Sections 3.1 and 17.1 walk the path in detail.

</details>

**13. What happens when a program allocates 1 GB and then touches it?**

<details><summary>Answer</summary>

**Any OS with virtual memory:**

1. `malloc(1 GB)` only reserves a range of addresses: the OS records "these addresses are yours, read-write". No RAM is used yet.
2. The first write to each 4 KB page causes a **page fault**: the CPU finds no translation for the address, stops the program, and enters the kernel. The kernel sees the address is in the reserved range, takes a free page of RAM, fills it with zeros (so the program can't see a previous owner's data), maps it, and lets the instruction run again. This is **demand paging**: memory arrives on demand, page by page. It exists because programs routinely reserve far more than they use, so giving RAM only on first touch means a program that reserves 1 GB and uses 10 MB costs 10 MB. Touching all 1 GB costs 1 GB / 4 KB = 262,144 faults, because each fault supplies exactly one page.
3. If free RAM runs short, the OS **reclaims**: it first drops file-cache pages, because they are copies of data still on storage and can be re-read later. Program memory has no copy anywhere else, so the OS must compress it or write it out ("swap") before it can reuse that RAM.
4. As a last resort it kills a process, because when nothing more can be dropped or written out, ending one program is the only way to free its memory (Android's low-memory killer, iOS's jetsam).

**In Linux:** a large `malloc` calls `mmap`, which creates a **VMA** (the kernel's record of one range of a process's addresses with uniform permissions). Each fault goes through the page-fault handler (section 1.6); reclaim is section 1.8; the last resort is the **OOM killer** (the kernel code that picks and kills a process when memory is exhausted). It's exactly what happens when your VMM `mmap`s guest RAM: the guest's first touch of each page faults it in on the host.

</details>

**14. What does a context switch cost?**

<details><summary>Answer</summary>

A **context switch** is the OS stopping one thread and running another on the same CPU.

- **Direct cost:** saving one thread's registers, restoring the other's, and switching to the new process's page tables if it's a different process. That is a few hundred to a few thousand instructions plus the scheduler's own bookkeeping, so on the order of a microsecond.
- **Indirect cost, usually larger:** the new thread starts with **cold caches**. The previous thread filled the CPU caches with *its* data, and the TLB (the CPU's small cache of recent address translations) with *its* translations. So the new thread's first thousands of memory accesses miss and go to RAM, each roughly a hundred times slower than a cache hit.

Without help, switching processes would have to flush the whole TLB, because process A's translation for address X is wrong for process B. Tagging each TLB entry with an address-space ID (**ASID** on Arm, **PCID** on x86) lets entries from several processes coexist, since the CPU only uses entries whose tag matches the running process, so a switch doesn't have to flush. **VPIDs** do the same for VM entries and exits, which you know from the VMM side (section 1.5).

</details>

**15. Why can't you sleep while holding a spinlock?**

<details><summary>Answer</summary>

**What the pieces mean.** A **spinlock**'s waiters don't sleep: they loop, checking the lock, burning their CPU until it's free. That's only sensible if the holder will release it within microseconds. To make sure of that, taking a spinlock also turns off **preemption** (the scheduler's ability to switch the holder out), and sometimes interrupts. **Sleeping** means the holder gives up its CPU until some event.

**What goes wrong, step by step.**

1. Thread A takes the spinlock, then calls something that sleeps (say, waits for memory).
2. The scheduler runs thread B on that CPU. B needs the same lock and spins.
3. A can't run until B gives up the CPU, but B is spinning with preemption off, so it never does. On a single CPU, that's a permanent deadlock; on many, every waiter wastes its CPU and the system grinds to a halt.

If the critical section must wait for something, use a lock whose waiters sleep (a mutex) instead.

**In Linux:** the kernel's `might_sleep()` checks catch this at run time, printing "BUG: sleeping function called from invalid context" (section 2.4; snippet D1 below).

</details>

**16. How does the kernel survive a bad pointer passed to a system call?**

<details><summary>Answer</summary>

**Any OS:** the kernel never trusts an address a program gives it.

1. It checks the whole range lies in the user part of the address space, so a program can't trick the kernel into reading or writing the kernel's own memory.
2. The address can still be unmapped. The kernel touches it only through special copy routines. If one faults, the fault handler recognises that the faulting instruction belongs to the copy routine and, instead of crashing, makes the copy return an error that the system call passes back.
3. It copies the program's data into kernel memory **once**, checks the copy, and uses only the copy. Another thread of the program can change the original at any moment, so checking the original and then reading it again (a "double fetch") is a security hole (snippet D2).

**In Linux:** `copy_from_user()` copies from a user address into kernel memory and returns the number of bytes it couldn't copy (0 on success). A fault inside it is resolved through the **exception table**: a list, built at compile time, of the kernel instructions that are allowed to fault and where to resume if they do. The system call then returns `-EFAULT` ("bad address"). Section 3.2.

</details>

**17. How do you decide between the kernel and user space for new code?**

<details><summary>Answer</summary>

Default to user space. Use the kernel only when the code must run in interrupt context (respond the instant hardware signals), needs privileged hardware access, or crossing the user/kernel boundary on every operation is too slow. Kernel code is harder to update, and a bug there compromises the whole device. **Microkernels** (OS designs where the kernel does only scheduling, memory and messaging, with drivers as ordinary processes; Fuchsia is one) push even drivers out of the kernel for this reason. Often the right answer is a thin driver that exposes *mechanism* (the hardware ability), with the *policy* (when and how to use it) in a user-space service.

</details>

**18. How would you isolate untrusted code on the device?**

<details><summary>Answer</summary>

Use layers, each catching what the previous misses:

- **A process sandbox** for most code: its own user ID (so file permissions apply), its own view of the filesystem and network, a **system-call filter** (an allow-list of kernel calls it may make; everything else fails), and **mandatory access control** (a system-wide security policy that even root can't override).
- **A protected virtual machine** for the highest-risk work: its own kernel, isolated by the hypervisor.

Say what each layer costs in memory, latency and complexity (section 8.8; protected VMs with pKVM, Android's hypervisor, in section 4.6).

</details>

**19. How would you design a kernel interface for a new device feature?**

<details><summary>Answer</summary>

Walk through section 3.8's checklist: who calls it and how often; the object model (usually a file descriptor); the control path vs. the data path (rare setup calls vs. the hot path, which may need shared memory); whether calls block; how it can grow later without breaking old programs; security; failure modes; tests. Bring your KVM ioctl experience: you've lived with an interface you couldn't change.

</details>

**20. A device won't stay asleep. How do you find out why?**

<details><summary>Answer</summary>

**Any OS:** something is either **waking** the system (an interrupt from a device, a timer, a network packet) or **holding it awake** (a driver or app that tells the OS "don't suspend now"). Find which, and who:

1. Count wake reasons per source: which interrupt or timer ended each sleep.
2. Count hold-awake requests per source and how long each was held.
3. Fix the worst offender, then repeat.

**In Linux:** a **wakeup source** is the kernel object a driver or app holds to keep the system out of suspend; its statistics (how often, how long) are in `/sys/kernel/debug/wakeup_sources`. The last wake interrupt is recorded too. Also look for devices stuck active under **runtime PM** (the framework that powers individual devices down when idle). Sections 7.4 and 7.5.

</details>

**21. The device hangs with no console output. What now?**

<details><summary>Answer</summary>

1. **Is it alive at all?** A hardware watchdog (Q37), a magic key combination that the kernel handles even when everything else is stuck, a heartbeat LED blinking from a timer.
2. **Read the log the previous boot left in RAM** that survives a warm reset.
3. **Turn on lockup detection and the earliest possible console,** so the next hang prints something.
4. **If it's truly dead,** halt the CPU with **JTAG** (a hardware debug port that lets an external probe stop the CPU and read its registers) and read the program counter to see where it's stuck (Chapter 5).

**In Linux:**

- **SysRq** is the magic key combination (or a write to `/proc/sysrq-trigger`): it can dump every task's stack, or force a crash dump, even when user space is frozen.
- **pstore/ramoops** keeps the kernel log in RAM across a reboot (section 5.9).
- The **soft and hard lockup detectors** report a CPU stuck in kernel code without scheduling for too long (soft) or with interrupts off (hard) (section 5.8).
- **`earlycon`** is a boot option that prints to the serial port from the first moments of boot, before normal console drivers load.

</details>

### In Linux

**22. How big is a kernel stack, and why does it matter?**

<details><summary>Answer</summary>

Every thread has a second stack used while it runs kernel code (in a system call or a fault), because the kernel can't trust or rely on the user stack, which the program controls. It is 16 KB on x86-64, and on arm64 with 4 KB pages.

It's small because there is one per thread and it is always allocated in RAM, never paged out: a device with 2,000 threads already spends 2,000 × 16 KB = 32 MB on kernel stacks. And it can't grow, because growing would need a page fault while in the middle of kernel code, possibly while holding locks. So kernel code avoids deep recursion and large local arrays: overflowing the stack corrupts memory or, with `CONFIG_VMAP_STACK` (Q3), faults. User-space threads get megabytes by default because their stacks are reserved address space filled in lazily by page faults (Q13).

</details>

**23. What makes a kernel patch reviewable?**

<details><summary>Answer</summary>

- One logical change per patch.
- Each patch builds and works alone, so **`git bisect`** (a binary search through history for the commit that broke something, Q52) stays useful.
- The commit message says *why*, not only what.
- Refactoring is in separate patches from behaviour changes.
- Tests are included (Chapter 20).

</details>

**24. How do you validate a kernel change against regressions?**

<details><summary>Answer</summary>

- **KUnit**: in-kernel unit tests for individual functions.
- **kselftest**: tests run from user space against the kernel's user-facing behaviour.
- **syzkaller**: a fuzzer that generates random sequences of system calls; essential for new interfaces.
- **Sanitizer builds**: **KASAN** finds out-of-bounds and use-after-free memory accesses, **KCSAN** finds data races (two CPUs touching the same memory without synchronisation), and **lockdep** checks that locks are always taken in a consistent order (D7).
- **A before/after benchmark** on a representative workload, with enough runs to see the noise (Q35).

Section 20.7.

</details>

**25. How do you carry product-specific kernel patches responsibly?**

<details><summary>Answer</summary>

"Upstream" means the official kernel maintained at kernel.org. Get what you can accepted there first, so you don't have to carry it. Keep the remaining private changes small and commented. Move them onto each new **long-term stable** release (Q53) on a schedule, and track every out-of-tree patch with an owner and a reason, so each one is either upstreamed or dropped eventually.

</details>

**26. Tell me about a hardware or firmware problem you diagnosed from software signals.**

<details><summary>Answer</summary>

Use your cross-boundary bug story (section 15.4): the symptom, the misleading first theory, the signal that broke the case, and the fix, with a number.

</details>

## Group C: posting keywords Group B missed

Storage, high-speed peripherals, thermal and regression statistics. More networking is in Group E.

### The concept

**27. What must happen before `fsync()` returns on a journaling filesystem?**

<details><summary>Answer</summary>

**What the pieces are.** `write()` only copies data into the OS's in-memory file cache; the OS writes it to storage later. **`fsync(fd)`** is the call that waits until the file is really on storage. A **journaling filesystem** first writes a description of each metadata change (new file size, which blocks hold the data) to a log called the **journal**, then applies it; after a crash, it replays complete journal entries and discards incomplete ones, so the filesystem's structure is never half-updated. Storage devices also have their own volatile **write cache**, which loses its contents on power loss.

**Any OS:** before `fsync` returns, the file's data must be on stable media, the metadata that points to it must be committed in the journal, and the drive's write cache must be flushed, so a power cut can't lose either. Data goes first, so committed metadata never points at blocks that hold garbage.

**In Linux (ext4, default `data=ordered` mode):**

1. The file's modified ("dirty") data pages are written to their final blocks.
2. **jbd2**, ext4's journaling layer, commits a transaction containing the metadata.
3. The commit block is written with a cache flush and **FUA** (force unit access: a write flag that tells the drive to put this write on stable media before reporting it done).
4. Only then does `fsync` return.

Sections 17.2–17.3.

</details>

**28. What is write amplification, and how does the OS reduce it?**

<details><summary>Answer</summary>

**What it is.** Flash memory can't overwrite data in place: a page can be written only after the whole **erase block** containing it (hundreds of KB to a few MB) has been erased, because erasing is done electrically on the whole block at once. So the drive writes updates to fresh pages elsewhere and marks the old copies invalid. When it needs a free block, it picks a partly used one, copies its still-valid pages out, then erases it. Those copies are writes the host never asked for.

**Write amplification** is the ratio of bytes the flash actually writes to bytes the host sent. The arithmetic: if a fraction *u* of the block being reclaimed is still valid, freeing it costs copying *u* of a block and gains only (1 − *u*) of a block of space for new data. So every (1 − *u*) of host data costs 1 block of flash writes: amplification ≈ 1 / (1 − *u*). At *u* = 0.75 that's 4: each host byte becomes four flash bytes. It matters because flash wears out after a limited number of erases, and the extra copying costs speed and energy.

**How the OS reduces it:**

- Write sequentially and in a log-structured way, so data written together becomes invalid together and whole blocks empty out, pushing *u* towards 0 (**f2fs**, the flash-friendly filesystem on many Android devices).
- Tell the drive which blocks are no longer used (**TRIM / discard**). Otherwise the drive still thinks a deleted file's pages are valid and copies them, raising *u*.
- Batch small writes.
- Keep swap and chatty logs off flash.

Section 17.4.

</details>

**29. Walk a received network packet up the stack.**

<details><summary>Answer</summary>

**Any OS:**

1. The driver has given the network card a **receive ring**: a circular list of empty buffers in RAM. The card writes each arriving frame into the next buffer by **DMA** (directly into RAM, without the CPU), then raises an interrupt.
2. At high packet rates, one interrupt per packet would leave the CPU doing nothing but entering and leaving interrupt handlers. So the driver turns the card's interrupt off and **polls** the ring, processing packets in batches until it's empty, then turns the interrupt back on.
3. Consecutive packets of the same connection are merged into one bigger packet to save per-packet work. The packet passes through the IP layer (routing) and TCP (ordering, acknowledgements), lands in the socket's receive queue, and the thread blocked in `recv()` is woken.

**In Linux:**

- **NAPI** is the interrupt-then-poll scheme: the driver's poll function runs in **softirq** context (deferred work the kernel runs right after interrupts) with a budget of packets per round, so one busy card can't hog the CPU.
- **GRO** (generic receive offload) is the merging step.
- **`sk_buff`** is the kernel's packet object (Q40).

It's the same idea as virtio's "disable notifications while polling" that you know from the VMM side. Chapter 19, sections 19.2–19.4.

</details>

**30. How does Wi-Fi save power on a device?**

<details><summary>Answer</summary>

The access point (the router) broadcasts a **beacon** about ten times a second. Every few beacons is a **DTIM** beacon (delivery traffic indication map), which says whether the access point is holding buffered traffic for a sleeping device. The device's radio sleeps between DTIM beacons, wakes to listen, and stays awake only if something is waiting. The saving comes from the radio receiver, which draws significant power whenever it's listening; sleeping most of each interval cuts that. The cost is latency for incoming traffic: a packet that arrives just after the device fell asleep waits up to one DTIM interval, because the access point holds it until it has announced it. **Wake-on-WLAN** goes further: the whole system suspends while the Wi-Fi chip itself filters packets and wakes the system only for ones that match a pattern (section 19.10).

</details>

**31. A device's DMA isn't cache-coherent. What must the driver do?**

<details><summary>Answer</summary>

**The problem.** The CPU reads and writes through its cache, so the newest copy of a buffer may sit in the cache and not yet in RAM. A device doing DMA reads and writes RAM directly. On many phone chips (SoCs) the device can't see the CPU's cache; the hardware doesn't keep the two consistent ("not cache-coherent"). So:

- **Before the device reads a buffer** the CPU filled, the CPU must **clean** the cache lines: write them back to RAM, or the device reads stale data.
- **Before the CPU reads a buffer** the device filled, the CPU must **invalidate** its cache lines: discard them, or it reads its old cached copy instead of the device's data.
- **While the device owns the buffer,** the CPU must not touch it, or a cache line may be written back over the device's data.

**In Linux (arm64 SoCs):** the **streaming DMA API** does this for drivers. `dma_map_single()` does the cache maintenance for a buffer and returns the address the device should use (which may go through the IOMMU). `dma_sync_single_for_cpu()` hands the buffer back to the CPU before it reads. `dma_alloc_coherent()` allocates memory that's mapped uncached instead, so no maintenance is needed, at the cost of slow CPU access. Section 9.5.

</details>

**32. How is thermal managed?**

<details><summary>Answer</summary>

**Any OS:** temperature sensors feed a control loop. Crossing a threshold, called a **trip point**, engages a **cooling action**: cap CPU or GPU frequency (less power, less heat), spin a fan, cut battery-charging current. On a fanless device the sustained power budget, not the peak clock speed, sets real performance: a phone can run flat out for seconds, not minutes.

**In Linux:** a **thermal zone** is one sensor plus its trip points; a **cooling device** is anything that can reduce heat (a CPU's frequency limit, a fan). A **governor** decides how hard to cool: `step_wise` steps through cooling levels one at a time as the temperature crosses trips, and `power_allocator` divides a total power budget among devices using a control loop. Section 7.3.

</details>

**33. Model inference is running and the UI stutters. What do you change?**

<details><summary>Answer</summary>

**Any OS:**

1. **Measure:** a scheduler trace (a record of which thread ran on which CPU, when) shows whether the UI thread was *runnable but waiting* for a CPU, or blocked on something.
2. **Give the UI more CPU share** and a fast core at a high enough frequency.
3. **Cap the inference's CPU share,** so it can't take every core.
4. **Check for priority inversion** (Q6) on locks the two share.

Avoid giving the UI a fixed real-time priority unless its work is bounded: a real-time thread with a bug can starve the whole system.

**In Linux:**

- A **cgroup** (control group) is a group of processes the kernel accounts and limits together. Put the UI in a cgroup with a higher CPU weight.
- **`uclamp.min`** is a floor on how busy the scheduler assumes the UI's threads are. Because the scheduler picks cores and frequencies from that estimate, a high floor steers the UI to a big core at a high frequency.
- **`cpu.max`** caps the inference cgroup at a CPU-time quota per period (for example 200 ms per 1,000 ms).
- **`SCHED_FIFO`** is the strict real-time policy: such a thread runs until it blocks. Don't give it to the UI unless its work is bounded.

Sections 6.8–6.10.

</details>

**34. You must change the layout of a struct in a binary interface (an ioctl, a shared ring). How?**

<details><summary>Answer</summary>

You don't change it: programs compiled against the old layout are already deployed. Instead:

- Add a new command, or have the struct carry its own `size` field, so the kernel can tell old and new versions apart and fill in defaults for missing fields.
- Reject non-zero values in unknown or reserved fields, so they can be given meaning later without old programs accidentally triggering it.
- Keep every old layout working.

KVM's capability checks (`KVM_CHECK_EXTENSION`) and versioned structs are the model you already know. Section 3.4.

</details>

**35. A benchmark shows a 3% regression. Is it real?**

<details><summary>Answer</summary>

1. **Pin what you can:** fixed CPU frequency, a cool device (thermal throttling, Q32, varies run to run), background services off.
2. **Run enough iterations** to see the run-to-run variance.
3. **Compare distributions** with a confidence interval (the range the true difference probably lies in), not two single averages.
4. **Repeat on a second unit,** since devices differ.

If the effect is smaller than the run-to-run noise, say so, rather than bisecting a ghost.

</details>

**36. The device leaks kernel memory over days. How do you find it?**

<details><summary>Answer</summary>

**Any OS:** the kernel's allocator keeps statistics per type of object. Trend them over days to find which type keeps growing. Then record the call stack that allocated each surviving object, and check the matching free paths, especially error paths (the "if this fails, undo" code that rarely runs and is rarely tested).

**In Linux:**

- `/proc/meminfo` shows system-wide memory use; `/proc/slabinfo` shows, per object cache (the kernel keeps one allocator cache per common object type), how many objects exist.
- **kmemleak** scans memory like a garbage collector for allocated objects that nothing points to any more, and reports their allocating stack.
- **page_owner** records the allocating stack of every page, for leaks of whole pages.

</details>

**37. A device hangs randomly after about three days.** (Reported.)

<details><summary>Answer</summary>

- **Make the hang visible:** lockup detectors (a CPU stuck without scheduling), a check for tasks blocked too long, a **watchdog** (a hardware timer that resets the device unless software resets the timer regularly) set to dump stacks just before it fires, and a log that survives the reboot.
- **Suspect time arithmetic.** A fixed-width counter overflows and wraps back to 0, so compute the wrap time of every counter from its width and rate, and see if one matches the time to failure:
  - 32-bit milliseconds: 2³² ms = 4,294,967,296 ms ÷ 86,400,000 ms per day ≈ 49.7 days.
  - The same counter treated as signed: 2³¹ ms ≈ 24.9 days.
  - 32-bit microseconds: 2³² µs ≈ 4,295 s ≈ 71.6 minutes.

  Code that compares times as `a > b` breaks at the wrap, because just after it the newer time is a small number and the older one is huge. The safe form subtracts and tests the sign, `(int32_t)(a - b) > 0`: unsigned subtraction wraps too, so the *difference* stays correct as long as the two times are less than half the range apart.
- **Also suspect** slow leaks (Q36) and counters that saturate (stop at their maximum and stop counting).

**In Linux:**

- The **soft/hard lockup detectors** and **`hung_task`** (which reports a task stuck in an uninterruptible wait for longer than a timeout, 120 s by default) are in section 5.8.
- **Watchdog pretimeout** is an early interrupt before the watchdog resets, used to dump state.
- **pstore** keeps the log (section 5.9).
- **`jiffies`** is the kernel's tick counter, incremented on every timer tick. Compare ticks with **`time_after()`**, a macro that does the wrap-safe subtraction. The kernel deliberately starts `jiffies` five minutes before its wrap point, so wrap bugs show up five minutes after every boot, in testing, instead of after weeks in the field.

</details>

**38. When is a sequence lock better than a reader-writer lock?**

<details><summary>Answer</summary>

**What it is.** A **sequence lock** (seqlock) protects a small piece of data with a counter. The writer increments the counter (making it odd), updates the data, and increments it again (even). A reader takes no lock: it reads the counter, copies the data, reads the counter again, and retries if the counter changed or was odd (a write was in progress).

**When it wins over a reader-writer lock:** reads are frequent and short, a reader can simply retry, and writers must never wait for readers. With a reader-writer lock, a stream of readers can delay a writer; with a seqlock the writer always goes first. Timekeeping is the classic user: the current time is read constantly and updated every tick.

**When it fails:** if readers follow pointers inside the data, a writer could free what they point to mid-read. A retry doesn't undo a crash.

**In Linux:** `seqlock_t` (section 2.6).

</details>

### In Linux

**40. What is an `sk_buff`?**

<details><summary>Answer</summary>

The kernel's packet object, one per packet. It holds metadata (which device, which protocol, timestamps) plus pointers into a separate data buffer. The buffer has spare room at the front (**headroom**), so each layer can add its header (TCP, then IP, then Ethernet on the way out) or strip it (on the way in) by moving a pointer, without copying the data. A **clone** shares the data buffer with the original (for example, when a packet is both sent and captured by `tcpdump`), so who may modify it and when it's freed are the rules that bugs break. Section 19.3.

</details>

**41. PCIe in two minutes, from a driver's view.**

<details><summary>Answer</summary>

**PCIe** is the high-speed bus that connects NVMe drives, Wi-Fi chips and GPUs.

1. **Enumeration:** at boot, the OS reads each device's **configuration space** (a small standard register block: vendor, device ID, capabilities) and assigns its **BARs** (base address registers: the windows of physical address space where the device's registers appear).
2. The driver maps the BARs into kernel addresses so it can read and write the device's registers.
3. It enables **bus mastering**, which allows the device to do DMA.
4. It sets up **MSI-X** interrupts: the device signals an interrupt by writing to a special address, with one vector per queue, each steerable to a different CPU.
5. It does DMA through the DMA API, which sets up **IOMMU** mappings so the device can only reach the buffers it's given.

You've seen all of this from the other side when emulating a virtio-pci device. Link power states (**ASPM**, active-state power management, especially the L1 substates) save power while the link is idle and add exit latency when traffic resumes, a classic source of mysterious stalls. Section 9.6.

</details>

**42. USB on a device: what do you need to know?**

<details><summary>Answer</summary>

- **xHCI** is the standard USB host controller; its driver runs the bus. **Class drivers** above it handle each kind of device (keyboards, storage, audio).
- **Autosuspend:** idle USB devices are powered down through **runtime PM** (the framework that suspends individual devices when unused).
- **Gadget mode:** when the device itself is the USB peripheral plugged into a computer (for example, for a debug link or file transfer), it runs "gadget" drivers instead of host drivers.

Bugs cluster around suspend/resume and unplugging a device while I/O is in flight. Section 9.6.

</details>

**43. Who pays for a buffer shared through `dma-buf`, and when is it freed?**

<details><summary>Answer</summary>

**`dma-buf`** is Linux's way to share one buffer between drivers and processes without copying: the buffer is represented as a file descriptor that can be passed around (camera → GPU → display, for each video frame). It's freed when the last reference drops, and every importing driver and every open fd holds one. Accounting is the weak spot: a buffer allocated by one process and held by another is easy to lose track of, so device platforms track dma-buf usage per process separately from normal memory statistics.

</details>

**44. How do you send a patch upstream?**

<details><summary>Answer</summary>

1. Find the maintainers and mailing lists with `scripts/get_maintainer.pl`.
2. Run `checkpatch.pl` (the kernel's style and common-mistake checker).
3. Write a commit message that explains why.
4. Split the series so each patch builds alone, and add a cover letter (an introductory email for the series).
5. Send with `git send-email` or `b4` (a tool that automates kernel patch submission).
6. For v2, list what changed below the `---` line (the part reviewers read but git drops), and answer every review comment with a change or a reason.

Chapter 20, sections 20.5–20.6.

</details>

**45. What do `READ_ONCE()` and `WRITE_ONCE()` do, and not do?**

<details><summary>Answer</summary>

**What they do.** They force the compiler to emit exactly one load or store of the full width, like a `volatile` access. Without them, the compiler may legally split ("tear") a 64-bit write into two halves, merge two writes, re-read a variable it already loaded, or keep a value in a register instead of re-reading it in a loop. Any of those breaks code that another CPU is reading concurrently.

**What they don't do.** They don't order the access against *other* memory accesses as seen by other CPUs. On arm64, the CPU itself can make stores visible to other cores in a different order. For "write the data, then publish the flag", you need acquire/release operations or barriers (D5; section 2.10).

</details>

## Group D: find the bug (kernel code review)

Each snippet is a pattern that ships in real bugs, and together they test the Kernel posting's "concurrency, synchronization, memory ownership, and resource lifetimes." Say what's wrong, why, and the fix, out loud; how you look matters as much as what you find. The corrected versions are compile-checked in `code/kernel/review_fixes.c`.

**The bug classes first (any OS).** Every snippet is one of these. Name the class before the Linux detail.

| Snippet | Bug class | The rule |
| --- | --- | --- |
| D1 | Waiting while holding a lock whose waiters spin | Allocate or wait before taking the lock |
| D2 | Trusting user memory; reading it twice | Copy in once, validate the copy, use only the copy |
| D3 | Taking a reference after the lookup's protection ends | Take it while still protected, and only if the object isn't already dying |
| D4 | Enabling an interrupt before its handler's data is ready | Set everything up, then turn on the interrupt last |
| D5 | Publishing data without ordering | Write the data, then release-store the index; acquire-load before reading |
| D6 | Deferred work outliving its object | Stop timers and queued work before the final free |
| D7 | Two locks taken in opposite orders | One global lock order |
| D8 | Ignoring the caller's buffer size | Bound every copy by the caller's length and your own buffer |

**The Linux names in the snippets, explained once.**

- **`kmalloc(size, flags)`** is the kernel's `malloc`. **`GFP_KERNEL`** is the usual flag: "you may sleep to free up memory if none is available". **`GFP_ATOMIC`** means "don't sleep; fail instead", for code that can't sleep.
- **`kref`** is a reference count embedded in an object, with a release function called when it reaches zero. `kref_get()` adds a reference; `kref_put()` drops one.
- **`rcu_read_lock()` / `rcu_read_unlock()`** mark an RCU read section: while inside it, objects reached through RCU-protected pointers won't be freed (section 2.8). **`kfree_rcu()`** frees an object only after every such section that might see it has ended.
- **`idr_find()`** looks up an object by an integer ID in an **IDR**, the kernel's ID-to-pointer map.
- **`platform_get_irq()`** returns the interrupt number the board description assigns to a device; **`request_irq()`** installs the handler for it, after which the handler can run at any moment.
- **`devm_*` functions** ("device-managed") allocate a resource that the kernel frees automatically when the driver detaches, so error paths don't need manual cleanup.
- **`smp_store_release()` / `smp_load_acquire()`** are ordered memory accesses: a release store makes all earlier writes visible before itself; an acquire load makes all later reads happen after itself (section 2.10).
- **`schedule_work()`** queues a function to run later on a kernel worker thread; **`mod_timer()`** arms a timer to call a function later. **`cancel_work_sync()`** and **`timer_shutdown_sync()`** stop queued work or a timer and wait for one that is already running to finish.

**D1.** The code adds a newly allocated buffer to a device's pending list, under the device's spinlock.

```c
spin_lock(&dev->lock);
buf = kmalloc(len, GFP_KERNEL);
if (!buf) { spin_unlock(&dev->lock); return -ENOMEM; }
list_add(&buf->node, &dev->pending);
spin_unlock(&dev->lock);
```

<details><summary>Bug and fix</summary>

**Bug:** `GFP_KERNEL` may sleep to reclaim memory, and sleeping while holding a spinlock can deadlock (Q15). The kernel's debug checks (`might_sleep()`, lockdep) report "BUG: sleeping function called from invalid context."

**Fix:** allocate before taking the lock; take the lock only to link the buffer in. Use `GFP_ATOMIC` only if the allocation truly must happen where sleeping is impossible, and then handle failure, because atomic allocations can't wait for memory to be freed and fail more often.

</details>

**D2.** An **ioctl** handler (a driver's catch-all "device-specific command" entry point, called when a program runs `ioctl(fd, cmd, arg)`) receives a pointer to a request struct in user memory. The struct holds a count and a pointer to an array of items, also in user memory.

```c
struct req { u32 count; struct item __user *items; };

static long foo_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct req __user *u = (void __user *)arg;
	struct req r;
	struct item *items;

	if (copy_from_user(&r, u, sizeof(r)))
		return -EFAULT;
	if (r.count > MAX_ITEMS)
		return -EINVAL;
	items = kmalloc(r.count * sizeof(*items), GFP_KERNEL);
	if (!items)
		return -ENOMEM;
	if (copy_from_user(items, r.items, u->count * sizeof(*items))) {
		kfree(items);
		return -EFAULT;
	}
	...
```

<details><summary>Bug and fix</summary>

**Bugs:**

1. `u->count` dereferences a user pointer directly, instead of through `copy_from_user()`. If the address is bad, the kernel crashes. On modern CPUs it faults anyway: **PAN** (Arm) and **SMAP** (x86) are CPU features that block the kernel from touching user memory except inside the sanctioned copy routines.
2. It's also a **double fetch**: the kernel checked `r.count`, but then reads `count` again from user memory. Another thread can raise it in between, so the second copy writes past the end of the buffer sized for the checked value.
3. `r.count * sizeof(*items)` can overflow and allocate a tiny buffer if `MAX_ITEMS` is ever raised.

**Fix:** use the validated `r.count` everywhere. Let `memdup_array_user(r.items, r.count, sizeof(*items))` allocate and copy with an overflow check (or use `kmalloc_array()`, which checks the multiplication, then `copy_from_user()`). The rule: copy user data into the kernel once, validate the copy, use only the copy.

</details>

**D3.** A lookup function finds an object by ID and returns it with a reference taken, so the caller can use it safely. Objects can be removed and freed concurrently.

```c
struct obj *obj_lookup(u32 id)
{
	struct obj *o;

	rcu_read_lock();
	o = idr_find(&objs, id);
	rcu_read_unlock();
	if (o)
		kref_get(&o->ref);
	return o;
}
```

<details><summary>Bug and fix</summary>

**Bug:** the reference is taken *after* leaving the RCU read section. Between `rcu_read_unlock()` and `kref_get()`, another CPU can drop the last reference and free the object, so `kref_get()` writes into freed memory: use-after-free. Even inside the section, a plain `kref_get()` is wrong: the count may already be zero with the release function running, and incrementing it "revives" an object that is about to be freed.

```mermaid
sequenceDiagram
    participant A as CPU 0: obj_lookup(7)
    participant O as object 7 (refs = 1)
    participant B as CPU 1: last user
    A->>O: idr_find finds it (inside RCU section)
    A->>A: rcu_read_unlock()
    B->>O: kref_put: refs 1 → 0, release, kfree
    A->>O: kref_get: writes into freed memory
    Note over A,O: use-after-free: the window is between unlock and get
```

*Figure 14.2: the RCU read section is what keeps the object's memory valid. Once CPU 0 leaves it, nothing stops CPU 1 from freeing the object before CPU 0 has its own reference.*

**Fix:** inside `rcu_read_lock()`, write `if (o && !kref_get_unless_zero(&o->ref)) o = NULL;`. **`kref_get_unless_zero()`** increments only if the count isn't already zero, and reports whether it succeeded. On the release side, remove the object from the IDR (under its lock) first, then free it with `kfree_rcu()`, so readers that found it under RCU never touch freed memory (section 2.9).

</details>

**D4.** A **probe** function (what the kernel calls when it matches a driver to a device, to set the device up) allocates driver state, gets the device's clock, installs an interrupt handler, and maps the device's registers.

```c
static int foo_probe(struct platform_device *pdev)
{
	struct foo *f;
	int irq = platform_get_irq(pdev, 0), ret;

	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->clk = clk_get(&pdev->dev, NULL);
	if (IS_ERR(f->clk))
		return PTR_ERR(f->clk);
	ret = request_irq(irq, foo_irq, IRQF_SHARED, "foo", f);
	if (ret)
		goto err_clk;
	f->regs = devm_platform_ioremap_resource(pdev, 0);
	...
```

<details><summary>Bug and fix</summary>

**Bugs:**

1. `f` leaks when `clk_get()` fails: the function returns without freeing it.
2. The interrupt is requested before `f->regs` is set. `IRQF_SHARED` means the interrupt line is shared with other devices, so the handler can be called the instant it's installed, and it dereferences a NULL `regs`.
3. `platform_get_irq()` can return a negative error code, which is never checked.

**Fix:** check `irq < 0`. Use `devm_kzalloc()`, `devm_clk_get()` and `devm_request_irq()` so cleanup on failure is automatic. Map `regs` and store the driver data first, and request the interrupt **last**, once everything the handler touches is ready.

**The subtle part to say out loud:** with `devm_request_irq()`, the interrupt is freed only after the driver's `remove()` function returns, so the handler can still run during `remove()`. `remove()` must therefore silence the device's interrupts first.

</details>

**D5.** A single-producer, single-consumer ring (section 11.1): CPU 0 writes a value into the next slot and advances `head`; CPU 1 waits for `head` to move, then reads the slot.

```c
/* producer, CPU 0 */                 /* consumer, CPU 1 */
ring->buf[head & mask] = val;         while (ring->head == tail) cpu_relax();
ring->head = head + 1;                v = ring->buf[tail & mask];
```

<details><summary>Bug and fix</summary>

**Bug:** nothing orders the two stores, or the two loads. An arm64 CPU may make the new `head` visible to CPU 1 before the slot's contents, so the consumer sees the new `head` and reads a stale slot. The compiler may also reorder, merge or cache the plain accesses.

**Fix:** `smp_store_release(&ring->head, head + 1)` in the producer, so the slot write is visible before the new `head`. `smp_load_acquire(&ring->head)` in the consumer, so the slot read happens after it has seen the new `head`. If the consumer is a *device* reading a DMA descriptor, use `dma_wmb()` (a barrier ordering writes to DMA memory) before setting the descriptor's ownership bit, and `writel()` (an ordered register write) rather than `writel_relaxed()` for the doorbell. It's the same ordering a virtio ring needs between writing a descriptor and publishing the available index.

</details>

**D6.** An object's release function frees it when the last reference drops. Elsewhere, the object queues work and arms a timer that use it.

```c
static void foo_release(struct kref *ref)
{
	struct foo *f = container_of(ref, struct foo, ref);
	kfree(f);
}
/* elsewhere: schedule_work(&f->work);  mod_timer(&f->timer, ...); */
```

<details><summary>Bug and fix</summary>

**Bug:** a queued work item or armed timer can still run after the last reference is dropped and `f` is freed, and both use `f`: use-after-free. The reference count counts users that hold a reference, but the work item and timer don't hold one.

**Fix:** in teardown, first stop anything from arming them again, then call `cancel_work_sync(&f->work)` and `timer_shutdown_sync(&f->timer)` **before** the final put. (`timer_shutdown_sync()` exists since Linux 6.2 and also refuses later re-arming; on older kernels use `del_timer_sync()`.) Alternatively, have the work item hold its own reference and drop it when it finishes. `cancel_work_sync()` must not be called from the work item itself (it would wait for itself) or from code that can't sleep.

</details>

**D7.** Two code paths each need both the configuration lock and the I/O lock.

```c
/* path 1 */                        /* path 2 */
mutex_lock(&dev->cfg_lock);         mutex_lock(&dev->io_lock);
mutex_lock(&dev->io_lock);          mutex_lock(&dev->cfg_lock);
```

<details><summary>Bug and fix</summary>

**Bug:** an **ABBA deadlock**. If path 1 takes `cfg_lock` and path 2 takes `io_lock` at the same time, each then waits forever for the lock the other holds.

**Fix:** define one global order (say, always `cfg_lock` before `io_lock`), document it next to the lock declarations, and take the locks in that order everywhere. **Lockdep**, the kernel's lock-order checker, records every order in which locks are taken and reports an inversion the first time both orders are seen, even if no deadlock actually happened. That's why kernel tests run with lockdep on (section 2.11).

</details>

**D8.** A character device's `read` handler returns the device's name as text. The kernel passes it the user's buffer, the buffer's length `len`, and the file offset `*off`.

```c
static ssize_t foo_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	struct foo *dev = f->private_data;
	char kbuf[64];
	int n = snprintf(kbuf, sizeof(kbuf), "%s\n", dev->name);

	return copy_to_user(ubuf, kbuf, n) ? -EFAULT : n;
}
```

<details><summary>Bug and fix</summary>

**Bugs:**

1. It ignores `len` and `*off`. It can write past the end of the user's buffer, and it returns the same text on every call, so a program like `cat` that reads until it gets 0 bytes (end of file) never stops.
2. `snprintf()` returns the length it *would* have written, not what it did. If `name` is longer than 62 characters, `n` exceeds 64 and `copy_to_user()` copies past the end of `kbuf`, leaking kernel stack contents to user space.

**Fix:** `n = scnprintf(...)` (returns the bytes actually written), then `return simple_read_from_buffer(ubuf, len, off, kbuf, n);`, a helper that copies the part of `kbuf` starting at `*off`, bounded by `len`, advances `*off`, and returns 0 at the end.

</details>

## Group E: networking and kernel workflow

Both postings list networking among the subsystems, and the Kernel role expects upstream-style work. Chapter 19 teaches the network stack and Chapter 20 the kernel development workflow; Q23–Q25, Q29, Q40 and Q44 above belong here too.

### The concept

**48. Walk a sent packet down the stack.**

<details><summary>Answer</summary>

1. `send()` copies the data into the socket's **send buffer** in the kernel. If that buffer is full, the caller blocks (or, in non-blocking mode, gets `EAGAIN`, "try again"). That's how **backpressure** (a slow consumer slowing down the producer) reaches the application.
2. TCP cuts the stream into **segments** sized to fit the network path, adds its header, and keeps each segment until the receiver acknowledges it, so it can retransmit if it's lost.
3. IP adds its header, looks up the route, and picks the output interface. A **queueing discipline** (the per-interface queue that decides which packet goes next and how fast) orders and paces packets.
4. The driver places the packet in the network card's **transmit ring** and writes a **doorbell** register to tell the card. The card fetches it by DMA and sends it.
5. A transmit-complete interrupt (or a poll) lets the driver free the buffer.

**In Linux:** the queueing discipline is a **qdisc**. Large sends travel down the stack as one big buffer and are cut into segments as late as possible, ideally by the network card itself: **GSO** (generic segmentation offload, done in software just before the driver) and **TSO** (TCP segmentation offload, done in hardware). The same `sk_buff` (Q40) carries the data from socket to driver. Sections 19.4 and 19.6.

</details>

**49. Packets arrive faster than one CPU can process them. How does the OS spread the work?**

<details><summary>Answer</summary>

A **flow** is one connection, identified by its source and destination addresses and ports. Hash those to pick a CPU. Then one flow always lands on the same CPU (so its packets stay in order, and its state stays in that CPU's cache), while different flows spread across CPUs.

- A **multi-queue** network card does this in hardware: one receive queue and interrupt per CPU.
- On a single-queue card, the OS can do it in software after the interrupt, at the cost of an **inter-processor interrupt** (one CPU poking another to hand it work).
- Better still, steer each flow to the CPU where the thread reading that socket runs, so the data is already in the right cache.

**In Linux:** **RSS** (receive side scaling) is the hardware version; **RPS** (receive packet steering) the software version; **RFS** (receive flow steering) steers to the reading thread's CPU; **XPS** (transmit packet steering) chooses transmit queues per CPU ([scaling](https://docs.kernel.org/networking/scaling.html); section 19.5).

</details>

**50. A device uploads a large file and every other connection's latency jumps to seconds. Why, and what does the OS do?**

<details><summary>Answer</summary>

**Bufferbloat.** Every queue along the path (the OS's queueing discipline, the driver's transmit ring, the Wi-Fi chip's firmware) fills with the bulk upload's packets. A small packet, such as a video call's audio or a DNS lookup, joins the back of those queues and waits behind seconds' worth of upload. Big buffers were meant to avoid drops but end up adding delay.

The fix is to keep queues short where you control them, and to schedule fairly between flows:

- Limit how many bytes sit in the driver's ring, so the backlog stays in the OS queue, where it can be managed.
- Use a queue manager that keeps a separate queue per flow (so small flows don't wait behind big ones) and drops or marks packets when queueing delay grows (so the sender slows down).

**In Linux:** **BQL** (byte queue limits) caps the bytes queued in the driver ring. **fq_codel** is a qdisc that combines fair queueing per flow with CoDel, a policy that drops packets when they've waited too long (section 19.6).

</details>

**51. Where can you filter or redirect packets in the kernel, and what does each point cost?**

<details><summary>Answer</summary>

The earlier the hook, the cheaper the drop, and the less you know about the packet:

- **In the driver,** before the OS has built its packet object: a drop costs almost nothing, but you see raw bytes only.
- **In the IP layer:** headers are parsed, and the kernel knows which connection the packet belongs to.
- **At the socket:** you know which process owns it.

**In Linux:**

- **eBPF** lets you load small verified programs into the kernel and attach them to hooks (section 5.5).
- **XDP** (express data path) runs an eBPF program in the driver's receive path, before an `sk_buff` is allocated, when the driver supports it natively.
- **tc eBPF** attaches a program at the traffic-control layer, just above the driver, with an `sk_buff` available.
- **netfilter** (configured with **nftables**) is the IP-layer framework for firewalling, **NAT** (rewriting addresses) and **connection tracking** (remembering each connection's state).
- **Socket filters** and **cgroup eBPF** hooks act per socket or per group of processes.

Section 19.8.

</details>

### In Linux

**52. A kernel update breaks boot on the device. How do you find the commit?**

<details><summary>Answer</summary>

**`git bisect`** is a binary search through history: you mark a known good and a known bad version, git checks out the commit in the middle, you test it and say good or bad, and it halves the range again. Each test halves the candidates, so n commits take about log₂(n) tests: 4,000 commits need 12 builds, because 2¹² = 4,096.

1. First confirm the failure reproduces reliably. A flaky test bisects to noise.
2. Use the same kernel config for every build.
3. Script the pass/fail test and let `git bisect run` drive it.
4. Mark commits that don't build with `git bisect skip`.
5. Read the culprit commit, confirm by reverting it on top of the bad version, and report it to the author and mailing list with the bisect log.

Section 20.8.

</details>

**53. What are the stable and longterm kernels, and what does a device team ship?**

<details><summary>Answer</summary>

- **Mainline** is the main kernel line; a new release comes out every 9–10 weeks, because each cycle is a two-week merge window for new features followed by about seven or eight weeks of release candidates that only take fixes (section 20.2).
- **Stable** releases backport fixes to an existing release. A fix must be in mainline first (or have an equivalent there) and is tagged `Cc: stable@vger.kernel.org` ([stable rules](https://docs.kernel.org/process/stable-kernel-rules.html)).
- About one release a year becomes **longterm** (LTS), with a projected two years of fixes that industry interest can extend ([kernel.org](https://www.kernel.org/category/releases.html)).

A device ships an LTS plus its own patches and rebases on a schedule. Android goes further: one **Generic Kernel Image** (GKI) per LTS and CPU architecture, built from the Android Common Kernel. Chip-specific and board-specific code lives in vendor modules that bind to a stable **KMI** (kernel module interface: a fixed set of kernel functions modules may use), so the core kernel can be updated on its own ([GKI](https://source.android.com/docs/core/architecture/kernel/generic-kernel-image); section 20.3).

</details>

**54. What do `Fixes:`, `Cc: stable` and `Signed-off-by:` tags mean on a patch?**

<details><summary>Answer</summary>

These are lines at the end of a commit message:

- **`Fixes: <at least 12 hex digits of the SHA> ("subject")`** names the commit that introduced the bug, so maintainers and the stable tooling know where to backport.
- **`Cc: stable@vger.kernel.org`** in the sign-off area asks for a stable backport; `Fixes:` alone doesn't.
- **`Signed-off-by:`** certifies the **Developer's Certificate of Origin**: you have the right to submit the code under its license ([submitting patches](https://docs.kernel.org/process/submitting-patches.html)).

</details>

**55. Your change makes an old user-space program misbehave, but the new behaviour is "more correct". What happens?**

<details><summary>Answer</summary>

The change is reverted or reworked. The kernel's "no regressions" rule says a kernel update must not break user space, and any behaviour programs rely on counts as **ABI** (the binary interface programs are built against), whether or not it was documented ([handling regressions](https://docs.kernel.org/process/handling-regressions.html)). Add the new behaviour behind a new flag, command or file instead (Q34, section 3.4).

</details>
