# Chapter 4: KVM internals and Arm virtualization

> **Why it matters:** the Linux Kernel posting lists virtualization, and it's your strongest area. Expect the deep-dive round to go one layer below the ioctls: what KVM does inside `KVM_RUN`, how a guest fault gets resolved, how dirty tracking works, and how Arm's EL2 and pKVM isolate a guest from the host.

## At a glance

- **A hypervisor** runs guest kernels unmodified by letting them execute directly on the CPU and trapping only the operations that touch shared state (privileged registers, device memory, unmapped pages).
- **Hardware virtualization** (VT-x/AMD-V on x86, EL2 on Arm) adds a guest mode the CPU can run in natively, plus a second page-table stage, so the hypervisor no longer has to rewrite or shadow anything.
- **KVM is a kernel module that turns Linux into the hypervisor.** A VM is a process, each vCPU is an ordinary host thread scheduled like any other, and guest RAM is ordinary anonymous memory in that process.
- **Three fd levels:** `/dev/kvm` (system), the VM fd (memory, vCPUs, interrupt routing), the vCPU fd (`KVM_RUN`, registers). Each fd is an anonymous inode whose `private_data` points at a `struct kvm` or `struct kvm_vcpu`.
- **`KVM_RUN` is a loop inside the kernel:** handle pending requests, inject interrupts, disable IRQs, enter the guest, take the exit, dispatch by reason. Most exits are handled in the kernel and loop back; only the rest return to the VMM.
- **Exits that reach user space:** MMIO no in-kernel device claims, port I/O on x86, system events (PSCI off/reset), dirty ring full, memory-fault conversions, and pending signals (`-EINTR`).
- **Two-stage translation:** guest page tables map guest-virtual to guest-physical; KVM's stage-2 tables (EPT/NPT/Arm stage 2) map guest-physical to host-physical. A TLB miss with 4 levels at both stages costs up to 24 memory reads.
- **Stage-2 faults are lazy population:** KVM finds the memslot, resolves the VMM's virtual address through the host's normal fault path, and installs the stage-2 entry. No memslot means MMIO.
- **MMU notifiers** let the host reclaim, migrate or swap guest pages: the host tells KVM to zap the stage-2 entry, and the next guest access faults it back.
- **Dirty tracking** write-protects stage 2 and records the first write per page. Collect it as a per-slot **bitmap** (cost ∝ guest size) or per-vCPU **dirty ring** (cost ∝ pages dirtied, throttles the dirtying vCPU).
- **Arm exception levels:** EL0 apps, EL1 kernel, EL2 hypervisor, EL3 firmware. **VHE** runs the whole host kernel at EL2 (fast). **nVHE** keeps it at EL1 with a small EL2 stub. **pKVM** uses the nVHE split on purpose and stops trusting the host kernel.
- **pKVM isolates a protected VM** by owning every stage-2 table, including the host's own, and the IOMMU, so neither the host CPU nor host-programmed DMA can touch guest memory.

## 4.1 What a hypervisor does

A **hypervisor** (or virtual machine monitor) runs several operating systems on one machine, each believing it owns the hardware. It has to virtualize three things: the CPU (privileged instructions and registers), memory (each guest thinks its RAM starts at address 0) and devices.

The classic technique is **trap-and-emulate**. Run the guest kernel deprivileged, directly on the CPU. Whenever it executes a sensitive instruction, the CPU traps to the hypervisor, which emulates the instruction's effect on the virtual machine's state and resumes the guest. This works only if every sensitive instruction traps (the Popek–Goldberg condition). Early x86 broke that rule: some instructions silently behaved differently in user mode instead of trapping.

| Approach | How sensitive operations are caught | Cost | Example |
| --- | --- | --- | --- |
| Trap-and-emulate | Guest runs deprivileged; the CPU traps | Fine if traps are rare | Classic mainframes |
| Binary translation | Hypervisor rewrites guest kernel code on the fly | Complex, translation overhead | Early VMware on x86 |
| Paravirtualization | Guest is modified to call the hypervisor (hypercalls) | Needs a modified guest | Xen PV, virtio drivers |
| Hardware-assisted | CPU has a guest mode and a configurable set of traps | Exits cost roughly a microsecond | KVM on VT-x, AMD-V, Arm EL2 |

