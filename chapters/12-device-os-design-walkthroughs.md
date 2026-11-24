# Chapter 12: Device OS design walkthroughs

> **Why it matters:** the system-design round for this team is most likely about a device, where the limits are RAM, battery, flash wear and the fact that a shipped unit can't be recalled. These five worked answers cover the prompts most likely to come up; each is presented in the order you'd say it out loud. All numbers are example budgets to reason with, not facts about any product.

## At a glance

**The 5-step answer frame.** Use it for every device design prompt; it keeps you from diving into mechanisms before the interviewer knows what you're optimising.

```mermaid
flowchart LR
  R["1. Requirements<br/>and budgets<br/>(RAM, mW, ms,<br/>flash, privacy)"] --> A["2. Architecture<br/>kernel / user split,<br/>draw the boxes"]
  A --> P["3. Main path<br/>with numbers"]
  P --> D["4. Key decisions<br/>and failure modes"]
  D --> M["5. Measure<br/>and roll out"]
```
*Figure 12.1: spend the first 5 minutes on step 1. Interviewers judge whether your numbers drive your design.*

1. **Requirements and budgets.** Turn adjectives into numbers: "fast" becomes "first response < 500 ms", "battery-friendly" becomes "≤ 5 mW while listening". Say what must never happen (brick, lose audio privacy, jank the UI).
2. **Architecture.** Draw the boxes and say which live in the kernel (drivers, mechanisms, enforcement) and which in user space (policy, decisions, anything that can crash and restart). "Mechanism in the kernel, policy in user space" is the default split on every OS.
3. **Main path with numbers.** Walk one request end to end with a rough time or size per step.
4. **Key decisions and failure modes.** For each fork in the design, name the alternative and why you didn't pick it. Then list how it breaks: power loss, crash, attacker, overload.
5. **Measure and roll out.** Metrics that prove it works in the field, a staged rollout, and a kill switch.

Answer each prompt OS-neutral first (the design any phone OS would need), then say how you'd build it on Linux. The five walkthroughs in one line each:

- **12.1 Updates that can't brick:** keep two copies of the OS; write the idle one; boot it on probation with a try counter; commit only after a health check; raise the anti-rollback minimum only after commit.
- **12.2 Memory pressure with an on-device model:** keep the weights as droppable file-backed pages; protect them only while in use; compress idle apps' memory in RAM; a user-space killer acts on early stall signals before the UI janks; watch for thrashing.
- **12.3 Always-listening wake word:** a tiny always-on processor listens while the main CPU sleeps; a cheap first stage wakes the CPU, which confirms with a bigger model; block re-suspend until the event is handled.
- **12.4 Crash and telemetry pipeline:** keep the last kernel log in RAM across reboot, a watchdog for hangs, small dumps with build IDs for apps; symbolicate on the server; upload aggregated, consented data; crash rates gate update rollout.
- **12.5 App/agent sandbox and permission broker:** untrusted code gets an empty sandbox; a small broker checks kernel-supplied identity and user consent, then hands back a handle for exactly one resource; revocable resources are streamed, not handed over.

**As a VMM engineer:** the shapes are familiar. A device model validating untrusted guest requests is 12.5's broker; guest RAM backed by a file the host can drop and re-fault is 12.2's model weights; a vCPU thread that must not lose an interrupt while it's halted is 12.3's suspend race. The device version swaps a server's resources for "one battery and 8 GB", and adds "the user can't call support".

## 12.1 Updates that can't brick the device

**Prompt:** "Design OTA updates for the device."

**The concept (any OS).** An update must be **atomic**: after any crash or power cut, the device runs exactly the old OS or exactly the new one. The general trick is the same as atomic file replace (Chapter 17): build the new version beside the old one, then flip a single small pointer. iOS, Android and ChromeOS all do some version of this.

**1. Requirements and budgets.**

