# Chapter 18: The user-space platform: services, IPC, crashes, time, graphics and keys

> **Why it matters:** this is half of the **OS Engineer** posting: init and service management, IPC/RPC, crash handling and symbolication, time, measured boot, key handling and, *strongly preferred*, "windowing and compositing (e.g., Wayland), input pipelines, graphics (DRM/KMS)." For the Kernel role it's the user space needed to ship a kernel feature. For graphics, learn the vocabulary and the latency story, not compositor internals.

## At a glance

**The concepts (any OS)**

- **The first process is special:** it must never exit, must reap orphaned processes, and supervises every service: start in dependency order, restart by policy, stop cleanly.
- **Started ≠ ready ≠ alive.** A supervisor needs an explicit "I can serve now" signal, a periodic heartbeat, and a restart limit so a crash loop doesn't burn the battery.
- **IPC: the kernel tells the server who's calling,** and the server hands back **handles** (capabilities) for exactly what the client may use. Small messages for control, shared memory for bulk data. Every call has a timeout; every queue has a bound.
- **Crash pipeline:** a helper outside the dying process captures a small dump with **build IDs** → upload → the server matches build IDs to stored symbols → readable stack. Never symbolicate on the device.
- **Three time questions:** "how long did this take?" (a clock that never jumps), "how long since X, counting sleep?" (keeps counting in suspend), and "what time is it?" (wall time, which can jump). Use the wrong one and timeouts misfire.
- **Display pipeline:** apps draw into buffers; a **compositor** combines them, ideally by handing buffers straight to hardware layers. Changes apply together at the next vertical blank, or not at all.
- **Zero-copy graphics:** one buffer shared between GPU, camera, decoder and display, plus a **fence** that says when the producer is done with it.
- **Input-to-photon latency** is a sum of stages; waits for the next frame are as large as the real work. One missed refresh at 60 Hz costs 16.7 ms.
- **Verified boot refuses to run unsigned code; measured boot records what ran** so it can be attested and secrets sealed to it. **Keys live in hardware:** the OS gets handles, never raw keys.

**In Linux**

- systemd is PID 1: `Type=notify` + `READY=1` for readiness, `WatchdogSec=` for liveness, `StartLimitBurst=` for crash loops.
- IPC: Unix sockets with `SO_PEERCRED`/`SO_PEERPIDFD` (caller identity) and `SCM_RIGHTS` (pass fds); sealed memfd and dma-buf for bulk data. Crash dumps leave through `core_pattern` on distributions, and through `crash_dump` tombstones on Android.
- Clocks: `CLOCK_MONOTONIC`, `CLOCK_BOOTTIME`, `CLOCK_REALTIME`. Display: DRM/KMS (framebuffer → plane → CRTC → encoder → connector) with atomic commits; buffers are dma-bufs and fences are sync_files.

## 18.1 Init and service management

### The concept

**Init** is the first user-space process the kernel starts, and it supervises every system **service** (a long-running daemon: Wi-Fi manager, audio server, update agent). You already run your VMM under such a supervisor; here you'd write the policy. Linux uses systemd, Android its own `init`, macOS `launchd`, Windows the Service Control Manager.

What init must do:

1. **Never exit.** If the first process dies, the kernel has nothing to fall back to and panics.
2. **Reap orphans.** A process whose parent died is re-parented to init, which must collect its exit status or it stays a **zombie** (a dead process whose entry lingers) forever.
3. **Start services in dependency order, restart them by policy, and shut down cleanly.**

What a good supervisor adds:

- **Ordering vs requirement** are separate: "start B after A" is not "B needs A".
- **Readiness:** the service says when it can actually serve; dependents wait for that, not for "process started".
- **Liveness:** a periodic heartbeat; a hung service is killed and restarted.
- **Restart limits:** after N crashes in a window, stop restarting and escalate instead of burning the battery.
- **On-demand start:** the supervisor holds the service's listening socket and starts it when the first client connects, so clients can connect before it runs and a restart drops no connections (macOS `launchd` and systemd both do this).
- **Per-service sandboxing and resource limits** as configuration, reviewed like code (Chapter 8).

### In Linux

