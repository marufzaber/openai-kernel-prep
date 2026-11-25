# Start here: the 3-week plan

## At a glance

- **Target the Linux Kernel role** (virtualization is a listed subsystem; base $230K–$385K). The OS Engineer role ($230K–$342K) is the fallback, and it weights user-space platform work (Chapters 17–18) more.
- **The loop:** recruiter → technical screen(s) → 4–6 hours of final interviews over 1–2 days, virtual by default. Formats vary by team, so confirm this team's loop with the recruiter.
- **Coding rounds are practical builds, not puzzles.** One problem grows through about four gates; clearing roughly two passes. A working first version early beats an elegant one late. OpenAI says it grades "well-designed solutions, high-quality code, optimal performance, and good test coverage."
- **AI tools depend on the round.** Some allow them, most don't. A beta "agentic" round (60 minutes in an unfamiliar codebase, AI allowed) exists. Practise both modes.
- **Your strengths:** the KVM ioctl boundary seen from user space (`KVM_RUN`, guest memory, virtio, ioeventfd/irqfd), your Local SSD live-migration project (Chapter 15), latency, debugging across the kernel/user boundary, isolation.
- **Your gaps:** what happens *inside* the kernel, arm64, drivers, power, upstream patches, C under a timer. The plan spends its hours here.
- **Every weekday:** about 1 hour of C coding plus 1.5 hours of one chapter. Read each chapter's OS concepts first and its Linux details second; say the concept answer before the Linux one in interviews too. Weekends: mocks, design prompts, the project deck.
- **Never cut:** daily coding, Chapters 1–2, the project deck, and two mocks with another person.

## The two roles

|  | OS Engineer | OS Engineer, Linux Kernel |
| --- | --- | --- |
| Core work | Kernel plus the user-space platform: init, services, IPC, updates, crash handling, security, platform APIs | Kernel subsystem changes carried up through user-space interfaces, tracing and patches |
| Must-haves | Kernel work, C and C++, core OS services, debugging across the boundary, OS security | One subsystem in depth (memory, storage, networking, peripherals, power, scheduling or virtualization), C, concurrency and lifetimes, interface design |
| Preferred | Rust, SELinux/seccomp/secure boot, eBPF/perf, power, Wayland/DRM/input latency, OTA | Rust in the kernel, upstream work, evidence-based trade-offs |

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

- Expect heavy follow-ups after every working answer: "why?", "what if it fails?", "now make it concurrent."
- Answer from memory unless the round's prep materials say AI tools are allowed ([OpenAI interview guide](https://openai.com/interview-guide/)).
- OpenAI often levels candidates below their current title. Ask what level the role is scoped at, and make scope explicit in the project deck.

**Ask the recruiter:**

- [ ] Is there a kernel or OS deep-dive round? Is design device-focused or cloud-focused?
- [ ] Which languages are accepted (C, C++, Rust)? CoderPad or my own IDE?
- [ ] Which rounds allow AI tools? Is there an agentic round, or a code-review or debugging round?
- [ ] What level is this scoped at? How many days onsite in SF, and is relocation offered?
- [ ] Which subsystems does the team need most right now?

## What to study, in priority order

| Priority | Topic | Chapter | Explain cold |
| --- | --- | --- | --- |
| P0 | Memory management | 1 | Translation and the TLB, the fault path, reclaim, PSI, zram, OOM, cgroups, THP, pinning, userfaultfd |
| P0 | Concurrency and lifetimes | 2 | Contexts, choosing a lock, RCU, refcounted lookups, arm64 memory ordering |
| P0 | Kernel/user interfaces | 3 | System call path, `copy_from_user`, ioctl ABI rules, shared rings, eventfd |
| P0 | KVM and Arm | 4 | `KVM_RUN`, two-stage translation, VHE/nVHE, pKVM |
| P0 | Coding | 11, 13, 16 | The reported OpenAI problems and the kernel-flavoured builds |
| P0 | Code review | 14 (Group D) | Sleep in atomic, double fetch, refcount races, probe order, barriers, teardown |
| P0 (OS) / P1 (Kernel) | Storage | 17 | `write()` path, `fsync`, atomic replace, journaling, flash wear |
| P0 (OS) / P2 (Kernel) | User-space platform | 18 | Services, IPC, crash pipeline, clocks, graphics boundary, boot integrity, keys |
| P1 | Debugging and tracing | 5 | ftrace, perf, eBPF, reading an oops, hangs |
| P1 | Scheduling | 6 | EEVDF, classes, wakeups, EAS, uclamp |
| P1 | Power and boot | 7 | Idle, frequency, suspend, runtime PM, wakeups, boot time |
| P1 | Security | 8 | Namespaces, seccomp, SELinux, verified boot, mitigations |
| P1 | Networking | 19 | Packet path NIC ring → NAPI → socket, offloads, RSS, bufferbloat, XDP, Wi-Fi power save, vhost-net |
| P1 | Kernel development workflow | 20 | Release cycle, stable/LTS/GKI, a well-formed patch, `git bisect`, KUnit/kselftest/syzbot |
| P1 | Device design | 12 | OTA, memory pressure, wake word, crash pipeline, sandbox |
| P2 | Drivers and peripherals | 9 | Probe, device tree, IRQ halves, DMA/IOMMU, PCIe/USB |
| P2 | Rust in the kernel | 10 | Ownership in C terms, layering, status |

## How to practise coding

- Write C (or C++ if allowed) without autocomplete, under a 45-minute timer, then extend it twice.
- Say the invariants out loud: who owns this memory, what this lock protects, what happens if allocation fails.
- Write 3–4 tests before saying "done". Compile with `-Wall -fsanitize=address,undefined`; use TSan for threaded code.
- **Agentic round, twice:** take a mid-sized C project you don't know, 60 minutes, one concrete change with an AI assistant, and finish with a tested change. Narrate what you verify and what you reject.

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

For mocks, ask a kernel-savvy colleague outside your org, or use a paid service. Do at least two with another person; solo mocks don't catch communication gaps.

## Risks and what to cut

- **C is rusty under a timer** (likely): coding every weekday from day 1, with sanitizers on.
- **"What does the kernel do here?" exposes the user-space gap** (likely): learn the code paths in Chapters 1–4, and say plainly what you've touched versus what you've read.
- **Device design feels foreign**: do the Chapter 12 prompts timed; reuse VM lifecycle thinking (create, pause, resume, snapshot map onto boot, suspend and update).
- **The loop differs from this plan**: re-plan the day after the recruiter call.
- **Sleep debt with a newborn**: protect the weekend blocks. Missing one weekday is fine; two in a row isn't.

**If you lose a week, cut in this order:** P2 chapters, then the cloud-design fallback (15.1), then 16.1 and 16.4, then design prompts 12.3–12.5.

My rough estimate, not data: the screen is very passable in 3 weeks; the onsite is where you meet people who've shipped Android, ChromeOS or embedded kernels, and the odds rise if the team wants virtualization depth (pKVM, on-device sandboxing).
