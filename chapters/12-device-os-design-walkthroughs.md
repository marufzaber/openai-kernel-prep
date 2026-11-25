# Chapter 12: Device OS design walkthroughs

> **Why it matters:** this team's system-design round will most likely be about a device, where the limits are RAM, battery and flash wear, and a shipped unit can't be recalled. All numbers below are example budgets to reason with, not facts about any product.

## At a glance

**The answer frame.** Use it for every device design prompt, in this order.

```mermaid
flowchart LR
  R["1. Requirements<br/>and budgets<br/>(RAM, mW, ms,<br/>flash, privacy)"] --> A["2. Architecture<br/>kernel / user split,<br/>draw the boxes"]
  A --> P["3. Main path<br/>with numbers"]
  P --> D["4. Key decisions<br/>and trade-offs"]
  D --> F["5. Failure modes<br/>(power, crash,<br/>attacker, overload)"]
  F --> M["6. Measure<br/>and roll out"]
```
*Figure 12.1: spend the first 5 minutes on step 1. Interviewers judge whether your numbers drive your design.*

- **Budgets:** turn adjectives into numbers ("fast" → "first response < 500 ms"; "battery-friendly" → "≤ 5 mW while listening") and say what must never happen (brick, leak audio, jank).
- **Architecture:** "mechanism in the kernel, policy in user space" is the default split on every OS: drivers and enforcement below, decisions and anything that can crash and restart above.
- **Decisions:** at each fork, name the alternative and why you didn't pick it. **Failure modes:** power loss, crash, attacker, overload. **Roll out:** field metrics, a staged rollout and a kill switch.

Answer OS-neutral first, with the design any phone OS would need. Then say how you'd build it on Linux. The five walkthroughs:

- **12.1 Updates that can't brick:** keep two copies of the OS and write the idle one. Boot it on probation with a try counter, and commit only after a health check. Raise the anti-rollback minimum only after commit.
- **12.2 Memory pressure with an on-device model:** keep the weights as file-backed pages the OS can drop, and protect them only while they're in use. Compress idle apps' memory in RAM. A user-space killer acts on early stall signals before the UI janks.
- **12.3 Always-listening wake word:** a tiny always-on processor listens while the main CPU sleeps. A cheap first stage wakes the CPU, which confirms with a bigger model. Block re-suspend until the event is handled.
- **12.4 Crash and telemetry pipeline:** keep the last kernel log in RAM across reboot and use a watchdog for hangs. Apps get small dumps with build IDs, symbolicated on the server. Upload aggregated, consented data; crash rates gate update rollout.
- **12.5 App/agent sandbox and permission broker:** untrusted code gets an empty sandbox. A small broker checks kernel-supplied identity and user consent, then hands back a handle for exactly one resource. Revocable resources are streamed, not handed over.

**As a VMM engineer:** the shapes are familiar. A device model validating untrusted guest requests is 12.5's broker; file-backed guest RAM the host can drop and re-fault is 12.2's model weights; a halted vCPU that must not lose an interrupt is 12.3's suspend race.

## 12.1 Updates that can't brick the device

**Prompt:** "Design OTA updates for the device."

### The concept

An update must be **atomic**: after any crash or power cut, the device runs exactly the old OS or exactly the new one. The trick is the same as atomic file replace (section 17.2): build the new version beside the old one, then flip one small pointer. iOS, Android and ChromeOS all do a version of this.

### The walkthrough

**1. Requirements and budgets.** Old or new, never a mix, even with power cut at any instant. Only signed images install, and old signed images can't be replayed (no downgrade). A broken build rolls back by itself. The user keeps working during install; the only interruption is one reboot. Example budget: a 2 GB system image, a 300 MB compressed delta.

**2. Architecture.** Keep two copies (**slots** A and B) of every updatable part: bootloader stages after the ROM, kernel and system image. An update agent in user space downloads and writes the **inactive** slot. The bootloader picks which slot to boot from a small metadata block.

![Figure 12.2: A/B update flow](../figures/fig-12-1-ab-update.png)
*Figure 12.2: slot A is untouched until slot B has booted and passed its health check, so every failure path ends on a working system.*

Each slot's metadata holds a priority, a tries-remaining counter and a "successful" flag. The bootloader boots the highest-priority bootable slot and decrements its counter on every attempt:

