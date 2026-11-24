# Chapter 18: The user-space platform: services, IPC, crashes, time, graphics and keys

> **Why it matters:** This is half of the **OS Engineer** posting: "daemons for init, service management, device discovery, networking, time, logging, update hooks, and crash handling," "IPC/RPC," "symbolication," "measured boot," "secrets management, secure storage, key handling," and, *strongly preferred*, "windowing and compositing (e.g., Wayland), input pipelines, graphics (DRM/KMS)." Expect it in OS design and debugging rounds. For the Kernel role it's the "userspace services, libraries, and tools needed to ship" a kernel feature. For graphics, learn the vocabulary and the latency story, not compositor internals.

## At a glance

- **PID 1 must never exit** (the kernel panics), must reap orphaned zombies, and starts, restarts and stops services by policy.
- **systemd: ordering ≠ requirement.** `After=` orders startup; `Requires=`/`Wants=` pull a unit in. **Started ≠ ready**: `Type=notify` + `READY=1`. **Alive** = `WatchdogSec=` + `WATCHDOG=1`. A crash loop stops at `StartLimitBurst=` instead of burning the battery.
- **IPC default on a device: Unix domain sockets.** The kernel tells the server who's calling (`SO_PEERCRED` / `SO_PEERPIDFD`), and the server can hand over open file descriptors (`SCM_RIGHTS`). Bulk data goes through shared memory (sealed memfd, dma-buf), not messages.
- **Pass capabilities, not names:** hand a client an open fd for exactly what it may use. Take identity from the kernel, never from the message. Every call has a timeout; every queue has a bound.
- **Crash pipeline:** signal → `core_pattern` helper → **minidump** with **build IDs** → upload → server matches build IDs to stored symbols → symbolicated stack. Never symbolicate on the device.
- **Three clocks:** `CLOCK_MONOTONIC` for timeouts (stops in suspend), `CLOCK_BOOTTIME` for "how long since" across sleep, `CLOCK_REALTIME` only for display (it jumps). `CLOCK_BOOTTIME_ALARM` timers wake the device.
- **KMS pipeline:** framebuffer → plane → CRTC → encoder → connector. An **atomic commit** applies all changes together at the next vblank, or none, and can be tested first.
- **dma-buf + fences = zero-copy and no CPU stalls:** one buffer shared as an fd between GPU, camera, decoder and display; a fence says when the GPU is done with it.
- **Input-to-photon latency** is a sum of stages: touch scan, driver, compositor, app render, composition, vblank wait, scanout. One missed vblank at 60 Hz costs 16.7 ms. Measure with a high-speed camera, attribute with trace points.
- **Verified boot refuses to run unsigned code; measured boot records what ran** so it can be attested and secrets sealed to it.
- **Keys live in hardware** (TEE, secure element, TPM): the OS gets handles, never raw keys, and keys are bound to boot state and a rollback counter.

## 18.1 Init and service management

**Init** is the first user-space process the kernel starts (PID 1). On most Linux devices it's **systemd**, which also supervises every system **service** (a long-running daemon: Wi-Fi manager, audio server, update agent). You already run your VMM under a supervisor like this; here you're writing the policy.

**What PID 1 must do.**

1. **Never exit.** If PID 1 dies, the kernel panics.
2. **Reap zombies.** A process whose parent died is re-parented to PID 1, which must `wait()` for it or it stays a zombie forever.
3. **Start services in dependency order, restart them by policy, and shut down cleanly.**

```mermaid
stateDiagram-v2
    [*] --> inactive
    inactive --> activating: start (or socket / D-Bus activation)
    activating --> active: READY=1 (Type=notify)
    activating --> failed: exits, or start timeout
    active --> failed: crash, or no WATCHDOG=1 within WatchdogSec
    active --> deactivating: stop
    deactivating --> inactive
    failed --> activating: Restart=on-failure, after RestartSec
    failed --> [*]: StartLimitBurst reached, stays failed, OnFailure= escalates
```

*Figure 18.1: a service's life under systemd. Readiness and the watchdog are the two arrows people forget; the start limit is what stops a crash loop.*

