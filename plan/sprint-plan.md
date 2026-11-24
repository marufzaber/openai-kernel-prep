# Sprint plan (Part 1)

## Snapshot

Push for the **Linux Kernel** role. It lists virtualization as a qualifying kernel subsystem and pays more ($230K–$385K base vs. $230K–$342K). Use the general OS Engineer role as the fallback. The sprint assumes about 65 hours over 3 weeks, built around a full-time job and a newborn at home.

|  | OS Engineer | OS Engineer, Linux Kernel |
| --- | --- | --- |
| Core work | Kernel plus userspace platform: init, services, IPC, updates, crash handling, security, platform APIs | Kernel subsystem changes carried up through userspace interfaces, tracing, and patches |
| Must-haves | Kernel work, C/C++, core OS services, debugging across the kernel/userspace boundary, OS security basics | One subsystem in depth (virtualization counts), C, kernel concurrency and lifetimes, kernel/userspace API design |
| Preferred | Rust, SELinux/seccomp/cgroups/secure boot, eBPF/perf, power, Wayland | Rust in the kernel, upstream participation, tradeoffs backed by evidence |
| Base (SF) | $230K–$342K + equity | $230K–$385K + equity |

**Where you're strong:** the KVM ioctl interface is a real kernel/userspace boundary. You also bring memory-heavy work (dirty tracking, migration downtime), latency engineering, debugging on production fleets, and isolation thinking from your security research.

**Gaps the interviewers will find:**

- You don't commit to `arch/x86/kvm` itself. Expect "what happens inside the kernel when you call X" questions.
- No drivers, device tree, ARM, or power management. A consumer device is ARM, power-bound, and memory-tight.
- Probably no upstream patches and little production Rust.
- You may not have written much C recently, if your daily work is mostly C++.

The sprint spends its hours on these gaps, not on your strengths.

## Interview process