```mermaid
stateDiagram-v2
  direction LR
  [*] --> Writing: update starts
  Writing --> Unbootable: power cut or bad payload
  Writing --> Trying: verified, tries = 3
  Trying --> Unbootable: tries reach 0
  Trying --> Successful: health check passes
  Successful --> [*]: bump rollback index
  Trying: Trying (each boot attempt does tries - 1)
  Unbootable: Unbootable (bootloader boots A)
```
*Figure 12.3: slot B's life. Only "Successful" is final; every other state falls back to A.*

**3. Main path.**

1. Download in the background, resumably, at low I/O and CPU priority, on a charger or enough battery.
2. Verify the payload's signature before writing anything; write slot B; verify what was written.
3. Mark B active with tries = 3; reboot when the user is idle.
4. The bootloader verifies B's signature; the OS verifies each system block as it's read (section 8.6).
5. After boot, health checks: critical services up, no crash loop for a few minutes, network and UI alive. Only then mark B successful, and raise the stored rollback index to B's version.

**4. Key decisions and trade-offs.**

| Scheme | Extra storage | Brick risk | Device unusable for |
| --- | --- | --- | --- |
| A/B slots | A second full copy of the system | Very low | One reboot |
| Virtual A/B (Android) | A compressed copy-on-write snapshot, merged after a good boot | Very low | One reboot, plus a background merge |
| Single slot + recovery partition | A small recovery image | Higher: a failed install needs recovery to finish | Minutes |

