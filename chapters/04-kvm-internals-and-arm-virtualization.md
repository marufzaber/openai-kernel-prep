# Chapter 4: KVM internals and Arm virtualization

> **Why it matters:** the Linux Kernel posting lists virtualization, and it is your strongest area. Expect the deep-dive round to go one layer below the ioctls you already call: how any hypervisor fakes a CPU, memory and devices for a guest OS, what the Linux kernel does while your vCPU thread sits inside `KVM_RUN`, how a guest's first touch of a memory page gets resolved, and how Android phones run a VM that even the phone's own Linux kernel can't read.

## At a glance

A **virtual machine (VM)** is a whole computer imitated in software well enough that an unmodified operating system runs on it. The OS running inside the VM is the **guest**. The real machine's OS is the **host**. The software that creates the illusion is the **hypervisor**, and it has to imitate three things: the CPU, memory and devices.

**Faking the CPU.** Most instructions a guest runs (adds, loads, branches) are harmless, so the hypervisor lets them run directly on the real CPU at full speed. A few instructions would change the whole real machine, for example "turn off interrupts" or "switch to a different page table". Modern CPUs have a special **guest mode** for this: the hypervisor gives the CPU a list of such operations, and when the guest tries one, the CPU stops the guest and jumps into the hypervisor. That jump is a **VM exit**. The hypervisor applies the operation to the guest's pretend machine, then resumes the guest, which is a **VM entry**. One exit-and-entry round trip costs roughly a microsecond, because the CPU has to save the guest's registers, load the hypervisor's, run the handling code and then do it all in reverse. A microsecond is a few thousand instructions the guest didn't get to run, so a fast VM is one that exits rarely.

**Faking memory.** The guest OS believes it owns physical RAM starting at address 0. In reality that "guest RAM" is an ordinary buffer in a host process. So the CPU translates every guest memory address twice: first through the guest's own page tables (the per-process maps every OS keeps), then through a second table the hypervisor owns, which says where each guest page really lives. The hypervisor fills that second table only when the guest first touches a page, because a guest given 4 GB often uses far less and there is no reason to spend real RAM on pages nobody touches. The same trick lets the host take a page back later: it removes the entry, and if the guest touches the page again, the CPU stops and asks the hypervisor to supply it again.

**Faking devices.** A guest drives a device by reading and writing special addresses. The hypervisor can imitate a real device, which is slow because there is no real device behind those addresses, so every single access has to exit to the hypervisor to be imitated. It can offer a device designed for VMs that passes whole batches of work through shared-memory queues (**virtio**), which is fast because one notification covers many requests. Or it can hand a real device straight to the guest, which is fastest but needs extra hardware: the device reads and writes memory by itself, so something must stop it from touching memory outside that guest.

**In Linux**, the hypervisor is **KVM**, a part of the Linux kernel. Your VMM (the user-space program, such as QEMU or crosvm, that sets up the VM and imitates its devices) talks to KVM through ioctls. A virtual CPU (**vCPU**) is just one of your VMM's threads, blocked inside `ioctl(KVM_RUN)`. This way KVM needs no scheduler of its own: Linux already knows how to share CPUs between threads, so it shares them between vCPUs too. Inside that call the kernel loops: enter the guest, take an exit, handle it, enter again. It returns to your VMM only when it meets an exit it can't handle itself, such as the guest touching a device that only your VMM imitates, because each return to user space and back costs extra time. Guest RAM is memory your VMM `mmap`ed. When the guest touches a page for the first time, KVM uses the host's normal page-fault code to get a real page and then records it in the second table.

**On Arm phones**, the CPU has four privilege levels called **exception levels**: EL0 for apps, EL1 for an OS kernel, EL2 for a hypervisor and EL3 for firmware. Android's **pKVM** ("protected KVM") puts a small hypervisor at EL2 that does not trust the Android Linux kernel. Because EL2 is more privileged than the kernel at EL1 and owns the memory mappings, even a hacked Android kernel can't read a protected VM's memory.

### Key terms

- **Host / guest** — the host is the real OS on the machine (here, Linux). The guest is the OS running inside a VM.
- **Hypervisor** — the software that runs VMs: it decides which guest runs on the CPU and catches the guest's attempts to touch the real machine.
- **VMM (virtual machine monitor)** — in this chapter, the user-space process (QEMU, crosvm, Firecracker) that creates a VM through KVM, loads its firmware and imitates its devices.
- **vCPU (virtual CPU)** — one CPU of the guest. In KVM it is a host thread that calls `ioctl(KVM_RUN)` in a loop.
- **Privileged / sensitive instruction** — an instruction that reads or changes machine-wide state (interrupts, page tables, timers). A guest must not run it on the real machine unchecked.
- **Trap** — the CPU stopping a program mid-instruction and jumping to more privileged code to deal with what it tried to do.
- **VM exit / VM entry** — a trap out of the guest into the hypervisor, and the return into the guest. Each round trip costs roughly a microsecond.
- **Page table / TLB** — a page table is the tree of tables that maps a program's virtual addresses to physical RAM in 4 KB pages. The TLB is the CPU's small cache of recent translations, so most accesses don't need to read the tables (Chapter 1).
- **Two-stage translation** — the CPU translates a guest address through the guest's page table (stage 1) and then through the hypervisor's table (stage 2).
- **GVA / GPA / HPA** — guest-virtual address (what guest programs use), guest-physical address (what the guest kernel thinks is RAM; Arm calls it IPA) and host-physical address (real RAM).
- **Stage-2 fault** — the VM exit that happens when the guest touches a guest-physical page that the hypervisor's table doesn't map yet.
- **Memslot** — a KVM record saying "guest-physical range X is backed by this range of the VMM's memory". You create one with `KVM_SET_USER_MEMORY_REGION`.
- **MMIO (memory-mapped I/O)** — talking to a device by loading from and storing to special physical addresses that belong to the device rather than to RAM.
- **DMA (direct memory access)** — a device reading or writing RAM by itself, without the CPU copying the data.
- **IOMMU** — a translation unit between devices and RAM, like a page table for DMA. It limits which memory each device can reach. Arm's is called the SMMU.
- **virtio** — a standard family of devices designed for VMs: guest and host exchange requests through rings in shared memory instead of imitating real hardware registers.
- **eventfd / ioeventfd / irqfd** — an eventfd is a kernel counter that one thread writes to wake another. An ioeventfd turns a guest write to a chosen address into an eventfd signal; an irqfd turns an eventfd write into an interrupt for the guest.
- **vhost** — a virtio device backend that runs as a kernel worker thread instead of in the VMM, so packets don't pass through user space.
- **Exception level (EL0–EL3)** — Arm's name for CPU privilege levels: EL0 apps, EL1 OS kernel, EL2 hypervisor, EL3 secure firmware.
- **VHE / nVHE** — two ways to run KVM on Arm: with VHE the whole host kernel runs at EL2 (fast); with nVHE the host kernel stays at EL1 and only a small KVM piece runs at EL2.
- **pKVM / protected VM** — Android's KVM mode in which the small EL2 hypervisor doesn't trust the host kernel, so a protected VM's memory can't be read by the host.
- **Confidential VM** — any VM whose memory and state are hidden from the host OS, enforced by hardware or by a small trusted hypervisor (pKVM on Arm phones, AMD SEV-SNP and Intel TDX on x86 servers).

![Figure 4.1: the layers of a KVM virtual machine](../figures/fig-4-1-kvm-stack.svg)

*Figure 4.1: the whole chapter in one picture. Your VMM and its vCPU threads are ordinary host processes; KVM sits in the host kernel; the guest runs directly on the CPU in guest mode, and the second-stage table decides which real RAM it can see.*

