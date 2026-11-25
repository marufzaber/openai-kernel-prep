# Start here: the 3-week plan

## At a glance

OpenAI's Consumer Devices team is hiring for two roles. The **Linux Kernel role** writes code inside the kernel, the core of the OS that controls memory, CPUs and hardware. The **OS Engineer role** also covers the programs that run just above the kernel. Target the Linux Kernel role (base $230K–$385K), because virtualization, your field, is one of the subsystems its posting lists. The OS Engineer role ($230K–$342K) is the fallback; it weights the user-space platform (Chapters 17–18) more.

**The interview loop.** A recruiter call, then one or two technical screens, then 4–6 hours of final interviews over 1–2 days, virtual by default. Formats vary by team, so confirm this team's loop with the recruiter.

**Coding rounds are practical builds, not puzzles.** You get one problem that grows through about four stages ("gates"): get it working, then add a feature, then make it concurrent, and so on. Clearing roughly two gates passes. A working first version early beats an elegant one late, because each gate builds on the version before it: with no working first version there are no later gates to clear. OpenAI says it grades "well-designed solutions, high-quality code, optimal performance, and good test coverage."

**AI tools depend on the round.** Some rounds allow AI coding assistants; most don't. A beta "agentic" round exists: 60 minutes in a codebase you've never seen, with an AI assistant allowed. Practise both modes.

**Your strengths.** You know the boundary between KVM (the Linux kernel module that runs virtual machines) and the user-space program that drives it, seen from the user-space side: the ioctl calls, guest memory, virtual devices. You also have your Local SSD live-migration project (Chapter 15), plus latency work, debugging across the kernel/user boundary, and isolation.

**Your gaps.** What happens *inside* the kernel. Arm's 64-bit architecture (arm64), which consumer devices use. Drivers (the kernel code that runs a piece of hardware). Power management. Upstream patches (changes sent to the public Linux project). Writing C under a timer. The plan spends most of its hours here, because the gaps are where an interviewer will find you weakest.

**Every weekday:** about 1 hour of C coding plus 1.5 hours on one chapter. Read each chapter's general OS concepts first and its Linux details second, and answer the same way in interviews: an interviewer can follow the concept answer even if you misremember a Linux name. Weekends: mock interviews, design prompts, the project slide deck.

**Never cut:** daily coding, Chapters 1–2 (memory and concurrency, the two topics every kernel interview reaches), the project deck, and two mock interviews with another person.

### Key terms

- **Kernel.** The part of the OS that runs with full hardware privilege and manages memory, CPU time and devices for every program. Chapter 3 explains how programs ask it for things.
- **User space.** Everything outside the kernel: apps, services, your VMM. It reaches the kernel only through system calls (section 3.1).
- **Subsystem.** One area of the kernel with its own code and maintainers, such as memory management, networking or virtualization.
- **KVM.** The Linux kernel module that runs virtual machines. Your VMM is the user-space program that drives it (Chapter 4).
- **ioctl.** A system call that sends a numbered command to a kernel driver through a file descriptor. Your VMM uses ioctls to talk to KVM (section 3.4).
- **`KVM_RUN`.** The ioctl a vCPU thread calls to run the guest. It returns when the guest needs something the kernel can't handle alone (section 4.3).
- **virtio.** The standard family of virtual devices (disk, network, and so on) that a guest talks to through shared-memory queues (section 3.5).
- **ioeventfd, irqfd.** Two ways KVM signals through a file descriptor instead of stopping in your VMM: ioeventfd fires when the guest writes a device register, and irqfd lets your VMM raise an interrupt in the guest (sections 3.6 and 4.5).
- **Live migration, Local SSD.** Moving a running VM to another server; Local SSD is a disk attached to the server itself, so its data must move too (Chapter 15).
- **arm64.** The 64-bit Arm CPU architecture used in phones and most consumer devices (sections 2.10 and 4.6).
- **Upstream.** The official Linux project that Linus Torvalds releases; "sending a patch upstream" means getting a change accepted there (Chapter 20).
- **Gate.** One stage of a growing coding problem (Chapter 13 lists the gates for each reported problem).
- **Mock.** A practice interview with someone playing the interviewer.

