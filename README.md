# OpenAI Consumer Devices: OS / Linux Kernel interview prep

Study material and runnable code for the Operating Systems Engineer and Linux Kernel roles on OpenAI's Consumer Devices team. Generated on Nov 23, 2026 from the prep doc; this repo is the same content split into chapters, plus every code sample as a real file.

Keep this repository private.

## Contents

**Part 1: plan.** [Sprint plan](plan/sprint-plan.md): role snapshot, interview process, recruiter-call checklist, study map, 3-week schedule, risks.

**Part 2: technical study guide**

| # | Chapter |
| --- | --- |
| 1 | [Memory management](chapters/01-memory-management.md) |
| 2 | [Concurrency and synchronization](chapters/02-concurrency-and-synchronization.md) |
| 3 | [Kernel/userspace interfaces](chapters/03-kernel-userspace-interfaces.md) |
| 4 | [KVM internals and Arm virtualization](chapters/04-kvm-internals-and-arm-virtualization.md) |
| 5 | [Debugging, tracing and observability](chapters/05-debugging-tracing-and-observability.md) |
| 6 | [Scheduling](chapters/06-scheduling.md) |
| 7 | [Power management and boot](chapters/07-power-management-and-boot.md) |
| 8 | [Security and isolation](chapters/08-security-and-isolation.md) |
| 9 | [Device and driver model](chapters/09-device-and-driver-model.md) |
| 10 | [Rust in the kernel](chapters/10-rust-in-the-kernel.md) |
| 11 | [Systems coding patterns in C](chapters/11-systems-coding-patterns-in-c.md) |
| 12 | [Device OS design walkthroughs](chapters/12-device-os-design-walkthroughs.md) |

**Part 3: OpenAI question bank**

| # | Chapter |
| --- | --- |
| 13 | [OpenAI question bank: coding](chapters/13-openai-question-bank-coding.md) |
| 14 | [OpenAI question bank: systems and kernel](chapters/14-openai-question-bank-systems-and-kernel.md) |
| 15 | [OpenAI question bank: system design and behavioral](chapters/15-openai-question-bank-system-design-and-behavioral.md) |

[Sources](SOURCES.md) lists every page the material was checked against, and what was not checked.

## Code

| Directory | What | How to use |
| --- | --- | --- |
| `code/c` | Systems patterns and syscall demos in C | `make test` |
| `code/cpp` | Solutions to reported OpenAI coding questions, C++17 | `make test` |
| `code/kernel` | Kernel-style samples as buildable modules | `make -C code/kernel` (needs kernel headers; compile-check only) |
| `code/rust` | Ownership example; the kernel's minimal Rust module | `make rust` builds and runs `guard.rs` |

```sh
make test     # build with ASan + UBSan and run every self-testing program
make tsan     # re-run the threaded programs under ThreadSanitizer
make          # also builds the four demos in build/c (run those by hand)
```

The four demos need a kernel feature or privilege:

- `psi_monitor`: needs `/proc/pressure`. Its 1 s window needs `CAP_SYS_RESOURCE`; without it, change the window to 2 s.
- `uffd_demo`: needs root or `vm.unprivileged_userfaultfd=1`.
- `seccomp_filter`, `eventfd_epoll`: run anywhere on Linux.

## What was verified

- Every program under `code/c` and `code/cpp` compiled with `-Wall -Wextra` and passed its own tests under AddressSanitizer and UndefinedBehaviorSanitizer. The threaded ones also passed under ThreadSanitizer.
- The files under `code/kernel` compiled as modules against Linux 6.8 headers. They were never loaded or run.
- `code/rust/guard.rs` compiled and ran. `rust_minimal.rs` is the kernel's own sample with its parameters removed, and was not built.
- The ftrace, perf and bpftrace commands in Chapter 5 were not run. The bpftrace one-liners were syntax-checked only.
- The reported interview questions come from prep sites covering general software roles. None is confirmed for the Consumer Devices team.

## Licensing note

The kernel samples carry `GPL-2.0` SPDX tags, and `rust_minimal.rs` comes from the Linux source tree.