## 4.1 What a hypervisor does

### The concept

**What it is.** A **hypervisor** (also called a virtual machine monitor) is software that runs several operating systems on one machine at the same time, each believing it owns the whole computer.

**Why it exists.** One phone or server can then run isolated workloads that each need their own kernel: an untrusted app in a sealed-off VM, a Linux environment on Android, many customers' servers on one cloud machine. If one guest crashes or is compromised, the others and the host keep running.

The hypervisor must imitate three things:

- **The CPU.** Instructions that touch machine-wide state must affect the *virtual* machine, not the real one. Examples are masking interrupts, setting the page-table base register (the CPU register that says where the current page table lives) and programming a timer.
- **Memory.** Each guest believes its RAM starts at address 0 and belongs to it alone.
- **Devices.** Disks, network cards (NICs) and interrupt controllers, which the guest drives with ordinary loads and stores to device addresses (MMIO).

**The problem: privilege.** A CPU runs code at different **privilege levels**. Ordinary programs run at the lowest level, where the CPU refuses to run privileged instructions. The OS kernel runs at a higher level, where everything is allowed. A guest kernel expects to run at that higher level. If the hypervisor simply let it, the guest kernel could switch the real page table or turn off the real interrupts and take over the machine.

**Trap-and-emulate** is the classic answer.

1. The hypervisor runs the guest kernel at a lower privilege level than it expects ("deprivileged"), directly on the CPU. Ordinary instructions run at full speed.
2. The guest kernel executes a **sensitive instruction**, one that reads or changes machine-wide state. Example: it writes the page-table base register to switch to another process's page table.
3. Because the guest is deprivileged, the CPU refuses and **traps**: it stops the guest before the instruction completes and jumps into the hypervisor, recording which instruction it was.
4. The hypervisor **emulates** the instruction: it doesn't touch the real register, it records "this guest's page-table base is now X" in its saved copy of the guest's CPU state.
5. The hypervisor resumes the guest at the next instruction. The guest can't tell the difference.

```mermaid
sequenceDiagram
  participant G as Guest kernel (deprivileged)
  participant CPU as CPU
  participant H as Hypervisor
  G->>CPU: ordinary instructions run natively
  G->>CPU: sensitive instruction (e.g. write page-table base)
  CPU->>H: trap (VM exit) with the reason
  Note over H: apply the effect to the<br/>guest's saved CPU state
  H->>CPU: resume guest (VM entry)
  CPU->>G: continue after the instruction
```

*Figure 4.2: trap-and-emulate. The guest runs natively until it touches shared state; only then does the hypervisor step in.*

**When it fails.** Trap-and-emulate works only if *every* sensitive instruction traps when run deprivileged. This requirement is known as the **Popek–Goldberg condition**. Classic x86 broke it: some instructions (for example `POPF`, which restores the flags register including the interrupt-enable bit) silently behaved differently at low privilege instead of trapping. The guest kernel then ran with wrong state and nobody noticed. That gap is why four approaches exist:

| Approach | How sensitive operations are caught | Cost | Example |
| --- | --- | --- | --- |
| Trap-and-emulate | Guest runs deprivileged; the CPU traps | Fine if traps are rare | Classic mainframes |
| Binary translation | Hypervisor rewrites the guest kernel's code on the fly, replacing problem instructions with calls into itself | Complex, translation overhead | Early VMware on x86 |
| Paravirtualization | The guest OS is modified to call the hypervisor directly (a **hypercall**, the VM version of a system call) | Needs a modified guest | Xen PV, virtio drivers |
| Hardware-assisted | The CPU has a guest mode and a configurable list of what traps | Exits cost roughly a microsecond | KVM, Hyper-V, Apple's Hypervisor.framework |

**Hardware-assisted virtualization** is what everything uses today, because it removes the Popek–Goldberg problem at the source. The CPU gains a **guest mode** with its own full set of privilege levels, so the guest kernel really runs at kernel privilege and instructions like `POPF` behave correctly. Kernel privilege inside guest mode is still safe, because the CPU checks every operation against a list the hypervisor wrote. The hypervisor tells the CPU which events should leave guest mode. Such a trap out is a **VM exit**, and resuming the guest is a **VM entry**. Memory gets a second hardware translation stage (section 4.4).

**What it costs.** Each exit saves the guest's registers, runs hypervisor code and restores them: roughly a microsecond, often more because caches and branch predictors get disturbed. A guest that exits 100 000 times a second loses about 100 000 × 1 µs = 0.1 s of every second, roughly 10% of a CPU, to exits. You'd notice it as high CPU use on the host with little guest progress, and you'd count exits by reason with `perf kvm stat` (section 4.3).

**Type 1 vs. type 2** ("bare-metal" hypervisor vs. one hosted inside an OS) is mostly a historical label now. Hyper-V is type 1, with Windows itself running in a privileged "root partition". KVM turns the Linux kernel itself into the hypervisor. macOS's Hypervisor.framework gives user-space VMMs a create-VM, map-memory, run-vCPU-until-exit API much like KVM's.

### In Linux

**KVM** (Kernel-based Virtual Machine) is the part of the Linux kernel that uses hardware-assisted virtualization. Each CPU family calls its guest mode something different:

