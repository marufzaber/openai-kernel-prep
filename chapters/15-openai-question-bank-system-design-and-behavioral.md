# Chapter 15: Behavioral, project deep dive, and a cloud-design fallback

> **Why it matters:** Every loop has a behavioral round and a 45-minute past-project presentation, and the project round is the one you're most likely to win. Cloud-scale design matters only if this team uses OpenAI's general loop (ask the recruiter); for a device-focused design round, prepare with Chapter 12, not 15.1.

## At a glance

- **The 60-second pitch** names your boundary: "userspace core of GCP's KVM-based VMM, live migration including Local SSD, dirty tracking, downtime, VM lifecycle at fleet scale → I want that depth on a device where the OS is the product."
- **The project deck** is 8 slides around Local SSD live migration: problem, constraints, architecture, your decisions, numbers, hardest bug, what you'd change, how it maps to a device OS.
- **Interviewers push one layer below your slides:** for migration, KVM's dirty tracking, precopy convergence and the ioctl boundary, from the kernel side. Short answers are in 15.3.
- **Separate "I" from "we"** in every answer; they probe what you did versus the team.
- **Six STAR stories, two minutes each, a number in every one**: hardest cross-boundary bug, disagreement won with data, regression caught, a time you were wrong, leading without authority, a hard deadline and what you cut.
- **"You're a VMM person; can you do device kernel work?"** Overlap (kernel/user boundary, memory, latency) + evidence you're learning (this prep, code you wrote).
- **Why OpenAI / AI risk:** one specific, sincere view. For devices: an assistant with a microphone and personal data needs strong isolation, on-device privacy defaults and verifiable updates.
- **Cloud-design fallback:** clarify → numbers → API → data model → core flow → failures → "now 100x". Idempotency keys, per-partition sequence numbers, leases with fencing tokens.
- **"Now 100x":** quantify, name what breaks first, change one component and state its cost, recheck failure modes.

## 15.1 If you get a cloud-style design prompt

Reported prompts for OpenAI's general loop: Slack-style or ChatGPT-style chat, the OpenAI Playground, a job scheduler, payment processing, a streaming platform, and a GPU scheduler using credits ([Aced](https://www.aced.io/guides/openai-software-engineer-interview), [Exponent](https://www.tryexponent.com/blog/openai-system-design-interview), [IGotAnOffer](https://igotanoffer.com/en/advice/openai-interview-questions)). Graders reportedly look for the bottleneck as scale grows, production correctness (idempotency, retries, recovery), depth on anything you name, and the whole stack from UI sketch to schema. Confirm scope early; they won't tell you where to focus.

**The answer frame** (about 60 minutes):

```mermaid
flowchart LR
    A["1. Clarify scope<br/>~5 min"] --> B["2. Numbers:<br/>users, QPS, storage<br/>~3 min"]
    B --> C["3. API<br/>~5 min"]
    C --> D["4. Data model,<br/>partition key<br/>~5 min"]
    D --> E["5. Core flow<br/>end to end<br/>~15 min"]
    E --> F["6. Failures:<br/>retries, crashes<br/>~10 min"]
    F --> G["7. Now 100x<br/>~10 min"]
```

*Figure 15.1: a fixed order keeps you from spending 30 minutes on boxes and none on failures, which is where the grading is.*

**Worked briefly: "Design a chat app like Slack."**

- **Scope and numbers:** channels and DMs, real-time delivery, history, several devices per user. Say 10M daily users, 100K messages/s at peak.
- **API:** a WebSocket per device for pushes; a request API to send and to page history. Each send carries a **client-generated ID**, so a retry can't create a duplicate.
- **Data:** messages partitioned by channel, ordered by a per-channel **sequence number** assigned by one writer per partition. Separate tables for membership and each user's read position.
- **Flow:** gateway → message service (assign sequence, persist) → publish to a log partitioned by channel → gateways holding connections for online members push it.
- **Failures:** a device reconnects and asks for everything after its last sequence number; push notifications cover offline devices. When the log lags, degrade presence and typing indicators before messages.
- **At 100x:** huge channels can't fan out on write, so push only to connected members and let the rest fetch. Shard gateways by region; give each workspace a home region.

