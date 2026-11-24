# Sources

Pages opened for this doc on Nov 23, 2026. Kernel documentation links also appear inline where each fact is used.

**Roles**

- [Operating Systems Engineer | Consumer Devices](https://openai.com/careers/operating-systems-engineer-or-consumer-devices-san-francisco/) (OpenAI)
- [Operating Systems Engineer, Linux Kernel | Consumer Devices](https://openai.com/careers/operating-systems-engineer-linux-kernel-or-consumer-devices-san-francisco/) (OpenAI)
- [Embedded Systems SWE, Linux Kernel & BSP](https://openai.com/careers/embedded-systems-software-engineer-linux-kernel-and-bsp-or-consumer-devices-san-francisco/) (source of the 4-days-onsite policy)

**Interview process and reported questions**

- [OpenAI interview questions and process](https://interviewing.io/openai-interview-questions) (interviewing.io)
- [OpenAI software engineer interview guide](https://www.aced.io/guides/openai-software-engineer-interview) (Aced, formerly Exponent)
- [OpenAI system design interview](https://www.tryexponent.com/blog/openai-system-design-interview) (Exponent)
- [OpenAI coding interviews: real questions](https://www.hellointerview.com/blog/openai-coding-questions) (Hello Interview)
- [OpenAI coding question bank](https://www.linkjob.ai/interview-questions/openai-coding-interview/) (Linkjob)
- [OpenAI embedded engineer guide](https://dataford.io/interview-guides/openai/embedded-engineer) (Dataford)
- [OpenAI interview questions](https://igotanoffer.com/en/advice/openai-interview-questions) (IGotAnOffer; search summary only)

**Kernel documentation (docs.kernel.org)**

- Memory: [userfaultfd](https://docs.kernel.org/admin-guide/mm/userfaultfd.html), [PSI](https://docs.kernel.org/accounting/psi.html), [Multi-Gen LRU](https://docs.kernel.org/admin-guide/mm/multigen_lru.html), [vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html), [cgroup v2](https://docs.kernel.org/admin-guide/cgroup-v2.html), [THP](https://docs.kernel.org/admin-guide/mm/transhuge.html), [zram](https://docs.kernel.org/admin-guide/blockdev/zram.html), [pin\_user\_pages](https://docs.kernel.org/core-api/pin_user_pages.html), [arm64 memory layout](https://docs.kernel.org/arch/arm64/memory.html)
- Concurrency: [lock types](https://docs.kernel.org/locking/locktypes.html), [What is RCU?](https://docs.kernel.org/RCU/whatisRCU.html), [KCSAN](https://docs.kernel.org/dev-tools/kcsan.html)
- Interfaces and KVM: [ioctl guide](https://docs.kernel.org/driver-api/ioctl.html), [KVM API](https://docs.kernel.org/virt/kvm/api.html)
- Debugging: [ftrace](https://docs.kernel.org/trace/ftrace.html), [KASAN](https://docs.kernel.org/dev-tools/kasan.html), [ramoops](https://docs.kernel.org/admin-guide/ramoops.html)
- Scheduling and power: [EEVDF](https://docs.kernel.org/scheduler/sched-eevdf.html), [energy-aware scheduling](https://docs.kernel.org/scheduler/sched-energy.html), [cpufreq](https://docs.kernel.org/admin-guide/pm/cpufreq.html), [runtime PM](https://docs.kernel.org/power/runtime_pm.html), [sleep states](https://docs.kernel.org/admin-guide/pm/sleep-states.html), [suspend and interrupts](https://docs.kernel.org/power/suspend-and-interrupts.html)
- Security and drivers: [seccomp](https://docs.kernel.org/userspace-api/seccomp_filter.html), [dm-verity](https://docs.kernel.org/admin-guide/device-mapper/verity.html), [generic IRQ](https://docs.kernel.org/core-api/genericirq.html), [DMA API](https://docs.kernel.org/core-api/dma-api-howto.html), [Rust general information](https://docs.kernel.org/rust/general-information.html)

**Android and news**

- [AVF architecture (pKVM)](https://source.android.com/docs/core/virtualization/architecture), [lmkd](https://source.android.com/docs/core/perf/lmkd), [Virtual A/B](https://source.android.com/docs/core/ota/virtual_ab) (AOSP)
- [Stabilizing per-VMA locking](https://lwn.net/Articles/937943), [The end of the kernel Rust experiment](https://lwn.net/Articles/1049831/), [The state of the kernel Rust experiment](https://lwn.net/Articles/1050174/), [Kernel prepatch 6.12-rc1](https://lwn.net/Articles/992185/) (LWN)
- [C Binder driver removed in Linux 7.4](https://phoronix.com/news/Linux-7.4-Char-Misc) (Phoronix)
- [rust\_minimal.rs](https://raw.githubusercontent.com/torvalds/linux/master/samples/rust/rust_minimal.rs) (kernel sample)

**Not verified against a source.** A few statements rest on general knowledge: per-operation cost estimates (system call, VM exit, context switch), the 16 KB page-size notes for Apple silicon and Android 15, and the example budgets in Chapter 12. They're marked as rough or as examples where they appear.