- Atomic: the device runs either the old or the new version, never a mix.
- Power can be cut at any instant, and the device must still boot.
- Only signed images install; an attacker can't downgrade to an old vulnerable image.
- A build that fails to boot, or boots broken, rolls back by itself.
- The user keeps using the device during install; the only interruption is one reboot.
- Budget example: a 2 GB system image, a 300 MB compressed delta, flash wear and storage both limited.

**2. Architecture.** Two copies (**slots** A and B) of every updatable part: bootloader stages after the ROM, kernel, system image. An update agent in user space downloads and writes the **inactive** slot; the bootloader chooses which slot to boot from a small metadata block.

![Figure 12.2: A/B update flow](../figures/fig-12-1-ab-update.png)
*Figure 12.2: slot A is untouched until slot B has booted and passed its health check, so every failure path ends on a working system.*

Each slot's metadata holds a priority, a tries-remaining counter and a "successful" flag. The bootloader picks the highest-priority bootable slot and decrements its counter on every attempt:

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

1. Download in the background, resumably, with each chunk's hash checked. Run the writer at low I/O and CPU priority so the UI doesn't notice. Require battery > ~30% or a charger.
2. Verify the whole payload's signature before writing anything.
3. Write slot B; verify what was written.
4. Mark B active with tries = 3; reboot when the user is idle.
5. The bootloader verifies B's signature; the OS verifies every system block as it's read (Chapter 8.6).
6. After boot, user space runs health checks: critical services up, no crash loop for a few minutes, network and UI alive. Only then mark B successful.
7. Raise the stored rollback index to B's version.

**4. Key decisions and trade-offs.**

| Scheme | Extra storage | Brick risk | Device unusable for |
| --- | --- | --- | --- |
| A/B slots | A second full copy of the system | Very low | One reboot |
| Virtual A/B (Android) | Compressed copy-on-write snapshot, merged after a good boot | Very low | One reboot, plus a background merge |
| Single slot + recovery partition | Small recovery image | Higher: a failed install needs recovery to finish | Minutes |