- **Intel VMX** (Virtual Machine Extensions): the guest runs in "VMX non-root mode". The hypervisor keeps the guest's state and its list of what-should-exit in an in-memory structure called the **VMCS** (Virtual Machine Control Structure).
- **AMD SVM** (Secure Virtual Machine): the same idea with a structure called the VMCB.
- **Arm**: the guest runs at the normal app and kernel levels (EL0 and EL1), and the hypervisor runs one level above at **EL2** (Arm's hypervisor privilege level; section 4.6 explains all four levels). The list of what should exit is a set of bits in a register, `HCR_EL2` (the Hypervisor Configuration Register). Each bit says "trap this kind of guest operation to EL2", for example "trap guest accesses to these system registers" or "route physical interrupts to EL2".

Paravirtualization didn't go away; it moved to devices. **virtio** drivers in the guest talk to the host through shared-memory queues, which is far cheaper than imitating a real NIC register by register (section 4.5).

## 4.2 KVM's object model: three levels of fd

### The concept

**What it is.** Every hypervisor is split into a **small privileged part** and a **larger, less privileged part**. The small part switches the CPU in and out of guest mode and owns the memory mappings. The large part imitates devices, loads firmware and makes policy decisions.

**Why it exists.** Device emulation is a lot of code that parses guest-controlled data, so it is where bugs (and exploits) live. If it runs in an unprivileged process, a bug there gives an attacker one process, not the whole host kernel. The smaller the privileged part, the less can go catastrophically wrong.

### In Linux

**KVM is the privileged part.** It is a kernel module that exposes the CPU's virtualization features through ioctls on special files. Everything else (device models, the boot flow, snapshots) lives in a user-space VMM such as QEMU, crosvm or Firecracker.

KVM does not schedule anything itself. A vCPU runs only while one of your VMM's threads is inside `ioctl(KVM_RUN)`, so the ordinary Linux scheduler (Chapter 6) decides when the guest runs. The mental shift from the VMM side: every ioctl is a call into a kernel object, and "the guest is running" just means "a host thread is inside `KVM_RUN` and the CPU is in guest mode".

Your VMM holds three kinds of file descriptor (fd), each a handle on one kernel object:

```mermaid
flowchart TB
  subgraph US["User space: the VMM process"]
    direction LR
    D["/dev/kvm"] -- "KVM_CREATE_VM" --> V["VM fd"]
    V -- "KVM_CREATE_VCPU" --> C0["vCPU fd<br/>+ mmap'd kvm_run"]
  end
  subgraph K["Kernel: KVM"]
    direction LR
    G["(no object:<br/>global queries)"]
    SK["struct kvm<br/>memslots, mmu_lock,<br/>stage-2 table root"]
    V0["struct kvm_vcpu<br/>saved registers,<br/>requests, kvm_run page"]
  end
  D -.- G
  V -.- SK
  C0 -.- V0
```

*Figure 4.3: each fd is a handle on one kernel object. System-wide questions go to `/dev/kvm`, VM-wide state to the VM fd, per-CPU state and `KVM_RUN` to a vCPU fd.*

| fd | Typical ioctls | Kernel object |
| --- | --- | --- |
| `/dev/kvm` | `KVM_CREATE_VM`, `KVM_CHECK_EXTENSION`, `KVM_GET_VCPU_MMAP_SIZE` | None (global) |
| VM fd | `KVM_SET_USER_MEMORY_REGION(2)`, `KVM_CREATE_VCPU`, `KVM_IRQFD`, `KVM_IOEVENTFD`, `KVM_CREATE_DEVICE` | `struct kvm` |
| vCPU fd | `KVM_RUN`, `KVM_GET/SET_ONE_REG`, `KVM_ARM_VCPU_INIT` | `struct kvm_vcpu` |

**Following one example: the smallest VMM.** This is the user-space side you know. Notice that guest RAM is a plain `mmap`, and that the run loop only ever sees the exits the kernel couldn't handle.

```c
int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);          /* system fd */
int vm  = ioctl(kvm, KVM_CREATE_VM, 0);                   /* VM fd     */

/* 1 GB of guest RAM: ordinary anonymous memory in this process. */
size_t ram_size = 1UL << 30;
void *ram = mmap(NULL, ram_size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);

/* Memslot 0: guest-physical 0x4000_0000 onwards is backed by ram. */
struct kvm_userspace_memory_region region = {
    .slot            = 0,
    .guest_phys_addr = 0x40000000,
    .memory_size     = ram_size,
    .userspace_addr  = (uint64_t)ram,
};
ioctl(vm, KVM_SET_USER_MEMORY_REGION, &region);

int vcpu = ioctl(vm, KVM_CREATE_VCPU, 0);                 /* vCPU fd   */
int run_size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
struct kvm_run *run = mmap(NULL, run_size, PROT_READ | PROT_WRITE,
                           MAP_SHARED, vcpu, 0);
/* (arm64: KVM_ARM_VCPU_INIT and setting the PC with KVM_SET_ONE_REG go here) */

for (;;) {
    ioctl(vcpu, KVM_RUN, 0);          /* guest runs until an exit the kernel can't finish */
    switch (run->exit_reason) {
    case KVM_EXIT_MMIO:               /* guest touched an address no memslot covers */
        if (!run->mmio.is_write)
            run->mmio.data[0] = 0;    /* value the guest's load will receive */
        break;
    case KVM_EXIT_SYSTEM_EVENT:       /* guest asked to power off or reset */
        return 0;
    }
}
```

**What each call does inside the kernel:**

1. **`KVM_CREATE_VM`** allocates a **`struct kvm`**, the kernel's record of one whole VM. It holds the VM's memslots, a pointer to your VMM's address space, the vCPUs, interrupt routing, and **`mmu_lock`**, the lock that protects the VM's second-stage page table (section 4.4). It also registers an MMU notifier on your process's memory (section 4.4), then returns a new fd whose kernel-side pointer leads back to this `struct kvm`.
2. **`mmap` of guest RAM** creates nothing in KVM. To the host it is a normal anonymous mapping, and no RAM is used until something touches it.
3. **`KVM_SET_USER_MEMORY_REGION`** installs a **memslot**, `struct kvm_memory_slot`: the record "guest-physical `0x4000_0000` + 1 GB is backed by your process's virtual addresses starting at `ram`". It does not map any page for the guest yet. Pages are mapped one at a time, the first time the guest touches each (section 4.4). Nice to know: running vCPUs read the memslot array without taking a lock, using SRCU (a "sleepable read-copy-update" scheme: an updater publishes a new array and then waits until every old reader has finished before freeing the old one), so changing memslots never stalls a running vCPU.
4. **`KVM_CREATE_VCPU`** allocates a **`struct kvm_vcpu`**, the kernel's record of one virtual CPU: the guest's saved registers while it isn't running, a set of pending requests from other threads, and one shared page.
5. **`mmap` of the vCPU fd** maps that shared page into your process. It is **`struct kvm_run`**: when `KVM_RUN` returns, KVM writes the reason (`exit_reason`) and its details (for MMIO: the address, size, direction and data) there, and your VMM writes answers back. No copying is needed in either direction.

The architecture-independent code lives in `virt/kvm/kvm_main.c`. It takes a per-vCPU lock, `vcpu->mutex`, because one virtual CPU has one set of saved registers: two threads running it at once would load and save them over each other. Then it hands off to the architecture code in `arch/x86/kvm` or `arch/arm64/kvm`. The [KVM API doc](https://docs.kernel.org/virt/kvm/api.html) also asks you to issue a vCPU's ioctls from the thread that created it.

## 4.3 Inside `KVM_RUN`: the run loop and exits

### The concept

**What it is.** Every hardware-assisted hypervisor runs the same loop for each virtual CPU: prepare the guest (deliver any pending virtual interrupts), enter guest mode, run until something exits, look at why, handle it, and go round again.

**Why the design matters.** Two choices decide how fast the VM is:

- **Where is each exit handled?** Cheap, common exits (the guest reading a timer register, the guest touching a page of its RAM for the first time) should be handled close to the hardware, in the kernel. Rare or complicated ones (the guest talking to an emulated disk controller) can go out to the device-model process, which costs several times more because it needs a full return to user space and back.
- **What happens when the guest has nothing to do?** An idle guest kernel executes a "wait for interrupt" instruction (`WFI` on Arm, `HLT` on x86). The hypervisor should give the real CPU to someone else, but putting the vCPU thread to sleep and waking it later adds latency. So hypervisors often spin briefly first, betting that an interrupt will arrive soon.

### In Linux

```mermaid
flowchart LR
  A["VMM thread:<br/>ioctl(KVM_RUN)"] --> B["KVM: prepare<br/>(requests, inject<br/>interrupts)"]
  B -- "VM entry" --> C["Guest runs until<br/>the CPU exits"]
  C -- "VM exit" --> D{"KVM: can the<br/>kernel finish it?"}
  D -- "yes: loop" --> B
  D -- "no" --> E["KVM: fill kvm_run,<br/>return from ioctl"]
  E --> F["VMM handles it:<br/>MMIO, system<br/>event, signal"]
  F -- "KVM_RUN again" --> A
```

*Figure 4.4: the inner loop (prepare, guest, handle) stays in the kernel. Only exits the kernel can't finish take the outer loop through your VMM.*

**The steps from `ioctl()` to the first guest instruction and back.**

1. **Enter the kernel.** `kvm_vcpu_ioctl()`, the function that handles every ioctl on a vCPU fd, takes `vcpu->mutex`. The architecture code first finishes any MMIO left over from the previous exit (more on that below). Then it checks `kvm_run->immediate_exit`, a flag your VMM can set in the shared page; if it is set, `KVM_RUN` returns `-EINTR` at once without running the guest.
2. **Process requests.** Other threads ask a vCPU to do things (flush its TLB, reload its clock, re-check for interrupts) by setting a bit in the vCPU's request mask. These bits are named `KVM_REQ_*`, for example `KVM_REQ_TLB_FLUSH`. The vCPU handles every pending request now, before entering the guest.
3. **Inject interrupts.** Any virtual interrupt waiting for this vCPU is loaded into hardware so the guest will see it on entry: on x86 into the VMCS, on arm64 into the interrupt controller's "list registers", a few hardware registers per CPU from which the CPU itself presents virtual interrupts to the guest (section 4.5).
4. **Disable host interrupts and check again** for a pending signal or a new request. Without this re-check, a request that arrived between step 2 and now could be missed until the next exit.
5. **Enter the guest.** On x86 this is the `VMRESUME` instruction. On arm64 it is a **world switch** at EL2: save the host's register state, load the guest's, and jump into the guest.
6. **The guest runs** until something exits: a stage-2 fault (section 4.4), a trapped instruction, `WFI`/`HLT`, or a host interrupt (a real device or timer interrupt for the host always forces an exit, so the host stays in control).
7. **Exit.** The hardware records why. On x86 it is an exit-reason number in the VMCS. On arm64 it is **`ESR_EL2`** (the Exception Syndrome Register: an "exception class" saying what kind of trap it was, plus details such as access size) and, for memory faults, the faulting address. Host interrupts are re-enabled, so if a host interrupt caused the exit, it is handled right now.
8. **Dispatch.** The exit handler returns either "handled, loop" (back to step 2) or "needs user space". In the second case it writes `kvm_run->exit_reason` and its details, and the ioctl returns to your VMM.

The same loop on each architecture, with the function names you'd grep for. Each line is one of the steps above:

```text
x86                                        arm64
kvm_arch_vcpu_ioctl_run()                  kvm_arch_vcpu_ioctl_run()     arch/arm64/kvm/arm.c
└─ vcpu_run()                              └─ loop:
   └─ vcpu_enter_guest()                      ├─ check_vcpu_requests()       step 2
      ├─ requests, inject events              ├─ kvm_vgic_flush_hwstate()    step 3
      ├─ vmx_vcpu_run()  VMRESUME             ├─ kvm_arm_vcpu_enter_exit()   steps 5-7, world switch at EL2
      └─ vmx_handle_exit()                    ├─ kvm_vgic_sync_hwstate()     read back interrupt state
                                              └─ handle_exit()               step 8, by ESR_EL2 class
```

The two to remember are `vcpu_enter_guest()`, the x86 function that does one complete trip into the guest and back, and `handle_exit()`, the arm64 function that looks at the exception class in `ESR_EL2` and calls the right handler. On arm64 the common classes are:

| Exit cause (arm64 exception class) | Handled by | Usually ends in |
| --- | --- | --- |
| Data or instruction abort at stage 2 (guest touched an unmapped guest-physical page) | `kvm_handle_guest_abort()` | Map the page in the kernel, or MMIO: an in-kernel device or `KVM_EXIT_MMIO` |
| `HVC` / `SMC` (hypervisor call / secure monitor call: instructions a guest uses to ask for a service) | PSCI and hypercall handlers | Kernel. PSCI is Arm's standard "power control" call: CPU on/off is handled in the kernel; system off/reset → `KVM_EXIT_SYSTEM_EVENT` |
| `WFI` / `WFE` (wait for interrupt / wait for event: the guest is idle) | `kvm_handle_wfx()` | Kernel: poll briefly, then put the vCPU thread to sleep until an interrupt arrives |
| System register access (e.g. a guest reading a debug or performance-counter register that is set to trap) | Trap-and-emulate tables | Kernel |
| Host interrupt | Nothing to do | Kernel; loop again |

**Following one example: a guest prints a character.** Say your VMM emulates a serial port (UART) whose transmit register sits at guest-physical `0x0900_0000`, and no memslot covers that address.

1. The guest's serial driver executes a 1-byte store of `'A'` to `0x0900_0000`.
2. The CPU looks in the stage-2 table, finds no mapping, and exits with a **data abort**. `ESR_EL2` says "1-byte write from register x1"; another register holds the faulting address.
3. `handle_exit()` sends it to `kvm_handle_guest_abort()`. No memslot covers the address, so this is MMIO, not RAM. No in-kernel device claims it either.
4. KVM fills `kvm_run->mmio`: `phys_addr = 0x09000000`, `len = 1`, `is_write = 1`, `data[0] = 'A'`. It sets `exit_reason = KVM_EXIT_MMIO` and returns from the ioctl.
5. Your VMM's loop sees the exit, writes `'A'` to the terminal, and calls `KVM_RUN` again.
6. On re-entry KVM moves the guest's program counter past the store (step 1 of the loop), and the guest continues.

For a *load*, step 5 is "VMM writes the value into `run->mmio.data`", and step 6 also copies that value into the guest's register.

```mermaid
sequenceDiagram
  participant G as Guest serial driver
  participant K as KVM (host kernel)
  participant V as VMM vCPU thread
  G->>K: store 'A' to 0x0900_0000, stage-2 data abort (VM exit)
  Note over K: no memslot, no in-kernel device,<br/>so fill the mmio part of kvm_run
  K->>V: KVM_RUN returns, exit_reason = KVM_EXIT_MMIO
  Note over V: emulate the UART:<br/>print 'A'
  V->>K: ioctl(KVM_RUN) again
  Note over K: complete the access,<br/>skip the instruction
  K->>G: VM entry, guest continues
```

*Figure 4.5: an MMIO exit to user space. Two kernel/user transitions plus the exit itself make this several times more expensive than an exit handled in the kernel.*

The syndrome register is what makes this cheap on Arm: it already says the access size, direction and register, so KVM doesn't have to read and decode the guest's instruction. Nice to know: some instructions (for example a load-pair that reads two registers at once) aren't described by the syndrome. KVM can't emulate those and, if the VMM opted in, returns `KVM_EXIT_ARM_NISV` so the VMM can decide what to do.

**Facts to have ready:**

- **Which exits reach user space:** MMIO that no in-kernel device claims (and port I/O on x86), system events (power off, reset), memory-conversion faults for confidential guests (section 4.4), hypercalls the VMM asked to have forwarded, and a pending signal for the vCPU thread (`KVM_RUN` returns `-EINTR`). Everything else loops inside the kernel.
- **Cost:** an exit handled in the kernel costs roughly a microsecond or less. A round trip to user space costs several times that, because on top of the exit it adds a kernel→user switch, your VMM's own code, a user→kernel switch for the next `KVM_RUN`, and the entry preparation (requests, interrupts) again.
- **How you'd notice too many exits:** `perf kvm stat record` then `perf kvm stat report` on the host counts exits by reason and the time spent in each. The `kvm:kvm_exit` tracepoint records every exit if you need a timeline.
- **MMIO completes on re-entry.** If you need to stop a vCPU right after an MMIO exit (pause, reset, reading its registers), first call `KVM_RUN` once with `immediate_exit` set. That finishes the pending access without running more guest code ([KVM API](https://docs.kernel.org/virt/kvm/api.html)).
- **Kicking a vCPU.** Another thread sometimes needs a running guest to stop and look at something new, for example a freshly injected interrupt. Inside the kernel, `kvm_vcpu_kick()` does this: it sends an **IPI** (inter-processor interrupt, one CPU interrupting another) to the physical CPU running that vCPU, which forces a VM exit; the vCPU then processes its requests and re-enters. This is what happens underneath when your irqfd write raises a guest interrupt. From user space, you stop a vCPU by sending its thread a signal or by setting `immediate_exit`.
- **Halt polling.** When the guest idles (`WFI`/`HLT`), KVM spins for a short while before putting the vCPU thread to sleep, because if an interrupt arrives within that window, the guest wakes up without paying for a sleep and a wakeup. It trades host CPU time for lower wake-up latency, and `KVM_CAP_HALT_POLL` caps it per VM ([docs](https://docs.kernel.org/virt/kvm/halt-polling.html)). You'd notice it as host CPU usage on an idle guest.
- **The vCPU thread is an ordinary thread.** The host scheduler can preempt it or move it to another physical CPU like any other thread. KVM saves the guest's CPU state when that happens and reloads it before the next entry (nice to know: it hooks the scheduler through "preempt notifiers"), so the guest never notices except as lost time.

**How to talk about this as a VMM engineer:** "From user space I see one blocking ioctl. Underneath, it's a loop that handles most exits in the kernel at roughly a microsecond each. My job in the VMM is to keep the remaining exits rare, which is why we use ioeventfd, irqfd and in-kernel interrupt controllers."

## 4.4 Guest memory: two-stage translation and stage-2 faults

### The concept

**A quick recap of one translation** (Chapter 1 has the full story). Programs use **virtual addresses**. The CPU's memory management unit (**MMU**) translates each one to a **physical address** in RAM by walking a **page table**, a tree of tables the OS maintains, in 4 KB **pages**. On a 64-bit CPU the tree usually has 4 levels, so a translation costs up to 4 memory reads. The 4 comes from arithmetic: a 4 KB page needs 12 address bits for the byte inside it (4096 = 2^12), which leaves 36 of the 48 used address bits to translate; each table is one 4 KB page holding 512 eight-byte entries, so each level consumes 9 bits (512 = 2^9), and 36 / 9 = 4 levels. The CPU caches recent translations in the **TLB** (translation lookaside buffer) so most accesses skip the walk. If the walk finds no entry, the CPU raises a **page fault**: it stops the instruction and asks the OS to fix the mapping, then re-runs the instruction.

**What a VM adds.** A VM adds a second translation, so there are three kinds of address:

- **GVA** (guest virtual): what programs inside the guest use.
- **GPA** (guest physical; Arm calls it **IPA**, intermediate physical address): what the guest kernel believes is RAM and writes into its own page tables.
- **HPA** (host physical): real RAM.

**Why the second translation exists.** The guest kernel hands out "physical" pages as if it owned RAM from address 0. Several guests do this at once, and the host also needs RAM. Something must map each guest's GPAs onto real RAM that belongs to that guest only. That is the hypervisor's table.

There are two ways to make the hardware honour both translations:

- **Shadow page tables** (older, in software). The hypervisor write-protects the guest's page tables so every change traps, and it keeps a combined GVA→HPA table that the real MMU uses. It is correct, but every guest page-table edit causes an exit.
- **Nested paging** (today, in hardware). The guest owns its GVA→GPA table (**stage 1**). The hypervisor owns a second GPA→HPA table (**stage 2**). On a TLB miss the MMU walks both by itself. Guest page-table edits cause no exits at all.

**What owning stage 2 lets the hypervisor do.** Because it decides every GPA→HPA mapping, the hypervisor can:

- **allocate guest RAM lazily**: map a real page only the first time the guest touches it;
- **overcommit**: promise guests more RAM in total than the machine has, betting they won't all use it;
- **take memory back**: unmap a page (to swap it to storage or give it to someone else) and let the guest's next access fault it back in.

**What it costs.** The guest's stage-1 tables live in guest RAM, so the address of every stage-1 entry is a GPA, and the hardware has to translate that GPA through stage 2 before it can read the entry. Count the reads on one TLB miss:

1. Each of the 4 stage-1 levels needs a 4-read stage-2 walk to find where its table really is, plus 1 read of the entry itself: 4 × (4 + 1) = 20 reads.
2. The stage-1 walk ends with the GPA of the data, which needs one more 4-read stage-2 walk: 20 + 4 = 24.

So a TLB miss can cost 24 memory reads instead of 4, the same as (4 + 1) × (4 + 1) − 1 (section 1.4). Mapping guest RAM with **huge pages** at stage 2 (2 MB or 1 GB blocks instead of 4 KB pages) cuts this sharply for two reasons. A 2 MB block entry sits one level up the tree, so each stage-2 walk stops after 3 reads instead of 4 (and after 2 for a 1 GB block). And one TLB entry then covers 2 MB, which is 512 × 4 KB, so misses happen far less often. You'd notice the cost as a workload running measurably slower in a guest than on the host even though it rarely exits, and as high TLB-miss counts in `perf stat`.

**TLB tagging.** Two VMs use the same guest addresses for different real pages, so a TLB entry cached while VM A ran would give VM B a wrong translation. Without help, the hypervisor would have to empty the TLB on every switch, and the next VM would start with every access missing (at up to 24 reads each). So TLB entries are tagged with a VM identifier (**VMID** on Arm, **VPID** on x86), and the CPU only uses entries whose tag matches the VM currently running.

### In Linux

- **Stage 1** belongs to the guest. KVM never touches it, because with nested paging the hardware walks the guest's tables directly and edits to them need no help.
- **Stage 2** belongs to KVM. Intel calls it **EPT** (Extended Page Tables), AMD calls it **NPT** (Nested Page Tables), and Arm just calls it stage 2. On arm64 its root address lives in the register **`VTTBR_EL2`** (the stage-2 translation table base register, which also holds the VMID). It maps GPAs to HPAs in ordinary 4 KB pages or in 2 MB / 1 GB blocks.
- **Guest physical memory** is the region you `mmap`ed in the VMM and registered as a memslot. To the host it is a **VMA** like any other: a VMA (virtual memory area) is the kernel's record of one contiguous range of a process's address space with the same permissions and backing.

![Figure 4.6: two-stage translation](../figures/fig-4-3-two-stage-translation.svg)

*Figure 4.6: the hardware walks both stages on a TLB miss (top row). On a stage-2 fault, KVM goes the long way round once, through the memslot and your VMM's own page tables (bottom row), and then writes the GPA→HPA entry so the hardware can do it alone next time.*

**A stage-2 fault.**

- **What it is.** The VM exit that happens when the guest touches a GPA that stage 2 doesn't map yet, or writes to a GPA that stage 2 maps read-only.
- **Why it exists.** It is how KVM fills guest memory on demand. At boot, stage 2 is empty; every page the guest uses is mapped by a stage-2 fault the first time it is touched.
- **When it happens.** The first touch of each guest page; any touch after the host has taken a page away (see MMU notifiers below); and every access to a device address (which is how MMIO exits arise).

**How it works, following one example.** Your VMM registered the memslot from section 4.2: GPA `0x4000_0000` + 1 GB, backed by `ram = 0x7f00_0000_0000`. Nothing has been touched yet, so no RAM is used.

1. The guest kernel zeroes a page at GPA `0x4000_1000`. Stage 2 has no entry, so the CPU exits. On arm64 the exit is a data abort and the faulting IPA is recorded in a register.
2. KVM's handler, `kvm_handle_guest_abort()` (the arm64 function that decides whether a stage-2 abort is RAM or MMIO), looks for a memslot covering `0x4000_1000`. Slot 0 covers it, so this is RAM. (No memslot would mean MMIO, as in section 4.3.)
3. KVM converts the GPA to your VMM's virtual address: `0x7f00_0000_0000 + (0x4000_1000 − 0x4000_0000) = 0x7f00_0000_1000`.
4. KVM asks the host's memory manager for the physical page behind that address. Your VMM has never touched it, so the host runs its **ordinary page-fault path**, exactly as if your VMM had written to it: allocate a free 4 KB page, zero it, and map it in your VMM's page table.
5. KVM takes `mmu_lock` and checks whether the host changed this memory while it was working (the MMU-notifier check below). If so, it gives up and lets the guest fault again.
6. KVM writes the stage-2 entry GPA `0x4000_1000` → that page's HPA, and releases the lock. On arm64 the function that does steps 3–6 is `user_mem_abort()`; on x86 the equivalent entry point is `kvm_tdp_page_fault()`, the fault handler for EPT/NPT.
7. KVM re-enters the guest, and the CPU re-runs the store. This time both stages translate, and the guest never knew.

```mermaid
flowchart LR
  A["Guest touches GPA;<br/>VM exit with<br/>faulting GPA"] --> C{"Memslot<br/>covers it?"}
  C -- no --> M["MMIO: in-kernel<br/>device or<br/>KVM_EXIT_MMIO"]
  C -- yes --> D["GPA → VMM<br/>virtual address"]
  D --> E["Get host page<br/>(host fault path<br/>if absent)"]
  E --> F{"Host changed<br/>this memory<br/>meanwhile?"}
  F -- yes --> A
  F -- no --> G["Install stage-2<br/>entry under<br/>mmu_lock"]
  G --> H["Re-enter guest;<br/>instruction<br/>re-executes"]
```

*Figure 4.7: a stage-2 fault is a memslot lookup plus an ordinary host page fault, then one page-table insert. A missing memslot means the access was to a device.*

**What it costs.** A stage-2 fault on a page the host can get from RAM costs a few microseconds, because it is one exit (about a microsecond) plus a memslot lookup, possibly allocating and zeroing a 4 KB page, and one table insert. If the host has swapped the page out to storage, step 4 must first read it back, and a storage read takes milliseconds, so the vCPU stalls that long; the guest sees one instruction take milliseconds. You'd notice a burst of stage-2 abort exits in `perf kvm stat` right after boot (normal: memory being filled in) or after host memory pressure (pages being faulted back).

**MMU notifiers: keeping stage 2 in sync.**

- **What they are.** An **MMU notifier** (`struct mmu_notifier`) is a set of callbacks that the host's memory manager calls *before* it changes or removes a mapping in a process's page tables. KVM registers one on your VMM's address space when the VM is created.
- **Why they exist.** Stage 2 is effectively a second copy of part of your VMM's page table. If the host swaps out, moves or frees a page of your process and only updates the process's own page table, the guest's stage-2 entry would still point at the old physical page, and the guest would read or corrupt memory that now belongs to someone else.
- **How it works, following one example.** The host runs low on memory and decides to swap out the page behind `0x7f00_0000_1000`.
  1. Before unmapping it, the memory manager calls KVM's notifier for that address range.
  2. KVM takes `mmu_lock`, removes ("zaps") the stage-2 entry for GPA `0x4000_1000`, and flushes it from the TLB.
  3. KVM bumps a sequence counter. Any stage-2 fault that was resolving this same page at that moment sees the changed counter in its step 5 and retries instead of installing a stale entry.
  4. The host writes the page out and reuses the RAM.
  5. Later the guest touches `0x4000_1000` again, takes a fresh stage-2 fault, and step 4 of the fault path reads the page back from swap.

The consequence to say out loud: **guest RAM is ordinary host memory.** Everything the host does to process memory applies to it: swap, moving pages around to defragment memory or put them on a closer memory node, transparent huge pages (the kernel automatically backing memory with 2 MB pages), same-page merging (KSM: sharing identical pages between VMs), and userfaultfd (letting the VMM resolve page faults itself, section 1.12). None of it needs guest RAM to be pinned. As a VMM engineer: "the memslot is just a VMA in my process; KVM borrows the host's page-fault and reclaim code and uses MMU notifiers to keep stage 2 in sync with it."

**guest_memfd: the exception for confidential guests.** A **confidential guest** is a VM whose memory the host must not be able to read (section 4.6). For such a guest, "guest RAM is ordinary memory in the VMM" is exactly wrong, because the VMM could just read it. So Linux 6.8 added **guest_memfd**:

1. The VMM calls `KVM_CREATE_GUEST_MEMFD` and gets back a file that belongs to one VM. User space can't `mmap`, `read` or `write` it.
2. `KVM_SET_USER_MEMORY_REGION2` attaches that file to a memslot, next to an ordinary `mmap`ed region for memory the guest chooses to share (for example, virtio buffers).
3. Per-page attributes mark each GPA as private (served from guest_memfd) or shared (served from the normal mapping).
4. If the guest touches a page whose state doesn't match, and the kernel can't resolve it, `KVM_RUN` returns `KVM_EXIT_MEMORY_FAULT` so the VMM can convert the page between private and shared.

## 4.5 Device I/O and interrupts without exits

### The concept

**Devices.** A guest needs disks, network cards and timers. It talks to them in two ways: the CPU reads and writes the device's registers through **MMIO** addresses, and the device reads and writes RAM itself through **DMA** (for example, a NIC copying a received packet straight into a buffer). A hypervisor can provide a device in three ways:

| Strategy | Guest sees | Cost per I/O | Trade-off |
| --- | --- | --- | --- |
| Full emulation | A model of a real device (e.g. an Intel e1000 NIC) | An exit per register access | Any unmodified driver works; slow |
| Paravirtual | A device designed for VMs (virtio) | One notification per batch; data in shared-memory queues | Needs a virtio driver; fast, portable |
| Passthrough | The real hardware | Near native | Needs an IOMMU to confine DMA; ties the VM to that device |

**Why paravirtual wins in practice.** Sending one packet through an emulated e1000 takes several register writes, and each is a full exit, because a register access to an imitated device is an access to an address with no RAM behind it. A virtio NIC instead keeps a **virtqueue**, a ring of descriptors in guest memory that both sides can read. Writing a descriptor is an ordinary memory store into guest RAM, so it causes no exit at all. The guest fills in many descriptors, then does a single write to a "notify" address (the **kick**), which is the only exit. The host processes the whole batch and raises one interrupt when it is done. Ten packets therefore cost one exit instead of several per packet.

**Interrupts.** The guest also needs to receive interrupts. Without help, one interrupt costs three exits: one to force the running guest out so the hypervisor can mark the interrupt pending, one when the guest reads the interrupt controller to ask "which interrupt?", and one when it writes "done", because both of those are accesses to an imitated device. So CPUs add **virtual interrupt controllers**: the hypervisor writes "interrupt 33 is pending" into a hardware register, and the guest takes it, acknowledges it and signals its completion (an **EOI**, end of interrupt) without any exit. The fastest exit is the one that never happens.

### In Linux

KVM moves the hot I/O paths into the kernel, so they don't go through your vCPU loop at all.

- **The in-kernel interrupt controller.** Arm's interrupt controller is the **GIC** (Generic Interrupt Controller). KVM's **vGIC** emulates its main configuration block (the "distributor") in the kernel, and before each guest entry it loads pending virtual interrupts into the GIC's hardware **list registers**, a small set of per-CPU registers the CPU reads to present virtual interrupts to the guest. The guest then acknowledges and completes them without trapping. x86 has the equivalent: KVM emulates the local APIC (x86's per-CPU interrupt controller), and APICv / posted interrupts let hardware deliver an interrupt without an exit.
- **eventfd.** An **eventfd** is a file descriptor wrapping a 64-bit counter. Writing to it adds to the counter and wakes any thread waiting on it, so it is the cheapest "wake that thread" signal Linux has. KVM's two I/O shortcuts are built on it.
- **irqfd** (`KVM_IRQFD`): you register an eventfd and a guest interrupt number. From then on, any write to that eventfd (from your device thread, from a vhost worker, even from another process) injects that interrupt into the guest, with no ioctl on the vCPU. For level-triggered interrupts (ones that stay asserted until the device is serviced), a second "resample" eventfd tells user space when the guest issued the EOI, so the device model can re-assert the line if needed.
- **ioeventfd** (`KVM_IOEVENTFD`): you register a guest-physical address (and optionally a value) plus an eventfd. When the guest writes there, KVM signals the eventfd inside the kernel and goes straight back into the guest, instead of returning `KVM_EXIT_MMIO` to your vCPU thread.
- **vhost.** A virtio backend can run in your VMM on its own thread, or in the kernel as **vhost**: a kernel worker that reads the virtqueues directly from guest memory and moves the data, for example `vhost-net` moving packets between the virtqueue and a host tap device. Section 19.11 walks through virtio-net with vhost-net and a tap device.
- **Passthrough** is **VFIO**, the Linux framework that gives a user-space program safe control of a whole device. The VMM maps guest RAM into the device's IOMMU domain, so the device's DMA can reach only that guest's memory (section 9.5).
- **Time.** arm64 guests read the Arm generic timer's virtual counter directly, with no exit. That works because the counter is a hardware register, and EL2 can set a per-VM offset (`CNTVOFF_EL2`) that the CPU subtracts on every guest read. KVM only has to handle the timer *interrupt*, because that fires as a physical interrupt to the host, which must forward it into the guest.

**Following one example: the guest sends a packet over virtio-net with vhost.**

1. The guest's virtio-net driver writes the packet into a buffer in its own RAM and puts a descriptor pointing at it on the transmit virtqueue.
2. It writes the queue number to the queue's notify address. That address has an ioeventfd registered, so the store exits, KVM signals the eventfd in the kernel, and the guest resumes immediately. Your VMM's vCPU thread never wakes up.
3. The eventfd write wakes the vhost worker thread (the wakeup path is section 6.5).
4. The vhost worker reads the descriptor and the packet from guest memory and hands the packet to the host's network stack through the tap device.
5. It marks the descriptor as used and writes the queue's irqfd.
6. KVM injects the interrupt through the vGIC (kicking the vCPU if it is running), and the guest's driver frees the buffer.

```mermaid
sequenceDiagram
  participant G as Guest vCPU
  participant K as KVM (host kernel)
  participant B as Device backend thread
  G->>K: MMIO write to queue-notify address
  K->>B: ioeventfd signaled (no exit to VMM)
  Note over G: guest keeps running
  Note over B: process descriptors<br/>in guest memory
  B->>K: write irqfd
  K->>G: inject virtual interrupt (vGIC list register)
```

*Figure 4.8: a virtio request with ioeventfd and irqfd. Your VMM's vCPU thread never sees it.*

**What it costs and how you'd notice.** With ioeventfd the kick still costs one exit handled in the kernel, but not the trip to user space. If you see many `KVM_EXIT_MMIO` returns in your VMM for a virtio notify address, the ioeventfd isn't registered (or doesn't match the written value). Device latency in a VM is then mostly the host's thread-wakeup path, which Chapter 6 covers.

**Interview angle:** "How would you make a virtual NIC fast?" Paravirtualize it (virtio). Batch work so one notification covers many packets. Put the kick on an ioeventfd and the completion on an irqfd so the vCPU never exits to user space. Run the data path in vhost or a dedicated backend thread. Use passthrough if you can give up sharing the device.

## 4.6 Arm: exception levels, VHE, nVHE and pKVM

### The concept

**Privilege levels.** CPUs run code at different **privilege levels**: x86 calls them rings, Arm calls them exception levels. Virtualization adds one more level, above the OS kernel, for the hypervisor. Where the host OS sits relative to that level is a design choice with three options:

- **Host OS beside the hypervisor level.** The host kernel runs at normal kernel level and a small piece of hypervisor code runs above it. The host kernel is still fully trusted, and every entry into a guest needs an extra hop up to the hypervisor level.
- **Host OS inside the hypervisor level.** The whole host kernel runs at the hypervisor level. It is the fastest option, and the host kernel can see everything.
- **Host OS below a tiny hypervisor.** The small hypervisor owns all memory mappings, and it stops trusting the big host kernel once the machine has booted. This is a **confidential** (or **protected**) **VM** design.

**Why the third option exists.** On a phone, the host kernel is a large codebase with many drivers, so it is a big attack surface. If an attacker compromises it, every VM's memory is exposed under the first two designs. Moving the trust into a few thousand lines at a higher level means a hacked host kernel can still crash the phone, but it can't read a protected VM's secrets. On x86 servers the same goal is met mostly in hardware, with AMD SEV-SNP and Intel TDX encrypting guest memory.

### In Linux

**Arm exception levels.** On Arm, an **exception level** (EL) is a privilege level. Higher numbers are more privileged. Taking an exception (a trap, an interrupt, a system call) can only keep the level or raise it, and it always lands at an entry address the more privileged level registered in advance. That is what makes the levels safe: less privileged code can ask for service, but it can never jump into more privileged code at a place of its own choosing.

- **EL0** runs applications.
- **EL1** runs an OS kernel.
- **EL2** runs a hypervisor. Stage-2 translation, the trap controls in `HCR_EL2` and the world switch all live here.
- **EL3** runs secure firmware: the TrustZone monitor and the PSCI power-control implementation.

![Figure 4.9: Arm exception levels in nVHE, VHE and pKVM](../figures/fig-4-2-arm-exception-levels.png)

*Figure 4.9: the three modes differ only in what runs at EL2 and whether it trusts the host kernel above it. ("pVM" means protected VM; "world switch" is saving one side's registers and loading the other's.)*

- **nVHE** ("no VHE"): the host kernel runs at EL1, and only a small KVM component (the "hyp" code) runs at EL2. To enter a guest, the host makes a hypercall up into EL2, which performs the world switch. So every exit and entry costs an extra EL1↔EL2 transition and a save/restore of the host's EL1 state.
- **VHE** (Virtualization Host Extensions, added in ARMv8.1): a CPU feature, turned on with the bit `HCR_EL2.E2H`, that lets a kernel written for EL1 run unmodified at EL2. It works because, with the bit set, the CPU redirects the kernel's accesses to its usual EL1 control registers to the matching EL2 registers. The whole host kernel then lives at EL2 and enters the guest directly, with no extra hop. This is the fast mode used on servers.
- **pKVM** (protected KVM, used by Android, enabled on the kernel command line with `kvm-arm.mode=protected`) keeps the nVHE split on purpose. Under VHE the host kernel *is* the EL2 code, so it controls every stage-2 table and could map any guest's memory; to distrust the host kernel, it has to sit below EL2. The EL2 code is small, and after boot it stops trusting the host kernel at EL1 ([AOSP](https://source.android.com/docs/core/virtualization/architecture)).

**How pKVM takes control and keeps it, step by step.**

1. **Boot.** The bootloader starts the kernel at EL2. The kernel installs the pKVM hypervisor there, then drops itself to EL1. From now on the host kernel is outside the **trusted computing base** (the set of code that must be correct for the security guarantee to hold).
2. **The host gets a stage 2 too.** pKVM puts the host kernel behind its own stage-2 table. It is identity-mapped (host-physical address X maps to X), so the host notices no difference, but EL2 can now remove any page from the host's view. pKVM also records the owner of every physical page: the host, the hypervisor, or a specific guest.
3. **Memory is donated.** When a protected VM faults on a page, the host donates a page to it. pKVM unmaps the page from the host's stage 2 and maps it into the guest's. If the host kernel touches that page now, the access faults at EL2 and is refused.
4. **Sharing is explicit.** The guest shares specific pages back with a hypercall. For virtio, the guest allocates its virtqueues and data buffers from one fixed window of shared memory and copies ("bounces") data through it. It copies instead of sharing each buffer in place because sharing works a whole 4 KB page at a time: sharing the page under a 100-byte buffer would also expose whatever else the guest keeps on that page. Linux's **swiotlb** (the kernel's bounce-buffer layer, originally for devices that can't reach all of RAM) does the copying. So the host's device model sees only what the guest chose to share.
5. **Reclaim is explicit.** Pages go back to the host only when the VM is torn down or when the guest gives them up with a hypercall. In the first case the hypervisor wipes them first, because otherwise the host could read the dead guest's secrets from them. The host can't simply take pages back, because that would let it read them.

**Device isolation.** Taking memory away from the host *CPU* isn't enough: the host kernel could program a DMA-capable device to read guest memory on its behalf. So pKVM requires an IOMMU (the **SMMU**, Arm's System MMU, section 9.5) in front of every DMA-capable device. The IOMMU driver runs at EL2 (as a vendor hypervisor module), so device page tables can't map pages that belong to guests. The host kernel still does the housekeeping, but EL2 enforces who can access what.

**What pKVM changes for a VMM engineer:**

- **No host-side inspection.** The VMM can't read a protected guest's memory or registers, so host-side debugging, memory dumps and snapshots don't work for protected VMs.
- **Slower exits.** pKVM gives up the VHE fast path (every entry pays the EL1↔EL2 hop), and the hypervisor checks every request from the host before acting on it.
- **The user-space stack is different.** The **Android Virtualization Framework (AVF)** runs VMs with **crosvm** (a VMM written in Rust). Protected VMs run **Microdroid**, a minimal Android-based guest OS, for isolated workloads. AVF can also run **non-protected** VMs: Android 16's Linux Terminal app boots a Debian VM with virtio block, network, GPU and filesystem devices, and only works on chips whose firmware allows non-protected VMs ([LPC 2025 slides](https://lpc.events/event/19/contributions/2123/attachments/1730/3786/LPC%202025%20-%20A%20Linux%20VM%20on%20Android%20via%20AVF%20(Android%20MC).pdf)).

Arm's hardware answer to the same problem is **CCA** (Confidential Compute Architecture, with "Realms" in Armv9), where a firmware monitor rather than EL2 software enforces guest isolation. pKVM is what ships on Android devices today.

Your pitch: a device that runs agents on private data or untrusted code needs isolation stronger than a process sandbox. Protected VMs are the mechanism that exists on Arm now, and you've spent years on the VMM side of that boundary.

## Self-test

1. What is trap-and-emulate, and why couldn't classic x86 do it?
   <details><summary>Answer</summary>Run the guest kernel deprivileged so every sensitive instruction traps to the hypervisor, which applies its effect to the guest's saved state. Some x86 instructions (e.g. POPF) were sensitive but didn't trap at low privilege, so they silently misbehaved; that led to binary translation and paravirtualization until hardware assist (Intel VT-x / AMD-V).</details>
2. What does hardware assist add, and what is a VM exit?
   <details><summary>Answer</summary>A guest mode in which the guest kernel runs at real kernel privilege, a hypervisor-configured list of events that leave guest mode, and a second translation stage for memory. A VM exit is that trap from guest mode to the hypervisor; it costs roughly a microsecond, so designs aim to make exits rare.</details>
3. Why split a hypervisor into a small privileged part and a large unprivileged one?
   <details><summary>Answer</summary>Device emulation is large and parses guest-controlled data, so it is where bugs are. Running it in a user-space process (the VMM) means a bug compromises one process, not the host kernel. KVM keeps only CPU switching, stage 2 and hot-path devices in the kernel.</details>
4. Shadow page tables vs. nested paging?
   <details><summary>Answer</summary>Shadow: the hypervisor traps guest page-table writes and maintains a combined GVA→HPA table, which costs many exits. Nested: the guest owns GVA→GPA, the hypervisor owns GPA→HPA, and hardware walks both; no exits on guest page-table edits, but TLB misses cost more.</details>
5. Name three ways to virtualize a device and the trade-off of each.
   <details><summary>Answer</summary>Full emulation (any driver works, an exit per register access), paravirtual/virtio (fast batched shared-memory queues, needs a virtio driver), passthrough (near native, needs an IOMMU and ties the VM to the hardware).</details>
6. What kernel object is behind a vCPU fd, and what is offset 0 of its mmap?
   <details><summary>Answer</summary>A `struct kvm_vcpu` (saved guest registers, pending requests). Offset 0 is `struct kvm_run`, the page shared with user space that carries the exit reason and its details.</details>
7. What happens between `ioctl(KVM_RUN)` and the first guest instruction?
   <details><summary>Answer</summary>Take the vCPU mutex, complete any pending MMIO, check `immediate_exit`, process `KVM_REQ_*` requests, inject pending interrupts, disable host interrupts and re-check for signals and requests, then VM entry (VMRESUME or the EL2 world switch).</details>
8. Which exits return to user space?
   <details><summary>Answer</summary>MMIO no in-kernel device claims (and port I/O on x86), system events such as power off/reset, memory-fault conversions for confidential guests, forwarded hypercalls, and a pending signal (`-EINTR`). Everything else loops inside the kernel.</details>
9. Walk through a guest's 1-byte store to an emulated UART at a GPA no memslot covers.
   <details><summary>Answer</summary>Stage-2 data abort; ESR_EL2 gives size, direction and register; no memslot and no in-kernel device, so KVM fills `kvm_run->mmio` (address, len 1, is_write, data) and returns KVM_EXIT_MMIO; the VMM emulates the write and calls KVM_RUN again; KVM skips the instruction and re-enters.</details>
10. Why can a TLB miss in a guest cost 24 memory reads?
    <details><summary>Answer</summary>Each of the 4 stage-1 table reads is at a guest-physical address that needs its own 4-level stage-2 walk, and the final GPA needs one more: (4+1)×(4+1)−1 = 24. Stage-2 huge pages reduce it.</details>
11. Walk through a stage-2 fault on guest RAM.
    <details><summary>Answer</summary>Exit with the faulting GPA; find the memslot (none means MMIO); compute the VMM virtual address; get the host page through the normal host fault path; check the MMU-notifier sequence and retry if it changed; install the stage-2 entry under `mmu_lock`; re-enter, and the instruction re-executes.</details>
12. Why can guest memory be swapped, and what keeps the guest from reading a page after the host reused it?
    <details><summary>Answer</summary>It's ordinary host memory mapped through memslots. Before the host unmaps a page, the MMU notifier makes KVM zap the stage-2 entry and flush the TLB; the next guest access faults it back in.</details>
13. What do ioeventfd and irqfd each replace?
    <details><summary>Answer</summary>ioeventfd replaces a KVM_EXIT_MMIO round trip to the VMM for a guest write to a notify address: KVM signals an eventfd in the kernel instead. irqfd replaces an ioctl to inject an interrupt: any eventfd write raises the guest interrupt.</details>
14. VHE vs. nVHE?
    <details><summary>Answer</summary>VHE runs the host kernel at EL2, so entering the guest needs no extra transition. nVHE runs it at EL1 with a small EL2 component, costing an extra EL1↔EL2 hop and state save per entry.</details>
15. What does pKVM protect against, and how does it handle DMA?
    <details><summary>Answer</summary>A compromised host kernel reading or mapping guest memory. EL2 owns all stage-2 tables, including the host's, and the IOMMU, so neither host CPU accesses nor host-programmed DMA can reach guest-owned pages. It costs the VHE fast path and host-side inspection of the guest.</details>
16. What is the difference between a protected and a non-protected VM under AVF, and why does it matter for an app like Android's Linux Terminal?
    <details><summary>Answer</summary>Both run under pKVM with crosvm. A protected VM's memory is donated to the guest and unmapped from the host, so the host can't read it; a non-protected VM is an ordinary KVM guest whose memory the host can see. A general-purpose Linux environment holds no secrets that must be hidden from Android, so it runs non-protected and needs a chip whose firmware allows that.</details>
