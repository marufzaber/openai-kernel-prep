# Chapter 4: KVM internals and Arm virtualization

> **Why it matters:** the Linux Kernel posting lists virtualization, and it's your strongest area. Expect the deep-dive round to go one layer below the ioctls: how any hypervisor virtualizes CPU, memory and I/O, then what KVM does inside `KVM_RUN`, how a guest fault gets resolved, and how Arm's EL2 and pKVM isolate a guest from the host.

## At a glance

**The concepts (any OS):**

- **A hypervisor** runs several operating systems on one machine, each believing it owns the hardware. It must virtualize three things: the CPU, memory and devices.
- **Trap-and-emulate:** run the guest kernel directly on the CPU but deprivileged; every sensitive operation traps to the hypervisor, which emulates its effect and resumes the guest. Works only if every sensitive instruction traps.
- **Hardware assist** adds a CPU "guest mode" with a configurable list of events that trap. A trap out is a **VM exit**, the return a **VM entry**; each round trip costs roughly a microsecond, so the hypervisor's job is to keep exits rare.
- **Memory needs two translations:** guest-virtual → guest-physical (the guest's page tables) → host-physical (the hypervisor's tables). Modern CPUs walk both in hardware; a TLB miss can then cost up to 24 memory reads instead of 4.
- **Guest RAM is allocated lazily:** the hypervisor maps a guest page only when the guest first touches it, and can take pages back (swap, reclaim) because the next access simply traps again.
- **Three ways to virtualize a device:** emulate a real one (an exit per register access), paravirtualize it (shared-memory queues, one notification per batch; virtio), or pass a real device through (an IOMMU confines its DMA to the guest).
- **Confidential VMs** stop trusting the host OS: a small, more privileged component owns the guest's memory mappings and the IOMMU, so a compromised host can't read the guest.

**In Linux:**

- **KVM turns the Linux kernel into the hypervisor.** A VM is a process, each vCPU an ordinary host thread inside `ioctl(KVM_RUN)`, and guest RAM ordinary memory the VMM `mmap`'d. Devices live in the user-space VMM.
- **`KVM_RUN` is a loop inside the kernel:** enter the guest, take the exit, handle it in the kernel if possible and loop; only MMIO no in-kernel device claims, system events and signals return to the VMM.
- **Stage-2 faults populate guest memory** through the host's normal page-fault path; **MMU notifiers** zap stage-2 entries when the host reclaims, moves or swaps a page.
- **ioeventfd, irqfd and vhost** take the virtio data path out of the vCPU loop entirely.
- **Arm:** EL0 apps, EL1 kernel, EL2 hypervisor, EL3 firmware. **VHE** runs the host kernel at EL2 (fast); **nVHE** keeps it at EL1; **pKVM** uses the nVHE split on purpose so EL2 can stop trusting the host kernel.

## 4.1 What a hypervisor does

### The concept

A **hypervisor** (or virtual machine monitor) gives each guest OS the illusion of a whole machine. It virtualizes:

- **the CPU:** privileged instructions and registers (interrupt masking, page-table base, timers) must affect the *virtual* machine, not the real one;
- **memory:** each guest believes its RAM starts at address 0 and is all its own;
- **devices:** disks, NICs and interrupt controllers the guest drives with ordinary loads and stores.

The classic technique is **trap-and-emulate**. Run the guest kernel deprivileged, directly on the CPU, so ordinary instructions run at full speed. When it executes a **sensitive instruction** (one that reads or changes machine-wide state), the CPU traps to the hypervisor, which applies the instruction's effect to the virtual machine's saved state and resumes the guest.

```mermaid
sequenceDiagram
  participant G as Guest kernel (deprivileged)
  participant CPU as CPU
  participant H as Hypervisor
  G->>CPU: ordinary instructions run natively
  G->>CPU: sensitive instruction (e.g. write page-table base)
  CPU->>H: trap (VM exit) with the reason
  Note over H: emulate the effect on the<br/>virtual machine's state
  H->>CPU: resume guest (VM entry)
  CPU->>G: continue after the instruction
```

*Figure 4.1: trap-and-emulate. The guest runs natively until it touches shared state; only then does the hypervisor step in.*

