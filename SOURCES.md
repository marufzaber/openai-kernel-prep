# Sources

Pages opened for this doc on Nov 23, 2026, and for the revision on Nov 24, 2026 (marked *Nov 24*). Kernel documentation links also appear inline where each fact is used.

**Roles**

- [Operating Systems Engineer | Consumer Devices](https://openai.com/careers/operating-systems-engineer-or-consumer-devices-san-francisco/) (OpenAI)
- [Operating Systems Engineer, Linux Kernel | Consumer Devices](https://openai.com/careers/operating-systems-engineer-linux-kernel-or-consumer-devices-san-francisco/) (OpenAI)
- [Embedded Systems SWE, Linux Kernel & BSP](https://openai.com/careers/embedded-systems-software-engineer-linux-kernel-and-bsp-or-consumer-devices-san-francisco/) (source of the 4-days-onsite policy)
- *Nov 24:* both role pages re-read in full; the links the candidate received (`lnkd.in/gDVRRTMq`, `lnkd.in/g6wWtvFK`) redirect to the two roles above. Neither posting states an onsite policy.

**Interview process and reported questions**

- [OpenAI interview questions and process](https://interviewing.io/openai-interview-questions) (interviewing.io)
- [OpenAI software engineer interview guide](https://www.aced.io/guides/openai-software-engineer-interview) (Aced, formerly Exponent)
- [OpenAI system design interview](https://www.tryexponent.com/blog/openai-system-design-interview) (Exponent)
- [OpenAI coding interviews: real questions](https://www.hellointerview.com/blog/openai-coding-questions) (Hello Interview)
- [OpenAI coding question bank](https://www.linkjob.ai/interview-questions/openai-coding-interview/) (Linkjob)
- [OpenAI embedded engineer guide](https://dataford.io/interview-guides/openai/embedded-engineer) (Dataford)
- [OpenAI interview questions](https://igotanoffer.com/en/advice/openai-interview-questions) (IGotAnOffer; search summary only)
- *Nov 24:* [OpenAI interview guide](https://openai.com/interview-guide/) (OpenAI; formats, AI-tool policy, what engineering interviews look for)
- *Nov 24:* [OpenAI interview process 2026](https://prepare.sh/articles/openai-interview-process-2026) (prepare.sh), [OpenAI SWE guide](https://www.interviewquery.com/interview-guides/openai-software-engineer) (Interview Query; search summary only), [OpenAI on Glassdoor](https://www.glassdoor.com/Interview/OpenAI-Interview-Questions-E2210885.htm) (search summary only: 27-day average)
- *Nov 24:* dependency version check: [1point3acres](https://www.1point3acres.com/interview/post/7100047), [hack2hire](https://www.hack2hire.com/forum/6a81faa2701a76fc6843864a), [Blind: the eight recurring problems](https://www.teamblind.com/post/interview-experience-at-open-ai-lczesqph) (all search summaries only)
- *Nov 24:* no first-hand report of the Consumer Devices OS or kernel loop was found on Glassdoor, Blind or Reddit.

**Kernel documentation (docs.kernel.org)**

- Memory: [userfaultfd](https://docs.kernel.org/admin-guide/mm/userfaultfd.html), [PSI](https://docs.kernel.org/accounting/psi.html), [Multi-Gen LRU](https://docs.kernel.org/admin-guide/mm/multigen_lru.html), [vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html), [cgroup v2](https://docs.kernel.org/admin-guide/cgroup-v2.html), [THP](https://docs.kernel.org/admin-guide/mm/transhuge.html), [zram](https://docs.kernel.org/admin-guide/blockdev/zram.html), [pin\_user\_pages](https://docs.kernel.org/core-api/pin_user_pages.html), [arm64 memory layout](https://docs.kernel.org/arch/arm64/memory.html)
- Concurrency: [lock types](https://docs.kernel.org/locking/locktypes.html), [What is RCU?](https://docs.kernel.org/RCU/whatisRCU.html), [KCSAN](https://docs.kernel.org/dev-tools/kcsan.html)
- Interfaces and KVM: [ioctl guide](https://docs.kernel.org/driver-api/ioctl.html), [KVM API](https://docs.kernel.org/virt/kvm/api.html)
- Debugging: [ftrace](https://docs.kernel.org/trace/ftrace.html), [KASAN](https://docs.kernel.org/dev-tools/kasan.html), [ramoops](https://docs.kernel.org/admin-guide/ramoops.html)
- Scheduling and power: [EEVDF](https://docs.kernel.org/scheduler/sched-eevdf.html), [energy-aware scheduling](https://docs.kernel.org/scheduler/sched-energy.html), [cpufreq](https://docs.kernel.org/admin-guide/pm/cpufreq.html), [runtime PM](https://docs.kernel.org/power/runtime_pm.html), [sleep states](https://docs.kernel.org/admin-guide/pm/sleep-states.html), [suspend and interrupts](https://docs.kernel.org/power/suspend-and-interrupts.html)
- *Nov 24,* storage: [VFS](https://docs.kernel.org/filesystems/vfs.html), [blk-mq](https://docs.kernel.org/block/blk-mq.html), [ext4](https://docs.kernel.org/filesystems/ext4/index.html), [f2fs](https://docs.kernel.org/filesystems/f2fs.html), [fscrypt](https://docs.kernel.org/filesystems/fscrypt.html), [fs-verity](https://docs.kernel.org/filesystems/fsverity.html), [dm-crypt](https://docs.kernel.org/admin-guide/device-mapper/dm-crypt.html), [UFS](https://docs.kernel.org/scsi/ufs.html), [io_uring(7)](https://man7.org/linux/man-pages/man7/io_uring.7.html)
- *Nov 24,* platform and graphics: [KMS](https://docs.kernel.org/gpu/drm-kms.html), [dma-buf](https://docs.kernel.org/driver-api/dma-buf.html), [input](https://docs.kernel.org/input/input.html), [Wayland](https://wayland.freedesktop.org/docs/html/), [systemd.service](https://www.freedesktop.org/software/systemd/man/latest/systemd.service.html), [systemd.exec](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)
- Security and drivers: [seccomp](https://docs.kernel.org/userspace-api/seccomp_filter.html), [dm-verity](https://docs.kernel.org/admin-guide/device-mapper/verity.html), [generic IRQ](https://docs.kernel.org/core-api/genericirq.html), [DMA API](https://docs.kernel.org/core-api/dma-api-howto.html), [Rust general information](https://docs.kernel.org/rust/general-information.html)

**Android and news**

- [AVF architecture (pKVM)](https://source.android.com/docs/core/virtualization/architecture), [lmkd](https://source.android.com/docs/core/perf/lmkd), [Virtual A/B](https://source.android.com/docs/core/ota/virtual_ab) (AOSP)
- [Stabilizing per-VMA locking](https://lwn.net/Articles/937943), [The end of the kernel Rust experiment](https://lwn.net/Articles/1049831/), [The state of the kernel Rust experiment](https://lwn.net/Articles/1050174/), [Kernel prepatch 6.12-rc1](https://lwn.net/Articles/992185/) (LWN)
- [C Binder driver removed in Linux 7.4](https://phoronix.com/news/Linux-7.4-Char-Misc) (Phoronix)
- *Nov 24:* [PostgreSQL's fsync() surprise](https://lwn.net/Articles/752063/) (LWN), [Learnings from kCTF VRP's 42 Linux kernel exploits](https://security.googleblog.com/2023/06/learnings-from-kctf-vrps-42-linux.html) (Google Security Blog; io_uring)
- [rust\_minimal.rs](https://raw.githubusercontent.com/torvalds/linux/master/samples/rust/rust_minimal.rs) (kernel sample)

**Nov 25 research pass** (fact-check of every earlier "unverified" claim, Chapters 19–20, 2026 interview reports):

- ch20: docs.kernel.org/process/{2.Process,submitting-patches,stable-kernel-rules,handling-regressions,coding-assistants,generated-content,maintainer-netdev}.html; /admin-guide/bug-bisect.html; /dev-tools/{kunit/start,kselftest,sparse,coccinelle}.html; /kbuild/llvm.html; kernel.org/category/releases.html; source.android.com/docs/core/architecture/kernel/{android-common,generic-kernel-image}; github.com/arighi/virtme-ng; b4.docs.kernel.org; syzbot docs; smatch; kernelci.org
- ch19: docs.kernel.org/networking/{napi,scaling,segmentation-offloads,skbuff,af_xdp,tuntap,ip-sysctl}.html; /admin-guide/sysctl/net.html; /driver-api/80211/cfg80211.html; /bpf/redirect.html; net/core/hotdata.c and net-procfs.c; man7 tcp(7); LWN 469652 (BQL), 885729 (drop reasons); kernelnewbies Linux_6.6 (tcx); wireless.docs.kernel.org glossary; AOSP ebpf-traffic-monitor, android-packet-filter, bluetooth
- ch10-18: lwn 1049831, 1050174, 956321, 825750; phoronix Linux-7.4-Char-Misc; lore CVE-2025-68260; chromium.org memory-safety; cisa memory-safety; rust-for-linux.com/rust-version-policy; interviewlegend.com/guides/openai; prachub.com/companies/openai (+ fault-tolerant work queue); medium exponent "interview at openai in 2026"; hack2hire openai 2026; fastprep.io/openai-interview; docs.oasis-open.org virtio v1.2; source.android.com tests/debug, ota/virtual_ab; developer.android.com SystemClock; learn.microsoft.com CreateIoRing; QEMU invocation docs; docs.kernel.org timers/hrtimers, filesystems/path-lookup, filesystems/seq_file, driver-api/device_link, core-api/workqueue, userspace-api/netlink/intro

**Not verified against a source.** A few statements rest on general knowledge: per-operation cost estimates (system call, VM exit, context switch), the 16 KB page-size notes for Apple silicon and Android 15, and the example budgets in Chapter 12. They're marked as rough or as examples where they appear. *Nov 24:* the same applies to the latency-budget numbers in Chapter 18.5 and the flash page size in 17.4, and to the Group C answers on Wi-Fi and USB, which are general knowledge.