Expect about 4 steps over 6–8 weeks, with an onsite of 4–6 hours. Candidates report the coding rounds as practical work, not LeetCode puzzles. This is the generic SWE loop from [interviewing.io](https://interviewing.io/openai-interview-questions). The Consumer Devices loop very likely swaps in a kernel or OS deep-dive, so confirm that on the recruiter call.

1. **Recruiter call (30 min):** background, why OpenAI, goals.
2. **Technical phone screen (60 min):** coding in CoderPad on practical problems. **This is the sprint's main target.**
3. **Second screen (about 60 min):** varies by role. Senior candidates often get an architecture round. For this team, expect a systems or kernel conversation.
4. **Onsite (4–6 hr):**
   - Behavioral with a senior manager (45 min)
   - Past-project presentation (45 min). Bring slides.
   - Coding (60 min), in your own IDE or CoderPad
   - System design (60 min), in Excalidraw
   - Teamwork behavioral (30 min)

A second source ([Aced](https://www.aced.io/guides/openai-software-engineer-interview)) describes the screen differently: two 60-minute rounds on the same day, one coding and one system design, followed by a virtual onsite of 4–5 rounds, with team matching sometimes after the offer. Both describe general software roles. Prompts rotate, so prepare the skills, not specific questions.

Sources disagree on AI tools: one says they are strictly prohibited in interviews, another says OpenAI has published no policy. Ask the recruiter, and plan to work from memory. Expect heavy follow-ups: candidates say interviewers keep asking "why" and "what if it fails" after the first working answer.

## Recruiter call

Your goal is to come away with three things: the exact loop for this team, a phone screen about 2–3 weeks out, and the Kernel role on the table. Keep salary numbers and the status of any other searches to yourself for now.

**What to say**

- **Pitch (60 seconds):** "I build the userspace core of GCP's KVM-based VMM. I own live migration, including Local SSD instances, and the work is all about the kernel/userspace boundary: dirty-page tracking, migration downtime, and VM lifecycle across a huge fleet. I want to move that depth onto a device where the OS is the product."
- **Role:** say the Linux Kernel role fits best, since virtualization is a listed subsystem, and that you're open to the OS Engineer role.
- **Why OpenAI devices:** building a new OS end to end is rare. Bring one concrete reason that's your own.
- **Timing:** "I'd like the phone screen in about 2–3 weeks." That's a normal ask.

**Questions to ask**

- [ ] What does the loop for this team look like? Is there a kernel or OS deep-dive round, and is system design device-focused or cloud-focused?
- [ ] Can I code in C or C++ (or Rust) in the coding rounds? Do I use CoderPad or my own IDE?
- [ ] What level is this being scoped at?
- [ ] Is the role in SF onsite, and how many days a week? Is relocation offered? (A sibling Devices posting lists 4 days onsite and relocation help.)
- [ ] Which subsystems does the team need most right now: memory, power, storage, virtualization?
- [ ] Who is the hiring manager? Is Simon on the team?
- [ ] Is there prep material the recruiter recommends?

## Study map

Most of the hours go to the P0 topics. You need to be able to walk through the kernel code path from memory, not just the concepts. Each row points to the chapter that covers it.

| Priority | Topic | Chapter | What you must be able to explain cold |
| --- | --- | --- | --- |
| P0 | Memory management | 1 | Page tables and TLB, the fault path, reclaim and watermarks, PSI, zram, cgroup memory controls, THP, pinning, userfaultfd |
| P0 | Concurrency and lifetimes | 2 | Contexts, lock choice, RCU, refcounts and lookups, memory ordering on arm64, lockdep |
| P0 | Kernel/userspace interfaces | 3 | ioctl ABI rules, shared rings, eventfd, how to design and evolve an interface |
| P0 | KVM internals and Arm | 4 | The `KVM_RUN` path, stage-2 faults, dirty tracking, VHE vs. nVHE, pKVM |
| P0 | Coding in C | 11, 13 | Ring, LRU, allocator, limiter, blocking queue; the reported OpenAI problems |
| P1 | Debugging and tracing | 5 | ftrace, perf, eBPF, sanitizers, reading an oops, field diagnostics |
| P1 | Scheduling | 6 | EEVDF, classes, wakeup path, schedutil, energy-aware scheduling |
| P1 | Power and boot | 7 | Runtime PM, system sleep, wakeup sources, boot chain and boot time |
| P1 | Security and isolation | 8 | Namespaces, cgroups, seccomp, SELinux, verified boot, sandbox design |
| P1 | Device design | 12 | OTA updates, memory pressure, wake word, crash pipeline |
| P2 | Drivers | 9 | Probe, device tree, interrupts in two halves, DMA and IOMMU |
| P2 | Rust in the kernel | 10 | Ownership in C terms, layering, current status |
| P2 | General system design | 15 | Chat, job scheduler, credits ledger; only if the loop is the general one |
| Skip | Wayland, graphics, bootloader internals, NUMA | — | Know only what they are |

For deeper reading on a P0 topic, use the kernel.org pages linked inside each chapter. Don't collect more resources than that.

## Coding prep

Practice by building small, real systems components in C under a 45-minute timer. Then extend each one twice, because interviewers add requirements once the first version works. Reported OpenAI themes include time-based data structures, versioned stores, concurrency, and object-oriented design. A kernel team will grade you on C fluency, pointer and lifetime discipline, and locking.

**Rules for every problem**

- Use C, or C++ if the recruiter allows it. Write it without autocomplete and compile it with `-Wall -fsanitize=address,thread`.
- Talk through invariants out loud: who owns this memory, what this lock protects, and what happens when the allocation fails.
- Write 3–4 tests before you say "done".

**Problem set.** Do each one timed, then extend it twice. Worked, tested solutions are in the sections named.

Kernel-flavoured, in C:

- [ ] Lock-free ring buffer, then a blocking version (11.1)
- [ ] LRU cache with an intrusive list, then thread-safe, then with expiry (11.2)
- [ ] Buddy allocator, then fragmentation statistics (11.3)
- [ ] Token-bucket rate limiter, then one bucket per client (11.4)
- [ ] Bounded blocking queue with close (11.5)
- [ ] malloc and free with coalescing (11.6)
- [ ] Reverse bits, CIDR membership, debounce (13.10)
- [ ] Dirty-page tracker for live migration: rounds, convergence, downtime (your home turf; section 4.4)

Reported at OpenAI, in whichever language the recruiter allows:

- [ ] Time-based key-value store, then thread-safe (13.1)
- [ ] Key-value serialization and persistence (13.2)
- [ ] Resumable iterator, then 2D and multi-file (13.3)
- [ ] Spreadsheet with formulas and cycle detection (13.4)
- [ ] Expiring GPU credits (13.5)
- [ ] `cd` with symbolic links (13.6)
- [ ] In-memory database (13.7)
- [ ] Multithreaded web crawler (13.8)
- [ ] Node counting across machines (13.9)

Generic LeetCode practice is no longer in this plan. Candidate reports consistently describe OpenAI's coding rounds as practical builds with follow-ups, not puzzles. I also dropped four practice problems from the first draft that no report or posting supports: timer wheel, TLV parser, epoll event loop and page-table simulator.

## System design prep

Prepare for **device** OS design, not cloud-scale design. The constraints that matter are power, RAM, thermals, offline operation, and devices you can't recall once shipped. Ask on the recruiter call which one you'll get. If it turns out to be cloud-focused, your GCP background already covers it.

**Answer frame (about 45 min)**

1. **Requirements and budget (5 min):** for example 4 GB RAM, a battery-life target, a boot-time target, and always-on features.
2. **Kernel vs. userspace split (10 min):** what lives in the kernel and why, and what the interfaces between them are.
3. **Main data and control path (15 min):** draw it, with rough numbers for latency, memory, and milliwatts.
4. **Failure modes (10 min):** crash, power loss mid-write, a bad update, memory pressure, a malicious app.
5. **Observability and rollout (5 min):** metrics, tracing hooks, and how you'd catch a regression before users do.

**Practice prompts (do 5, out loud, 45 min each, drawn in Excalidraw)**

- [ ] OTA update system: A/B slots, dm-verity, signed images, rollback on boot failure, a power cut mid-update
- [ ] Memory pressure on a 4 GB device running an on-device model: zram, PSI-driven low-memory killer, pinning model weights, cgroup priorities
- [ ] Always-listening wake-word pipeline: low-power DSP/coprocessor handoff, wakeup sources, latency from wake to first response under 300 ms
- [ ] Crash and telemetry pipeline: kernel panics, userspace crashes, a ramoops/pstore buffer that survives reboot, symbolization, privacy-preserving upload
- [ ] App sandbox and permissions: namespaces, seccomp, binder-style IPC, a permission broker for the mic and camera
- [ ] Stretch: boot-time budget under 3 s, from bootloader to first frame
- [ ] Stretch: isolate an untrusted agent workload on the device with a micro-VM or pKVM (this plays directly to your strength)

Worked answers for the first four prompts are in Chapter 12. Outlines for the cloud-scale prompts that OpenAI's general loops use are in Chapter 15.

## Behavioral and project deep dive

The 45-minute project presentation is the round you're most likely to win. Build it once, as 8–10 slides, around the Local SSD live-migration work. Interviewers probe the impact, the tradeoffs you made, and exactly what you did versus the team.

**Deck outline**

1. The problem: why migrating VMs with Local SSD is hard (state lives on the host)
2. Constraints: downtime budget, fleet scale, guest transparency
3. Architecture: VMM components, the kernel interfaces used, and the data path
4. Your two or three key decisions and the alternatives you rejected
5. Numbers: before and after on downtime, success rate, and fleet coverage (use public-safe figures only)
6. The hardest bug, debugged across the kernel/userspace boundary
7. What you'd do differently
8. How it maps to a device OS: lifecycle, state, and latency

**Stories to prepare (STAR format, 2 min each, with a number in every one)**

- [ ] The hardest cross-boundary bug: symptom, the dead end you hit, the tooling, the root cause
- [ ] A disagreement with another team where you pushed back with data
- [ ] A regression you caught or prevented, and how you made sure it stayed fixed
- [ ] A time you were wrong and changed course
- [ ] Leading without authority: driving a change across teams
- [ ] Delivering under a hard deadline: what you cut
- [ ] Why OpenAI, why devices, why now. Read OpenAI's Charter and one recent safety post, and have one honest sentence about AI safety.

Also be ready to explain why you'd leave Google, and to answer "you're a VMM person, can you do device kernel work?" Answer the second with the boundary, memory, and latency overlap, plus what you're actively learning.

## 3-week sprint schedule

The plan totals about 64 hours: 2.5 hours on weekday evenings, about 5 on weekends, and 1 on Thanksgiving. Week 1 is C and memory management, week 2 is concurrency and design, and week 3 is mocks. Every weekday includes about 1 hour of coding; theory and design fill the rest.

| Date | Hrs | Coding (about 1 hr) | Study, design and behavioral |
| --- | --- | --- | --- |
| Tue Nov 24 | 2.5 | Ring buffer (11.1) | Recruiter call follow-up; Ch 1.1–1.3 |
| Wed Nov 25 | 2.5 | Buddy allocator (11.3) | Ch 1.4–1.5: reclaim, PSI, huge pages |
| Thu Nov 26 | 1 | — | Thanksgiving: Ch 1 self-test only |
| Fri Nov 27 | 2.5 | LRU cache (11.2) | Ch 1.6–1.8; run the userfaultfd sample |
| Sat Nov 28 | 5 | Time-based store (13.1); serialization (13.2) | Ch 4.1–4.4 with a KVM source walk |
| Sun Nov 29 | 5 | Mock #1 with a friend (C, 45 min) | Draft the project deck (slides 1–5) |
| Mon Nov 30 | 2.5 | Token bucket (11.4) | Ch 2.1–2.2: contexts and lock types |
| Tue Dec 1 | 2.5 | Bounded blocking queue (11.5) | Ch 2.3–2.4; explain RCU out loud in 5 minutes |
| Wed Dec 2 | 2.5 | Resumable iterator (13.3) | Ch 2.5–2.7 and Ch 3 |
| Thu Dec 3 | 2.5 | malloc and free (11.6) | Design: OTA update (12.1), timed at 45 min |
| Fri Dec 4 | 2.5 | Spreadsheet (13.4) | Ch 5; ftrace, perf and bpftrace hands-on in a VM |
| Sat Dec 5 | 5 | Mock #2 (paid or peer) | Ch 6; design: memory pressure (12.2) |
| Sun Dec 6 | 5 | GPU credits (13.5); `cd` (13.6) | Finish the deck (slides 6–8); write the STAR stories |
| Mon Dec 7 | 2.5 | In-memory database (13.7) | Ch 7: power and boot |
| Tue Dec 8 | 2.5 | Web crawler (13.8) | Ch 8: security and isolation |
| Wed Dec 9 | 2.5 | Redo your weakest problem from scratch | Ch 4.5–4.6; design: wake word (12.3) |
| Thu Dec 10 | 2.5 | Node counting (13.9); bit utilities (13.10) | Design: crash pipeline (12.4); Ch 14 Group A out loud |
| Fri Dec 11 | 2.5 | Mock #3, kernel-focused | Ch 9 and Ch 10 |
| Sat Dec 12 | 5 | Mock #4, full coding round | Present the deck, timed at 40 min; Ch 15 outlines |
| Sun Dec 13 | 4 | Light review | Ch 14 Group B out loud; every self-test |
| Mon Dec 14 | 1 | — | Rest. Check your setup (IDE, compiler, camera). |

For mocks, ask a kernel-savvy colleague outside your org, or use a paid service such as interviewing.io for the coding rounds. Do at least 2 of the mocks with someone else; mocks you run alone don't catch the communication gaps.

## Risks, odds, and what to cut

The phone screen is very passable in 3 weeks. The onsite is where you'll be up against people who've shipped Android, ChromeOS, or embedded kernels. My rough judgment (an estimate, not data) is a 15–25% chance of an offer once you reach the onsite, rising if the team specifically wants virtualization depth (pKVM, sandboxing on the device).

| Risk | Likelihood | Mitigation |
| --- | --- | --- |
| C is rusty under a timer | High | Coding every weekday from day 1; sanitizers on |
| "What does the kernel do here?" exposes the userspace-VMM gap | High | P0 source walks; say plainly what you've touched versus what you've read |
| Device design (power, OTA) feels foreign | Medium | 5 timed prompts; reuse lifecycle and migration thinking |
| The loop isn't what this plan assumes | Medium | Re-plan the day after the recruiter call |
| Sleep debt with a newborn | High | Protect the weekend blocks; a missed weekday is fine, two in a row isn't |
| Relocation (4 days a week in SF) | Unknown | Settle it before investing in the onsite |

**If you lose a week, cut in this order:** P2 topics, then the stretch design prompts, then LeetCode, then design prompts 4–5. **Never cut:** daily C coding, the P0 memory-management and concurrency topics, the deck, and at least 2 mocks with another person.