On most Linux devices init is **systemd**, which runs each service in its own cgroup ([systemd.service](https://www.freedesktop.org/software/systemd/man/latest/systemd.service.html)):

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

- **Ordering vs requirement:** `After=` orders startup; `Requires=`/`Wants=` pull a unit in. Mixing them up causes most boot-order bugs.
- **Readiness, liveness, restarts:** a `Type=notify` service calls `sd_notify("READY=1")` when it can serve and `sd_notify("WATCHDOG=1")` within every `WatchdogSec=`; `Restart=on-failure` is capped by `StartLimitIntervalSec=`/`StartLimitBurst=`.
- **Socket activation:** systemd passes the listening sockets to the service when it starts (`LISTEN_FDS`).
- **Sandboxing and resources:** `NoNewPrivileges=`, `ProtectSystem=strict`, `PrivateTmp=`, `CapabilityBoundingSet=`, `SystemCallFilter=` (seccomp), `DynamicUser=` ([systemd.exec](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)); memory limits, CPU weight and `OOMScoreAdjust=` per service.

**Design question: "boot to first frame in under 3 seconds."** Measure first (`systemd-analyze critical-chain`, bootloader timestamps, `initcall_debug` for driver init). Start only what the first screen needs; start the rest lazily with socket or D-Bus activation and defer non-critical driver probes. Keep the root image small and read-only (EROFS, Chapter 17).

## 18.2 IPC and RPC

### The concept

**IPC** (inter-process communication) is how services talk; **RPC** is IPC shaped as function calls. On a device dozens of services talk all the time, so the IPC design decides security (who may call what) and performance (copies, wakeups). Two basic styles:

- **Message passing:** the kernel copies a message from sender to receiver. Simple and safe; a copy and a wakeup per message.
- **Shared memory:** both sides map the same pages. No copies, but it needs a separate wakeup signal, and the reader must not trust data the writer can change at any time.

Good OS-provided IPC adds two things messages alone can't: **kernel-verified caller identity** (the kernel, not the message, says who is calling) and **handle passing** (send an open file, socket or memory region to another process; the handle is a capability for exactly that object). Every major OS has this: Mach ports on macOS/iOS (XPC is built on them), ALPC on Windows, Binder on Android.

**Design rules to state out loud.**

1. **Pass capabilities, not names.** An open handle for exactly what the client may use *is* the permission, with no time-of-check-to-time-of-use race on a path.
2. **Take identity from the kernel**, never from the message body.
3. **Version the schema** and keep old fields working (Chapter 3's ABI rules apply to user space too).
4. **Every call has a timeout, and every queue a bound.** A peer dying mid-call gives a death notification or a closed connection, never a hang.
5. **Separate control from data.** Small RPC messages for control; shared memory for bulk data (18.5).

### In Linux

| Mechanism | Use it for | Key property |
| --- | --- | --- |
| Pipe, `eventfd` | Byte streams; wakeups | Simple; no caller identity |
| Unix domain socket | Local RPC between services | Kernel-verified caller identity; can pass file descriptors |
| `memfd_create` + seals | Large buffers shared with a less-trusted peer | Seals stop the peer from shrinking or changing memory you're reading |
| D-Bus | Desktop-style service bus with policy | Central broker; flexible and slow; good for control, not data |
| Binder (Android) | Object-oriented RPC across many processes | Kernel-mediated object references, caller identity, death notifications, calls that carry the caller's priority |

You've used most of these from the VMM side: **vhost-user** is a Unix socket over which the VMM passes the guest-RAM memfd and the kick/call **eventfds** to a backend process. The kernel names to know:

- **`SO_PEERCRED`** (a socket option that returns the connected peer's PID, UID and GID, as recorded by the kernel) and **`SO_PEERPIDFD`** (since Linux 6.5 ([Linux 6.5 notes](https://kernelnewbies.org/Linux_6.5)): returns a **pidfd**, a file descriptor for that exact process, so PID reuse can't fool you).
- **`SCM_RIGHTS`** (a `sendmsg()` control message that copies open file descriptors into the receiving process).
- **`memfd_create()`** (creates an anonymous, memory-backed file you can `mmap` and pass as an fd) with **file seals** (`F_SEAL_SHRINK`, `F_SEAL_GROW`, `F_SEAL_WRITE`, `F_SEAL_FUTURE_WRITE`: once set, nobody can resize or write the file, so a reader can trust it). Without `F_SEAL_SHRINK`, a peer could truncate the buffer while you read it and you'd take a `SIGBUS`.

**The microphone broker** (section 12.5, Figure 12.7) in Linux terms: the app connects to `/run/mic.sock`; the broker reads `SO_PEERPIDFD` (plus UID and SELinux label) to learn who called; after policy and consent checks, the audio service opens a pipe; the broker hands the app its read end with `SCM_RIGHTS`. Revoking means the audio service closes the write end and the app sees EOF. The app never touches the audio device.

## 18.3 Logging, crash handling and symbolication

### The concept

**Logging.** Structured records (key=value) with a monotonic timestamp and a boot ID, rate-limited per source so one chatty service can't flood the log or wear the flash. Keep recent logs in a RAM ring (section 16.4) and flush in batches.

**App crashes.** A crashed process can't be trusted to report on itself, so a separate handler captures its state.

- A **minidump** is a small crash report: registers, stack memory, loaded modules with their build IDs, and a few bytes around the faulting address (the Breakpad/Crashpad approach).
- A **build ID** is a hash the linker stores in each binary to identify the exact build.
- **Symbolication** turns raw addresses into function names and source lines using that build's symbols; **unwinding** (recovering the call chain) needs frame pointers or unwind tables.

```mermaid
flowchart LR
    subgraph Dev["On the device"]
        A["Fatal signal"] --> B["Crash helper<br/>outside the<br/>process"]
        B --> C["Minidump:<br/>registers, stacks,<br/>build IDs"]
        C --> D["Scrub,<br/>rate-limit,<br/>upload later"]
    end
    subgraph Srv["On the server"]
        S["Unstripped binaries<br/>indexed by build ID"] --> E["Look up symbols<br/>by build ID"]
        E --> F["Unwind +<br/>symbolicate"]
        F --> G["Group by<br/>signature, alert<br/>on spikes"]
    end
    D --> E
```

*Figure 18.2: the device ships stripped binaries and uploads only a minidump; symbols never leave the server. Apple's crash reports and Android's tombstones follow the same split.*

**Kernel crashes** are harder: nothing in user space survives. Keep the last kernel log in RAM reserved across a warm reboot, or boot a second, standby kernel to capture memory. Section 12.4 has the full pipeline design.

**Privacy-preserving telemetry** (named in the OS posting): crash signatures and counters, not user content; scrub stack memory and paths; aggregate on the device and upload only counts above a threshold (k-anonymity) or with calibrated noise (differential privacy); consent, fixed retention, and a view of what's sent.

### In Linux

1. On a distribution, the kernel sends a fatal signal and, if **`core_pattern`** (the sysctl at `/proc/sys/kernel/core_pattern` that says where core dumps go) starts with `|`, pipes the core dump to that helper, for example `systemd-coredump` ([kernel sysctls](https://docs.kernel.org/admin-guide/sysctl/kernel.html)).
2. Android doesn't use `core_pattern` for this. The dynamic linker registers crash signal handlers in every process; on a crash they spawn `crash_dump`, which writes a short report to logcat and a **tombstone** to `/data/tombstones/` ([AOSP](https://source.android.com/docs/core/tests/debug)).
3. The build ID lives in the ELF note `.note.gnu.build-id`; `debuginfod` serves symbols by build ID.
4. Fedora 38 and Ubuntu 24.04 turned frame pointers back on, because profilers and crash tools need cheap, reliable stacks; the cost is one register and a few percent of performance at most.
5. Kernel crashes: **pstore/ramoops** keeps the last kernel log in RAM across a warm reboot; **kdump** boots a second kernel to capture a full memory image (heavy for a device).

**As a VMM engineer:** it's the pipeline you use for VMM core dumps, with new constraints (upload cost, flash wear, privacy), so the dump gets smaller and scrubbed.

## 18.4 Time

### The concept

A device has several clocks because three questions have different answers:

- **"How long did this take?"** needs a clock that only moves forward at a steady rate. It may stop during suspend.
- **"How long since X, counting sleep?"** needs one that keeps counting through suspend ("has the user been away 24 hours?").
- **"What time is it?"** is wall time, for display, and it **can jump**: time sync corrects it, the user changes it.

Android exposes the same split to apps: `SystemClock.uptimeMillis()` stops in deep sleep, `elapsedRealtime()` keeps counting, and `System.currentTimeMillis()` is wall time ([SystemClock](https://developer.android.com/reference/android/os/SystemClock)).

**The classic bug:** a timeout computed from wall time fires early or never after a time sync. Use a monotonic clock for timeouts.

**The time daemon's job:** keep the **RTC** (the battery-backed clock chip) in sync, use authenticated time sync (NTS) where possible, and bound how far one correction may move the clock.

### In Linux

![Figure 18.3: three clocks across a suspend](../figures/fig-18-1-clocks-across-suspend.svg)

*Figure 18.3: during suspend, MONOTONIC freezes, BOOTTIME keeps counting, and REALTIME follows the wall clock and can jump when it's corrected.*

| Clock | Use it for | Across suspend | Can jump? |
| --- | --- | --- | --- |
| `CLOCK_MONOTONIC` | Timeouts, intervals | Stops | No |
| `CLOCK_BOOTTIME` | "How long since X", including sleep | Keeps counting | No |
| `CLOCK_REALTIME` | Display, log timestamps for humans | Keeps counting | Yes: NTP or the user can set it back |
| `CLOCK_BOOTTIME_ALARM` | A timer that **wakes the device** from suspend (needs `CAP_WAKE_ALARM`) | Keeps counting, fires through suspend | No |

**As a VMM engineer:** a paused and resumed guest has the same problem as a suspended device: wall time moved while it wasn't running.

## 18.5 Graphics and input: the kernel/user boundary

### The concept

The display path has the same parts on every OS:

- **Buffers:** each app draws its window into a buffer of pixels, usually with the GPU.
- **Compositor:** a privileged process combines all windows into the frame the user sees, and decides which window gets input and what's on top (so consent prompts are drawn by it, section 12.5). Android's is SurfaceFlinger, Windows' the DWM, macOS's WindowServer.
- **Display controller hardware:** reads one or more buffers as **hardware layers** (overlays), blends them, and sends the result to the panel at a fixed refresh rate. Between frames is the **vertical blank (vblank)**, when it's safe to switch buffers without tearing.
- **Direct scanout:** if a window (say, full-screen video) can be put straight onto a hardware layer, the compositor skips copying it: less latency and less power. Android's Hardware Composer makes exactly this decision.
- **All-or-nothing updates:** changing several layers must take effect at the same vblank, or the user sees a half-updated frame.
- **Zero-copy sharing with fences:** one buffer is passed between camera, GPU, video decoder and display as a handle, never copied. A **fence** travels with it and signals when the producer has finished writing, so the consumer waits for exactly that work.
- **Frame pacing:** the compositor tells each app when to draw its next frame, so it renders once per refresh rather than as fast as possible.

**Input-to-photon latency** (the OS posting names "input latency" and "UI performance") is the time from a finger touching the glass to the changed pixels lighting up. It's a sum of stages, and several are waits for the next frame.

![Figure 18.4: input-to-photon latency budget](../figures/fig-18-2-input-to-photon.svg)

*Figure 18.4: an illustrative budget at 60 Hz. The two waits for a frame boundary are as large as all the real work; missing one vblank adds a full 16.7 ms.*

- **Measure:** film a finger and the screen with a high-speed camera for the end-to-end number, then attribute it with trace points at each stage.
- **Reduce:** raise the touch scan rate only while the screen is touched; schedule the compositor late in the frame so it composes the freshest buffer; use overlay planes; tell the scheduler the render thread needs a fast core.

**As a VMM engineer:** "I'd treat latency as a budget: measure end to end, break it into stages with trace points, then attack the biggest wait. Here the biggest waits are frame boundaries."

### In Linux

**DRM** (Direct Rendering Manager) is the kernel's GPU and display subsystem; **KMS** (kernel mode setting) is its display half ([KMS docs](https://docs.kernel.org/gpu/drm-kms.html)). KMS models the display hardware as a pipeline of objects:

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

- **Objects:** a **framebuffer** is a buffer of pixels; a **plane** is a hardware layer that scans out one framebuffer with position and scaling (primary, often cursor, sometimes overlay); a **CRTC** blends its planes and generates one display's timing, including vblank; the **encoder** and **connector** turn that into a signal on a physical output (DSI panel, HDMI).
- **Atomic modesetting:** the compositor builds one request with every property change, can test it with `DRM_MODE_ATOMIC_TEST_ONLY` (asks "would this work?" without applying it), and commits it all or nothing at the next vblank.
- **`dma-buf`** (a kernel object that lets one buffer be shared, without copying, between devices and processes) is passed as a file descriptor ([dma-buf](https://docs.kernel.org/driver-api/dma-buf.html)): the device-world version of your guest-RAM memfd shared with a vhost backend.
- **Fences:** a **`dma_fence`** (a kernel object that signals when a piece of GPU or device work completes) is exported to user space as a **`sync_file`** fd. With **explicit sync**, fences travel with the buffer.

**Wayland** ([docs](https://wayland.freedesktop.org/docs/html/)) is the protocol between apps and the compositor on Linux desktops. Each app renders into its own buffers, attaches one to its `wl_surface` (its window) and commits; the compositor combines all surfaces, ideally putting a buffer straight onto an overlay plane; frame callbacks tell the app when to draw next.

**Input path.** The touch controller raises an interrupt → the kernel driver reports events through **evdev** (the kernel's generic input-event interface, `/dev/input/event*`) ([input subsystem](https://docs.kernel.org/input/input.html)) → `libinput` (gestures, palm rejection) → the compositor, which picks the surface → the app → render → composite → scanout at the next vblank. Latency trace points come from ftrace and Perfetto (Chapter 5); the fast-core hint is **`uclamp`** (a per-task or per-cgroup minimum CPU performance level; section 6.10).

## 18.6 Boot integrity, keys and secure storage

### The concept

Verified and measured boot answer different questions, so be precise (section 8.6 has the mechanics).

- **Verified boot:** each stage checks the next stage's signature and **refuses to boot** it if the check fails. A hash tree extends that check to every block of the system image.
- **Measured boot:** each stage records a hash of the next stage before running it, in hardware that can only be appended to. It blocks nothing, but lets the device later **prove** what booted (**attestation**) and lets secrets be **sealed** to that exact boot state.

```mermaid
flowchart TB
    subgraph VB["Verified boot: refuse to run what isn't signed"]
        direction LR
        V1["Boot ROM"] -->|"check signature"| V2["Bootloader"]
        V2 -->|"check signature"| V3["Kernel"]
        V3 -->|"hash-tree root"| V4["system image"]
        V2 -.->|"bad signature"| VX["Stop, or boot the other slot"]
    end
    subgraph MB["Measured boot: record what ran"]
        direction LR
        M1["Boot ROM"] -->|"hash next stage into log"| M2["Bootloader"]
        M2 -->|"hash next stage"| M3["Kernel"]
        M3 --> MQ["Attestation: signed report<br/>to a remote verifier"]
        M3 --> MS["Sealed secrets unlock<br/>only for this boot state"]
    end
    VB ~~~ MB
```

*Figure 18.6: verified boot is a gate at each arrow; measured boot is a log at each arrow that someone else checks later.*

**Keys.**

- Generate and keep device keys inside hardware: a **TEE** (trusted execution environment: an isolated mode of the CPU, e.g. Arm TrustZone), a secure element or a TPM. The OS gets handles and operations, never the raw key (Apple's Secure Enclave and Android's Keystore work this way).
- Bind keys to the boot state and a rollback counter, so a downgraded or unlocked OS can't use them.
- Storage encryption keys should be **hardware-wrapped**: used by the inline crypto engine, never visible raw to the OS (section 17.5).
- Give each service only its own secrets.

**Least privilege in practice:** one user ID and MAC domain per service, system-call filters, and almost no root daemons.

### In Linux

- Verified boot: dm-verity with a root hash from the signed `vbmeta` partition on Android (sections 8.6 and 17.5).
- Measured boot: TPM **PCRs** (registers that can only be extended with new hashes, never set) on PCs and servers, or a **DICE** chain (a hardware scheme that derives each stage's identity key from the previous one and a hash of the next) on devices without a TPM. The kernel's IMA can extend measurements to files opened after boot.
- Keys: Android's Keystore, backed by KeyMint in the TEE, holds app and system keys; the kernel **keyring** holds keys the kernel itself needs (fscrypt, dm-crypt).
- A VMM can give a guest a virtual TPM (e.g. swtpm) so the guest's own boot can be measured and attested.

## 18.7 Observability beyond ftrace and perf

### The concept

Two kinds of evidence: **tracing** (record every event of interest with a timestamp, then read the timeline) and **sampling** (periodically record where each CPU is, then aggregate). On a device the hard parts are putting app, service and kernel events on **one timeline**, and catching regressions before they ship.

**Regression detection:** run the same workload on each build on real hardware, keep the distribution (not just the mean), and alert on significant changes in latency, memory, power and boot time. The posting asks for "automated regression detection" and "energy regression prevention", so describe the gate, not only the tools.

### In Linux

The OS posting lists **LTTng** and **SystemTap** next to ftrace, perf and eBPF (Chapter 5). Know what each is for:

- **LTTng:** low-overhead tracing of kernel and user-space events into per-CPU ring buffers, for long captures analysed afterwards (Trace Compass), with both on one timeline.
- **SystemTap:** scripts compiled into a kernel module that attach to probes. Powerful but heavy; eBPF (`bpftrace`) now does most of the same jobs more safely.

## Self-test

1. What three things must the first user-space process do?
   <details><summary>Answer</summary>Never exit (the kernel panics), reap orphaned zombie processes, and start, restart and stop services by policy.</details>
2. Why isn't "the process started" good enough as readiness?
   <details><summary>Answer</summary>Dependents would connect before it can serve. Signal readiness explicitly; in systemd, <code>Type=notify</code> and <code>READY=1</code>.</details>
3. A service crashes every 2 seconds at boot. What stops it from draining the battery?
   <details><summary>Answer</summary>A restart limit: after N restarts in a window it stays failed and escalates. In systemd, <code>StartLimitIntervalSec=</code> + <code>StartLimitBurst=</code>, with <code>OnFailure=</code>.</details>
4. What two things should OS-level IPC give you that plain messages can't?
   <details><summary>Answer</summary>Kernel-verified caller identity, and handle passing (sending an open file, socket or memory region as a capability).</details>
5. How does a Unix-socket server learn who's calling, safely?
   <details><summary>Answer</summary>From the kernel: <code>SO_PEERCRED</code>, or <code>SO_PEERPIDFD</code> to avoid PID reuse. Never from the message.</details>
6. Why seal a memfd before sharing it?
   <details><summary>Answer</summary>So the peer can't truncate it (which would crash you with <code>SIGBUS</code>) or change it while you're reading it.</details>
7. Walk a native crash from signal to a symbolicated stack.
   <details><summary>Answer</summary>Signal → a crash helper outside the process takes over (a <code>core_pattern</code> pipe on a Linux distribution; <code>crash_dump</code> on Android) → minidump with build IDs → scrub and upload → server finds symbols by build ID, unwinds and symbolicates → grouped by signature.</details>
8. Which clock for a 30-second network timeout, and which for "has the user been away 24 hours, including sleep"?
   <details><summary>Answer</summary>A monotonic clock (<code>CLOCK_MONOTONIC</code>); one that counts through suspend (<code>CLOCK_BOOTTIME</code>).</details>
9. What does a compositor do, and what is direct scanout?
   <details><summary>Answer</summary>It combines all windows into the displayed frame and routes input. Direct scanout puts an app's buffer straight onto a hardware layer, skipping the composition copy: less latency and power.</details>
10. Name the KMS objects from buffer to panel, and say what an atomic commit guarantees.
    <details><summary>Answer</summary>Framebuffer → plane → CRTC → encoder → connector. All changes apply together at a vblank or none do, and the commit can be tested without applying it.</details>
11. Why do fences matter for latency?
    <details><summary>Answer</summary>They let the display wait for exactly the GPU work it needs, without the CPU blocking or guessing.</details>
12. Where does input latency come from, and how would you measure it?
    <details><summary>Answer</summary>Touch scan, driver, compositor dispatch, app render, composition, vblank wait, scanout. Measure end to end with a high-speed camera, then attribute with trace points.</details>
13. Verified vs measured boot in one sentence each.
    <details><summary>Answer</summary>Verified refuses to run unsigned code. Measured records what ran, so it can be attested and secrets sealed to it.</details>
14. Where should the disk-encryption key live?
    <details><summary>Answer</summary>In hardware, wrapped, used by the inline crypto engine; never in OS memory in raw form.</details>
