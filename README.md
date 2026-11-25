# OpenAI Consumer Devices: OS / Linux Kernel interview prep

Crash-course tutorials, runnable code and a question bank for OpenAI's Consumer Devices "OS Engineer" and "OS Engineer, Linux Kernel" roles. The reader is a userspace virtualization engineer: someone who builds the **VMM** (virtual machine monitor), the user-space program that creates virtual machines and drives KVM, the Linux kernel module that runs virtual machines, but who hasn't worked inside the kernel. Each chapter starts from what you know on the VMM side and builds up to the kernel side. Keep this repository private.

**Start here:** [plan/sprint-plan.md](plan/sprint-plan.md) has the schedule, the interview loop and the recruiter checklist.

Every chapter has the same shape:

1. *Why it matters*: which role and which interview round the chapter serves.
2. *At a glance*: the whole chapter as a short plain-English story, followed by *Key terms*, a list that defines every term the summary uses.
3. Numbered sections. In the study guides, each one is split into *The concept*, which explains the idea as it applies to any OS, and *In Linux*, which shows how Linux does it, with figures and code.
4. A self-test: questions with the answers hidden in collapsible `<details>` blocks, so you can check yourself.

No term is used before it is explained. Each Linux name (a function, a structure, a kernel thread) gets a full sentence on what it is and why you'd care the first time it appears.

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

The solutions in the coding chapters are real programs under `code/`, and they test themselves. These commands build and run them:

```sh
make test         # build code/c and code/cpp with ASan+UBSan (no recovery) and run every self-test
make tsan         # threaded programs under ThreadSanitizer (ASLR off; GCC 13 TSan needs it on 6.8)
make docs         # render chapters 11, 13, 16 from their .md.in, with listings pulled from code/
make check-docs   # fail if a rendered chapter is out of date with code/
make -C code/kernel   # compile-check kernel samples (needs kernel headers; never loaded)
make rust         # build and run code/rust/guard.rs
```

What the terms in those comments mean:

- **Sanitizers** are compiler options that add checks at run time. **ASan** (AddressSanitizer) stops the program at the first out-of-bounds access or use of freed memory. **UBSan** (UndefinedBehaviorSanitizer) stops it at undefined C behaviour such as signed integer overflow. "No recovery" means the first error aborts the program, so a test can't pass with an error in it. **TSan** (ThreadSanitizer) reports two threads touching the same memory without synchronization.
- **ASLR off for TSan:** ASLR (address space layout randomization) places a program's memory at random addresses each run. On the 6.8 kernel used here, ASLR uses enough random bits that GCC 13's TSan finds memory where it doesn't expect any and aborts, so `make tsan` runs the binaries with randomization disabled.
- **Rendered chapters:** chapters 11, 13 and 16 are generated, so the code listings in them are always the tested code. Edit the `.md.in` and run `make docs`; `make check-docs` catches a chapter that has drifted from `code/`.
- **Kernel samples** are small kernel modules (code loaded into the running kernel). They are compiled against the kernel's headers to prove they build, but never loaded.

Every solution is tested against a brute-force or exact reference (a slow but obviously correct version whose answers the fast version must match), and the threaded ones under TSan.

Two demos need privileges, so `make test` skips them:

- `uffd_demo` handles its own page faults with userfaultfd (section 1.12). It needs root, or the setting `vm.unprivileged_userfaultfd=1`, because by default the kernel restricts userfaultfd for unprivileged users.
- `psi_monitor` watches memory pressure through `/proc/pressure` (section 1.8). A 1-second window needs `CAP_SYS_RESOURCE`, a privilege normally held only by root.

## Not verified

- Kernel modules were compiled against 6.8 headers, never loaded. `demo_plat.c` has one `-Wunused-function` warning (the compiler noting a function that is defined but never called).
- ftrace/perf/bpftrace commands (Chapter 5) were syntax-checked only. The arm64 oops in 5 (the crash report the kernel prints when it hits a bug) is constructed, not captured from a real crash.
- Latency, power and wear numbers in 12, 17 and 18 are illustrative and labelled as such.
- Reported interview questions come from general prep sites. None is confirmed for this team. Chapter 14 Groups B–D and 16.1–16.4 are inference from the postings.

The kernel samples carry `GPL-2.0` SPDX tags (a one-line licence label at the top of each file, the form the kernel requires). `rust_minimal.rs` comes from the Linux source tree.
