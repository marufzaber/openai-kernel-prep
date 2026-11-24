# Chapter 18: The user-space platform: services, IPC, crashes, time, graphics and keys

> **Why it matters:** This is half of the **OS Engineer** posting: "daemons for init, service management, device discovery, networking, time, logging, update hooks, and crash handling," "IPC/RPC," "symbolication," "measured boot," "secrets management, secure storage, key handling," and, *strongly preferred*, "windowing and compositing (e.g., Wayland), input pipelines, graphics (DRM/KMS)." Expect it in OS design and debugging rounds. For the Kernel role it's the "userspace services, libraries, and tools needed to ship" a kernel feature. For graphics, learn the vocabulary and the latency story, not compositor internals.

## At a glance

**The concepts (any OS)**

- **The first process is special:** it must never exit, must clean up orphaned processes, and supervises every system service: start in dependency order, restart by policy, stop cleanly.
- **Started ≠ ready ≠ alive.** A supervisor needs an explicit "I can serve now" signal and a periodic heartbeat, plus a restart limit so a crash loop doesn't burn the battery.
- **IPC: the kernel tells the server who's calling,** and the server hands back **handles** (capabilities) for exactly what the client may use. Small messages for control, shared memory for bulk data. Every call has a timeout; every queue has a bound.
- **Crash pipeline:** the OS captures a small dump with **build IDs** from outside the dying process → upload → the server matches build IDs to stored symbols → readable stack. Never symbolicate on the device.
- **Three different time questions:** "how long did this take?" (a clock that never jumps), "how long since X, counting sleep?" (one that keeps counting in suspend), and "what time is it?" (wall time, which can jump). Use the wrong one and timeouts misfire.
- **Display pipeline:** apps draw into buffers; a **compositor** combines them, ideally by handing buffers straight to hardware layers; the display reads the result at each refresh. Changes apply together at the next vertical blank, or not at all.
- **Zero-copy graphics:** one buffer shared between GPU, camera, decoder and display, plus a **fence** that says when the producer is done with it, so nobody copies and the CPU never waits blindly.
- **Input-to-photon latency** is a sum of stages; waits for the next frame are as large as the real work. One missed refresh at 60 Hz costs 16.7 ms.
- **Verified boot refuses to run unsigned code; measured boot records what ran** so it can be attested and secrets sealed to it. **Keys live in hardware:** the OS gets handles, never raw keys.

**In Linux**

- systemd is PID 1: `Type=notify` + `READY=1` for readiness, `WatchdogSec=` for liveness, `StartLimitBurst=` for crash loops.
- IPC: Unix sockets with `SO_PEERCRED`/`SO_PEERPIDFD` (caller identity) and `SCM_RIGHTS` (pass fds); sealed memfd and dma-buf for bulk data. Crash dumps leave through `core_pattern`.
- Clocks: `CLOCK_MONOTONIC`, `CLOCK_BOOTTIME`, `CLOCK_REALTIME`. Display: DRM/KMS (framebuffer → plane → CRTC → encoder → connector) with atomic commits; buffers are dma-bufs and fences are sync_files.

## 18.1 Init and service management

**The concept (any OS).** **Init** is the first user-space process the kernel starts. It also supervises every system **service** (a long-running daemon: Wi-Fi manager, audio server, update agent). You already run your VMM under a supervisor like this; here you'd be writing the policy. Linux uses systemd, Android its own `init`, macOS `launchd`, Windows the Service Control Manager.

What init must do:

1. **Never exit.** If the first process dies, the kernel has nothing to fall back to and panics.
2. **Reap orphans.** A process whose parent died is re-parented to init, which must collect its exit status or it stays a **zombie** (a dead process whose entry lingers) forever.
3. **Start services in dependency order, restart them by policy, and shut down cleanly.**

What a good supervisor adds:

- **Ordering vs requirement** are separate: "start B after A" is not "B needs A".
- **Readiness:** a service tells the supervisor when it can actually serve. "Process started" is not "ready", and dependents shouldn't start before readiness.
- **Liveness:** a periodic heartbeat; a hung service is killed and restarted.
- **Restart limits:** after N crashes in a window, stop restarting and escalate, instead of burning the battery.
- **On-demand start:** the supervisor holds a service's listening socket and starts the service when the first client connects. Clients can connect before the service runs, and a restart drops no connections. `launchd` popularised this.
- **Per-service sandboxing and resource limits** as configuration, reviewed like code (Chapter 8).

**In Linux.** On most Linux devices init is **systemd**, which runs each service in its own cgroup ([systemd.service](https://www.freedesktop.org/software/systemd/man/latest/systemd.service.html)):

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
- **Readiness:** with `Type=notify`, a service calls `sd_notify("READY=1")` when it can serve.
- **Liveness:** `WatchdogSec=` plus periodic `sd_notify("WATCHDOG=1")`.
- **Restart storms:** `Restart=on-failure` with `StartLimitIntervalSec=` and `StartLimitBurst=`; `OnFailure=` escalates.
- **Socket activation:** systemd passes the listening sockets to the service when it starts (`LISTEN_FDS`).
- **Sandboxing:** `NoNewPrivileges=`, `ProtectSystem=strict`, `PrivateTmp=`, `CapabilityBoundingSet=`, `SystemCallFilter=` (seccomp) and `DynamicUser=` ([systemd.exec](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)).
- **Resources:** memory limits, CPU weight, and `OOMScoreAdjust=` per service (Chapter 1).

**Design question: "boot to first frame in under 3 seconds."**

1. **Measure first:** `systemd-analyze critical-chain`, bootloader timestamps, `initcall_debug` for kernel driver init.
2. **Shorten the critical path:** start only what the first screen needs.
3. **Start the rest lazily** with socket or D-Bus activation, and defer non-critical driver probes.
4. **Keep the root image small and read-only** (EROFS, Chapter 17).

## 18.2 IPC and RPC

**The concept (any OS).** **IPC** (inter-process communication) is how services talk; **RPC** is IPC shaped as function calls with requests and replies. On a device, dozens of services talk all the time, so the IPC design decides security (who may call what) and performance (copies, wakeups). Two basic styles:

- **Message passing:** the kernel copies a message from sender to receiver. Simple and safe; costs a copy and a wakeup per message.
- **Shared memory:** both sides map the same pages. No copies, but you need a separate wakeup signal, and the reader must not trust the data, which the writer can change at any time.

The OS-provided IPC worth having adds two things messages alone can't:

- **Kernel-verified caller identity.** The kernel, not the message, says which process and user is calling.
- **Handle passing.** A process can send an open handle (file, socket, memory region) to another. The handle is a capability: it grants exactly that object.

Every major OS has this: Mach ports on macOS/iOS (port rights are capabilities; XPC is built on them), ALPC on Windows, Binder on Android.

**Design rules to state out loud.**

1. **Pass capabilities, not names.** Hand a client an open handle for exactly what it may use, instead of a path plus a permission check. The handle *is* the permission, and there's no time-of-check-to-time-of-use race.
2. **Take identity from the kernel**, never from the message body.
3. **Version the schema** and keep old fields working (Chapter 3's ABI rules apply to user space too).
4. **Every call has a timeout, and every queue has a bound.** Decide what happens when a peer dies mid-call: a death notification or a closed connection, never a hang.
5. **Separate control from data.** Small RPC messages for control; shared memory for bulk data (18.5).

**In Linux.**

| Mechanism | Use it for | Key property |
| --- | --- | --- |
| Pipe, `eventfd` | Byte streams; wakeups | Simple; no caller identity |
| Unix domain socket | Local RPC between services | Kernel-verified caller identity; can pass file descriptors |
| `memfd_create` + seals | Large buffers shared with a less-trusted peer | Seals stop the peer from shrinking or changing memory you're reading |
| D-Bus | Desktop-style service bus with policy | Central broker; flexible and slow; good for control, not data |
| Binder (Android) | Object-oriented RPC across many processes | Kernel-mediated object references, caller identity, death notifications, calls that carry the caller's priority |

You've used most of these from the VMM side: **vhost-user** is a Unix socket over which the VMM passes the guest-RAM memfd and the kick/call **eventfds** to a backend process. Device services use exactly the same tools.

The kernel names to know:

- **`SO_PEERCRED`** (a socket option that returns the connected peer's PID, UID and GID, as recorded by the kernel) and **`SO_PEERPIDFD`** (since Linux 6.5: returns a **pidfd**, a file descriptor that refers to that exact process, so PID reuse can't fool you).
- **`SCM_RIGHTS`** (a `sendmsg()` control message that copies open file descriptors into the receiving process).
- **`memfd_create()`** (creates an anonymous, memory-backed file you can `mmap` and pass as an fd) with **file seals** (`F_SEAL_SHRINK`, `F_SEAL_GROW`, `F_SEAL_WRITE`, `F_SEAL_FUTURE_WRITE`: once set, nobody can resize or write the file, so a reader can trust it). Without `F_SEAL_SHRINK`, a peer could truncate the buffer while you read it and you'd take a `SIGBUS`.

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

**The concept (any OS).**

**Logging.** Structured records (key=value) with a monotonic timestamp and a boot ID. Rate-limit per source, so one chatty service can't flood the log or wear the flash. Keep recent logs in a RAM ring (Chapter 16.4) and flush in batches.

**App crashes.** A crashed process can't be trusted to report on itself, so the OS hands its state to a separate handler.

- A **minidump** is a small crash report: registers, stack memory, the list of loaded modules with their build IDs, and a few bytes around the faulting address (the Breakpad/Crashpad approach).
- A **build ID** is a hash the linker stores in each binary that identifies the exact build.
- **Symbolication** turns raw addresses into function names and source lines using the symbols for that build.
- **Unwinding** (walking the stack to recover the call chain) needs frame pointers or unwind tables in the binary.

```mermaid
flowchart TB
    subgraph Dev["On the device"]
        direction LR
        A["Crash: kernel sends<br/>a fatal signal"] --> B["Kernel hands the dying<br/>process to a crash helper"]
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

Ship stripped binaries, keep symbols on a server indexed by build ID, and **symbolicate on the server**, never on the device. Apple's crash reports and Android's tombstones follow the same split.

**Kernel crashes** are harder: nothing in user space survives. Keep the last kernel log in RAM reserved across a warm reboot, or boot a second, standby kernel to capture memory. Chapter 12.4 has the full pipeline design.

**Privacy-preserving telemetry** (named in the OS posting). Collect the minimum: crash signatures and counters, not user content. Scrub stack memory and paths. Aggregate on the device and upload only counts above a threshold, so no single user stands out (k-anonymity), or add calibrated noise (differential privacy). Ask for consent, keep data for a fixed period, and let users see what's sent.

**In Linux.**

1. The kernel sends a fatal signal. If **`core_pattern`** (the sysctl at `/proc/sys/kernel/core_pattern` that says where core dumps go) starts with `|`, the kernel pipes the core dump to that helper (for example `systemd-coredump`, or Android's crash_dump/tombstoned).
2. The build ID lives in the ELF note `.note.gnu.build-id`; `debuginfod` serves symbols by build ID.
3. Several distributions turned frame pointers back on (Fedora 38, Ubuntu 24.04) because profilers and crash tools need cheap, reliable stacks. The trade-off: one register and at most a few percent of performance.
4. Kernel crashes: **pstore/ramoops** keeps the last kernel log in RAM across a warm reboot; **kdump** boots a second kernel to capture a full memory image (heavy for a device).

**As a VMM engineer:** if you've debugged VMM crashes from core dumps and symbol files, this is the same pipeline. On a device the new constraints are upload cost, flash wear and privacy, so the dump gets smaller and scrubbed.

## 18.4 Time

**The concept (any OS).** A device has several clocks because three questions have different answers:

- **"How long did this take?"** needs a clock that only moves forward at a steady rate. It may stop while the device is suspended.
- **"How long since X, counting sleep?"** needs a clock that keeps counting through suspend ("has the user been away 24 hours?").
- **"What time is it?"** is wall time. It's for display, and it **can jump**: time sync corrects it, the user changes it, the time zone changes.

Android exposes the same split to apps: `SystemClock.uptimeMillis()` stops in deep sleep, `elapsedRealtime()` keeps counting, `System.currentTimeMillis()` is wall time.

**The classic bug:** a timeout computed from wall time fires early or never after a time sync. Use a monotonic clock for timeouts.

**The time daemon's job:** keep the **RTC** (the battery-backed real-time clock chip) in sync, use authenticated time sync (NTS) where possible, and bound how far one correction may move the clock.

**In Linux.**

![Figure 18.4: three clocks across a suspend](../figures/fig-18-1-clocks-across-suspend.svg)

*Figure 18.4: during suspend, MONOTONIC freezes, BOOTTIME keeps counting, and REALTIME follows the wall clock and can jump when it's corrected.*

| Clock | Use it for | Across suspend | Can jump? |
| --- | --- | --- | --- |
| `CLOCK_MONOTONIC` | Timeouts, intervals | Stops | No |
| `CLOCK_BOOTTIME` | "How long since X", including sleep | Keeps counting | No |
| `CLOCK_REALTIME` | Display, log timestamps for humans | Keeps counting | Yes: NTP or the user can set it back |
| `CLOCK_BOOTTIME_ALARM` | A timer that **wakes the device** from suspend (needs `CAP_WAKE_ALARM`) | Keeps counting, fires through suspend | No |

**As a VMM engineer:** a guest that the VMM pauses and later resumes sees the same problem as a device in suspend: wall time moved while the guest wasn't running, and code that mixed up "elapsed" and "wall" clocks misbehaves after resume.

## 18.5 Graphics and input: the kernel/user boundary

**The concept (any OS).** The display path has the same parts on every OS:

- **Buffers:** each app draws its window into a buffer of pixels, usually with the GPU.
- **Compositor:** a privileged system process combines all windows into the frame the user sees. It's also the only process that decides which window gets input and what's drawn on top (which is why consent prompts are drawn by it, Chapter 12.5). Android's is SurfaceFlinger, Windows' the DWM, macOS's WindowServer.
- **Display controller hardware:** reads one or more buffers as **hardware layers** (overlays), blends them, and sends the result to the panel at a fixed refresh rate. Between frames is the **vertical blank (vblank)**, when it's safe to switch buffers without tearing.
- **Direct scanout:** if a window (say, full-screen video) can be put straight onto a hardware layer, the compositor skips copying it: less latency and less power. Android's Hardware Composer makes exactly this decision.
- **All-or-nothing updates:** changing several layers must take effect at the same vblank, or the user sees a half-updated frame.
- **Zero-copy sharing with fences:** one buffer is passed between camera, GPU, video decoder and display as a handle, never copied. A **fence** travels with it and signals when the producer has finished writing, so the consumer waits for exactly that work, and the CPU never blocks guessing.
- **Frame pacing:** the compositor tells each app when to draw its next frame, so it renders once per refresh rather than as fast as possible.

**In Linux.** **DRM** (Direct Rendering Manager) is the kernel's GPU and display subsystem; **KMS** (kernel mode setting) is its display half ([KMS docs](https://docs.kernel.org/gpu/drm-kms.html)). KMS models the display hardware as a pipeline of objects:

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
- **Plane:** a hardware layer that scans out one framebuffer, with position and scaling: a primary plane, often a cursor plane, sometimes overlay planes.
- **CRTC:** blends its planes and generates the timing (including vblank) for one display.
- **Encoder** and **connector:** turn that into a signal for a physical output (DSI panel, HDMI).
- **Atomic modesetting:** user space builds one request with every property change, can test it first with `DRM_MODE_ATOMIC_TEST_ONLY` (a flag that asks "would this work?" without applying it), and commits it all or nothing at the next vblank. That's the interface a compositor uses.
- **`dma-buf`** (a kernel object that lets one buffer be shared, without copying, between devices and processes) is passed as a file descriptor ([dma-buf](https://docs.kernel.org/driver-api/dma-buf.html)). It's the device-world version of your guest-RAM memfd shared with a vhost backend: one buffer, many users, passed as an fd.
- **Fences:** a **`dma_fence`** (a kernel object that signals when a piece of GPU or device work completes) is exported to user space as a **`sync_file`** fd. With **explicit sync**, fences travel with the buffer.

**Wayland in four sentences** ([Wayland docs](https://wayland.freedesktop.org/docs/html/)). Wayland is the protocol between apps and the compositor on Linux desktops. Each app renders into its own buffers, attaches a buffer to its `wl_surface` (its window) and commits. The compositor combines all surfaces, ideally by putting a buffer straight onto an overlay plane. Frame callbacks tell the app when to draw next.

**Input path.** The touch controller raises an interrupt → the kernel driver reports events through **evdev** (the kernel's generic input-event interface, `/dev/input/event*`) ([input subsystem](https://docs.kernel.org/input/input.html)) → `libinput` (gestures, palm rejection) → the compositor, which decides which surface gets the event → the app → render → composite → scanout at the next vblank.

### Input-to-photon latency

**The concept (any OS).** The OS posting names "input latency" and "UI performance." **Input-to-photon latency** is the time from a finger touching the glass to the changed pixels lighting up. It's a sum of stages, and several of them are waits for the next frame.

![Figure 18.6: input-to-photon latency budget](../figures/fig-18-2-input-to-photon.svg)

*Figure 18.6: an illustrative budget at 60 Hz. The two waits for a frame boundary are as large as all the real work; missing one vblank adds a full 16.7 ms.*

- **Measure:** film a finger and the screen with a high-speed camera for the end-to-end number, then attribute it with trace points at each stage.
- **Reduce:** raise the touch scan rate only while the screen is touched; schedule the compositor late in the frame so it composes the freshest buffer; use overlay planes; tell the scheduler the render thread needs a fast core.

**In Linux.** Trace points come from ftrace and Perfetto (Chapter 5). The scheduler hint is **`uclamp`** (a per-task or per-cgroup hint that sets a minimum CPU performance level, so the scheduler picks a fast core and frequency; Chapter 6).

**As a VMM engineer:** "I'd treat latency as a budget: measure end to end, break it into stages with trace points, then attack the biggest wait. Here the biggest waits are frame boundaries."

## 18.6 Boot integrity, keys and secure storage

**The concept (any OS).** Verified and measured boot answer different questions, so be precise (Chapter 8.6 has the mechanics).

- **Verified boot:** each stage checks the next stage's signature and **refuses to boot** it if the check fails. A hash tree extends that check to every block of the system image.
- **Measured boot:** each stage records a hash of the next stage before running it, in hardware that can only be appended to. It blocks nothing. It lets the device later **prove** what booted (**attestation**), and lets secrets be **sealed** so they unlock only for that exact boot state.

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

*Figure 18.7: verified boot is a gate at each arrow; measured boot is a log at each arrow that someone else checks later.*

**Keys.**

- Generate and keep device keys inside hardware: a **TEE** (trusted execution environment: an isolated mode of the CPU, e.g. Arm TrustZone), a secure element, or a TPM. The OS gets handles and operations, never the raw key. Apple's Secure Enclave and Android's Keystore follow this model.
- Bind keys to the boot state and a rollback counter, so a downgraded or unlocked OS can't use them.
- Storage encryption keys should be **hardware-wrapped**: used by the inline crypto engine and never visible to the OS in raw form (Chapter 17.5).
- Key a service's secrets to its identity, and give them to that service only.

**Least privilege in practice:** one user ID per service, a MAC domain per service, system-call filters, and no root daemons except the few that truly need it, each small and audited.

**In Linux.**

- Verified boot: dm-verity with a root hash from `vbmeta` on Android (Chapter 8.6, Chapter 17.5).
- Measured boot: TPM **PCRs** (registers that can only be extended with new hashes, never set) on PCs and servers, or a **DICE** chain (a hardware scheme that derives each stage's identity key from the previous one and a hash of the next) on devices without a TPM. The kernel's IMA can extend measurements to files opened after boot.
- Keys: Android's Keystore and KeyMint (the TEE-side implementation) hold app and system keys; the kernel **keyring** holds keys the kernel itself needs (fscrypt, dm-crypt).
- A VMM can give a guest a virtual TPM (e.g. swtpm) so the guest's own boot can be measured and attested; a device does the same with a real TPM or DICE.

## 18.7 Observability beyond ftrace and perf

**The concept (any OS).** Two kinds of evidence: **tracing** (record every event of interest with a timestamp, then read the timeline) and **sampling** (interrupt periodically and record where each CPU is, then aggregate). On a device the hard part is putting app, system service and kernel events on **one timeline**, and catching regressions before they ship.

- **Flame graphs:** collapse sampled stacks into one picture of where CPU time goes. An off-CPU flame graph shows where time goes *waiting*.
- **Regression detection:** run the same workload on each build on real hardware, keep the distribution and not just the mean, and alert on statistically significant changes in latency, memory, power and boot time. The posting asks for "automated regression detection" and "energy regression prevention," so describe the gate, not only the tools.

**In Linux.** The OS posting lists **LTTng** and **SystemTap** next to ftrace, perf and eBPF (Chapter 5). Know what each is for:

- **LTTng:** low-overhead tracing of kernel and user-space events into per-CPU ring buffers, built for long captures analysed afterwards (Trace Compass). Its strength is putting user-space and kernel events on one timeline.
- **SystemTap:** scripts compiled into a kernel module that attach to probes. Powerful, but loading a module is heavy; on most modern systems eBPF (`bpftrace`) does the same job more safely.
- **Flame graphs** come from `perf record -g` output.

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
   <details><summary>Answer</summary>Signal → kernel hands the process to a crash helper (<code>core_pattern</code> on Linux) → minidump with build IDs → scrub and upload → server finds symbols by build ID, unwinds and symbolicates → grouped by signature.</details>
8. Which clock for a 30-second network timeout, and which for "has the user been away 24 hours, including sleep"?
   <details><summary>Answer</summary>A monotonic clock (<code>CLOCK_MONOTONIC</code>); one that counts through suspend (<code>CLOCK_BOOTTIME</code>).</details>
9. What does a compositor do, and what is direct scanout?
   <details><summary>Answer</summary>It combines all windows into the displayed frame and routes input. Direct scanout puts an app's buffer straight onto a hardware layer, skipping the composition copy: less latency and power.</details>
10. Name the KMS objects in order from buffer to panel.
    <details><summary>Answer</summary>Framebuffer → plane → CRTC → encoder → connector.</details>
11. What does an atomic KMS commit guarantee?
    <details><summary>Answer</summary>All the changes apply together at a vblank, or none do; and it can be tested without applying.</details>
12. Why do fences matter for latency?
    <details><summary>Answer</summary>They let the display wait for exactly the GPU work it needs, without the CPU blocking or guessing.</details>
13. Where does input latency come from, and how would you measure it?
    <details><summary>Answer</summary>Touch scan, driver, compositor dispatch, app render, composition, vblank wait, scanout. Measure end to end with a high-speed camera, then attribute with trace points.</details>
14. Verified vs measured boot in one sentence each.
    <details><summary>Answer</summary>Verified refuses to run unsigned code. Measured records what ran, so it can be attested and secrets sealed to it.</details>
15. Where should the disk-encryption key live?
    <details><summary>Answer</summary>In hardware, wrapped, used by the inline crypto engine; never in OS memory in raw form.</details>
