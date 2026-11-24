# Chapter 4: KVM internals and Arm virtualization

You know the ioctl side. Interviewers will go one layer down: what the kernel does inside `KVM_RUN`, how a guest fault gets resolved, and how dirty tracking differs by architecture. On a device the architecture is arm64, and the hypervisor that matters is pKVM.

## 4.1 The kernel's object model

- `KVM_CREATE_VM` returns an fd backed by a `struct kvm`. It holds the memslots, a reference to the VMM's `mm`, the `mmu_lock`, the vCPU array, interrupt routing and the I/O buses.
- `KVM_CREATE_VCPU` creates a `struct kvm_vcpu`. Its `kvm_run` page is what you `mmap` at offset 0 of the vCPU fd.
- Generic code lives in `virt/kvm/kvm_main.c`. Architecture code is in `arch/x86/kvm` (with `vmx/` and `svm/`) and `arch/arm64/kvm` (with `hyp/`).
- Memslots are read under SRCU (`kvm->srcu`), so vCPU threads never block a memslot update and can sleep while reading.
- **MMU notifiers** tie KVM to the host mm. When the host unmaps, migrates or reclaims a page of the VMM's address space, a notifier callback tears down the matching stage-2 mapping. That's why guest RAM can be swapped, compacted and written back like any other memory, without being pinned.

## 4.2 Inside KVM\_RUN

![Figure 4.1: the KVM_RUN loop · 6 steps, 1 decision](../figures/fig-4-1-kvm-run-loop.png)

Figure 4.1. The inner loop (prepare, guest, handle) stays in the kernel. Only exits the kernel can't finish take the outer loop through the VMM.

On x86:

```text
ioctl(vcpu_fd, KVM_RUN)
└─ kvm_vcpu_ioctl()                      virt/kvm/kvm_main.c; takes vcpu->mutex
   └─ kvm_arch_vcpu_ioctl_run()          arch/x86/kvm/x86.c
      └─ vcpu_run()                      loops until something needs user space
         └─ vcpu_enter_guest()
            ├─ handle pending requests   KVM_REQ_*: TLB flush, clock update, events
            ├─ inject interrupts and exceptions
            ├─ IRQs off; last check for signals and new requests
            ├─ vmx_vcpu_run()            VMLAUNCH/VMRESUME ... VM exit
            ├─ IRQs on; the host takes the interrupt that caused the exit
            └─ vmx_handle_exit()         dispatch by exit reason
               ├─ returns 1: handled in the kernel, loop and re-enter
               └─ returns 0: fill kvm_run->exit_reason, return to user space
```

On arm64:

```text
kvm_arch_vcpu_ioctl_run()                arch/arm64/kvm/arm.c
└─ loop:
   ├─ check_vcpu_requests()
   ├─ kvm_vgic_flush_hwstate()           load pending virtual interrupts
   ├─ kvm_arm_vcpu_enter_exit()          → __kvm_vcpu_run(): world switch at EL2
   ├─ kvm_vgic_sync_hwstate()
   └─ handle_exit()                      dispatch by ESR_EL2 exception class
      ├─ data or instruction abort → kvm_handle_guest_abort()   stage-2 fault or MMIO
      ├─ HVC / SMC                 → PSCI and hypercalls
      ├─ WFI / WFE                 → kvm_handle_wfx()           block or yield
      └─ system register trap      → emulate
```