- **A/B vs Virtual A/B:** two full copies double system storage. Virtual A/B writes only the changes as a snapshot and merges them after commit: less space, but the merge must itself survive power loss ([AOSP](https://source.android.com/docs/core/ota/virtual_ab)).
- **Full vs delta payloads:** deltas are smaller but depend on the exact source build; keep full images as the fallback.
- **When to bump the rollback index:** only after commit. Bump it earlier and the fallback slot becomes "too old" to boot: you've destroyed your own safety net.
- **User data across a rollback:** the old version must still read the data. Don't convert data formats until commit.
- **The bootloader itself:** A/B it too where the ROM can choose, and keep the first stage tiny and rarely changed.

**5. Failure modes.** Power cut while writing, an image that won't boot, and one that boots broken all end on A (Figure 12.3). An attacker replaying an old signed image fails the rollback-index check: the signature is valid, the version too low. A bad build reaching the fleet is stopped by the staged rollout halting on telemetry (12.4).

**6. Measure and roll out.** Install success, boot success after update, automatic rollback rate, crash rate per build, share of the fleet on the latest version. Roll out 1% → 10% → 100%, halting automatically when boot failures or crash rates rise.

### In Linux

- Android's `update_engine` (the A/B update agent) writes the inactive slot. Run such a writer in its own cgroup with low I/O and CPU weight.
- AOSP's reference boot-control code keeps slot metadata in the small `misc` partition, and the bootloader resets the try counter to "usually 3" when a slot is made active ([AOSP bootloader](https://source.android.com/docs/core/architecture/bootloader/updating)).
- The kernel verifies the system image with **dm-verity** (section 8.6) against a root hash stored in the signed `vbmeta` partition.
- Virtual A/B's copy-on-write snapshots first used the kernel's `dm-snapshot`. Since Android 13 a user-space daemon, `snapuserd`, serves the snapshot through `dm-user` (a FUSE-like way for user space to implement a block device).

## 12.2 Memory pressure with an on-device model

**Prompt:** "The device runs a 3 GB on-device model next to normal apps on 8 GB of RAM. Design memory management so the UI never stutters."

### The concept

When RAM runs short, the OS must free pages, and the cost depends on the kind of page:

- **Clean file-backed pages** are a copy of something on flash. The OS can drop them instantly and re-read them later.
- **Dirty or anonymous pages** (heap, stacks) exist only in RAM. Freeing them means writing them somewhere (swap, or compressed in RAM) or killing their owner.

Phones swap little to flash, because it's slow and wears the part. Instead they **kill background apps** in priority order before the foreground suffers. iOS calls its killer *jetsam*; Android's is *lmkd*. The design question is how to keep the model cheap to free without making it slow to start.

### The walkthrough

**1. Requirements and budgets.** The foreground UI never waits for memory to be freed on its behalf (section 5.10). Time to first token after idle stays under ~1 s. The foreground app is never OOM-killed; background apps may be, in priority order. No constant re-reading of the weights (flash wear).

| Consumer | Example size | Kind of memory |
| --- | --- | --- |
| Kernel and system services | 1.5 GB | Mixed |
| Model weights | 3 GB | File-backed, read-only |
| Model working state (KV cache, activations) | 1 GB | Anonymous |
| Foreground app | 1 GB | Mostly anonymous |
| Cached apps and page cache | 1.5 GB | Reclaimable |

**2. Architecture.** Kernel mechanisms: a cache of file pages, background reclaim, compressed swap in RAM, per-group memory protection and limits, and a **pressure signal** (how much time tasks spent stalled waiting for memory). User-space policy: a memory manager daemon that watches the pressure signal and kills or trims by priority, plus a model runtime that can unload on request.

```mermaid
flowchart LR
  N["1. Background reclaim<br/>drops clean<br/>cached file pages"] --> Z["2. Idle apps'<br/>anon pages<br/>compressed in RAM"]
  Z --> H["3. Background<br/>groups hit their<br/>soft limit"]
  H --> T["4. Pressure over<br/>threshold: kill<br/>cached apps"]
  T --> U["5. Assistant idle:<br/>drop weight<br/>protection / unload"]
  U --> O["6. Last resort:<br/>kernel OOM killer"]
```
*Figure 12.4: the pressure ladder. Each rung costs the user less than the next; the design goal is that the last rung never fires.*

**3. Main path.**

1. **Map the weights** read-only from a verified file. They're clean file pages: shared, never swapped, droppable under pressure.
2. **While the assistant is active**, protect them: give the runtime's group a memory guarantee covering the weights plus working state, so reclaim skips it.
3. **When idle**, drop the guarantee, so reclaim can take the weights first. A cold start then re-reads them: 3 GB at an example 1–2 GB/s of flash is 1.5–3 s. So pre-warm on a likely trigger such as the wake word (12.3).
4. **Background apps' anonymous memory** is **compressed in RAM** (roughly 2:1). That's cheaper than reading flash and causes no wear.
5. **A user-space killer** watches the pressure signal and kills cached apps by priority before the UI starts stalling.

**4. Key decisions and trade-offs.**

- **Map the weights vs read them into the heap:** mapped pages are droppable and shared; heap pages need compression or a kill to free. The cost is first-touch page faults, so prefetch.
- **A revocable group guarantee vs pinning pages:** pinning is absolute and easy to leak; a guarantee the daemon raises and lowers is safer and accounted per group.
- **User-space killer vs kernel OOM killer:** the kernel kills only after reclaim has failed, usually after seconds of thrashing. A pressure-driven daemon acts on early stall and knows app priorities.
- **Accelerator memory:** NPU/GPU buffers are often not charged to any group. Track them separately or the budget is fiction.
- **VMM bridge:** this is guest-memory overcommit on one machine; unloading the model is inflating a balloon.

**5. Failure modes.**

- **Thrashing:** the weights are evicted and re-read over and over, so responses are slow and flash wears. Detect it from the **refault rate** (pages read back soon after being dropped); then kill cached apps or unload the model on purpose.
- **Killer too late:** thresholds too lax, so the UI janks before kills start. Tune on real traces.
- **Protection too big** starves everything else into OOM: cap it, release it on idle. A **leak in the runtime** is contained by a hard limit on its group.

**6. Measure.** Memory pressure (some/full stall time), direct-reclaim stalls, refault rate, kills per day by reason and priority, time to first token warm and cold, and UI frame-time p99 while the model runs.

### In Linux

| Concept | Linux mechanism |
| --- | --- |
| Map the weights | `mmap()` of the file; `madvise(MADV_WILLNEED)` to prefetch |
| Group guarantee / soft limit / hard limit | cgroup v2 `memory.min`, `memory.high`, `memory.max` (section 1.9) |
| Pinning (the alternative) | `mlock()` |
| Compressed RAM | **zram** (a compressed block device in RAM, used as swap) |
| Pressure signal | **PSI** (pressure stall information) in `/proc/pressure/memory`. Writing the trigger `some 150000 1000000` and polling the fd wakes you on 150 ms of stall within any 1 s window ([PSI](https://docs.kernel.org/accounting/psi.html)) |
| User-space killer | Android's **lmkd** |
| Refault rate | `workingset_refault_file` in `/proc/vmstat` or a cgroup's `memory.stat` |
| Direct-reclaim stalls | `allocstall_*` in `/proc/vmstat` |
| Accelerator buffers | `dma-buf` (section 18.5). Large contiguous ones may need a **CMA** region (memory lent to movable pages until a driver needs it contiguous) |

## 12.3 Always-listening wake word on a power budget

**Prompt:** "The device listens for a wake word all day on battery. Design it."

### The concept

Phones are **heterogeneous**: next to the main application processor (AP) sit small always-on processors (audio DSP, sensor hub) drawing a few milliwatts. The OS keeps the AP asleep, lets a small processor do the always-on work, and wakes the AP only for real work, without losing the event that woke it.

### The walkthrough

**1. Requirements and budgets.** Do the arithmetic out loud. A 5 Wh battery and a 5-day standby target allow 5 Wh / 120 h ≈ **42 mW for everything**. An awake AP draws hundreds of milliwatts, so it can't listen; give listening ≤ 5 mW. Also: wake-to-response < 500 ms, few false wakes, and audio stays on the device until the wake word is heard.

**2. Architecture.** A **low-power audio DSP** runs a tiny first-stage detector all the time. The **AP** stays suspended (Chapter 7) until the DSP raises a wakeup interrupt. The OS has a driver that loads and restarts the DSP's firmware, a message channel to it, and a shared-memory ring buffer for audio.

```mermaid
sequenceDiagram
  participant Mic
  participant DSP as Audio DSP (always on)
  participant K as AP kernel (suspended)
  participant S as Wake service (user space)
  Mic->>DSP: continuous audio
  DSP->>DSP: stage 1 detector: maybe the wake word
  DSP->>K: wakeup IRQ + ring holds last ~2 s of audio
  K->>K: resume (~50 ms), driver blocks re-suspend
  K->>S: event readable on the device fd
  S->>S: stage 2 model on the buffered audio (~100 ms)
  alt confirmed
    S->>S: start assistant, stream live audio
  else false trigger
    S->>K: release, system suspends again
  end
```
*Figure 12.5: the cheap detector may be sloppy because the AP double-checks. The buffered audio means nothing said before the wake is lost.*

**3. Main path and latency budget (example).**

| Step | Example budget |
| --- | --- |
| Stage 1 detection on the DSP | Fires within ~200 ms of the word ending |
| AP resume from suspend | ~50 ms |
| Audio path and stage 2 model ready | ~100 ms |
| Stage 2 confirmation | ~100 ms |
| First audible or visible response | < 500 ms total |

**4. Key decisions.**

- **Two stages:** stage 1 is cheap and tuned to miss nothing (recall); stage 2 rejects false triggers (precision). One big model on the DSP would blow the power budget; one on the AP would keep it awake.
- **The suspend race:** between the interrupt and user space reading the event, the system could decide it's idle and suspend again, leaving the event unread. The driver needs a way to say "don't suspend until this event is consumed".
- **Shallow vs deep suspend:** deeper states save more but resume slower. Pick by the latency budget.
- **Pre-warm:** start paging in the assistant's weights (12.2) as soon as stage 1 fires, in parallel with stage 2.

**5. Failure modes.**

- **Lost wake** from the suspend race above.
- **DSP firmware crash:** its watchdog fires; the OS reloads the firmware and the service re-arms.
- **False-wake storm** (a TV in the background): rate-limit wakes and back off stage 1 sensitivity.
- **Privacy:** audio stays in the DSP until a confirmed trigger. A hardware mute switch and a hard-wired indicator light can't be overridden by software; access control lets only the wake service open the audio device.

**6. Measure.** False accepts per hour, missed wakes (from opt-in testing), wake-to-response p50/p95, standby power in mW, AP wakeups per day and their causes.

### In Linux

- **remoteproc** (the framework that loads, starts and restarts firmware on a co-processor) manages the DSP. **rpmsg** (a message channel to co-processor firmware over shared memory) carries control messages.
- The AP sits in **suspend-to-idle** or a deeper suspend state (Chapter 7).
- **Wakeup sources** close the suspend race. The driver arms the interrupt with `enable_irq_wake()` (lets this IRQ wake the system from suspend). It calls `pm_stay_awake()` (holds a wakeup source that blocks suspend) until user space has consumed the event, then `pm_relax()`. Android exposes the same idea to apps as wakelocks.
- SELinux limits who may open the audio device node.

## 12.4 Crash and telemetry pipeline

**Prompt:** "Design crash reporting and telemetry for the device fleet."

### The concept

Three kinds of failure need three capture paths:

- The **kernel crashes**: nothing in user space survives, so the record must outlive the reboot.
- The **system hangs**: nothing runs at all, so hardware must reset it.
- An **app crashes**: the OS captures its state from outside the dying process.

The reports then flow to a server that turns raw addresses into function names. Apple's crash reporter, Windows Error Reporting and Android's tombstones all follow this shape.

### The walkthrough

**1. Requirements.** Learn about every panic, watchdog reset and app crash in the field, even when the OS itself crashed. Never upload user content; cost little battery, data and flash; respect consent.

**2. Architecture.**

```mermaid
flowchart LR
  KP["Kernel panic:<br/>log kept in reserved RAM"] --> COL["Collector<br/>(starts early in boot)"]
  WD["Hang: watchdog reset,<br/>reason recorded"] --> COL
  UC["App crash: minidump<br/>with build IDs"] --> COL
  COL --> SP["Spool: size-capped,<br/>survives reboot"]
  SP -->|"consented, scrubbed,<br/>Wi-Fi + charging"| SRV["Server: symbolicate<br/>by build ID, group by<br/>stack signature"]
  SRV --> R["Crash rates per build<br/>and rollout stage"]
  R -->|"rate up"| OTA["Halt OTA<br/>rollout (12.1)"]
```
*Figure 12.6: three crash sources feed one collector. The server, not the device, turns addresses into function names, and crash rates feed back into update rollout.*

**3. Main path.** Follow Figure 12.6. A panic's final log goes to reserved RAM that survives a warm reboot; a hang ends in a watchdog reset whose reason the bootloader records; an app crash produces a **minidump** (registers, stacks, loaded modules with build IDs, a little memory near the fault; section 18.3). The collector spools them, and uploads happen in batches, with consent, scrubbed of paths and memory contents.

**4. Key decisions and trade-offs.**

- **Minidump vs full core dump:** minidumps are kilobytes and carry little user data; full cores are hundreds of MB of user content. Allow full dumps only on internal dogfood devices.
- **Symbolicate on the server:** symbols are large and the device shouldn't ship them. Build IDs make the match exact.
- **Crash handler out of process** (the Crashpad model): a crashed process can't be trusted to write its own report.
- **Privacy:** signatures and counters, not content. Aggregate on device; upload counts only above a threshold (k-anonymity) or with calibrated noise (differential privacy). Sample frequent identical crashes; keep every new signature.

**5. Failure modes.**

- **Boot crash loop:** if the device crashes before the uploader starts, nothing gets reported. The bootloader counts failed boots and falls back (12.1), and the collector starts early and saves the previous boot's kernel records first.
- **Report storm:** one bug crashing every second fills the spool and wears flash. Dedupe and rate-limit per signature.
- **Spool full or corrupt:** cap its size, drop the oldest, write atomically (temp file, flush, rename; section 17.2).
- **Wrong clock:** wall time may be unset after a reset, so stamp reports with a boot ID and monotonic time too (section 18.4).

**6. Measure.** Crash-free devices and sessions per build, kernel panics and watchdog resets per 1,000 device-days, time from release to detecting a regression, share of fully symbolicated stacks, upload success rate.

### In Linux

- Kernel panics: with `panic_on_oops=1`, the log lands in **pstore/ramoops** (the reserved-RAM log backend). After reboot it appears under `/sys/fs/pstore/` (section 5.9).
- App crashes on a Linux distribution: **`core_pattern`** (the sysctl that says where core dumps go) can start with `|`, which pipes the dump to a helper such as `systemd-coredump` ([kernel sysctl](https://docs.kernel.org/admin-guide/sysctl/kernel.html)).
- Android does it in-process instead: when a dynamically linked program starts, the linker registers crash signal handlers. On a crash they spawn `crash_dump`, which writes a short dump to logcat and a **tombstone** to `/data/tombstones/` ([AOSP](https://source.android.com/docs/core/tests/debug)).
- The server finds symbols by the ELF build ID, as `debuginfod` does.

## 12.5 App/agent sandbox and permission broker

**Prompt:** "Third-party apps and an on-device agent run code we didn't write. They sometimes need the mic, camera, files or network. Design the sandbox and the permission system."

### The concept

Untrusted code runs with no rights of its own (section 8.8). A small trusted **broker** owns every sensitive decision. It learns from the kernel who is asking, checks policy and user consent, and hands back a **handle to exactly one resource**. Android's permission system, iOS's privacy prompts and browser permission prompts all work this way underneath.

### The walkthrough

**1. Requirements and budgets.**

- Nothing sensitive by default; each access is granted explicitly, scoped, auditable and revocable. Grants without a prompt take under ~50 ms.
- Prompt only when it matters (too many and people click "allow" blindly), and make prompts impossible to fake.
- A compromised app can't reach other apps' data, directly or through the broker. The broker must not become a **confused deputy** (a privileged service tricked into using its authority for a caller who lacks it).
- Agents add a twist: content they read can hijack their *intent* (prompt injection), so grants should be tied to the task the user asked for.

**2. Architecture.**

- **Sandbox** per app or agent task (section 8.8): own identity and MAC domain, private views, a system-call allow-list, quotas; a lightweight VM for the riskiest code.
- **Broker:** a small, trusted user-space service (ideally memory-safe, e.g. Rust) in its own domain, not root.
- **Resource services** (audio, camera, files, network) actually touch the hardware or data; the broker tells them to open a stream for a caller.
- **Consent UI:** drawn by the system compositor on a surface apps can't overlay, accepting only real user input.
- **Policy store and audit log:** grants with scope and expiry; an append-only log the user can view.

```mermaid
sequenceDiagram
  participant A as Agent (sandboxed)
  participant B as Broker
  participant K as Kernel
  participant UI as Consent UI (system)
  participant AU as Audio service
  A->>B: request "microphone" over IPC
  B->>K: who is my peer?
  K-->>B: process handle, user ID, MAC label
  B->>B: policy: is there a live grant for this task?
  B->>UI: no grant: ask the user
  UI-->>B: "Allow while this task runs"
  B->>AU: open a stream for this caller
  AU-->>B: handle of a stream that AU feeds
  B-->>A: pass the handle, indicator on
  Note over A,AU: revoke or task ends: AU stops feeding and closes, agent sees end-of-stream, indicator off
```
*Figure 12.7: identity comes from the kernel, permission is a handle, and revocation works because the broker handed out a stream it controls, not the device itself.*

**3. Main path.** Follow Figure 12.7. The points to say out loud: the caller's identity is a stable reference to the process (not a reusable process number) plus its MAC label, never a name in the message; the prompt is specific and scoped ("Allow *Notes agent* to use the microphone *while this task runs*?"); the indicator stays on while the stream is open, and every grant is logged.

**4. Key decisions and trade-offs.**

- **Capabilities (handles) vs name checks:** a handle grants exactly one object. Checking a path and then letting the caller open it invites time-of-check/time-of-use races.
- **Revocation:** many OSes, Linux included, can't take back a handle once passed. For revocable resources (mic, camera, location), hand out a **stream a service controls** (a socket, pipe or shared ring it feeds), not the device; revoking means closing its end. For files, pass a handle to just that file, read-only if possible.
- **Grant scope:** one-time, while-in-use, or per-task for agents, expiring when the task ends. Per-task scope limits what a prompt-injected agent can do with a grant it already holds.
- **Process sandbox vs VM:** a process sandbox for first-party and vetted apps (fast, small); a VM for code fetched at run time (it survives a kernel exploit; section 8.8).
- **Small broker:** keep policy logic small and audited; parse complex data elsewhere. It's the most valuable target on the device.

**5. Failure modes.**

| Failure | Defence |
| --- | --- |
| Confused deputy, spoofed identity, process-number reuse | Kernel-supplied identity and stable process handles; pass handles, not paths |
| Fake or overlaid consent prompt | Prompt drawn by the compositor on a protected layer; ignore synthetic input |
| Prompt-injected agent requests access | Task-scoped grants, prompts naming the task, rate limits |
| Broker overloaded or hung | Per-caller rate limits, bounded queues, timeouts; a supervisor restarts it |
| Broker crash | Fail closed: no new grants; existing streams keep their own lifetime |

**6. Measure.** Grant latency p95; prompts per user per day (too many means fatigue); denial and revocation rates; sandbox denials per app build (spikes mean a bug or an attack); fuzzing coverage of the broker's IPC parser.

### In Linux

- IPC is a Unix domain socket, or Binder on Android.
- Caller identity: `SO_PEERPIDFD` (Linux 6.5+; returns a pidfd, a file descriptor for the peer process that PID reuse can't fool), `SO_PEERCRED` (UID/GID/PID) and `SO_PEERSEC` (the peer's SELinux label).
- Handles are file descriptors, passed with `SCM_RIGHTS` (a `sendmsg()` control message that copies open fds into the receiver). There's no general `revoke()` for an fd.
- Safe path resolution: `openat2()` with `RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS` refuses any path that escapes the starting directory or uses a symlink.

**How to say it as a VMM engineer:** "It's the same shape as a VMM: untrusted guest code, a narrow interface, and a privileged side that validates every request and hands out the minimum. The broker is my virtio device model; the fd it returns is the queue it controls."

## Self-test

1. What are the six steps of the answer frame?
   <details><summary>Answer</summary>Requirements and budgets; architecture (kernel/user split); main path with numbers; key decisions and trade-offs; failure modes; measure and roll out.</details>
2. What makes an OS update atomic, in one sentence?
   <details><summary>Answer</summary>Build the new version beside the old one and switch to it by flipping one small piece of metadata, so every crash point leaves one complete version bootable.</details>
3. In an A/B update, why bump the rollback index only after commit?
   <details><summary>Answer</summary>Bumping earlier makes the old slot "too old" to boot, destroying the fallback if the new slot fails.</details>
4. Power is cut halfway through writing slot B. What happens on the next boot?
   <details><summary>Answer</summary>Nothing bad: B was never marked bootable, so the bootloader boots A as before, and the agent restarts the update.</details>
5. Why are clean file-backed pages cheaper to free than anonymous pages?
   <details><summary>Answer</summary>A clean file page is a copy of data on storage, so it can be dropped and re-read later. An anonymous page exists only in RAM; freeing it means compressing/swapping it or killing its owner.</details>
6. Why do phones kill background apps instead of swapping to flash?
   <details><summary>Answer</summary>Flash swap is slow and wears the part. Killing low-priority apps early (Android lmkd, iOS jetsam) keeps the foreground responsive.</details>
7. How do you detect thrashing on the device, and what do you do?
   <details><summary>Answer</summary>A high refault rate (on Linux, <code>workingset_refault_file</code>) and rising memory pressure (PSI). Act decisively: kill cached apps, or unload the model deliberately.</details>
8. Why can't the main CPU listen for the wake word? Show the arithmetic.
   <details><summary>Answer</summary>5 Wh over 120 h of standby is ~42 mW for everything; an awake AP draws hundreds of mW. A DSP at a few mW must listen.</details>
9. What is the suspend race in wake-word handling and how is it closed?
   <details><summary>Answer</summary>The system could re-suspend between the wake interrupt and user space reading the event. The driver blocks suspend until the event is consumed; on Linux it holds a wakeup source (<code>pm_stay_awake()</code>).</details>
10. Why minidumps and server-side symbolication?
    <details><summary>Answer</summary>Small, little user data, no symbols shipped on device; build IDs let the server match exact symbols.</details>
11. The device crashes during early boot every time. How does your pipeline learn about it?
    <details><summary>Answer</summary>The bootloader counts failed boots and falls back to the other slot; the collector starts early and uploads the kernel logs saved in reserved RAM (pstore) from the failed boots.</details>
12. Why does the permission broker hand out a stream instead of the mic device's handle?
    <details><summary>Answer</summary>A passed handle can't be revoked on Linux. A stream the audio service feeds can be cut off at any time, which makes revocation and the privacy indicator reliable.</details>
13. How does the broker know who is calling, safely?
    <details><summary>Answer</summary>From the kernel: <code>SO_PEERPIDFD</code>/<code>SO_PEERCRED</code> and <code>SO_PEERSEC</code> on a Unix socket, or Binder's caller identity; never from the message.</details>
14. What is a confused deputy, and how does the broker avoid being one?
    <details><summary>Answer</summary>A privileged service tricked into using its own authority for a caller. Resolve caller-supplied paths with restrictions (<code>openat2()</code> with <code>RESOLVE_BENEATH</code>), check the caller's rights, and pass handles rather than acting on names.</details>