This works only if every sensitive instruction traps (the **Popek–Goldberg condition**). Classic x86 broke the rule: some instructions silently behaved differently in user mode instead of trapping. That's why four approaches exist:

| Approach | How sensitive operations are caught | Cost | Example |
| --- | --- | --- | --- |
| Trap-and-emulate | Guest runs deprivileged; the CPU traps | Fine if traps are rare | Classic mainframes |
| Binary translation | Hypervisor rewrites guest kernel code on the fly | Complex, translation overhead | Early VMware on x86 |
| Paravirtualization | Guest is modified to call the hypervisor (hypercalls) | Needs a modified guest | Xen PV, virtio drivers |
| Hardware-assisted | CPU has a guest mode and a configurable set of traps | Exits cost roughly a microsecond | KVM, Hyper-V, Apple's Hypervisor.framework |

**Hardware-assisted virtualization** is what everything uses today. The CPU gets a guest mode, and the hypervisor configures which events trap out of it. Memory gets a second hardware translation stage (section 4.4), which replaced expensive software tricks.

**Type 1 vs. type 2** ("bare-metal" hypervisor vs. one hosted inside an OS) is mostly a historical label now. Hyper-V is type 1 with Windows itself running in a privileged "root partition"; KVM is a module that makes the Linux kernel the hypervisor; macOS's Hypervisor.framework gives user-space VMMs a similar create-VM, map-memory, run-vCPU-until-exit API.

### In Linux

KVM uses hardware assist: VMX non-root mode on Intel, SVM on AMD, and EL1/EL0 under an EL2 hypervisor on Arm. On Arm the trap list is a set of bits in `HCR_EL2` (the Hypervisor Configuration Register, which selects which guest operations trap to EL2).

Paravirtualization didn't go away: it moved to devices. **virtio** drivers in the guest talk to the host through shared-memory queues, which is far cheaper than emulating a real NIC register by register (section 4.5).

## 4.2 KVM's object model: three levels of fd

### The concept

Every hypervisor splits into a **small privileged part** that switches the CPU in and out of guest mode and owns the memory mappings, and a **larger, less privileged part** that models devices, loads firmware and decides policy. Keeping the privileged part small reduces what a bug in device emulation can break.

### In Linux

**KVM** is the privileged part: a Linux kernel module that exposes hardware virtualization through ioctls. Everything else (device models, the boot flow, snapshots) lives in a user-space VMM such as QEMU, crosvm or Firecracker. KVM does not schedule anything: a vCPU runs only while a host thread sits inside `ioctl(KVM_RUN)`, so the host scheduler decides when the guest runs.

The mental shift from the VMM side: every ioctl is a call into a kernel object, and "the guest is running" just means "a host thread is inside `KVM_RUN` and the CPU is in guest mode".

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
    SK["struct kvm<br/>memslots, mmu_lock,<br/>stage-2 root, vGIC"]
    V0["struct kvm_vcpu<br/>registers, requests,<br/>kvm_run page"]
  end
  D -.- G
  V -.- SK
  C0 -.- V0