The same toolkit covers the other prompts: a job scheduler is a jobs table + **leases** with heartbeats + **fencing tokens** so an expired worker can't commit, delivering at least once with idempotent jobs; a credits or payments system is an **append-only ledger** with idempotency keys and hold → capture → release (the coding question in section 13.5 is its in-memory core).

**Prompts reported in 2026.** [InterviewLegend](https://interviewlegend.com/guides/openai) lists a cloud devbox and power-grid or smart-device telemetry among OpenAI's design prompts; metrics monitoring comes from a [PracHub](https://prachub.com/companies/openai) summary that couldn't be re-checked (the page needs JavaScript). Same frame; the key decisions for each:

- **Smart-device telemetry and control** (also asked as a power-grid variant): millions of devices send readings and receive commands.
  - *Uplink:* each device keeps one long-lived, authenticated connection (MQTT or WebSocket over TLS, per-device keys from manufacturing). Devices batch and compress readings, and buffer them locally while offline, with a cap and oldest-first drop.
  - *Ingest:* gateways write to a log partitioned by device ID, then a time-series store keyed by (device, time), with downsampling for old data.
  - *Commands:* desired state, not fire-and-forget. Store "desired" vs. "reported" state per device (a device shadow); the device reconciles on reconnect. Each command has an ID and an expiry, so a retry is idempotent and a stale "turn on" isn't applied hours later.
  - *Failures:* a reconnect storm after an outage (jittered backoff, admission control at gateways); a bad command or firmware rollout (staged rollout by cohort, automatic halt on error-rate rise). For a grid: safety limits enforced on the device, so a cloud bug can't command something dangerous.
  - *Your edge:* you know the device end. Say what the device does when the cloud is gone.
- **Metrics monitoring** (a Prometheus/Datadog-style system):
  - *Data:* a series = metric name + labels; points are (time, value). Cardinality (number of distinct label sets) is the real limit, not points per second; cap labels per metric.
  - *Ingest and storage:* agents push or the server scrapes; write-ahead log plus in-memory head block, compressed chunks (delta-of-delta timestamps, XOR values) flushed to object storage; downsample old data.
  - *Queries and alerts:* an inverted index from label to series; alert rules evaluated on a schedule, with "for 5 minutes" debouncing and deduplication before paging.
  - *Failures:* the monitoring system must stay up when what it watches is down: run it separately, and alert on missing data ("absent"), not only on bad values.
- **Cloud devbox** (on-demand development machines, like Codespaces):
  - *Control plane:* create/start/stop/delete as a state machine per devbox, driven by a reconciler; the request returns quickly and the client polls or streams progress.
  - *Fast start:* a warm pool of pre-booted VMs or microVMs, base images cached on hosts, the user's disk attached on assignment. Start time is the metric users feel.
  - *Isolation and state:* one VM per devbox (containers alone are a weak boundary for untrusted code); the home directory on a persistent volume, everything else disposable; idle auto-stop to save cost.
  - *Your edge:* this is your world: VM lifecycle, boot time, snapshots, noisy neighbours, and what happens to a devbox when its host must be drained.

**"Now 100x" in four steps:**

1. **Quantify** the new load: requests per second, storage per day, concurrent connections.
2. **Name what breaks first**: usually a single writer, a hot key, or connections per machine.
3. **Change one component** (partition, replicate, cache, queue) and say what it costs.
4. **Recheck failure modes**: partitioning adds rebalancing and cross-partition operations.

## 15.2 The 60-second pitch

Use it on the recruiter call and to open the behavioral round:

> "I build the userspace core of GCP's KVM-based VMM. I own live migration, including Local SSD instances, and the work is all about the kernel/userspace boundary: dirty-page tracking, migration downtime, and VM lifecycle across a huge fleet. I want to move that depth onto a device where the OS is the product."

- **Role:** the Linux Kernel role fits best because virtualization is a listed subsystem; you're open to the OS Engineer role.
- **Why OpenAI devices:** building a new OS end to end is rare. Bring one concrete reason that's your own.

## 15.3 The project deep dive

Build the 45-minute past-project presentation once, as 8–10 slides around the Local SSD live-migration work, and present it in about 30 minutes so the rest is questions. Interviewers probe the impact, the trade-offs, and exactly what you did versus the team.

**Deck outline:**

1. **The problem:** why migrating VMs with Local SSD is hard (state lives on the host).
2. **Constraints:** downtime budget, fleet scale, guest transparency.
3. **Architecture:** VMM components, the kernel interfaces used, and the data path.
4. **Your two or three key decisions** and the alternatives you rejected.
5. **Numbers:** before and after on downtime, success rate and fleet coverage (public-safe figures only).
6. **The hardest bug**, debugged across the kernel/userspace boundary.
7. **What you'd do differently.**
8. **How it maps to a device OS:** lifecycle, state and latency.

**Reported probes** ([Aced](https://www.aced.io/guides/openai-software-engineer-interview)): did you own it end to end, how long did it take, what were the hard technical problems, who did you work with, what would you do differently.

**Expect a drill one layer below your slides.** A kernel interviewer will ask what happens underneath your ioctls. Have a crisp answer to each:

- **How does KVM know a page is dirty, and what does collecting the dirty set cost: bitmap vs. dirty ring?**
  <details><summary>Answer</summary>When dirty logging is on for a memory slot, KVM write-protects the guest's pages in the second-stage page tables (x86 can instead let the CPU log written addresses, Intel PML). The first write to each page faults into KVM, which records the page as dirty and makes it writable again. User space collects the set in one of two ways. A per-slot <b>bitmap</b> (<code>KVM_GET_DIRTY_LOG</code>, which also re-protects the pages, or <code>KVM_CLEAR_DIRTY_LOG</code> to re-protect a chosen range later) costs time proportional to guest memory size on every pass. A per-vCPU <b>dirty ring</b> costs time proportional to pages actually dirtied, and a full ring forces that vCPU to exit to user space until it is harvested, which throttles exactly the vCPU doing the dirtying.</details>
- **Why might precopy not converge, and what do you do then?**
  <details><summary>Answer</summary>Precopy sends all memory, then keeps resending pages dirtied meanwhile. If the guest dirties pages faster than the link sends them, the remaining set stops shrinking. Options: throttle the vCPUs (auto-converge) so the dirty rate drops below bandwidth; send faster (compression, more bandwidth); accept a longer pause; or switch to <b>post-copy</b>: start the VM on the destination now and fetch each missing page on first touch, caught with <code>userfaultfd</code> (page faults delivered to a user-space handler). Post-copy's risk: once the VM runs on the destination, losing the source or the network loses the VM, because its memory is split across two hosts.</details>
- **What makes up the final downtime?**
  <details><summary>Answer</summary>Three parts: the last dirty set divided by bandwidth; saving, sending and loading vCPU and device state; and the switchover itself (stop on the source, resume on the destination, re-announce the network address). Precopy shrinks the first; the other two are fixed costs you measure and optimise separately.</details>
- **How were guest writes to the Local SSD tracked and copied while the guest kept running?**
  <details><summary>Answer</summary>Answer with what your system actually did. The general pattern is the same as memory: track written blocks in a bitmap at the I/O path, copy the whole disk in the background, then iterate over the blocks written since, and send the final set during the pause. State where the tracking lived (VMM, host kernel, storage layer) and why.</details>
- **What happens if migration fails halfway? Who owns the VM, and how do you roll back?**
  <details><summary>Answer</summary>Exactly one side runs the VM at any moment, and a handshake decides the switchover. Before it, the source keeps running and the destination is discarded: rollback is free. After it, the destination owns the VM. In post-copy there is no clean rollback, because neither host has all the memory; that is the main reason to prefer precopy when it converges.</details>
- **What would change on a device?**
  <details><summary>Answer</summary>There's no second host, but the same lifecycle problem appears in suspend/resume and in updates (section 12.1): capture state consistently, switch over atomically, and always have a way back.</details>

Prepare more detail and trade-offs than the slides show; interviewers push past the prepared material.

## 15.4 Behavioral rounds

**Reported questions** ([Aced](https://www.aced.io/guides/openai-software-engineer-interview)):

- What draws you to OpenAI's mission, and why OpenAI and not another AI lab?
- How could AI go wrong, and what part do engineers play in preventing it?
- Tell me about a conflict with a coworker or stakeholder.
- Tell me about a time you disagreed with your manager.
- Tell me about working with a non-engineering function, such as legal.

**STAR** is the shape of each story: **S**ituation (one sentence), **T**ask (what you owned), **A**ction (what *you* did, most of the time), **R**esult (a number, plus what you learned).

**Stories to prepare (2 minutes each, a number in every one):**

- [ ] **The hardest cross-boundary bug:** symptom, the dead end, the tooling, the root cause. (Also answers Chapter 14, Q26.)
- [ ] **A disagreement with another team** where you pushed back with data.
- [ ] **A regression you caught or prevented**, and how you made sure it stayed fixed.
- [ ] **A time you were wrong** and changed course.
- [ ] **Leading without authority:** driving a change across teams.
- [ ] **Delivering under a hard deadline:** what you cut, and why.

One story can answer several questions: the disagreement story usually covers both "conflict with a coworker" and "disagreed with your manager".

**Questions to have one honest answer for:**

- **Why OpenAI, why devices, why now?** Read OpenAI's Charter and one recent safety post. One honest sentence on AI safety; for this team, a natural one is about devices: an assistant with a microphone and access to personal data needs strong isolation, on-device privacy defaults and verifiable updates (Chapters 8 and 12).
- **Why leave Google?** Toward something (building a device OS end to end), never away from something.
- **"You're a VMM person; can you do device kernel work?"** The overlap is real, and every piece of it is an OS concept you use daily: the kernel/userspace boundary (`KVM_RUN` and its exits, ioctl ABIs you couldn't change), memory (guest RAM is an `mmap`, every first touch a page fault), devices and interrupts (virtio rings, ioeventfd and irqfd, vhost worker threads: a driver seen from the other side), and lifecycle (pause, resume and snapshot are suspend/resume in miniature). Then the evidence that you're closing the gap: what you've studied and built for drivers, power and Arm.

## Self-test

1. Say the 60-second pitch out loud. Did it name the boundary and end on why a device?
   <details><summary>Check</summary>VMM userspace core → live migration incl. Local SSD → kernel/userspace boundary: dirty tracking, downtime, lifecycle at fleet scale → "a device where the OS is the product."</details>
2. Name the 8 slides of the deck in order.
   <details><summary>Answer</summary>Problem, constraints, architecture, key decisions, numbers, hardest bug, what you'd do differently, mapping to a device OS.</details>
3. An interviewer asks how KVM tracks dirty pages for your migration. What's your two-sentence answer?
   <details><summary>Answer</summary>KVM write-protects guest memory in the second-stage page tables and records the first write to each page. User space collects the set as a per-slot bitmap (cost grows with guest size) or a per-vCPU dirty ring (cost grows with pages dirtied, and a full ring throttles the vCPU doing the dirtying).</details>
4. Which story answers "a time you disagreed with your manager", and what's its number?
   <details><summary>Check</summary>Usually the disagreement-with-data story. If you can't say its number, the story isn't ready.</details>
5. What are the four steps of "now 100x"?
   <details><summary>Answer</summary>Quantify the new load, name what breaks first, change one component and state its cost, recheck failure modes.</details>
6. In a chat design, how do you stop a retried send from creating a duplicate?
   <details><summary>Answer</summary>A client-generated message ID used as an idempotency key; the server drops a second message with the same ID.</details>