**Hardware-assisted virtualization** is what KVM uses. The CPU gets a guest mode (VMX non-root on Intel, EL1/EL0 under an EL2 hypervisor on Arm). The hypervisor configures which events trap (on Arm, bits in `HCR_EL2` (the Hypervisor Configuration Register that selects which guest operations trap to EL2)). A trap out of guest mode is a **VM exit**; the return is a **VM entry**. Memory is virtualized with a second translation stage (section 4.4), which replaced the older and expensive **shadow page tables** (hypervisor-maintained copies of every guest page table).

Paravirtualization didn't go away: it moved to devices. **virtio** drivers in the guest talk to the host through shared-memory queues, which is far cheaper than emulating a real NIC register by register.

## 4.2 KVM's object model: three levels of fd

**KVM** is a Linux kernel module that exposes hardware virtualization through ioctls. Everything else (device models, migration, the boot flow) lives in a user-space VMM such as QEMU, crosvm or Firecracker. KVM does not schedule anything: a vCPU runs only while a host thread sits inside `ioctl(KVM_RUN)`, so the host scheduler decides when the guest runs.

You've driven this API from the VMM side. The useful mental shift for the interview: every ioctl you call is a function call into a kernel object, and "the guest is running" just means "a host thread is inside `KVM_RUN` and the CPU is in guest mode".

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

*Figure 4.1: each fd is a handle on one kernel object. System ioctls go to `/dev/kvm`, VM-wide state to the VM fd, per-CPU state and `KVM_RUN` to a vCPU fd.*

| fd | Typical ioctls | Kernel object |
| --- | --- | --- |
| `/dev/kvm` | `KVM_CREATE_VM`, `KVM_CHECK_EXTENSION`, `KVM_GET_VCPU_MMAP_SIZE` | None (global) |
| VM fd | `KVM_SET_USER_MEMORY_REGION(2)`, `KVM_CREATE_VCPU`, `KVM_IRQFD`, `KVM_IOEVENTFD`, `KVM_CREATE_DEVICE`, `KVM_GET_DIRTY_LOG` | `struct kvm` |
| vCPU fd | `KVM_RUN`, `KVM_GET/SET_ONE_REG`, `KVM_ARM_VCPU_INIT` | `struct kvm_vcpu` |

What happens in the kernel when you call these:

- **`KVM_CREATE_VM`** allocates a `struct kvm` (one VM: its memslots, a reference to the VMM's `mm`, the `mmu_lock` protecting stage-2 tables, the vCPU array, interrupt routing and I/O buses). It registers an MMU notifier on the VMM's `mm` (section 4.4) and returns an fd from `anon_inode_getfd()` (makes an fd backed by no real file; its `private_data` points at the object).
- **`KVM_CREATE_VCPU`** allocates a `struct kvm_vcpu` (one virtual CPU: saved guest registers, pending requests, and the shared run page) and another anonymous fd. Offset 0 of that fd's `mmap` is **`struct kvm_run`** (the page shared with user space that carries the exit reason and its details).
- **`KVM_SET_USER_MEMORY_REGION`** installs a **memslot**, `struct kvm_memory_slot` (maps a guest-physical range to a range of the VMM's virtual addresses). It does not touch stage 2; pages are mapped lazily on first guest access. Nice to know: vCPUs read the memslot array under SRCU (a "sleepable RCU" scheme where readers take no lock and an updater publishes a new array, then waits for old readers to finish), so a memslot update never blocks a running vCPU.
- vCPU ioctls are meant to be called from the thread that created the vCPU ([API doc](https://docs.kernel.org/virt/kvm/api.html)). The generic code (`virt/kvm/kvm_main.c`) takes `vcpu->mutex` and hands off to architecture code in `arch/x86/kvm` or `arch/arm64/kvm`.

## 4.3 Inside `KVM_RUN`: the run loop and exits

![Figure 4.2: the KVM_RUN loop](../figures/fig-4-1-kvm-run-loop.png)

*Figure 4.2: the inner loop (prepare, guest, handle) stays in the kernel. Only exits the kernel can't finish take the outer loop through the VMM.*

The steps from `ioctl()` to the first guest instruction and back:

1. **Enter.** `kvm_vcpu_ioctl()` (the vCPU fd's ioctl handler) takes `vcpu->mutex` and checks `kvm_run->immediate_exit`; if it's set it returns `-EINTR` at once.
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

The VMM side of the loop, as real API usage:

```c
/* One vCPU thread. run = mmap(vcpu_fd, 0, KVM_GET_VCPU_MMAP_SIZE). */
for (;;) {
	if (ioctl(vcpu_fd, KVM_RUN, 0) < 0) {
		if (errno == EINTR)          /* signal or immediate_exit: check for stop */
			continue;
		return -errno;
	}
	switch (run->exit_reason) {
	case KVM_EXIT_MMIO:          /* device emulation; completes on the next KVM_RUN */
		mmio_access(run->mmio.phys_addr, run->mmio.data,
			    run->mmio.len, run->mmio.is_write);
		break;
	case KVM_EXIT_SYSTEM_EVENT:  /* arm64 PSCI SYSTEM_OFF / SYSTEM_RESET */
		return run->system_event.type;
	case KVM_EXIT_DIRTY_RING_FULL:
		harvest_dirty_rings();   /* section 4.5 */
		break;
	default:
		return -EIO;
	}
}
```

Facts to have ready:

- **Cost:** an exit handled in the kernel is roughly a microsecond or less; a round trip to user space is several times that. Measure on your hardware.
- **MMIO completes on re-entry.** For a load, the VMM writes `run->mmio.data` and KVM copies it into the guest register on the next `KVM_RUN`. Before saving vCPU state for migration, re-enter with `immediate_exit` set to complete the pending access without running more guest code.
- **Kicking a vCPU:** inside the kernel, `kvm_vcpu_kick()` (sends an IPI, an inter-processor interrupt, to the physical CPU running the vCPU so it exits guest mode) is how requests and interrupts reach a running guest. This is also what your irqfd write triggers underneath. From user space, signal the vCPU thread or set `kvm_run->immediate_exit`.
- **Halt polling:** when the guest idles (`WFI`/`HLT`), KVM spins briefly before blocking the thread. It trades host CPU for wake-up latency; `KVM_CAP_HALT_POLL` caps it per VM ([docs](https://docs.kernel.org/virt/kvm/halt-polling.html)).
- **The vCPU is preemptible.** The host scheduler can preempt or migrate the vCPU thread like any other; KVM saves and reloads guest CPU state around it (nice to know: via "preempt notifiers"), so the guest moves between physical CPUs transparently.

**How to talk about this as a VMM engineer:** "From user space I see one blocking ioctl. Underneath it's a loop that handles most exits in the kernel at roughly microsecond cost; my job in the VMM is to keep the remaining exits rare, which is why we use ioeventfd, irqfd and in-kernel interrupt controllers."

## 4.4 Guest memory: two-stage translation and stage-2 faults

**Virtual vs. physical, in one line:** a program uses virtual addresses; the MMU translates them through page tables (a tree of tables, 512 entries per 4 KB table on 64-bit, 9 address bits per level) to physical RAM addresses, caching results in the TLB (Chapter 1). A VM adds a second translation.

**Guest physical memory** is what the guest kernel believes is RAM. In KVM it's the region you `mmap` in the VMM and register as a memslot. So there are three kinds of address:

- **GVA** (guest virtual): what guest programs use.
- **GPA** (guest physical; Arm calls it IPA, intermediate physical address): what the guest kernel puts in its page tables.
- **HPA** (host physical): real RAM.

![Figure 4.3: two-stage translation](../figures/fig-4-3-two-stage-translation.svg)

*Figure 4.3: the hardware walks both stages on a TLB miss (top row). KVM builds stage 2 lazily through the memslot and the host's own page tables (bottom row).*

- **Stage 1** belongs to the guest. KVM never touches it; the guest changes its page tables without exits.
- **Stage 2** belongs to KVM (EPT on Intel, NPT on AMD, stage 2 on Arm, rooted in `VTTBR_EL2`). It maps GPA to HPA in ordinary 4 KB pages or 2 MB / 1 GB blocks.
- **The cost:** every guest page-table entry is itself at a GPA, so each stage-1 step needs a stage-2 walk. With 4 levels at both stages, a TLB miss can take (4+1)×(4+1)−1 = 24 memory reads instead of 4. Huge pages at stage 2 cut this sharply, which is why VMMs back guest RAM with THP or hugetlbfs.
- **TLB tagging:** entries are tagged with a VM identifier (VMID on Arm, VPID on x86), so switching VMs doesn't flush the TLB.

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

*Figure 4.4: a stage-2 fault is a memslot lookup plus an ordinary host fault, then a page-table insert. A missing memslot means the access was to a device.*

The entry points: arm64 `kvm_handle_guest_abort()` (classifies a stage-2 abort as memory or MMIO) calls `user_mem_abort()` (resolves the host page and installs the stage-2 mapping); on x86 the equivalent is `kvm_tdp_page_fault()` (the EPT/NPT fault handler).

**MMU notifiers** (`mmu_notifier`: callbacks the host mm invokes before it changes a process's page tables) are the other half. When the host reclaims, migrates, compacts or swaps a page of the VMM, KVM's callback zaps the matching stage-2 entry and flushes the TLB. The sequence-count check in Figure 4.4 catches a notifier that fired while the fault was in flight.

The consequence to say out loud: **guest RAM is ordinary host memory.** Swap, page migration, transparent huge pages (THP), same-page merging (KSM) and userfaultfd (the basis of postcopy migration) all apply to it, and nothing needs to be pinned. As a VMM engineer: "the memslot is just a VMA in my process; KVM borrows the host's page-fault and reclaim machinery and keeps stage 2 in sync with it."

**guest_memfd** (6.8) is the exception, built for confidential guests. `KVM_CREATE_GUEST_MEMFD` returns a file bound to one VM that user space can't map, read or write. `KVM_SET_USER_MEMORY_REGION2` attaches it to a memslot, per-page attributes mark ranges private or shared, and a private/shared mismatch the kernel can't resolve returns `KVM_EXIT_MEMORY_FAULT` so the VMM can convert the page.

## 4.5 Dirty tracking

Live migration copies guest memory while the guest runs, so it needs to know which pages changed since they were sent. KVM marks pages dirty in one of two ways:

- **Write protection** (all architectures): clear write permission in stage 2. The first write to each page faults; KVM records the page, restores write access and resumes. Logging also forces 4 KB granularity, so KVM splits huge stage-2 mappings when it starts.
- **PML** (Intel Page-Modification Logging): the CPU itself appends dirtied GPAs to a 512-entry buffer and exits when it fills, saving a fault per page.

It then hands the dirty set to user space in one of two forms. You've used both from the VMM; the figure shows what each costs.

![Figure 4.5: dirty bitmap vs dirty ring](../figures/fig-4-5-dirty-bitmap-vs-ring.svg)

*Figure 4.5: the bitmap is scanned in full every round; the ring holds only the pages that were dirtied, and the VMM chases KVM's write position.*

**Bitmap.** `KVM_GET_DIRTY_LOG` copies out one bit per page for a memslot. With `KVM_CAP_MANUAL_DIRTY_LOG_PROTECT2`, the get no longer clears and re-protects; you call `KVM_CLEAR_DIRTY_LOG` on 64-page-aligned chunks just before sending them. `KVM_DIRTY_LOG_INITIALLY_SET` starts with every bit set, so enabling logging doesn't write-protect all memory at once.

**Dirty ring.** One ring per vCPU of `struct kvm_dirty_gfn {flags, slot, offset}` entries, mmap'd from the vCPU fd. Enable `KVM_CAP_DIRTY_LOG_RING` right after `KVM_CREATE_VM` and before creating vCPUs; the size must be a power of two. A vCPU whose ring fills exits with `KVM_EXIT_DIRTY_RING_FULL`, which throttles exactly the vCPU doing the dirtying.

| | Bitmap | Dirty ring |
| --- | --- | --- |
| Cost per round | ∝ guest memory size | ∝ pages dirtied |
| Granularity | Per memslot | Per vCPU |
| Throttling | None built in | A full ring stops that vCPU |
| Writes outside vCPU context | Captured | Need a backup bitmap |

**Ring protocol.** Kick all vCPUs first (so PML buffers drain into the rings). For each ring, read entries in order while `flags == DIRTY`, record the page, set `flags = RESET`. Then call `KVM_RESET_DIRTY_RINGS`, which re-write-protects those pages, and only **then** read their contents. Reversed, a write between your read and the re-protect is never logged and you send a stale page.

File: [`code/c/dirty_ring.c`](../code/c/dirty_ring.c) (with a small test). Notice the acquire/release pair: the flag is the publication point between KVM and the VMM.

```c
/*
 * ring:      mmap(vcpu_fd, offset = KVM_DIRTY_LOG_PAGE_OFFSET * page_size)
 * ring_size: number of entries (a power of two), fixed when the cap is enabled
 * fetch:     this vCPU's read index, kept by user space across calls
 */
static uint32_t dirty_ring_harvest(struct kvm_dirty_gfn *ring, uint32_t ring_size,
				   uint32_t *fetch,
				   void (*mark_dirty)(uint32_t slot, uint64_t offset))
{
	uint32_t n = 0;

	for (;;) {
		struct kvm_dirty_gfn *e = &ring[*fetch & (ring_size - 1)];

		/* acquire/release: needed on arm64, harmless on x86 */
		if (__atomic_load_n(&e->flags, __ATOMIC_ACQUIRE) != KVM_DIRTY_GFN_F_DIRTY)
			break;                  /* unused or already harvested */
		mark_dirty(e->slot, e->offset);
		__atomic_store_n(&e->flags, KVM_DIRTY_GFN_F_RESET, __ATOMIC_RELEASE);
		(*fetch)++;
		n++;
	}
	return n;
}

/* After harvesting every vCPU: re-protect the pages, then read their data. */
static int dirty_ring_reset(int vm_fd)
{
	return ioctl(vm_fd, KVM_RESET_DIRTY_RINGS, 0);
}
```

Arm specifics: weakly ordered CPUs must enable `KVM_CAP_DIRTY_LOG_RING_ACQ_REL` instead of the plain ring cap. Pages dirtied outside any vCPU, such as the vGIC ITS tables saved at migration time, have no ring to land in, so `KVM_CAP_DIRTY_LOG_RING_WITH_BITMAP` adds a small backup bitmap.

**Precopy convergence on a whiteboard.** Let *M* be guest memory, *B* the transfer rate and *D* the dirty rate. Each round resends what was dirtied during the previous one, so rounds shrink by *D/B*:

```math
R_{i+1} = R_i \cdot \frac{D}{B}, \qquad \text{total sent} = \frac{M}{1 - D/B}, \qquad \text{downtime} \approx \frac{R_{\text{last}}}{B} + t_{\text{device state}}
```

It converges only if *D < B*. Worked example: 16 GiB guest, 10 Gb/s link (about 1,192 MiB/s), dirtying 300 MiB/s, so *D/B* ≈ 0.25:

| Round | Sent | Takes |
| --- | --- | --- |
| 0 | 16,384 MiB | 13.7 s |
| 1 | 4,123 MiB | 3.5 s |
| 2 | 1,038 MiB | 870 ms |
| 3 | 261 MiB | 219 ms |
| 4 | 66 MiB | 55 ms |
| 5 | 16.5 MiB | 14 ms |

With a 50 ms downtime budget, pause after round 4 and send round 5's 16.5 MiB while stopped. Total sent is about 21.4 GiB in 18.4 s. If *D* approaches *B*, you need throttling (the dirty ring gives it per vCPU), compression or postcopy.

## 4.6 Arm: exception levels, VHE, nVHE and pKVM

An **exception level** (EL) is Arm's privilege level; higher numbers are more privileged and an exception can only raise or keep the level. EL0 runs applications, EL1 a kernel, EL2 a hypervisor and EL3 secure firmware (the PSCI and TrustZone monitor). Stage-2 translation, the trap controls in `HCR_EL2` and the world switch all live at EL2.

![Figure 4.6: Arm exception levels in nVHE, VHE and pKVM](../figures/fig-4-2-arm-exception-levels.png)

*Figure 4.6: the three modes differ only in what runs at EL2 and whether it trusts the host kernel above it.*

- **nVHE** (no Virtualization Host Extensions): the host kernel runs at EL1 and only a small KVM "hyp" component runs at EL2. Every guest entry is a hypercall from the host into EL2, then a world switch, so each exit costs an extra EL1↔EL2 transition and a save/restore of host EL1 state.
- **VHE** (ARMv8.1): setting `HCR_EL2.E2H` lets an unmodified kernel run at EL2, so the whole host kernel lives there and enters the guest directly. This is the fast mode for servers.
- **pKVM** (protected KVM, used by Android, enabled with `kvm-arm.mode=protected`) keeps the nVHE split deliberately. The EL2 code is small and stops trusting the host kernel after boot ([AOSP](https://source.android.com/docs/core/virtualization/architecture)).

How pKVM takes control and keeps it:

1. **Boot.** The bootloader enters the kernel at EL2. The kernel installs the pKVM hypervisor there, then drops itself to EL1. From then on the host kernel is outside the trusted computing base.
2. **The host gets a stage 2 too.** pKVM puts the host kernel behind its own stage-2 table (identity-mapped), and tracks the owner of every physical page: host, hypervisor or a specific guest.
3. **Memory is donated.** When a protected VM (pVM) faults in a page, the host donates it; pKVM unmaps it from the host's stage 2 and maps it into the guest's. A host access to it now faults at EL2.
4. **Sharing is explicit.** The guest shares specific pages back with a hypercall. That's how virtio works: the guest forces DMA through a bounce buffer (swiotlb) in shared pages, so the host-side device model only ever sees what the guest chose to share.
5. **Reclaim is explicit.** Pages come back to the host only when the VM is torn down (after pKVM wipes them) or through the balloon.

**Device isolation.** Taking memory away from the host CPU isn't enough: a host driver could program a DMA-capable device to read guest memory. So pKVM also controls the IOMMU (the SMMU on Arm, section 9.5) from EL2 and gives each device page tables that exclude pages owned by guests. Devices assigned directly to a pVM are mapped only into that pVM's memory.

What pKVM changes for a VMM engineer:

- **No host-side inspection.** The VMM can't read protected guest memory or registers, so VMM-driven precopy migration and host-side debugging don't apply to pVMs.
- **Slower exits.** You lose the VHE fast path, and the hypervisor validates every host request.
- **User space:** Android's Virtualization Framework runs pVMs with crosvm (a VMM in Rust) and a minimal guest OS, Microdroid.

Arm's hardware answer to the same problem is **CCA** (Confidential Compute Architecture, Armv9 Realms), where a firmware monitor rather than EL2 software enforces guest isolation. pKVM is what ships on Android devices today.

Your pitch: a device that runs agents on private data or untrusted code needs isolation stronger than a process sandbox. Protected VMs are the mechanism that exists on Arm now, and you've spent years on the VMM side of that boundary.

## 4.7 Interrupts and I/O without exits

The fastest exit is the one that never happens. KVM moves the hot I/O paths into the kernel:

- **In-kernel interrupt controller.** arm64 has the **vGIC**: KVM emulates the distributor and loads pending virtual interrupts into the GIC's hardware list registers before each entry, so the guest acknowledges and completes them without trapping. x86 emulates the local APIC; APICv or posted interrupts deliver without an exit.
- **irqfd:** writing to an eventfd raises a guest interrupt. In resample mode for level-triggered lines, a second eventfd tells user space when the guest issued the EOI.
- **ioeventfd:** a guest write to a registered MMIO address signals an eventfd inside the kernel instead of returning `KVM_EXIT_MMIO`.
- **virtio + vhost:** virtio queues are shared rings in guest memory. The guest's kick is an ioeventfd and the completion interrupt is an irqfd, so with an in-kernel (vhost) or separate-thread backend the data path never goes through the vCPU's `KVM_RUN` loop.
- **Time:** arm64 guests read the virtual arch timer directly; KVM only emulates the timer interrupt. x86 guests use kvmclock and TSC scaling. Migration must carry the clock so guest time doesn't jump.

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

*Figure 4.7: a virtio request with ioeventfd and irqfd. The VMM's vCPU thread never sees it.*

## Self-test

1. What is trap-and-emulate, and why couldn't classic x86 do it?
   <details><summary>Answer</summary>Run the guest deprivileged and let every sensitive instruction trap to the hypervisor, which emulates it. Some x86 instructions were sensitive but didn't trap in user mode, so they silently misbehaved; that led to binary translation and paravirtualization until VT-x/AMD-V.</details>
2. What kernel object is behind a vCPU fd, and what is offset 0 of its mmap?
   <details><summary>Answer</summary>A `struct kvm_vcpu`, reached through the anonymous inode's `private_data`. Offset 0 is `struct kvm_run`, the shared page with the exit reason and its details.</details>
3. What happens between `ioctl(KVM_RUN)` and the first guest instruction?
   <details><summary>Answer</summary>Take the vCPU mutex, check `immediate_exit`, process `KVM_REQ_*` requests, inject pending interrupts, disable host IRQs and re-check for signals and requests, then VM entry (VMRESUME or the EL2 world switch).</details>
4. Which exits return to user space?
   <details><summary>Answer</summary>Unclaimed MMIO (and port I/O on x86), system events such as PSCI off/reset, dirty ring full, memory-fault conversions, forwarded hypercalls, and a pending signal (`-EINTR`). Everything else loops inside the kernel.</details>
5. Why can a TLB miss in a guest cost 24 memory reads?
   <details><summary>Answer</summary>Each of the 4 stage-1 table reads is at a guest-physical address that needs its own 4-level stage-2 walk, and the final GPA needs one more: (4+1)×(4+1)−1 = 24. Stage-2 huge pages reduce it.</details>
6. Walk through a stage-2 fault.
   <details><summary>Answer</summary>Exit with the faulting GPA; find the memslot (none means MMIO); compute the VMM virtual address; resolve it to a host page through the normal host fault path; check the MMU-notifier sequence and retry if it changed; install the stage-2 entry under `mmu_lock`; re-enter, and the instruction re-executes.</details>
7. Why can guest memory be swapped?
   <details><summary>Answer</summary>It's ordinary host memory mapped through memslots. The MMU notifier zaps the stage-2 entry when the host reclaims the page, and the next guest access faults it back in.</details>
8. Bitmap or dirty ring?
   <details><summary>Answer</summary>The ring costs in proportion to pages dirtied and throttles the dirtying vCPU when full. The bitmap costs in proportion to guest size but captures writes made outside vCPU context. On arm64 use the ACQ_REL ring plus the backup bitmap.</details>
9. Why call `KVM_RESET_DIRTY_RINGS` before reading page contents?
   <details><summary>Answer</summary>The reset re-write-protects the pages. If you read first, a guest write between the read and the re-protect is never logged, and the destination keeps a stale page.</details>
10. VHE vs. nVHE?
    <details><summary>Answer</summary>VHE runs the host kernel at EL2, so entering the guest needs no extra transition. nVHE runs it at EL1 with a small EL2 stub, costing an extra EL1↔EL2 hop and state save per entry.</details>
11. What does pKVM protect against, and how does it handle DMA?
    <details><summary>Answer</summary>A compromised host kernel reading or mapping guest memory. EL2 owns all stage-2 tables, including the host's, and the IOMMU, so neither host CPU accesses nor host-programmed DMA can reach guest-owned pages. It costs the VHE fast path and host-side inspection such as precopy migration.</details>
12. How does a virtio request avoid exiting to the VMM?
    <details><summary>Answer</summary>The guest's queue notify is an ioeventfd, handled in the kernel by signaling the backend; the completion is an irqfd that KVM injects through the in-kernel interrupt controller.</details>