## The two roles

|  | OS Engineer | OS Engineer, Linux Kernel |
| --- | --- | --- |
| Core work | Kernel plus the user-space platform: init, services, IPC, updates, crash handling, security, platform APIs | Kernel subsystem changes carried up through user-space interfaces, tracing and patches |
| Must-haves | Kernel work, C and C++, core OS services, debugging across the boundary, OS security | One subsystem in depth (memory, storage, networking, peripherals, power, scheduling or virtualization), C, concurrency and lifetimes, interface design |
| Preferred | Rust, SELinux/seccomp/secure boot, eBPF/perf, power, Wayland/DRM/input latency, OTA | Rust in the kernel, upstream work, evidence-based trade-offs |

What the terms in the table mean, and where each is explained:

- **Init and services:** init is the first program the kernel starts; it then starts and supervises the long-running background programs (services) the device needs (section 18.1).
- **IPC (inter-process communication):** how separate programs send each other messages and data (section 18.2).
- **Updates (OTA, "over the air"):** installing a new OS version on a device remotely, safely enough that a failed update can't leave it unbootable (section 12.1).
- **Crash handling:** catching a crashed program's state and sending a report back (sections 12.4 and 18.3).
- **Platform APIs:** the interfaces the OS offers to apps.
- **Concurrency and lifetimes:** code that runs on several CPUs at once without corrupting shared data, and objects that are freed only when nobody can still use them (Chapter 2).
- **Interface design:** choosing how user space talks to the kernel so the interface can stay stable for years (Chapter 3).
- **Peripherals:** hardware attached to the main chip: cameras, sensors, USB devices (Chapter 9).
- **Rust in the kernel:** Linux now accepts some code in Rust, a language that rules out many memory bugs at compile time (Chapter 10).
- **SELinux, seccomp, secure boot:** SELinux is a policy that limits what each program may touch even if it runs as root; seccomp limits which system calls a program may make; secure boot checks that each piece of boot software is signed before running it (Chapter 8).
- **eBPF, perf:** eBPF runs small verified programs inside the kernel to trace or filter events; perf counts and samples what the CPU is doing (Chapter 5).
- **Wayland, DRM, input latency:** Wayland is the protocol between apps and the program that draws the screen; DRM is the kernel's graphics-driver subsystem; input latency is the time from a touch to the pixels changing (section 18.5).
- **Tracing:** recording kernel events with timestamps to see what happened and when (Chapter 5).
- **Evidence-based trade-offs:** backing a design choice with measurements rather than opinion.

## The interview loop

```mermaid
flowchart LR
  R["Recruiter call<br/>30 min"] --> S["Technical screen<br/>60 min coding<br/>(+ 60 min design for some)"]
  S --> F["Final interviews, 4–6 h"]
  F --> C1["Coding<br/>60 min"]
  F --> C2["Design<br/>60 min<br/>(device OS, Ch 12)"]
  F --> C3["Project deep dive<br/>45 min, slides"]
  F --> C4["Behavioral<br/>45 + 30 min"]
  F -.-> C5["Likely for this team:<br/>kernel/OS deep dive"]
```
*Reported for general software roles. No public report covers the Consumer Devices kernel loop, so the dashed box is an expectation to confirm.*

What each round is:

- **Technical screen:** a first coding interview, sometimes with a design interview, that decides whether you go to the final round.
- **Coding:** one growing problem in C or C++ (Chapters 11, 13 and 16).
- **Design:** "design the update system for a device" and similar prompts; you talk through the architecture and its failure cases (Chapter 12; Chapter 15.1 if the prompt is about cloud services).
- **Project deep dive:** you present a past project with slides, then answer questions on it (section 15.3).
- **Behavioral:** questions about how you've handled people and situations in the past (section 15.4).
- **Kernel/OS deep dive:** questions on how the kernel works inside (Chapter 14 is the question bank).