```

*Figure 4.2: each fd is a handle on one kernel object. System ioctls go to `/dev/kvm`, VM-wide state to the VM fd, per-CPU state and `KVM_RUN` to a vCPU fd.*

| fd | Typical ioctls | Kernel object |
| --- | --- | --- |
| `/dev/kvm` | `KVM_CREATE_VM`, `KVM_CHECK_EXTENSION`, `KVM_GET_VCPU_MMAP_SIZE` | None (global) |
| VM fd | `KVM_SET_USER_MEMORY_REGION(2)`, `KVM_CREATE_VCPU`, `KVM_IRQFD`, `KVM_IOEVENTFD`, `KVM_CREATE_DEVICE` | `struct kvm` |
| vCPU fd | `KVM_RUN`, `KVM_GET/SET_ONE_REG`, `KVM_ARM_VCPU_INIT` | `struct kvm_vcpu` |

What happens in the kernel when you call these:

- **`KVM_CREATE_VM`** allocates a `struct kvm` (one VM: its memslots, a reference to the VMM's address space, the `mmu_lock` protecting stage-2 tables, the vCPU array, interrupt routing and I/O buses). It registers an MMU notifier on the VMM's address space (section 4.4) and returns an fd from `anon_inode_getfd()` (makes an fd backed by no real file; its `private_data` points at the object).
- **`KVM_CREATE_VCPU`** allocates a `struct kvm_vcpu` (one virtual CPU: saved guest registers, pending requests, and the shared run page) and another anonymous fd. Offset 0 of that fd's `mmap` is **`struct kvm_run`** (the page shared with user space that carries the exit reason and its details).
- **`KVM_SET_USER_MEMORY_REGION`** installs a **memslot**, `struct kvm_memory_slot` (maps a guest-physical range to a range of the VMM's virtual addresses). It does not touch stage 2; pages are mapped lazily on first guest access. Nice to know: vCPUs read the memslot array under SRCU (a "sleepable RCU" scheme where readers take no lock and an updater publishes a new array, then waits for old readers to finish), so a memslot update never blocks a running vCPU.
- vCPU ioctls are meant to be called from the thread that created the vCPU ([API doc](https://docs.kernel.org/virt/kvm/api.html)). The generic code (`virt/kvm/kvm_main.c`) takes `vcpu->mutex` and hands off to architecture code in `arch/x86/kvm` or `arch/arm64/kvm`.

## 4.3 Inside `KVM_RUN`: the run loop and exits

### The concept

Every hardware-assisted hypervisor runs the same loop per virtual CPU: prepare (deliver pending virtual interrupts), enter guest mode, run until something traps, look at why, handle it, repeat. Two design questions decide performance:

- **Where is each exit handled?** Cheap, common exits (a timer register, a page fault on guest RAM) should be handled close to the hardware; rare or policy-heavy ones (an access to an emulated disk) can go further out, to the device-model process, at several times the cost.
- **What happens when the guest idles?** A guest that executes "wait for interrupt" should give the physical CPU back, but sleeping and waking costs latency, so hypervisors often spin briefly first.

### In Linux

```mermaid
flowchart LR
  A["VMM thread:<br/>ioctl(KVM_RUN)"] --> B["KVM: prepare<br/>(requests, inject<br/>interrupts)"]
  B -- "VM entry" --> C["Guest runs until<br/>the CPU traps out"]
  C -- "VM exit" --> D{"KVM: can the<br/>kernel finish it?"}
  D -- "yes: loop" --> B
  D -- "no" --> E["KVM: fill kvm_run,<br/>return from ioctl"]
  E --> F["VMM handles it:<br/>MMIO, system<br/>event, signal"]
  F -- "KVM_RUN again" --> A
```

*Figure 4.3: the inner loop (prepare, guest, handle) stays in the kernel. Only exits the kernel can't finish take the outer loop through the VMM.*

The steps from `ioctl()` to the first guest instruction and back:

1. **Enter.** `kvm_vcpu_ioctl()` (the vCPU fd's ioctl handler) takes `vcpu->mutex`. The arch code first completes any MMIO/port I/O left over from the previous exit, then checks `kvm_run->immediate_exit`; if it's set it returns `-EINTR` without running the guest.
2. **Process requests.** Other threads ask a vCPU to do things (flush its TLB, reload the clock, re-check interrupts) by setting `KVM_REQ_*` bits and kicking it. The vCPU handles them now.
3. **Inject.** Pending virtual interrupts are loaded: on x86 into the VMCS, on arm64 into the GIC's list registers.
4. **Disable host IRQs and re-check** for signals and new requests. This closes the race where a kick arrives just before entry.
5. **Enter the guest.** x86: `VMRESUME`. arm64: a world switch at EL2 that saves host state and loads guest state.
6. **The guest runs** until something traps: a stage-2 fault, a trapped instruction, `WFI`/`HLT`, or a host interrupt.
7. **Exit.** Hardware records why (x86: the exit reason; arm64: `ESR_EL2` (the Exception Syndrome Register: exception class plus details) and the faulting address). Host IRQs are re-enabled, so the interrupt that caused the exit is handled now.
8. **Dispatch.** The exit handler returns "handled, loop" or "needs user space". In the second case it fills `kvm_run->exit_reason` and returns from the ioctl.

The same loop on each architecture, with the names you'd grep for:

```text
x86                                        arm64
kvm_arch_vcpu_ioctl_run()                  kvm_arch_vcpu_ioctl_run()     arch/arm64/kvm/arm.c
└─ vcpu_run()                              └─ loop:
   └─ vcpu_enter_guest()                      ├─ check_vcpu_requests()
      ├─ requests, inject events              ├─ kvm_vgic_flush_hwstate()
      ├─ vmx_vcpu_run()  VMRESUME             ├─ kvm_arm_vcpu_enter_exit()   world switch at EL2
      └─ vmx_handle_exit()                    ├─ kvm_vgic_sync_hwstate()
                                              └─ handle_exit()               by ESR_EL2 class