Facts to have ready ([KVM API](https://docs.kernel.org/virt/kvm/api.html)):

- **Cost:** an exit handled in the kernel is on the order of a microsecond or less. A round trip to user space is several times that. These are rough orders of magnitude; measure on your hardware.
- **What returns to user space:** MMIO or port I/O that no in-kernel device or ioeventfd claims, forwarded hypercalls, `KVM_EXIT_DIRTY_RING_FULL`, `KVM_EXIT_MEMORY_FAULT`, or a pending signal (`-EINTR`).
- **Kicking a vCPU:** inside the kernel, `kvm_vcpu_kick()` sends an IPI to force an exit. From user space, send the thread a signal or set `kvm_run->immediate_exit`. KVM polls that field once at the start of `KVM_RUN` and returns `-EINTR` if it's set.
- **MMIO completes on re-entry.** After `KVM_EXIT_MMIO`, the instruction only finishes when you call `KVM_RUN` again. Before saving vCPU state for migration, re-enter with `immediate_exit` set to complete the pending operation without running more guest code.
- **Halt polling:** when the guest idles (HLT or WFI), KVM spins briefly before descheduling the vCPU. It trades host CPU for wake-up latency. `KVM_CAP_HALT_POLL` caps the poll time per VM.

## 4.3 Guest memory and stage-2 faults

A guest address is translated twice: guest page tables map guest-virtual to guest-physical, and stage-2 tables (EPT on Intel, NPT on AMD, stage-2 on Arm) map guest-physical to host-physical. A memslot ties a guest-physical range to a virtual address range in the VMM.

The fault path, with x86 TDP names and the arm64 equivalent:

```text
guest touches an unmapped guest-physical address
└─ EPT violation exit        (arm64: stage-2 abort → kvm_handle_guest_abort → user_mem_abort)
   └─ kvm_tdp_page_fault()
      ├─ find the memslot for the gfn; none → treat as MMIO
      ├─ resolve gfn → host pfn through the VMM's page tables;
      │  if the host page isn't present, this runs the host fault path of Chapter 1
      ├─ recheck the MMU-notifier sequence; retry if the host mapping changed
      └─ install the stage-2 entry under mmu_lock, then re-enter the guest
```

The consequence to say out loud: guest RAM is ordinary host memory. Reclaim, THP and userfaultfd all apply to it through the host fault path.

**guest\_memfd** (6.8) changes that for confidential guests. `KVM_CREATE_GUEST_MEMFD` returns a file that is bound to one VM and, by default, can't be mapped, read or written by user space. `KVM_SET_USER_MEMORY_REGION2` binds it to a memslot, per-page attributes mark ranges private or shared, and a conversion the kernel can't resolve surfaces as `KVM_EXIT_MEMORY_FAULT`.

## 4.4 Dirty tracking

| Mechanism | How a page gets marked | Where |
| --- | --- | --- |
| Write protection | Stage-2 write permission is cleared; the first write faults; KVM records the page and restores write access | All architectures |
| PML | The CPU logs dirtied guest-physical addresses into a 512-entry buffer and exits when it fills | Intel |

Two ways to collect:

- **Bitmap:** `KVM_GET_DIRTY_LOG` returns one bit per page per slot. With `KVM_CAP_MANUAL_DIRTY_LOG_PROTECT2`, the get no longer clears or re-protects; you call `KVM_CLEAR_DIRTY_LOG` on chunks (64-page granularity) just before sending them. `KVM_DIRTY_LOG_INITIALLY_SET` starts with every bit set, so enabling logging doesn't write-protect all memory at once.
- **Dirty ring:** one ring per vCPU of `{flags, slot, offset}` entries, enabled right after `KVM_CREATE_VM` and before any vCPU exists. The size must be a power of two. Cost scales with pages dirtied, not with guest size, and a vCPU that fills its ring exits with `KVM_EXIT_DIRTY_RING_FULL`, which throttles exactly the vCPU doing the dirtying.

Ring protocol: read entries in order while the flags equal DIRTY, set RESET on each, then call `KVM_RESET_DIRTY_RINGS` to re-protect those pages **before** reading their contents. Kick the vCPUs first so buffered PML entries are flushed into the rings.

File: [`code/c/dirty_ring.c`](../code/c/dirty_ring.c) (with a small test)

```c
/* Harvest one vCPU's KVM dirty ring (user-space side). */
#include <linux/kvm.h>
#include <stdint.h>
#include <sys/ioctl.h>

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

Arm specifics: weakly ordered CPUs must use `KVM_CAP_DIRTY_LOG_RING_ACQ_REL`. Pages dirtied outside vCPU context, such as saving vGIC ITS tables, have no ring to land in, so `KVM_CAP_DIRTY_LOG_RING_WITH_BITMAP` adds a small backup bitmap.

Dirty logging also forces 4 KB granularity, so KVM splits huge stage-2 mappings when logging starts.

**Precopy convergence on a whiteboard.** Let *M* be guest memory, *B* the transfer rate and *D* the dirty rate. Each round resends what was dirtied during the previous one, so round sizes shrink by the ratio *D/B*:

```math
R_{i+1} = R_i \cdot \frac{D}{B}, \qquad \text{total sent} = \frac{M}{1 - D/B}, \qquad \text{downtime} \approx \frac{R_{\text{last}}}{B} + t_{\text{device state}}
```

It converges only if *D < B*. Worked example for a 16 GiB guest on a 10 Gb/s link (about 1,192 MiB/s) dirtying 300 MiB/s, so *D/B* ≈ 0.25:

| Round | Sent | Takes |
| --- | --- | --- |
| 0 | 16,384 MiB | 13.7 s |
| 1 | 4,123 MiB | 3.5 s |
| 2 | 1,038 MiB | 870 ms |
| 3 | 261 MiB | 219 ms |
| 4 | 66 MiB | 55 ms |
| 5 | 16.5 MiB | 14 ms |

With a 50 ms downtime budget you pause after round 4 and send round 5's 16.5 MiB while stopped. Total sent is about 21.4 GiB in 18.4 s. If *D* approaches *B*, you need throttling, compression or postcopy.

## 4.5 Interrupts and I/O

- **In-kernel interrupt controllers:** x86 emulates the local APIC and IOAPIC, and APICv or posted interrupts deliver without an exit. arm64 has the vGIC, which loads pending interrupts into GIC list registers before each entry.
- **irqfd:** signaling an eventfd raises a guest interrupt. In resample mode for level-triggered lines, a second eventfd tells user space when the guest issued the EOI.
- **ioeventfd:** a guest write to a registered address signals an eventfd in the kernel instead of exiting.
- **virtio:** queues are shared rings in guest memory. The guest's kick is an ioeventfd and the device's interrupt is an irqfd, so with vhost the data path never enters the VMM.
- **Time:** arm64 guests use the virtual arch timer, emulated by KVM. x86 guests use kvmclock and TSC scaling. Migration must carry the clock so guest time doesn't jump.

## 4.6 Arm: EL2, VHE, nVHE and pKVM

Arm has four exception levels: EL0 for applications, EL1 for a kernel, EL2 for a hypervisor and EL3 for secure firmware. KVM/arm64 runs in one of three arrangements.

![Figure 4.2: Arm exception levels · nVHE, VHE and pKVM](../figures/fig-4-2-arm-exception-levels.png)

Figure 4.2. The three modes differ only in what runs at EL2 and whether it trusts the host kernel above it.

- **nVHE:** the host kernel runs at EL1 and only a small KVM "hyp" component runs at EL2. Every guest entry is a hypercall from the host into EL2 and then a world switch.
- **VHE** (ARMv8.1): the whole host kernel runs at EL2, so KVM needs no extra transition. This is the fast mode for servers.
- **pKVM** uses the nVHE split on purpose. The EL2 code is small and stops trusting the host kernel after boot. It gives the host its own stage-2 table, tracks who owns every page, and unmaps a protected VM's memory from the host ([AOSP](https://source.android.com/docs/core/virtualization/architecture)).

What pKVM changes for a VMM engineer:

- **Boot:** the bootloader enters the kernel at EL2. The kernel installs pKVM, then drops itself to EL1. From then on the host kernel is outside the trusted base.
- **Memory:** guest pages are donated to the VM. The guest shares specific pages back by hypercall, which is how virtio buffers work, and returns pages through the balloon.
- **DMA:** the IOMMU is controlled from EL2, so a host driver can't point a device at guest memory.
- **Limits:** the host can't read protected guest memory, so classic VMM-driven precopy doesn't apply. `KVM_SET_GUEST_DEBUG` returns `EPERM` for protected VMs, and `KVM_PRE_FAULT_MEMORY` is unsupported with pKVM.
- **User space:** Android's Virtualization Framework runs protected VMs with crosvm, a VMM written in Rust, and a minimal guest OS called Microdroid.

Your pitch here: a device that runs agents on private data or untrusted code needs isolation stronger than a process sandbox. Protected VMs are the mechanism that exists on Arm today, and you've spent years on the VMM side of that boundary.

## Self-test

1. **What happens between `ioctl(KVM_RUN)` and the first guest instruction?** vCPU mutex, pending requests, interrupt injection, IRQs off with a final signal check, then VM entry.
2. **Which exits return to user space?** Unclaimed MMIO or port I/O, forwarded hypercalls, dirty ring full, memory fault, or a signal.
3. **Why can guest memory be swapped?** It's host memory mapped through memslots. MMU notifiers drop the stage-2 entry when the host reclaims the page, and the next guest access faults it back in.
4. **Bitmap or dirty ring?** The ring costs in proportion to pages dirtied and throttles per vCPU. The bitmap costs in proportion to guest size but handles non-vCPU writers.
5. **Why reset the ring before reading page contents?** Otherwise a write that lands after your read but before re-protection is never logged, and the page is sent stale.
6. **VHE vs. nVHE?** In VHE the host kernel is at EL2. In nVHE it's at EL1 with a small EL2 stub, which costs an extra transition per entry.
7. **What does pKVM protect against, and what does it cost?** A compromised host kernel reading or mapping guest memory. It costs the VHE fast path, and features that rely on the host seeing guest memory.