How to handle them:

- Expect heavy follow-ups after every working answer: "why?", "what if it fails?", "now make it concurrent." Interviewers use follow-ups to find the edge of what you know, so a working answer is where the interview starts, not where it ends.
- Answer from memory unless the round's prep materials say AI tools are allowed ([OpenAI interview guide](https://openai.com/interview-guide/)).
- OpenAI often levels candidates below their current title: it offers a lower seniority level than the one you hold now. Ask what level the role is scoped at, and make the scope of your work (how many people and systems it affected) explicit in the project deck, because scope is what leveling decisions rest on.

**Ask the recruiter:**

- [ ] Is there a kernel or OS deep-dive round? Is design device-focused or cloud-focused?
- [ ] Which languages are accepted (C, C++, Rust)? CoderPad (a shared online code editor) or my own IDE?
- [ ] Which rounds allow AI tools? Is there an agentic round, or a code-review or debugging round?
- [ ] What level is this scoped at? How many days onsite in SF, and is relocation offered?
- [ ] Which subsystems does the team need most right now?

## What to study, in priority order

P0 means "must know cold", P1 "should know well", P2 "know the basics". The last column lists what you should be able to explain without notes; the numbers in brackets are the sections that explain each item.

| Priority | Topic | Chapter | What it is, in plain words | Explain cold |
| --- | --- | --- | --- | --- |
| P0 | Memory management | 1 | How the OS gives each program its own view of memory and shares limited RAM between them | Translation and the TLB (1.3–1.5), the fault path (1.6), reclaim, PSI, zram, OOM (1.8), cgroups (1.9), THP (1.10), pinning (1.11), userfaultfd (1.12) |
| P0 | Concurrency and lifetimes | 2 | Keeping shared data correct when many CPUs and interrupts touch it at once | Contexts (2.2), choosing a lock (2.7), RCU (2.8), refcounted lookups (2.9), arm64 memory ordering (2.10) |
| P0 | Kernel/user interfaces | 3 | How programs call into the kernel and exchange data with it safely | System call path (3.1), `copy_from_user` (3.2), ioctl ABI rules (3.4), shared rings (3.5), eventfd (3.6) |
| P0 | KVM and Arm | 4 | What the kernel does underneath your VMM, and how Arm CPUs support virtualization | `KVM_RUN` (4.3), two-stage translation (4.4), VHE/nVHE, pKVM (4.6) |
| P0 | Coding | 11, 13, 16 | Writing correct, tested C or C++ under time pressure | The reported OpenAI problems and the kernel-flavoured builds |
| P0 | Code review | 14 (Group D) | Spotting the classic kernel bugs in a short snippet | Sleep in atomic, double fetch, refcount races, probe order, barriers, teardown (D1–D8) |
| P0 (OS) / P1 (Kernel) | Storage | 17 | How a write reaches flash, and how files survive a power cut | `write()` path (17.1), `fsync`, atomic replace (17.2), journaling (17.3), flash wear (17.4) |
| P0 (OS) / P2 (Kernel) | User-space platform | 18 | The system programs that run a device above the kernel | Services (18.1), IPC (18.2), crash pipeline (18.3), clocks (18.4), graphics boundary (18.5), boot integrity, keys (18.6) |
| P1 | Debugging and tracing | 5 | Finding out what the kernel did and why | ftrace (5.3), perf (5.4), eBPF (5.5), reading an oops (5.6), hangs (5.8) |
| P1 | Scheduling | 6 | Deciding which thread runs on which CPU, and for how long | EEVDF (6.4), classes (6.3), wakeups (6.5), EAS (6.9), uclamp (6.10) |
| P1 | Power and boot | 7 | Saving battery when idle, and starting the device quickly and safely | Idle (7.2), frequency (7.3), suspend and wakeups (7.4), runtime PM (7.5), boot time (7.6) |
| P1 | Security | 8 | Keeping apps apart, and keeping attackers out of the kernel | Namespaces (8.3), seccomp (8.4), SELinux (8.5), verified boot (8.6), mitigations (8.7) |
| P1 | Networking | 19 | How a packet gets from the network card to a program | Packet path NIC ring → NAPI → socket (19.2), offloads (19.4), RSS (19.5), bufferbloat (19.6), XDP (19.8), Wi-Fi power save (19.10), vhost-net (19.11) |
| P1 | Kernel development workflow | 20 | How kernel changes are written, reviewed, tested and released | Release cycle (20.2), stable/LTS/GKI (20.3), a well-formed patch (20.5), `git bisect` (20.8), KUnit/kselftest/syzbot (20.7) |
| P1 | Device design | 12 | Whole-system designs for a consumer device | OTA (12.1), memory pressure (12.2), wake word (12.3), crash pipeline (12.4), sandbox (12.5) |
| P2 | Drivers and peripherals | 9 | The kernel code that sets up and runs each piece of hardware | Probe (9.2), device tree (9.1), IRQ halves (9.3), DMA/IOMMU (9.5), PCIe/USB (9.6) |
| P2 | Rust in the kernel | 10 | Using a memory-safe language for kernel code | Ownership in C terms (10.2), layering (10.3), status (10.1) |