**The systemd vocabulary interviewers expect** ([systemd.service](https://www.freedesktop.org/software/systemd/man/latest/systemd.service.html)):

- **Ordering vs. requirement.** `After=` orders startup; `Requires=`/`Wants=` pull a unit in. They're independent, and mixing them up causes most boot-order bugs.
- **Readiness.** With `Type=notify`, a service calls `sd_notify("READY=1")` when it can actually serve. "Process started" is not "ready", and dependents shouldn't start before readiness.
- **Liveness.** `WatchdogSec=` plus periodic `sd_notify("WATCHDOG=1")`; a hung service is killed and restarted.
- **Restart storms.** `Restart=on-failure` with `StartLimitIntervalSec=` and `StartLimitBurst=`, so a crash loop stops and escalates instead of burning the battery.
- **Socket activation.** systemd creates and holds the listening socket and passes it to the service when it starts (`LISTEN_FDS`). Clients can connect before the service runs, and a restart drops no connections.
- **Sandboxing per service.** `NoNewPrivileges=`, `ProtectSystem=strict`, `PrivateTmp=`, `CapabilityBoundingSet=`, `SystemCallFilter=` (seccomp) and `DynamicUser=`. Least privilege becomes config, reviewed like code ([systemd.exec](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)).
- **Resources.** Each service is its own cgroup: memory limits, CPU weight, and `OOMScoreAdjust=` (Chapter 1).

**Design question: "boot to first frame in under 3 seconds."**

1. **Measure first:** `systemd-analyze critical-chain`, bootloader timestamps, `initcall_debug` for kernel driver init.
2. **Shorten the critical path:** start only what the first screen needs.
3. **Start the rest lazily** with socket or D-Bus activation, and defer non-critical driver probes.
4. **Keep the root image small and read-only** (EROFS, Chapter 17).

## 18.2 IPC and RPC

**IPC** (inter-process communication) is how services talk; **RPC** is IPC shaped as function calls with requests and replies. On a device, dozens of services talk all the time, so the IPC choice decides security (who may call what) and performance (copies, wakeups).

| Mechanism | Use it for | Key property |
| --- | --- | --- |
| Pipe, `eventfd` | Byte streams; wakeups | Simple; no caller identity |
| Unix domain socket | Local RPC between services | Kernel-verified caller identity; can pass file descriptors |
| `memfd_create` + seals | Large buffers shared with a less-trusted peer | Seals stop the peer from shrinking or changing memory you're reading |
| D-Bus | Desktop-style service bus with policy | Central broker; flexible and slow; good for control, not data |
| Binder (Android) | Object-oriented RPC across many processes | Kernel-mediated object references, caller identity, death notifications, calls that carry the caller's priority |

You've used most of these from the VMM side: **vhost-user** is a Unix socket over which the VMM passes the guest-RAM memfd and the kick/call **eventfds** to a backend process with `SCM_RIGHTS`. Device services use exactly the same tools.

The kernel names to know:

- **`SO_PEERCRED`** (a socket option that returns the connected peer's PID, UID and GID, as recorded by the kernel) and **`SO_PEERPIDFD`** (since Linux 6.5: returns a **pidfd**, a file descriptor that refers to that exact process, so PID reuse can't fool you).
- **`SCM_RIGHTS`** (a `sendmsg()` control message that copies open file descriptors into the receiving process).
- **`memfd_create()`** (creates an anonymous, memory-backed file you can `mmap` and pass as an fd) with **file seals** (`F_SEAL_SHRINK`, `F_SEAL_GROW`, `F_SEAL_WRITE`, `F_SEAL_FUTURE_WRITE`: once set, nobody can resize or write the file, so a reader can trust it). Without `F_SEAL_SHRINK`, a peer could truncate the buffer while you read it and you'd take a `SIGBUS`.

**Design rules to state out loud.**

1. **Pass capabilities, not names.** Hand a client an open fd for exactly what it may use, instead of a path plus a permission check. The fd *is* the permission, and there's no time-of-check-to-time-of-use race.
2. **Take identity from the kernel**, never from the message body.
3. **Version the schema** and keep old fields working (Chapter 3's ABI rules apply to user space too).
4. **Every call has a timeout, and every queue has a bound.** Decide what happens when a peer dies mid-call: a death notification or a closed socket, never a hang.
5. **Separate control from data.** Small RPC messages for control; shared memory or `dma-buf` for bulk data (18.5).

**Interview prompt: "Design the permission broker for the microphone."**

```mermaid
sequenceDiagram
    participant App
    participant B as Mic broker
    participant K as Kernel
    participant A as Audio service
    App->>B: connect to /run/mic.sock, request "record"
    B->>K: getsockopt(SO_PEERPIDFD)
    K-->>B: pidfd of the real caller (UID, SELinux label)
    B->>B: check policy + user consent, show mic indicator, audit log
    B->>A: open a capture stream for this app
    A-->>B: fd for the stream (read end of a pipe)
    B->>App: sendmsg with SCM_RIGHTS carrying the stream fd
    App->>App: read() audio from the fd
    Note over App,A: Revoke: audio service closes the write end, app sees EOF, indicator goes off
```

*Figure 18.2: identity comes from the kernel, permission travels as an fd, and revocation is closing the other end. The app never touches the audio device.*

## 18.3 Logging, crash handling and symbolication

**Logging.** Structured records (key=value) with a monotonic timestamp and the boot ID. Rate-limit per source, so one chatty service can't flood the log or wear the flash. Keep recent logs in a RAM ring (Chapter 16.4) and flush in batches.

**User-space crashes.** A **minidump** is a small crash report: registers, stack memory, the list of loaded modules with their build IDs, and a few bytes around the faulting address (the Breakpad/Crashpad approach). A **build ID** is a hash the linker stores in each binary (`.note.gnu.build-id`) that identifies the exact build. **Symbolication** turns raw addresses into function names and source lines using the symbols for that build.

```mermaid
flowchart TB
    subgraph Dev["On the device"]
        direction LR
        A["Crash: kernel sends<br/>a fatal signal"] --> B["core_pattern = |helper:<br/>kernel pipes the core to it"]
        B --> C["Minidump: registers, stacks,<br/>modules + build IDs"]
        C --> D["Scrub, rate-limit,<br/>upload later"]
    end
    subgraph Srv["On the server"]
        direction LR
        S["Build system kept unstripped<br/>binaries, indexed by build ID"] --> E["Look up symbols<br/>by build ID"]
        E --> F["Unwind + symbolicate:<br/>function, file:line"]
        F --> G["Group by signature,<br/>alert on new spikes"]
    end
    D --> E
```

*Figure 18.3: the device ships stripped binaries and uploads only a minidump; symbols never leave the server.*

1. The kernel sends a fatal signal. If **`core_pattern`** (the sysctl at `/proc/sys/kernel/core_pattern` that says where core dumps go) starts with `|`, the kernel pipes the core dump to that helper (for example `systemd-coredump`).
2. On a device, don't keep full core dumps; capture a minidump.
3. Ship stripped binaries; keep the symbols on a server indexed by build ID (`debuginfod` does exactly this).
4. **Symbolicate on the server**, never on the device.
5. **Unwinding** (walking the stack to recover the call chain) needs frame pointers or DWARF unwind tables. Several distributions turned frame pointers back on (Fedora 38, Ubuntu 24.04) because profilers and crash tools need cheap, reliable stacks. The trade-off: one register and at most a few percent of performance.

**Kernel crashes.** pstore/ramoops keeps the last kernel log in RAM across a warm reboot; kdump boots a second kernel to capture a full memory image (heavy for a device). Chapter 12.4 has the full pipeline design.

**Privacy-preserving telemetry** (named in the OS posting). Collect the minimum: crash signatures and counters, not user content. Scrub stack memory and paths. Aggregate on the device and upload only counts above a threshold, so no single user stands out (k-anonymity), or add calibrated noise (differential privacy). Ask for consent, keep data for a fixed period, and let users see what's sent.

**As a VMM engineer:** "I've run this pipeline for a fleet: build IDs, symbol servers, crash signatures, spike alerts. On a device the new constraints are upload cost, flash wear and privacy, so the dump gets smaller and scrubbed."

## 18.4 Time

A device has several clocks because "how long did this take?", "how long since X, counting sleep?" and "what time is it?" are different questions.

![Figure 18.4: three clocks across a suspend](../figures/fig-18-1-clocks-across-suspend.svg)

*Figure 18.4: during suspend, MONOTONIC freezes, BOOTTIME keeps counting, and REALTIME follows the wall clock and can jump when it's corrected.*

| Clock | Use it for | Across suspend | Can jump? |
| --- | --- | --- | --- |
| `CLOCK_MONOTONIC` | Timeouts, intervals | Stops | No |
| `CLOCK_BOOTTIME` | "How long since X", including sleep | Keeps counting | No |
| `CLOCK_REALTIME` | Display, log timestamps for humans | Keeps counting | Yes: NTP or the user can set it back |
| `CLOCK_BOOTTIME_ALARM` | A timer that **wakes the device** from suspend (needs `CAP_WAKE_ALARM`) | Keeps counting, fires through suspend | No |

**The classic bug:** a timeout computed from `CLOCK_REALTIME` fires early or never after a time sync. Use MONOTONIC for timeouts.

**The time daemon's job:** keep the RTC (the battery-backed real-time clock chip) in sync, use authenticated time sync (NTS) where possible, and bound how far one correction may move the clock.

**As a VMM engineer:** a guest paused for live migration sees the same problem as a device in suspend: wall time moved while the guest wasn't running, and code that mixed up "elapsed" and "wall" clocks misbehaves after resume.

## 18.5 Graphics and input: the kernel/user boundary

**DRM** (Direct Rendering Manager) is the kernel's GPU and display subsystem; **KMS** (kernel mode setting) is its display half: what's on screen, at what resolution, on which output ([KMS docs](https://docs.kernel.org/gpu/drm-kms.html)). KMS models the display hardware as a pipeline of objects:

```mermaid
flowchart LR
    F1["Framebuffer:<br/>compositor's frame"] --> P0["Primary plane"]
    F2["Framebuffer:<br/>video, via dma-buf"] --> P1["Overlay plane"]
    F3["Framebuffer:<br/>cursor image"] --> P2["Cursor plane"]
    P0 --> C["CRTC:<br/>blend planes,<br/>generate timing"]
    P1 --> C
    P2 --> C
    C --> E["Encoder:<br/>e.g. DSI"]
    E --> K["Connector"]
    K --> D["Panel"]
```

*Figure 18.5: buffers go onto planes, the CRTC blends the planes for one display, and the encoder and connector turn that into a signal on a wire.*

- **Framebuffer:** a buffer of pixels in memory.
- **Plane:** scans out one framebuffer, with position and scaling. There's a primary plane, often a cursor plane, and sometimes overlay planes.
- **CRTC:** blends its planes and generates the timing for one display. The **vblank** is the short gap between frames when it's safe to switch buffers.
- **Encoder** and **connector:** turn that into a signal for a physical output (DSI panel, HDMI).

**Atomic modesetting.** User space builds one request with every property change (which buffer on which plane, the mode, and so on), can test it first with `DRM_MODE_ATOMIC_TEST_ONLY` (a flag that asks "would this work?" without applying it), and commits it all or nothing at the next vblank. That's the interface a compositor uses.

**Buffers and synchronisation.**

- **`dma-buf`** (a kernel object that lets one buffer be shared, without copying, between devices and processes: GPU, camera, video decoder, display) is passed as a file descriptor ([dma-buf](https://docs.kernel.org/driver-api/dma-buf.html)). It's the device-world version of your guest-RAM memfd shared with a vhost backend: one buffer, many users, passed as an fd.
- **Fences**: a **`dma_fence`** (a kernel object that signals when a piece of GPU or device work completes) is exported to user space as a **`sync_file`** fd. It says "this buffer is ready when the GPU finishes." With **explicit sync**, fences travel with the buffer, so the display waits for exactly the right work and the CPU never blocks guessing.

**Wayland in four sentences** ([Wayland docs](https://wayland.freedesktop.org/docs/html/)). Each app renders into its own buffers. It attaches a buffer to its `wl_surface` (its window) and commits. The **compositor** combines all surfaces into the frame, ideally by putting a buffer straight onto an overlay plane (**direct scanout**: no copy, less power). Frame callbacks tell the app when to draw the next frame, so it renders once per refresh rather than as fast as possible.

**Input path.** The touch controller raises an interrupt → the kernel driver reports events through **evdev** (the kernel's generic input-event interface, `/dev/input/event*`) ([input subsystem](https://docs.kernel.org/input/input.html)) → `libinput` (gestures, palm rejection) → the compositor, which decides which surface gets the event → the app → render → composite → scanout at the next vblank.

### Input-to-photon latency

The OS posting names "input latency" and "UI performance." **Input-to-photon latency** is the time from a finger touching the glass to the changed pixels lighting up. It's a sum of stages, and several of them are waits for the next frame.

![Figure 18.6: input-to-photon latency budget](../figures/fig-18-2-input-to-photon.svg)

*Figure 18.6: an illustrative budget at 60 Hz. The two waits for a frame boundary are as large as all the real work; missing one vblank adds a full 16.7 ms.*

- **Measure:** film a finger and the screen with a high-speed camera for the end-to-end number, then attribute it with trace points at each stage (ftrace, Perfetto).
- **Reduce:** raise the touch scan rate only while the screen is touched; schedule the compositor late in the frame so it composes the freshest buffer; use overlay planes; give the render thread a performance hint with **`uclamp`** (a per-task or per-cgroup hint that sets a minimum CPU performance level, so the scheduler picks a fast core and frequency; Chapter 6).

**As a VMM engineer:** "I've done latency work as a budget: measure end to end, break it into stages with trace points, then attack the biggest wait. Here the biggest waits are frame boundaries."

## 18.6 Boot integrity, keys and secure storage

**Verified boot vs. measured boot.** They answer different questions, so be precise.

- **Verified boot:** each stage checks the next stage's signature and **refuses to boot** it if the check fails. dm-verity extends that check to every block of the system image (Chapter 8, Chapter 17.5).
- **Measured boot:** each stage records a hash of the next stage before running it: into TPM **PCRs** (registers that can only be extended with new hashes, never set) on PCs and servers, or into a **DICE** chain (a hardware scheme that derives each stage's identity key from the previous one and a hash of the next) on devices without a TPM. It blocks nothing. It lets the device later **prove** what booted (attestation), and lets secrets be **sealed** so they unlock only for that exact boot state.

```mermaid
flowchart TB
    subgraph VB["Verified boot: refuse to run what isn't signed"]
        direction LR
        V1["Boot ROM"] -->|"check signature"| V2["Bootloader"]
        V2 -->|"check signature"| V3["Kernel"]
        V3 -->|"dm-verity root hash"| V4["system image"]
        V2 -.->|"bad signature"| VX["Stop, or boot the other slot"]
    end
    subgraph MB["Measured boot: record what ran"]
        direction LR
        M1["Boot ROM"] -->|"hash next stage into PCR / DICE"| M2["Bootloader"]
        M2 -->|"hash next stage"| M3["Kernel"]
        M3 --> MQ["Attestation: signed report<br/>to a remote verifier"]
        M3 --> MS["Sealed secrets unlock<br/>only for this boot state"]
    end
    VB ~~~ MB
```

*Figure 18.7: verified boot is a gate at each arrow; measured boot is a log at each arrow that someone else checks later.*

You've seen measured boot from the cloud side: shielded VMs use a virtual TPM so the guest's boot can be attested. A device does the same with a real TPM or DICE.

**Keys.**

- Generate and keep device keys inside hardware: a **TEE** (trusted execution environment: an isolated mode of the CPU, e.g. Arm TrustZone), a secure element, or a TPM. The OS gets handles and operations, never the raw key; Android's Keystore and KeyMint follow this model.
- Bind keys to the boot state and a rollback counter, so a downgraded or unlocked OS can't use them.
- Storage encryption keys should be **hardware-wrapped**: used by the inline crypto engine and never visible to the kernel in raw form (Chapter 17.5).
- The kernel keyring holds keys the kernel itself needs (fscrypt, dm-crypt). Key a service's secrets to its identity, and give them to that service only.

**Least privilege in practice:** one user ID per service; an SELinux domain per service; seccomp filters; no root daemons except the few that truly need it, each small and audited.

## 18.7 Observability beyond ftrace and perf

The OS posting lists **LTTng** and **SystemTap** next to ftrace, perf and eBPF (Chapter 5). Know what each is for:

- **LTTng:** low-overhead tracing of kernel and user-space events into per-CPU ring buffers, built for long captures analysed afterwards (Trace Compass). Its strength is putting user-space and kernel events on one timeline.
- **SystemTap:** scripts compiled into a kernel module that attach to probes. Powerful, but loading a module is heavy; on most modern systems eBPF (`bpftrace`) does the same job more safely.
- **Flame graphs:** collapse sampled stacks (`perf record -g`) into one picture of where CPU time goes. An off-CPU flame graph shows where time goes *waiting*.
- **Regression detection:** run the same workload on each build on real hardware, keep the distribution and not just the mean, and alert on statistically significant changes in latency, memory, power and boot time. The posting asks for "automated regression detection" and "energy regression prevention," so describe the gate, not only the tools.

## Self-test

1. Why isn't "the process started" good enough as readiness?
   <details><summary>Answer</summary>Dependents would connect before it can serve. Use <code>Type=notify</code> and signal <code>READY=1</code> explicitly.</details>
2. A service crashes every 2 seconds at boot. What stops it from draining the battery?
   <details><summary>Answer</summary><code>StartLimitIntervalSec=</code> + <code>StartLimitBurst=</code>: after N restarts in the window it stays failed, and <code>OnFailure=</code> can escalate (log, report, fall back).</details>
3. How does a Unix-socket server learn who's calling, safely?
   <details><summary>Answer</summary>From the kernel: <code>SO_PEERCRED</code>, or <code>SO_PEERPIDFD</code> to avoid PID reuse. Never from the message.</details>
4. Why seal a memfd before sharing it?
   <details><summary>Answer</summary>So the peer can't truncate it (which would crash you with <code>SIGBUS</code>) or change it while you're reading it.</details>
5. Walk a native crash from signal to a symbolicated stack.
   <details><summary>Answer</summary>Signal → <code>core_pattern</code> helper → minidump with build IDs → scrub and upload → server finds symbols by build ID, unwinds and symbolicates → grouped by signature.</details>
6. Which clock for a 30-second network timeout, and which for "has the user been away 24 hours, including sleep"?
   <details><summary>Answer</summary><code>CLOCK_MONOTONIC</code>; <code>CLOCK_BOOTTIME</code>.</details>
7. Name the KMS objects in order from buffer to panel.
   <details><summary>Answer</summary>Framebuffer → plane → CRTC → encoder → connector.</details>
8. What does an atomic KMS commit guarantee?
   <details><summary>Answer</summary>All the changes apply together at a vblank, or none do; and it can be tested without applying.</details>
9. Why do fences matter for latency?
   <details><summary>Answer</summary>They let the display wait for exactly the GPU work it needs, without the CPU blocking or guessing.</details>
10. Where does input latency come from, and how would you measure it?
    <details><summary>Answer</summary>Touch scan, driver, compositor dispatch, app render, composition, vblank wait, scanout. Measure end to end with a high-speed camera, then attribute with trace points.</details>
11. Verified vs. measured boot in one sentence each.
    <details><summary>Answer</summary>Verified refuses to run unsigned code. Measured records what ran, so it can be attested and secrets sealed to it.</details>
12. Where should the disk-encryption key live?
    <details><summary>Answer</summary>In hardware, wrapped, used by the inline crypto engine; never in kernel memory in raw form.</details>