- **A/B vs Virtual A/B:** two full copies double system storage. Virtual A/B writes the update as a snapshot and merges it after commit, saving space at the cost of a more complex merge that must itself survive power loss ([AOSP](https://source.android.com/docs/core/ota/virtual_ab)).
- **Full vs delta payloads:** deltas are smaller to download but depend on the exact source build; keep full images as the fallback.
- **When to bump the rollback index:** only after commit. Bump it before and the fallback slot becomes "too old" to boot: you've destroyed your own safety net.
- **User data across a rollback:** the old version must still read the data. Don't convert data formats until commit, or write both formats during a transition.
- **Updating the bootloader itself:** A/B it too where the ROM supports choosing, and keep the first stage tiny and rarely changed.

**5. Failure modes.**

| Failure | What happens |
| --- | --- |
| Power cut while writing | Slot B is incomplete and was never marked bootable; A keeps running |
| New image doesn't boot | Tries run out; the bootloader boots A |
| Boots but is broken | Health check never commits; the next reboot falls back |
| Attacker replays an old signed image | Signature is valid, but its version is below the rollback index |
| Flash corruption later | Block verification detects it; error correction may repair it |
| Bad build reaches the fleet | Staged rollout halts on telemetry (12.4) |

**In Linux / Android.** Android's `update_engine` (the A/B update agent) writes the inactive slot; slot metadata usually lives in the small `misc` partition; the kernel verifies the system image with **dm-verity** (Chapter 8.6) against a root hash in `vbmeta`; run the writer in its own cgroup with low I/O and CPU weight. Virtual A/B builds the copy-on-write image on device-mapper snapshots.

**6. Measure and roll out.** Install success rate, time to install, boot success after update, automatic rollback rate, crash rate per build, share of the fleet on the latest version. Roll out 1% → 10% → 100%, halting automatically when boot failures or crash rates rise.

## 12.2 Memory pressure with an on-device model

**Prompt:** "The device runs a 3 GB on-device model next to normal apps on 8 GB of RAM. Design memory management so the UI never stutters."

**The concept (any OS).** When RAM runs short, the OS must free pages, and the cost depends on what kind of page it is:

- **Clean file-backed pages** are a copy of something on flash. The OS can drop them instantly and re-read them later.
- **Dirty or anonymous pages** (heap, stacks) exist only in RAM. They can be freed only by writing them somewhere (swap, or compressed in RAM) or by killing their owner.

Phones don't swap much to flash (it's slow and wears the part), so they **kill background apps** instead, in priority order, before the foreground suffers. iOS calls its killer *jetsam*; Android's is *lmkd*. The design question is how to keep the model cheap to free without making it slow to start.

**1. Requirements and budgets.**

- The foreground UI never waits for memory to be freed on its behalf (section 5.10).
- The assistant's time to first token after idle stays under ~1 s.
- No out-of-memory kills of the foreground app; background apps may be killed, in priority order.
- Flash wear is bounded: no constant re-reading of the weights.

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
*Figure 12.4: the pressure ladder, from "normal" to last resort. Each rung costs the user less than the next; the design goal is that the last rung never fires.*

**3. Main path.**

1. **Map the weights** read-only from a verified file. They're clean file pages: shared, never swapped, droppable under pressure.
2. **While the assistant is active**, protect them: give the runtime's group a memory guarantee covering the weights plus working state, so reclaim skips it.
3. **When idle**, drop the guarantee; under pressure, reclaim drops the weights first. Cold start then costs a re-read (3 GB at ~1–2 GB/s flash ≈ 2–3 s, so pre-warm on a likely trigger such as the wake word, 12.3).
4. **Anonymous memory** of background apps is **compressed in RAM** (roughly 2–3×): compressing is cheaper than reading flash and doesn't wear it.
5. **A user-space killer** watches the pressure signal and kills cached apps by priority before the UI starts stalling.

**4. Key decisions and trade-offs.**

- **Map vs read weights into the heap:** mapped pages are droppable and shared; heap pages would need compression or a kill to free. Cost: first-touch page faults, so prefetch when you expect use.
- **A revocable group guarantee vs pinning pages:** pinning is absolute and easy to leak; a guarantee the policy daemon raises and lowers is safer and accounted per group.
- **Compressed RAM vs swap on flash:** compression costs CPU but no wear and little latency; flash swap wears the device and adds I/O stalls.
- **User-space killer vs kernel OOM killer:** the kernel kills only after reclaim has failed, usually after seconds of thrashing; a pressure-driven daemon acts on early stall and knows app priorities.
- **Accelerator memory:** NPU/GPU buffers are often not charged to any group. Track them separately or the budget is fiction.
- **Bridge from VMM land:** this is guest-memory overcommit on one machine. Unloading the model is like inflating a balloon; file-backed weights are like file-backed guest RAM that the host can drop and re-fault.

**5. Failure modes.**

- **Thrashing:** weights evicted and re-read repeatedly; every response is slow and flash wears. Detect it from the **refault rate** (pages read back soon after being dropped) and act decisively: kill cached apps, or unload the model on purpose.
- **Killer too late:** pressure thresholds too lax; the UI janks before kills start. Tune on real traces.
- **Protection too big:** a guarantee larger than what's left starves everything else into OOM. Cap it and release it on idle.
- **Leak in the runtime:** anonymous growth inside the assistant's group; a hard limit on that group turns it into a contained OOM instead of a device-wide one.

**In Linux.**

| Concept | Linux mechanism |
| --- | --- |
| Map the weights | `mmap()` of the file, `madvise(MADV_WILLNEED)` to prefetch |
| Group guarantee / soft limit / hard limit | cgroup v2 `memory.min`, `memory.high`, `memory.max` (Chapter 8.3) |
| Pinning (the alternative) | `mlock()` |
| Compressed RAM | **zram** (a compressed block device in RAM used as swap) |
| Pressure signal | **PSI** (pressure stall information): `/proc/pressure/memory`; a trigger such as `some 150000 1000000` fires on 150 ms of stall within 1 s |
| User-space killer | Android's **lmkd** |
| Refault rate | `workingset_refault_file` in `/proc/vmstat` |
| Accelerator buffers | `dma-buf` (Chapter 18.5); large contiguous ones may need a **CMA** region (memory lent to movable pages until a driver needs it contiguous) |

**6. Measure.** PSI `some`/`full` for memory, direct-reclaim stalls (`allocstall_*`), refault rate, kills per day by reason and priority, time to first token warm and cold, UI frame-time p99 during model use.

## 12.3 Always-listening wake word on a power budget

**Prompt:** "The device listens for a wake word all day on battery. Design it."

**The concept (any OS).** Phones are **heterogeneous**: next to the main application processor (AP) sit small always-on processors (audio DSP, sensor hub) that draw a few milliwatts. The OS's job is to keep the AP asleep, let a small processor do the always-on work, and wake the AP only when there's real work, without ever losing the event that woke it.

**1. Requirements and budgets.** Do the arithmetic out loud: a 5 Wh battery and a 5-day standby target allow 5 Wh / 120 h ≈ **42 mW for everything**. The AP draws hundreds of milliwatts awake, so it can't be the one listening. Give the listening path a small slice, say ≤ 5 mW. Other requirements: wake-to-response < 500 ms, few false wakes (each costs battery), and audio stays on the device until the wake word is heard.

**2. Architecture.**

- A **low-power audio DSP** runs firmware with a tiny first-stage detector, continuously.
- The **AP** stays in a low-power suspend state (Chapter 7) until the DSP raises a wakeup interrupt.
- The OS has a driver that loads and restarts the DSP's firmware, a message channel to it, and a shared-memory ring buffer for audio.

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
*Figure 12.5: the cheap detector is allowed to be sloppy because the AP double-checks; the buffered audio means nothing said before the wake is lost.*

**3. Main path and latency budget.**

| Step | Example budget |
| --- | --- |
| Stage 1 detection on the DSP | Continuous; fires within ~200 ms of the word ending |
| AP resume from suspend | ~50 ms |
| Audio path and stage 2 model ready | ~100 ms |
| Stage 2 confirmation | ~100 ms |
| First audible or visible response | < 500 ms total |

**4. Key decisions.**

- **Two stages:** stage 1 is tuned to miss nothing (high recall, cheap); stage 2 rejects false triggers (precision). One big model on the DSP would blow the power budget; one model on the AP would require it awake.
- **The suspend race:** between the interrupt and user space reading the event, the system could decide it's idle and go back to sleep, and the event sits unread. The OS needs a way for the driver to say "don't suspend until this event is consumed".
- **Shallow vs deep suspend:** deeper states save more but resume slower; pick by the latency budget.
- **Pre-warm on wake:** start paging in the assistant model's weights (12.2) as soon as stage 1 fires, in parallel with stage 2.

**5. Failure modes.**

- **Lost wake** from the suspend race above.
- **DSP firmware crash:** the DSP's watchdog fires; the OS reloads the firmware and the service re-arms. Count these.
- **False-wake storm** (TV in the background): battery drains. Rate-limit wakes, back off stage 1 sensitivity, and count wakes in telemetry.
- **Privacy:** audio stays in the DSP until a confirmed trigger. A hardware mute switch cuts the mic electrically, and a hard-wired indicator light can't be overridden by software. Mandatory access control allows only the wake service to open the audio device.

**In Linux.**

- **remoteproc** (the framework that loads, starts and restarts firmware on a co-processor) manages the DSP; **rpmsg** (a message channel to co-processor firmware over shared memory) carries control messages.
- The AP sits in **suspend-to-idle** or a deeper suspend state (Chapter 7).
- The suspend race is closed with **wakeup sources**: the driver arms the interrupt with `enable_irq_wake()` (lets this IRQ wake the system from suspend) and calls `pm_stay_awake()` (holds a wakeup source that blocks suspend) until user space has consumed the event, then `pm_relax()`. Android exposes the same idea to apps as wakelocks.
- SELinux limits who may open the audio device node.

**6. Measure.** False accepts per hour, false rejects (missed wakes) from opt-in testing, wake-to-response p50/p95, standby power in mW, AP wakeups per day and their causes.

## 12.4 Crash and telemetry pipeline

**Prompt:** "Design crash reporting and telemetry for the device fleet."

**The concept (any OS).** Three kinds of failure need three capture paths: the **kernel crashes** (nothing in user space survives, so the record must outlive the reboot), the **system hangs** (nothing runs at all, so hardware must reset it), and an **app crashes** (the OS captures its state from outside the dying process). Then the reports flow to a server that turns raw addresses into function names. Apple's crash reporter, Windows Error Reporting and Android's tombstones all follow this shape.

**1. Requirements.** Learn about every kernel panic, watchdog reset and user-space crash in the field; never upload user content; work even when the thing that crashed is the OS itself; cost little battery, data and flash; respect consent.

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
*Figure 12.6: three crash sources feed one collector; the server, not the device, turns addresses into function names; crash rates feed back into update rollout.*

**3. Main path.**

- **Kernel panic:** the kernel writes its final log to a reserved RAM region that survives a warm reboot; after reboot the collector copies it into the spool.
- **Hard hang:** the hardware watchdog resets the device; the bootloader records the reset reason, which the collector reads.
- **User-space crash:** the kernel hands the dying process's state to a separate handler, which writes a **minidump** (registers, stacks, loaded modules with build IDs, a little memory near the fault), not a full core (Chapter 18.3).
- **Upload:** batched when on Wi-Fi and charging, only if the user consented; scrubbed of paths and memory contents.
- **Server:** symbolicate with stored symbols matched by build ID, group by stack signature, compare crash rates across builds and rollout stages.

**4. Key decisions and trade-offs.**

- **Minidump vs full core dump:** minidumps are kilobytes and carry little user data; full cores are hundreds of MB and full of user content. Allow full dumps only on internal dogfood devices.
- **Symbolicate on server, not device:** symbols are large and the device shouldn't ship them; build IDs make matching exact.
- **Crash handler out of process** (the Crashpad model): a crashed process can't be trusted to write its own report. A separate handler reads its memory.
- **Privacy:** collect signatures and counters, not content. Aggregate on device; upload counts only above a threshold (k-anonymity) or with calibrated noise (differential privacy); retention limits; let users see what's sent.
- **Sampling:** at fleet scale, sample frequent identical crashes and keep every new signature.

**5. Failure modes.**

- **Boot crash loop:** if the device crashes before the uploader starts, nothing gets reported. The bootloader counts failed boots and falls back (12.1), and the collector runs early and saves the previous boot's kernel records first.
- **Report storm:** one bug crashing every second fills the spool and wears flash. Dedupe by signature and rate-limit per signature.
- **Spool full or corrupt:** cap size, drop oldest, write atomically (write temp file, flush, rename; Chapter 17.2).
- **Wrong clock:** wall time may be unset after a reset; stamp reports with a boot ID and monotonic time too (Chapter 18.4).

**In Linux.**

- Kernel panics: `panic_on_oops=1`; the log lands in **pstore/ramoops** (the reserved-RAM log backend), and after reboot it appears under `/sys/fs/pstore/` (section 5.9).
- App crashes: **`core_pattern`** (the sysctl that says where core dumps go; starting it with `|` pipes the dump to a helper program) feeds a minidump writer such as Android's `tombstoned` or `systemd-coredump`.
- Symbols on the server are found by the ELF build ID, as `debuginfod` does.

**6. Measure.** Crash-free devices and sessions per build, kernel panics and watchdog resets per 1,000 device-days, time from release to detecting a regression, share of crashes with fully symbolicated stacks, upload success rate.

## 12.5 App/agent sandbox and permission broker

**Prompt:** "Third-party apps and an on-device agent run code we didn't write. They sometimes need the mic, camera, files or network. Design the sandbox and the permission system."

**The concept (any OS).** Untrusted code runs with no rights of its own (Chapter 8.8). A small trusted **broker** owns every sensitive decision: it learns who is asking from the kernel, checks policy and user consent, and hands back a **handle to exactly one resource**. This is how Android's permission system, iOS's privacy prompts and browser permission prompts all work underneath.

**1. Requirements and budgets.**

- Untrusted code can do nothing sensitive by default; each sensitive access is granted explicitly, scoped, auditable and revocable.
- The user is asked only when it matters (consent fatigue makes prompts useless), and can't be tricked by a fake prompt.
- Grants are fast: under ~50 ms when no prompt is needed.
- A compromised app or agent can't reach other apps' data, and can't use the broker to do so (no *confused deputy*: a privileged service tricked into using its authority for a caller who lacks it).
- Agents add a twist: their *intent* can be hijacked by content they read (prompt injection), so grants should be tied to the task the user asked for.

**2. Architecture.**

- **Sandbox** per app or agent task (section 8.8): own identity and MAC domain, private views, a system-call allow-list, resource quotas; a lightweight VM for the riskiest code.
- **Broker:** a small, trusted user-space service (ideally memory-safe, e.g. Rust) in its own domain, not root. It owns the policy decision.
- **Resource services:** audio, camera, files, network each run as separate services that actually touch the hardware or data. The broker tells them to open a stream for a caller.
- **Consent UI:** drawn by the system compositor on a surface apps can't overlay or spoof, accepting only real user input.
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

**3. Main path.**

1. The sandboxed code connects to the broker over IPC and asks for a resource.
2. The broker gets the caller's identity from the kernel, as a stable reference to the process (not a reusable process number) plus its MAC label. It never trusts a name in the message.
3. It checks policy: is this app/task allowed to ask at all; is there an unexpired grant?
4. If needed, the consent UI asks the user with a specific, scoped question ("Allow *Notes agent* to use the microphone *while this task runs*?").
5. The broker asks the resource service to open a stream and passes the resulting handle to the caller.
6. The privacy indicator stays on while the stream is open; every grant is logged.

**4. Key decisions and trade-offs.**

- **Capabilities (handles) vs name-based checks:** passing a handle grants exactly one object and avoids time-of-check/time-of-use races on paths. Checking a path then letting the caller open it invites races.
- **Revocation:** many OSes, Linux included, can't take back a handle once passed. So for revocable resources (mic, camera, location), hand out a **stream the broker or a service controls** (a socket, pipe or shared ring it feeds) instead of the device itself; revoking means it stops feeding and closes its end. For files, pass a handle to just that file, read-only if possible.
- **Path handling inside the broker:** when it must open a path for a caller, refuse anything that escapes the allowed directory or follows a symlink, so it can't become a confused deputy.
- **Grant scope:** one-time, while-in-use, or per-task for agents, expiring when the task ends. Per-task scope limits what a prompt-injected agent can do with a grant it already has.
- **Process sandbox vs VM:** process sandbox for first-party and vetted apps (fast, small); VM for code fetched at run time (survives a kernel exploit; section 8.8).
- **Small broker:** keep policy logic in a small audited service; put parsing of complex data elsewhere. The broker is the most valuable target on the device.

**5. Failure modes.**

| Failure | Defence |
| --- | --- |
| Confused deputy (broker opens a path the caller can't) | Resolve paths with the caller's restrictions; pass handles, not paths |
| Spoofed identity, process-number reuse | Kernel-supplied credentials; stable process handles |
| Fake or overlaid consent prompt | Prompt drawn by the compositor on a protected layer; ignore synthetic input |
| Prompt-injected agent requests access | Task-scoped grants, clear prompts naming the task, rate limits on requests |
| Broker overloaded or hung | Per-caller rate limits, bounded queues, timeouts; supervisor restarts it |
| Broker crash | Fail closed: no broker, no new grants; existing streams keep their own lifetime |

**In Linux.**

- IPC is a Unix domain socket (or Binder on Android).
- Caller identity: `SO_PEERPIDFD` (returns a pidfd, a file descriptor for the peer process that can't be fooled by PID reuse) and `SO_PEERSEC` (the peer's SELinux label); `SO_PEERCRED` gives UID/GID/PID.
- Handles are file descriptors, passed with `SCM_RIGHTS` (a `sendmsg()` control message that copies open fds into the receiver). There's no general `revoke()` for an fd.
- Safe path resolution: `openat2()` with `RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS` refuses any path that escapes the starting directory or uses a symlink.

**6. Measure.** Grant latency p95 with and without prompts; prompts per user per day (too many means fatigue); denial and revocation rates per permission; seccomp and SELinux denials per app build (spikes mean a bug or an attack); broker crash and restart counts; fuzzing coverage of the broker's IPC parser.

**How to say it as a VMM engineer:** "It's the same shape as a VMM: untrusted guest code, a narrow interface, and a privileged side that validates every request and hands out the minimum. The broker is my virtio device model; the fd it returns is the queue it controls."

## Self-test

1. What are the five steps of the answer frame?
   <details><summary>Answer</summary>Requirements and budgets; architecture (kernel/user split); main path with numbers; key decisions and failure modes; measure and roll out.</details>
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
   <details><summary>Answer</summary>A high refault rate (on Linux, `workingset_refault_file`) and rising memory pressure (PSI). Act decisively: kill cached apps, or unload the model deliberately.</details>
8. Why can't the main CPU listen for the wake word? Show the arithmetic.
   <details><summary>Answer</summary>5 Wh over 120 h of standby is ~42 mW for everything; an awake AP draws hundreds of mW. A DSP at a few mW must listen.</details>
9. What is the suspend race in wake-word handling and how is it closed?
   <details><summary>Answer</summary>The system could re-suspend between the wake interrupt and user space reading the event. The driver blocks suspend until the event is consumed; on Linux it holds a wakeup source (`pm_stay_awake()`).</details>
10. Why minidumps and server-side symbolication?
    <details><summary>Answer</summary>Small, little user data, no symbols shipped on device; build IDs let the server match exact symbols.</details>
11. The device crashes during early boot every time. How does your pipeline learn about it?
    <details><summary>Answer</summary>The bootloader counts failed boots and falls back to the other slot; the collector starts early and uploads the kernel logs saved in reserved RAM (pstore) from the failed boots.</details>
12. Why does the permission broker hand out a stream instead of the mic device's handle?
    <details><summary>Answer</summary>A passed handle can't be revoked on Linux. A stream the audio service feeds can be cut off at any time, which makes revocation and the privacy indicator reliable.</details>
13. How does the broker know who is calling, safely?
    <details><summary>Answer</summary>From the kernel: `SO_PEERPIDFD`/`SO_PEERCRED` and `SO_PEERSEC` on a Unix socket, or Binder's caller identity; never from the message.</details>
14. What is a confused deputy, and how does the broker avoid being one?
    <details><summary>Answer</summary>A privileged service tricked into using its own authority for a caller. Resolve caller-supplied paths with restrictions (`openat2()` with `RESOLVE_BENEATH`), check the caller's rights, and pass handles rather than acting on names.</details>