```

`vcpu_enter_guest()` (x86: one trip into the guest and back) and `handle_exit()` (arm64: dispatch on the exception class) are the two functions to name. On arm64 the classes map like this:

| Exit cause (arm64 exception class) | Handled by | Usually ends in |
| --- | --- | --- |
| Data/instruction abort at stage 2 | `kvm_handle_guest_abort()` | Map the page (kernel) or MMIO (kernel device or `KVM_EXIT_MMIO`) |
| `HVC`/`SMC` | PSCI and hypercall handlers | Kernel; CPU on/off in kernel, system off/reset → `KVM_EXIT_SYSTEM_EVENT` |
| `WFI`/`WFE` | `kvm_handle_wfx()` | Kernel: halt-poll, then block the vCPU thread until an interrupt |
| System register access | Trap-and-emulate tables | Kernel |
| Host interrupt | Nothing to do | Kernel; loop again |

**MMIO on Arm.** A guest store to an unmapped device address arrives as a stage-2 data abort, and the syndrome register tells KVM the access size, direction and register, so KVM can fill `kvm_run->mmio` without decoding the instruction. Nice to know: some instructions (e.g. load-pair) aren't described by the syndrome; KVM can't emulate those and, if the VMM opted in, returns `KVM_EXIT_ARM_NISV`.

Facts to have ready:

- **Exits that reach user space:** unclaimed MMIO (and port I/O on x86), system events (PSCI off/reset), memory-fault conversions for confidential guests, forwarded hypercalls, and a pending signal (`-EINTR`). Everything else loops inside the kernel.
- **Cost:** an exit handled in the kernel is roughly a microsecond or less; a round trip to user space is several times that.
- **MMIO completes on re-entry.** For a load, the VMM writes `run->mmio.data` and KVM copies it into the guest register on the next `KVM_RUN`. If you need to stop a vCPU right after such an exit (pause, reset, reading its registers), re-enter once with `immediate_exit` set so the access completes without running more guest code ([KVM API](https://docs.kernel.org/virt/kvm/api.html)).
- **Kicking a vCPU:** inside the kernel, `kvm_vcpu_kick()` (sends an IPI, an inter-processor interrupt, to the physical CPU running the vCPU so it exits guest mode) is how requests and interrupts reach a running guest. This is also what your irqfd write triggers underneath. From user space, signal the vCPU thread or set `kvm_run->immediate_exit`.
- **Halt polling:** when the guest idles (`WFI`/`HLT`), KVM spins briefly before blocking the thread. It trades host CPU for wake-up latency; `KVM_CAP_HALT_POLL` caps it per VM ([docs](https://docs.kernel.org/virt/kvm/halt-polling.html)).
- **The vCPU is preemptible.** The host scheduler can preempt the vCPU thread or move it to another physical CPU like any other thread; KVM saves and reloads guest CPU state around it (nice to know: via "preempt notifiers"), so the guest never notices.

**How to talk about this as a VMM engineer:** "From user space I see one blocking ioctl. Underneath it's a loop that handles most exits in the kernel at roughly microsecond cost; my job in the VMM is to keep the remaining exits rare, which is why we use ioeventfd, irqfd and in-kernel interrupt controllers."

## 4.4 Guest memory: two-stage translation and stage-2 faults

### The concept

Chapter 1 covered one translation (virtual → physical through page tables, cached in the TLB). A VM adds a second, so there are three kinds of address:

- **GVA** (guest virtual): what guest programs use.
- **GPA** (guest physical; Arm calls it IPA, intermediate physical address): what the guest kernel believes is RAM and puts in its page tables.
- **HPA** (host physical): real RAM.

Two ways to make the hardware honour both translations:

- **Shadow page tables** (older, software): the hypervisor write-protects the guest's page tables, traps every change, and keeps a combined GVA→HPA copy that the real MMU uses. Correct but exit-heavy.
- **Nested paging** (today, hardware): the guest owns GVA→GPA; the hypervisor owns a second table, GPA→HPA; the MMU walks both on a TLB miss. Guest page-table edits cause no exits.

Because the hypervisor owns the second table, it can **allocate guest RAM lazily** (map a page on first touch), **overcommit** (promise guests more RAM than exists), and **reclaim** (unmap a page and let the next guest access trap). Other hypervisors do the same; only the bookkeeping differs.

![Figure 4.4: two-stage translation](../figures/fig-4-3-two-stage-translation.svg)

*Figure 4.4: the hardware walks both stages on a TLB miss (top row). KVM builds stage 2 lazily through the memslot and the host's own page tables (bottom row).*

- **The cost:** every guest page-table entry is itself at a GPA, so each stage-1 step needs a stage-2 walk: up to 24 memory reads per TLB miss instead of 4 (section 1.4). Huge pages at stage 2 cut this sharply.
- **TLB tagging:** entries are tagged with a VM identifier (VMID on Arm, VPID on x86), so switching VMs doesn't flush the TLB.

### In Linux

- **Stage 1** belongs to the guest. KVM never touches it.
- **Stage 2** belongs to KVM (EPT on Intel, NPT on AMD, stage 2 on Arm, rooted in `VTTBR_EL2`). It maps GPA to HPA in ordinary 4 KB pages or 2 MB / 1 GB blocks.
- **Guest physical memory** is the region you `mmap` in the VMM and register as a memslot. To the host it's just a VMA (a range of the VMM's address space) like any other.

**A stage-2 fault** happens when the guest touches a GPA that has no stage-2 entry yet, or writes to one that's write-protected. It's how KVM populates guest memory on demand:

```mermaid
flowchart LR
  A["Guest touches GPA;<br/>VM exit with<br/>faulting GPA"] --> C{"Memslot<br/>covers it?"}
  C -- no --> M["MMIO: in-kernel<br/>device or<br/>KVM_EXIT_MMIO"]
  C -- yes --> D["GPA → VMM<br/>virtual address"]
  D --> E["Get host page<br/>(host fault path<br/>if absent)"]
  E --> F{"MMU notifier<br/>fired meanwhile?"}
  F -- yes --> A
  F -- no --> G["Install stage-2<br/>entry under<br/>mmu_lock"]
  G --> H["Re-enter guest;<br/>instruction<br/>re-executes"]
