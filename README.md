# OpenAI Consumer Devices: OS / Linux Kernel interview prep

Crash-course tutorials, runnable code and a question bank for OpenAI's Consumer Devices "OS Engineer" and "OS Engineer, Linux Kernel" roles. The reader is a userspace virtualization (VMM) engineer: each chapter starts from what you know on the VMM side and builds up to the kernel side. Keep this repository private.

**Start here:** [plan/sprint-plan.md](plan/sprint-plan.md) has the schedule, the interview loop and the recruiter checklist.

Every chapter has the same shape: *Why it matters* → *At a glance* (concepts first, then Linux) → sections, each split into *The concept* (any OS) and *In Linux*, with figures → a `<details>` self-test. Kernel names are kept to a short list, and each one is explained in brackets the first time it appears.

## Chapters

| # | Study guide | # | Coding and question banks |
| --- | --- | --- | --- |
| 1 | [Memory management](chapters/01-memory-management.md) | 11 | [Systems coding patterns in C](chapters/11-systems-coding-patterns-in-c.md) |
| 2 | [Concurrency and synchronization](chapters/02-concurrency-and-synchronization.md) | 13 | [Question bank: coding](chapters/13-openai-question-bank-coding.md) |
| 3 | [Kernel/userspace interfaces](chapters/03-kernel-userspace-interfaces.md) | 14 | [Question bank: systems and kernel](chapters/14-openai-question-bank-systems-and-kernel.md) |
| 4 | [KVM internals and Arm virtualization](chapters/04-kvm-internals-and-arm-virtualization.md) | 15 | [Behavioral, project deep dive, cloud-design fallback](chapters/15-openai-question-bank-system-design-and-behavioral.md) |
| 5 | [Debugging, tracing and observability](chapters/05-debugging-tracing-and-observability.md) | 16 | [Kernel-flavoured coding problems](chapters/16-kernel-flavoured-coding-problems.md) |
| 6 | [Scheduling](chapters/06-scheduling.md) | | |
| 7 | [Power management and boot](chapters/07-power-management-and-boot.md) | | |
| 8 | [Security and isolation](chapters/08-security-and-isolation.md) | | |
| 9 | [Device and driver model](chapters/09-device-and-driver-model.md) | | |
| 10 | [Rust in the kernel](chapters/10-rust-in-the-kernel.md) | | |
| 12 | [Device OS design walkthroughs](chapters/12-device-os-design-walkthroughs.md) | | |
| 17 | [Filesystems, storage and crash consistency](chapters/17-filesystems-storage-and-crash-consistency.md) | | |
| 18 | [User-space platform: services, IPC, crashes, time, graphics, keys](chapters/18-userspace-platform-ipc-graphics-and-security-services.md) | | |
| 19 | [Networking stack](chapters/19-networking-stack.md) | | |
| 20 | [Kernel development workflow: patches, testing, bisect](chapters/20-kernel-development-workflow.md) | | |

[SOURCES.md](SOURCES.md) lists what the material was checked against.

## Code

```sh
make test         # build code/c and code/cpp with ASan+UBSan (no recovery) and run every self-test
make tsan         # threaded programs under ThreadSanitizer (ASLR off; GCC 13 TSan needs it on 6.8)
make docs         # render chapters 11, 13, 16 from their .md.in, with listings pulled from code/
make check-docs   # fail if a rendered chapter is out of date with code/
make -C code/kernel   # compile-check kernel samples (needs kernel headers; never loaded)
make rust         # build and run code/rust/guard.rs
```

Chapters 11, 13 and 16 are generated: edit the `.md.in` and run `make docs`. Every solution is tested against a brute-force or exact reference, and the threaded ones under TSan. Demos that need privileges: `uffd_demo` (root or `vm.unprivileged_userfaultfd=1`), `psi_monitor` (`/proc/pressure`; a 1 s window needs `CAP_SYS_RESOURCE`).

## Not verified

- Kernel modules were compiled against 6.8 headers, never loaded. `demo_plat.c` has one `-Wunused-function` warning.
- ftrace/perf/bpftrace commands (Chapter 5) were syntax-checked only. The arm64 oops in 5 is constructed, not captured.
- Latency, power and wear numbers in 12, 17 and 18 are illustrative and labelled as such.
- Reported interview questions come from general prep sites. None is confirmed for this team. Chapter 14 Groups B–D and 16.1–16.4 are inference from the postings.

The kernel samples carry `GPL-2.0` SPDX tags. `rust_minimal.rs` comes from the Linux source tree.