The order follows two reasons. P0 topics come up in almost any kernel interview, whatever the team. And the P0 list leans on your strengths (Chapters 3–4 start from the VMM side) so early sessions build on what you already know.

## How to practise coding

- Write C (or C++ if allowed) without autocomplete, under a 45-minute timer, then extend it twice. Extending matters because the real round is a problem that grows through gates.
- Say the invariants out loud: who owns this memory, what this lock protects, what happens if allocation fails. An **invariant** is a statement that must stay true whenever no operation is half-done; saying them shows the interviewer you reason about correctness, not just about passing one test.
- Write 3–4 tests before saying "done". Compile with `-Wall -fsanitize=address,undefined`: `-Wall` turns on the compiler's common warnings, and the **sanitizers** add run-time checks that stop the program at the first out-of-bounds access or use-after-free (AddressSanitizer, ASan) or undefined C behaviour such as signed overflow (UndefinedBehaviorSanitizer, UBSan). Use **TSan** (ThreadSanitizer, which reports two threads touching the same memory without a lock) for threaded code.
- **Agentic round, twice:** take a mid-sized C project you don't know, 60 minutes, one concrete change with an AI assistant, and finish with a tested change. Narrate what you verify and what you reject: the round grades your judgment over the assistant's output, so the interviewer needs to hear it.

## Schedule (about 64 hours)