```

*Figure 4.5: a stage-2 fault is a memslot lookup plus an ordinary host fault, then a page-table insert. A missing memslot means the access was to a device.*

The entry points: arm64 `kvm_handle_guest_abort()` (classifies a stage-2 abort as memory or MMIO) calls `user_mem_abort()` (resolves the host page and installs the stage-2 mapping); on x86 the equivalent is `kvm_tdp_page_fault()` (the EPT/NPT fault handler).

**MMU notifiers** (`mmu_notifier`: callbacks the host memory manager invokes before it changes a process's page tables) are the other half. When the host reclaims, swaps, or moves a page of the VMM (compaction, NUMA balancing), KVM's callback zaps the matching stage-2 entry and flushes the TLB. The sequence-count check in Figure 4.5 catches a notifier that fired while the fault was in flight.

The consequence to say out loud: **guest RAM is ordinary host memory.** Swap, moving pages, transparent huge pages (THP), same-page merging (KSM) and userfaultfd (lets the VMM resolve guest page faults itself, section 1.12) all apply to it, and nothing needs to be pinned. As a VMM engineer: "the memslot is just a VMA in my process; KVM borrows the host's page-fault and reclaim machinery and keeps stage 2 in sync with it."

**guest_memfd** (6.8) is the exception, built for confidential guests. `KVM_CREATE_GUEST_MEMFD` returns a file bound to one VM that user space can't map, read or write. `KVM_SET_USER_MEMORY_REGION2` attaches it to a memslot, per-page attributes mark ranges private or shared, and a private/shared mismatch the kernel can't resolve returns `KVM_EXIT_MEMORY_FAULT` so the VMM can convert the page.

## 4.5 Device I/O and interrupts without exits

### The concept

A guest needs devices and interrupts. The three device strategies trade speed against generality:

| Strategy | Guest sees | Cost per I/O | Trade-off |
| --- | --- | --- | --- |
| Full emulation | A real device model (e.g. an e1000 NIC) | An exit per register access | Any unmodified driver works; slow |
| Paravirtual | A device designed for VMs (virtio) | One notification per batch; data in shared-memory queues | Needs a virtio driver; fast, portable |
| Passthrough | The real hardware | Near native | Needs an IOMMU to confine DMA; ties the VM to that device |

Interrupts need the same treatment. Delivering a virtual interrupt by exiting and editing guest state is slow, so CPUs add **virtual interrupt controllers**: the hypervisor writes a pending interrupt into hardware state, and the guest acknowledges and completes it without exiting. The fastest exit is the one that never happens.

### In Linux

KVM moves the hot I/O paths into the kernel:

- **In-kernel interrupt controller.** arm64 has the **vGIC**: KVM emulates the distributor and loads pending virtual interrupts into the GIC's hardware list registers before each entry, so the guest acknowledges and completes them without trapping. x86 emulates the local APIC; APICv or posted interrupts deliver without an exit.
- **irqfd:** writing to an eventfd raises a guest interrupt. In resample mode for level-triggered lines, a second eventfd tells user space when the guest issued the EOI.
- **ioeventfd:** a guest write to a registered MMIO address signals an eventfd inside the kernel instead of returning `KVM_EXIT_MMIO`.
- **virtio + vhost:** virtio queues are shared rings in guest memory. The guest's kick is an ioeventfd and the completion interrupt is an irqfd, so with an in-kernel (vhost) or separate-thread backend the data path never goes through the vCPU's `KVM_RUN` loop. Section 19.11 walks through virtio-net with vhost-net and a tap device.
- **Passthrough** is VFIO: the VMM gets the device's IOMMU domain and maps guest RAM into it (section 9.5).
- **Time:** arm64 guests read the virtual arch timer directly; KVM only emulates the timer interrupt. x86 guests use kvmclock and TSC scaling.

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

*Figure 4.6: a virtio request with ioeventfd and irqfd. The VMM's vCPU thread never sees it.*

**Interview angle:** "How would you make a virtual NIC fast?" Paravirtualize it (virtio), batch notifications, move the kick and completion onto ioeventfd/irqfd so the vCPU never exits to user space, and use vhost or a dedicated backend thread for the data path; passthrough if you can give up device sharing.

## 4.6 Arm: exception levels, VHE, nVHE and pKVM

### The concept

CPUs have **privilege levels** (x86 calls them rings, Arm calls them exception levels). Virtualization adds one more level above the OS kernel for the hypervisor. Where the host OS runs relative to that level is a design choice:

- **Host OS beside the hypervisor level:** the host kernel is trusted and every guest entry needs an extra hop.
- **Host OS inside the hypervisor level:** fastest, but the host kernel can see everything.
- **Host OS below a tiny hypervisor:** a **confidential** or **protected VM** design. The small hypervisor owns all memory mappings and stops trusting the big host kernel, so a compromised host can't read guest memory. On x86 the same goal is met in hardware with AMD SEV-SNP and Intel TDX.

### In Linux

On Arm, an **exception level** (EL) is Arm's privilege level; higher numbers are more privileged and an exception can only raise or keep the level. EL0 runs applications, EL1 a kernel, EL2 a hypervisor and EL3 secure firmware (the PSCI and TrustZone monitor). Stage-2 translation, the trap controls in `HCR_EL2` and the world switch all live at EL2.

![Figure 4.7: Arm exception levels in nVHE, VHE and pKVM](../figures/fig-4-2-arm-exception-levels.png)

*Figure 4.7: the three modes differ only in what runs at EL2 and whether it trusts the host kernel above it.*

- **nVHE** (no Virtualization Host Extensions): the host kernel runs at EL1 and only a small KVM "hyp" component runs at EL2. Every guest entry is a hypercall from the host into EL2, then a world switch, so each exit costs an extra EL1↔EL2 transition and a save/restore of host EL1 state.
- **VHE** (ARMv8.1): setting `HCR_EL2.E2H` lets an unmodified kernel run at EL2, so the whole host kernel lives there and enters the guest directly. This is the fast mode for servers.
- **pKVM** (protected KVM, used by Android, enabled with `kvm-arm.mode=protected`) keeps the nVHE split deliberately. The EL2 code is small and stops trusting the host kernel after boot ([AOSP](https://source.android.com/docs/core/virtualization/architecture)).

How pKVM takes control and keeps it:

1. **Boot.** The bootloader enters the kernel at EL2. The kernel installs the pKVM hypervisor there, then drops itself to EL1. From then on the host kernel is outside the trusted computing base.
2. **The host gets a stage 2 too.** pKVM puts the host kernel behind its own stage-2 table (identity-mapped), and tracks the owner of every physical page: host, hypervisor or a specific guest.
3. **Memory is donated.** When a protected VM (pVM) faults in a page, the host donates it; pKVM unmaps it from the host's stage 2 and maps it into the guest's. A host access to it now faults at EL2.
4. **Sharing is explicit.** The guest shares specific pages back with a hypercall. For virtio, the guest allocates its virtqueues and data buffers from one fixed window of shared memory and copies ("bounces") data through it (Linux's swiotlb bounce-buffer layer), so the host-side device model only sees what the guest chose to share.
5. **Reclaim is explicit.** Pages come back to the host when the VM stops (the hypervisor wipes them first) or when the guest relinquishes them with a hypercall.

**Device isolation.** Taking memory away from the host CPU isn't enough: a host driver could program a DMA-capable device to read guest memory. So pKVM requires an IOMMU (the SMMU on Arm, section 9.5) in front of every DMA-capable device, and the IOMMU driver runs at EL2 (as a vendor hypervisor module), so device page tables can't map pages owned by guests. The host kernel still does housekeeping, but EL2 enforces access.

What pKVM changes for a VMM engineer:

- **No host-side inspection.** The VMM can't read protected guest memory or registers, so host-side debugging, memory dumps and snapshots don't apply to pVMs.
- **Slower exits.** You lose the VHE fast path, and the hypervisor validates every host request.
- **User space:** the Android Virtualization Framework (AVF) runs VMs with crosvm (a VMM in Rust). Protected VMs run a minimal guest OS, Microdroid, for isolated workloads. AVF can also run **non-protected** VMs: Android 16's Linux Terminal app boots a Debian VM with virtio-blk/net/gpu/fs devices, and only works on SoCs whose firmware allows non-protected VMs ([LPC 2025 slides](https://lpc.events/event/19/contributions/2123/attachments/1730/3786/LPC%202025%20-%20A%20Linux%20VM%20on%20Android%20via%20AVF%20(Android%20MC).pdf)).

Arm's hardware answer to the same problem is **CCA** (Confidential Compute Architecture, Armv9 Realms), where a firmware monitor rather than EL2 software enforces guest isolation. pKVM is what ships on Android devices today.

Your pitch: a device that runs agents on private data or untrusted code needs isolation stronger than a process sandbox. Protected VMs are the mechanism that exists on Arm now, and you've spent years on the VMM side of that boundary.

## Self-test

1. What is trap-and-emulate, and why couldn't classic x86 do it?
   <details><summary>Answer</summary>Run the guest deprivileged and let every sensitive instruction trap to the hypervisor, which emulates it. Some x86 instructions were sensitive but didn't trap in user mode, so they silently misbehaved; that led to binary translation and paravirtualization until VT-x/AMD-V.</details>
2. What does hardware assist add, and what is a VM exit?
   <details><summary>Answer</summary>A guest mode the CPU runs natively plus a hypervisor-configured list of events that trap out of it, and a second translation stage for memory. A VM exit is the trap from guest mode to the hypervisor; it costs roughly a microsecond, so designs aim to make exits rare.</details>
3. Shadow page tables vs. nested paging?
   <details><summary>Answer</summary>Shadow: the hypervisor traps guest page-table writes and maintains a combined GVA→HPA table, which costs many exits. Nested: the guest owns GVA→GPA, the hypervisor owns GPA→HPA, and hardware walks both; no exits on guest page-table edits, but TLB misses cost more.</details>
4. Name three ways to virtualize a device and the trade-off of each.
   <details><summary>Answer</summary>Full emulation (any driver works, an exit per register access), paravirtual/virtio (fast batched shared-memory queues, needs a virtio driver), passthrough (near native, needs an IOMMU and ties the VM to the hardware).</details>
5. What kernel object is behind a vCPU fd, and what is offset 0 of its mmap?
   <details><summary>Answer</summary>A `struct kvm_vcpu`, reached through the anonymous inode's `private_data`. Offset 0 is `struct kvm_run`, the shared page with the exit reason and its details.</details>
6. What happens between `ioctl(KVM_RUN)` and the first guest instruction?
   <details><summary>Answer</summary>Take the vCPU mutex, complete any pending MMIO, check `immediate_exit`, process `KVM_REQ_*` requests, inject pending interrupts, disable host IRQs and re-check for signals and requests, then VM entry (VMRESUME or the EL2 world switch).</details>
7. Which exits return to user space?
   <details><summary>Answer</summary>Unclaimed MMIO (and port I/O on x86), system events such as PSCI off/reset, memory-fault conversions, forwarded hypercalls, and a pending signal (`-EINTR`). Everything else loops inside the kernel.</details>
8. Why can a TLB miss in a guest cost 24 memory reads?
   <details><summary>Answer</summary>Each of the 4 stage-1 table reads is at a guest-physical address that needs its own 4-level stage-2 walk, and the final GPA needs one more: (4+1)×(4+1)−1 = 24. Stage-2 huge pages reduce it.</details>
9. Walk through a stage-2 fault.
   <details><summary>Answer</summary>Exit with the faulting GPA; find the memslot (none means MMIO); compute the VMM virtual address; resolve it to a host page through the normal host fault path; check the MMU-notifier sequence and retry if it changed; install the stage-2 entry under `mmu_lock`; re-enter, and the instruction re-executes.</details>
10. Why can guest memory be swapped?
    <details><summary>Answer</summary>It's ordinary host memory mapped through memslots. The MMU notifier zaps the stage-2 entry when the host reclaims the page, and the next guest access faults it back in.</details>
11. VHE vs. nVHE?
    <details><summary>Answer</summary>VHE runs the host kernel at EL2, so entering the guest needs no extra transition. nVHE runs it at EL1 with a small EL2 stub, costing an extra EL1↔EL2 hop and state save per entry.</details>
12. What does pKVM protect against, and how does it handle DMA?
    <details><summary>Answer</summary>A compromised host kernel reading or mapping guest memory. EL2 owns all stage-2 tables, including the host's, and the IOMMU, so neither host CPU accesses nor host-programmed DMA can reach guest-owned pages. It costs the VHE fast path and host-side inspection of the guest.</details>
13. How does a virtio request avoid exiting to the VMM?
    <details><summary>Answer</summary>The guest's queue notify is an ioeventfd, handled in the kernel by signaling the backend; the completion is an irqfd that KVM injects through the in-kernel interrupt controller.</details>
14. What is the difference between a protected and a non-protected VM under AVF, and why does it matter for an app like Android's Linux Terminal?
    <details><summary>Answer</summary>Both run under pKVM with crosvm. A protected VM's memory is donated to the guest and unmapped from the host, so the host can't read it; a non-protected VM is an ordinary KVM guest whose memory the host can see. A general-purpose Linux environment holds no secrets that must be hidden from Android, so it runs non-protected and needs a SoC whose firmware allows that.</details>