| Date | Hrs | Coding (about 1 hr) | Study and design |
| --- | --- | --- | --- |
| Tue Nov 24 | 2.5 | Ring buffer (11.1) | Ch 1, first half |
| Wed Nov 25 | 2.5 | Buddy allocator (11.3) | Ch 1, second half |
| Thu Nov 26 | 1 | — | Thanksgiving: Ch 1 self-test only |
| Fri Nov 27 | 2.5 | LRU cache (11.2) | Ch 1 review; run the userfaultfd sample |
| Sat Nov 28 | 5 | Time-based store (13.1); serialization (13.2) | Ch 4 with a KVM source walk |
| Sun Nov 29 | 5 | Mock #1 with a friend (C, 45 min) | Project deck, slides 1–5 (Ch 15) |
| Mon Nov 30 | 2.5 | fd table with refcounts (16.2) | Ch 2, first half |
| Tue Dec 1 | 2.5 | Bounded blocking queue (11.5) | Ch 2, second half; explain RCU out loud in 5 minutes |
| Wed Dec 2 | 2.5 | Resumable iterator (13.3) | Ch 3; Ch 14 Group D, D1–D4 |
| Thu Dec 3 | 2.5 | malloc and free (11.6) | Design: OTA update (12.1), timed |
| Fri Dec 4 | 2.5 | Spreadsheet (13.4) | Ch 5; build and boot a kernel in QEMU with virtme-ng (20.4), then ftrace, perf, bpftrace in it |
| Sat Dec 5 | 5 | Mock #2 (paid or peer) | Ch 6; design: memory pressure (12.2) |
| Sun Dec 6 | 5 | GPU credits (13.5); `cd` (13.6) | Deck slides 6–8; STAR stories (Ch 15) |
| Mon Dec 7 | 2.5 | In-memory database (13.7) | Ch 7; Ch 17, first half |
| Tue Dec 8 | 2.5 | Web crawler (13.8) | Ch 8; Ch 18 boot integrity and keys |
| Wed Dec 9 | 2.5 | Crash-safe KV log (16.3) | Ch 4, second half; design: wake word (12.3) |
| Thu Dec 10 | 2.5 | Node counting (13.9); version check (16.5) | Design: crash pipeline (12.4); Ch 14 Group A |
| Fri Dec 11 | 2.5 | Mock #3, kernel-focused, with two Group D snippets | Ch 9; Ch 19 (networking); skim Ch 10 |
| Sat Dec 12 | 5 | Mock #4, full coding round; one agentic-round practice | Present the deck, timed at 40 min; OS role: Ch 18; Kernel role: Ch 17 second half |
| Sun Dec 13 | 4 | Redo your weakest problem or the work queue (13.11); bit utilities (13.10) | Ch 20 (patch workflow); Ch 14 Groups B–E; every self-test |
| Mon Dec 14 | 1 | — | Rest. Check your setup (IDE, compiler, camera). |

Reading the schedule:

- Numbers in brackets are sections; each coding item is a problem with a worked, tested solution in that section.
- **The userfaultfd sample** is `code/c/uffd_demo.c`, a small program that handles its own page faults (section 1.12; it needs root or `vm.unprivileged_userfaultfd=1`).
- **A KVM source walk** means reading the kernel's KVM code along the path one `KVM_RUN` call takes (section 4.3 gives the path).
- **virtme-ng** is a tool that boots a kernel you just built inside a QEMU virtual machine in seconds, using your own files, so you can test it without a spare device (section 20.4). **ftrace, perf and bpftrace** are the tracing tools of Chapter 5.
- **RCU** is a way to let readers use shared data without taking a lock (section 2.8). Explaining it out loud in 5 minutes is the test that you really understand it.
- **Group D, D1–D4** are the first four find-the-bug snippets in Chapter 14.
- **STAR stories** are the two-minute behavioral stories of section 15.4.

For mocks, ask a kernel-savvy colleague outside your org, or use a paid service. Do at least two with another person; solo mocks don't catch communication gaps, because only a listener can tell you where your explanation lost them.

## Risks and what to cut

- **C is rusty under a timer** (likely): coding every weekday from day 1, with sanitizers on.
- **"What does the kernel do here?" exposes the user-space gap** (likely): learn the code paths in Chapters 1–4, and say plainly what you've touched versus what you've read.
- **Device design feels foreign**: do the Chapter 12 prompts timed; reuse VM lifecycle thinking (create, pause, resume, snapshot map onto boot, suspend and update).
- **The loop differs from this plan**: re-plan the day after the recruiter call.
- **Sleep debt with a newborn**: protect the weekend blocks. Missing one weekday is fine; two in a row isn't.

**If you lose a week, cut in this order:** P2 chapters, then the cloud-design fallback (15.1), then 16.1 and 16.4, then design prompts 12.3–12.5.

My rough estimate, not data: the screen is very passable in 3 weeks; the onsite is where you meet people who've shipped Android, ChromeOS or embedded kernels, and the odds rise if the team wants virtualization depth (pKVM, Android's way of running VMs so that even the main OS kernel can't read a protected VM's memory, section 4.6; on-device sandboxing, section 12.5).
