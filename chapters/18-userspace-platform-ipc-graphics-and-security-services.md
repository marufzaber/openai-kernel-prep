# Chapter 18: The user-space platform: services, IPC, crashes, time, graphics and keys

> **Why it matters:** this is half of the **OS Engineer** posting. It names starting and supervising system programs, how programs talk to each other, crash reports, time, secure boot and key handling, and, as *strongly preferred*, "windowing and compositing (e.g., Wayland), input pipelines, graphics (DRM/KMS)". Wayland is the Linux protocol between apps and the program that draws the screen, and DRM/KMS is the Linux kernel's display and GPU interface; both are explained in 18.5. For the Kernel role, this is the user space you need to ship a kernel feature. For graphics, learn the vocabulary and the latency story, not compositor internals.

## At a glance

A phone or headset runs dozens of background programs besides the apps: one manages Wi-Fi, one mixes audio, one installs updates. This chapter is about the operating-system code that runs *outside* the kernel and holds those programs together. It answers seven questions.

**Who starts the background programs, and who restarts them when they crash?** The kernel starts exactly one program, called **init**. Init starts everything else in the right order, notices when something dies or hangs, restarts it, and gives up after too many crashes so a broken program can't drain the battery by crashing in a loop. "The program started" is not the same as "it's ready to serve requests", so a good init waits for an explicit "I'm ready" message.

**How do programs talk to each other safely?** Through **IPC** (inter-process communication): the kernel carries messages between programs. Two features matter most. The kernel itself tells the receiver *who* sent the message, so a program can't lie about its identity. And a program can hand another program an open file, connection or memory region, which works as a key to exactly that one thing. Small messages carry commands; big data (video frames, audio) goes through memory both programs share.

**What happens when a program crashes?** A separate helper program saves a small snapshot of the crashed program's state, sends it to a server later, and the server turns raw memory addresses into function names using a copy of the program that was never shipped to the device.

**What time is it?** That's really three questions with three different clocks: "how long did this take?", "how long has it been, counting the time the device slept?" and "what does the wall clock say?". Only the last one can jump, even backwards, because it is periodically corrected to match a time server; so using it for a timeout is a classic bug.

**How do pixels get to the screen?** Each app draws its window into a block of memory. One privileged program, the **compositor**, combines all windows into one image, and display hardware sends it to the panel at a fixed rate, usually 60 or 120 times per second. The time from a finger touching the glass to the pixels changing is mostly spent waiting for the next of those fixed moments. A new image can only be shown at one of them, so being late for one costs a whole frame (1000 ms / 60 = 16.7 ms at 60 Hz).

**How does the device know it's running the right software, and where do keys live?** **Verified boot** refuses to start software that isn't signed by the vendor. **Measured boot** records what started, so a server can later check it and secrets can be locked to it. Secret keys stay inside special hardware; the OS can ask the hardware to use a key but never sees the key itself.

**How do you see what the system is doing?** By recording events with timestamps (tracing) or by periodically noting what each CPU is doing (sampling), and by running the same test on every build so a slowdown is caught before it ships.

### Key terms

- **Process** — a running program with its own memory, files and identity. Each one has a number, its **PID** (process ID).
- **Service (daemon)** — a process that runs in the background for a long time and serves other programs, such as the Wi-Fi manager.
- **Init** — the first process the kernel starts (PID 1). It starts and supervises all services. On most Linux systems it is **systemd**.
- **Readiness** — a service's explicit signal "I can handle requests now", which is later than "my process exists".
- **Watchdog** — a timer the service must keep resetting; if it stops, the supervisor assumes it's hung and restarts it.
- **IPC** — inter-process communication: any way for two processes to exchange data through the kernel. **RPC** (remote procedure call) is IPC shaped like a function call with arguments and a return value.
- **File descriptor (fd)** — a small integer a process uses to name something it has opened (a file, a connection, a pipe). The kernel keeps the real object; the number is only meaningful inside that process.
- **Capability (handle)** — a reference to one specific object that also *is* the permission to use it: if you hold it, you may use it, and nobody needs to check a name or path.
- **Shared memory** — the same physical memory mapped into two processes, so both see the same bytes without copying.
- **Minidump** — a small crash snapshot: CPU registers, the stack memory, and the list of loaded program files.
- **Build ID** — a unique fingerprint the build tools stamp into each compiled program file, so a crash report can name the exact build.
- **Symbolication** — turning raw memory addresses from a crash into function names and source lines.
- **Suspend** — the low-power state where the CPU stops and RAM keeps its contents (Chapter 7). No program runs during it.
- **Monotonic clock** — a clock that only moves forward and never jumps. Used for timeouts.
- **Wall-clock time** — the date and time shown to people. It can jump when it's corrected.
- **Frame buffer** — a block of memory holding one image's pixels.
- **Compositor** — the privileged process that combines all apps' windows into the one image shown on the screen.
- **Refresh rate and vblank** — the screen is redrawn a fixed number of times a second (60 Hz = every 16.7 ms). **Vblank** (vertical blank) is the short gap between two redraws, the safe moment to switch to a new image.
- **Hardware plane (overlay)** — a layer the display hardware can read from memory and blend by itself, so the compositor doesn't have to copy that window.
- **Fence** — a small object that says "this piece of GPU or device work is finished", so the next user of a buffer knows when it may read it.
- **Input-to-photon latency** — the time from a touch to the screen showing the result.
- **Signature** — a short value made with a private key that proves who produced some data and that it hasn't changed. Anyone with the matching public key can check it.
- **Verified boot** — each boot stage checks the next stage's signature and refuses to run it if the check fails.
- **Measured boot** — each boot stage records a fingerprint (hash) of the next stage in tamper-proof hardware before running it.
- **Attestation** — the device proving to a remote server, with a hardware-held key, what software it booted.
- **TEE** (trusted execution environment) — a separate, isolated mode of the CPU running a tiny trusted OS that holds keys; the main OS can't read its memory.
- **Tracing / sampling** — tracing records every event of interest with a timestamp; sampling periodically records what each CPU is doing and counts.

## 18.1 Init and service management

### The concept

**What it is.** **Init** is the first program the kernel starts after it boots, and its job is to start, watch and stop every background **service** on the system.

**Why it exists.** The kernel knows how to run processes but has no idea which ones a product needs, in what order, or what to do when one crashes. Something has to hold that policy. You already run your VMM under such a supervisor on servers; on a device you would write the policy. Linux distributions use systemd, Android has its own program also called `init`, macOS uses `launchd`, and Windows uses the Service Control Manager.

Some background first. Every process has a **parent**, the process that created it. When a process exits, it leaves behind a small record with its **exit status** (did it succeed, did it crash and with which signal). The parent must collect that record with a `wait()` call. The kernel can't know when, or whether, the parent will ask, so until the parent does, the dead process stays in the process table as a **zombie**: it uses no CPU or memory, but its PID and record are not freed. If the parent itself dies first, the child becomes an **orphan**. Somebody must still be able to collect its record when it eventually exits, so the kernel makes init its new parent.

**What init must do, and why:**

1. **Never exit.** If PID 1 exits, the kernel has nobody to hand orphans to and no program left that knows how to run the system, so it panics (halts with a fatal error).
2. **Reap orphans.** Init must call `wait()` for every orphan it inherits. PIDs come from a fixed-size range and a zombie keeps its PID until it is reaped, so unreaped zombies pile up until no new process can be created.
3. **Start services in dependency order, restart them by policy, and shut down cleanly.**

**What a good supervisor adds on top:**

- **Ordering is not requirement.** "Start the audio service *after* the Bluetooth service" is a different statement from "the audio service *needs* Bluetooth and must not run without it". Many services need another one only eventually (they retry their connection), so they can start at the same time. If "needs" always implied "wait for", everything would start one after another and boot would be slow. If "after" always implied "needs", one optional service failing would take down everything ordered after it. Keeping the two separate lets init start as much as possible in parallel.
- **Readiness.** A process can exist for seconds before it can serve: it may still be loading firmware or opening its socket. If dependents start as soon as the process exists, their first request fails. So the service tells the supervisor "ready" explicitly, and dependents wait for that.
- **Liveness (a watchdog).** A service can be alive but stuck, for example deadlocked. So the service sends a periodic "still alive" message. If one doesn't arrive in time, the supervisor kills and restarts it.
- **Restart limits.** A service that crashes on start will usually crash again, because whatever caused it (a corrupt file, a bad update, missing hardware) is still there after the restart. Restarting it forever wastes CPU and battery and floods the logs. So after N crashes in a time window, the supervisor stops trying and escalates (raises an alert, reboots into a safe mode, or rolls back an update).
- **On-demand start.** The supervisor itself creates the service's listening socket (the address clients connect to) and only starts the service when the first client connects. This works because the kernel queues incoming connections on a listening socket until somebody accepts them. Since the supervisor holds the socket open, clients can connect before the service runs, and while the service restarts their connections simply wait in that queue instead of being refused. macOS `launchd` and systemd both do this.
- **Sandboxing and resource limits per service**, written as configuration and reviewed like code (Chapter 8).

**One example all the way through.** A Wi-Fi manager service has a bug: it crashes 1 second after start whenever a certain config file is corrupt.

1. At boot, init starts the Wi-Fi manager. Its process exists, but it hasn't said "ready", so the network-settings UI service, which depends on it, waits.
2. The Wi-Fi manager crashes with a segmentation fault (an invalid memory access). Init, as the parent, gets its exit status and marks it failed.
3. Policy says "restart on failure after 1 second". Init starts it again. It crashes again.
4. After the fifth crash within 10 seconds, init stops restarting it and runs the escalation action, say, a service that moves the corrupt config aside and reports the event.
5. Without the limit, the device would restart the service forever: a CPU core busy, logs filling the flash, battery draining in the user's pocket.

**What it costs and how you'd notice.** A missing readiness signal shows up as flaky boot-time failures that disappear when you retry. A missing restart limit shows up as a hot device and a log full of the same crash. A missing watchdog shows up as a feature that "just stops working" until reboot.

### In Linux

On most Linux systems init is **systemd**. Each service is described by a **unit file**, a small text config file such as `wifi-manager.service`, that says how to start it, what it depends on and what to do when it fails ([systemd.service](https://www.freedesktop.org/software/systemd/man/latest/systemd.service.html)). systemd puts each service's processes into its own **cgroup** (control group): a kernel feature that groups processes so limits can be applied to the group as a whole (Chapter 8). systemd needs this because a service can start helper processes, and those can outlive or escape their parent; with a cgroup, systemd can find and kill *every* process the service spawned, not only the first one.

Here is a unit file for the Wi-Fi manager above. Each line is explained below it.

```ini
[Unit]
Description=Wi-Fi manager
Wants=dbus.service
After=dbus.service
StartLimitIntervalSec=10s
StartLimitBurst=5
OnFailure=wifi-recover.service

[Service]
Type=notify
ExecStart=/usr/bin/wifi-manager
WatchdogSec=5s
Restart=on-failure
RestartSec=1s
NoNewPrivileges=yes
ProtectSystem=strict
```

- **`Wants=` and `Requires=`** pull another unit in: starting this one also starts that one (`Requires=` also stops this unit if that one stops). **`After=`** only orders startup and says nothing about whether the other unit runs. systemd's docs stress that requirement dependencies don't influence order ([systemd.unit](https://www.freedesktop.org/software/systemd/man/latest/systemd.unit.html)), so you usually write both. Confusing them causes most boot-order bugs.
- **`Type=notify`** means "this service will tell you when it's ready". The service calls the library function `sd_notify(0, "READY=1")`, which sends a short message to systemd over a socket. Until then the unit stays "activating" and units ordered after it wait.
- **`WatchdogSec=5s`** means the service must call `sd_notify(0, "WATCHDOG=1")` at least every 5 seconds. If it doesn't, systemd marks it failed and kills it with `SIGABRT` (a signal that makes the process dump its state and exit). systemd picks that signal instead of a plain kill because the dump shows where the service was stuck, which is the thing you need to fix the hang.
- **`Restart=on-failure`** with **`RestartSec=1s`** restarts it a second after a crash. **`StartLimitIntervalSec=`** and **`StartLimitBurst=`** cap that: more than 5 starts in 10 seconds and systemd stops trying (those are also the defaults, from `DefaultStartLimitIntervalSec=10s` and `DefaultStartLimitBurst=5` ([systemd-system.conf](https://www.freedesktop.org/software/systemd/man/latest/systemd-system.conf.html))). **`OnFailure=`** names a unit to start when it ends up failed: the escalation.
- **Sandboxing lines** are per-service kernel restrictions set up by systemd before the program runs ([systemd.exec](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)). `NoNewPrivileges=yes` stops the service from ever gaining privileges (for example by running a setuid program, one marked to run with its owner's privileges, such as root's). `ProtectSystem=strict` makes the whole file system read-only for it except paths you list. Others in the same family: `PrivateTmp=` (a private `/tmp`), `CapabilityBoundingSet=` (which root powers it may keep), `SystemCallFilter=` (a seccomp filter, i.e. a list of allowed system calls; Chapter 8) and `DynamicUser=` (run as a throwaway user ID). Resource lines such as `MemoryMax=` and `CPUWeight=` set cgroup limits, and `OOMScoreAdjust=` makes the service more or less likely to be killed when memory runs out.

```mermaid
stateDiagram-v2
    [*] --> inactive
    inactive --> activating: start (or first client connects)
    activating --> active: service sends READY=1
    activating --> failed: exits, or start timeout
    active --> failed: crash, or no WATCHDOG=1 in time
    active --> deactivating: stop
    deactivating --> inactive
    failed --> activating: Restart=on-failure, after RestartSec
    failed --> [*]: start limit reached, stays failed, OnFailure= runs
```

*Figure 18.1: a service's life under systemd. Readiness and the watchdog are the two arrows people forget; the start limit is what stops a crash loop.*

**Socket activation** is systemd's version of on-demand start. A separate `.socket` unit tells systemd to create the listening socket at boot. When the first client connects, systemd starts the service and passes it the already-open socket. The socket is passed as an inherited fd, so the service needs to be told it's there: the `LISTEN_FDS` environment variable says how many sockets it was given. **D-Bus activation** (D-Bus is explained in 18.2) works the same way for services reached by name on the system message bus.

**Design question: "boot to first frame in under 3 seconds."**

1. Measure first. `systemd-analyze critical-chain` prints the chain of units that the slowest path waited on, with times. Bootloader timestamps give the time before the kernel. The kernel boot option `initcall_debug` logs how long each driver's start-up function took.
2. Start only what the first screen needs, because every service started early competes for the same CPU cores and flash bandwidth as the ones on the critical path. Everything else starts later or on demand through socket or D-Bus activation.
3. Defer driver set-up that the first screen doesn't need (for example, the camera).
4. Keep the system image small and read-only (EROFS, a compressed read-only file system; Chapter 17), so less has to be read from flash.

## 18.2 IPC and RPC

### The concept

**What it is.** **IPC** is any way for two processes to exchange data. **RPC** is IPC dressed up as a function call: the client calls `set_volume(30)`, the request travels to the audio service, and a return value comes back.

**Why it exists.** Processes are isolated on purpose: one can't read another's memory. But a device is built from dozens of cooperating services, so they need a controlled channel. The design of that channel decides **security** (who may ask for what) and **performance** (how many copies and thread wakeups each message costs).

**Two basic styles.**

- **Message passing.** The sender gives the kernel a message; the kernel copies it into the receiver and wakes the receiver up. It's simple and safe, because the receiver gets a private copy that the sender can no longer change. Each message costs a copy, because the two processes share no memory so the bytes must physically move, and usually a wakeup, because the receiver is asleep waiting for work and must be scheduled to run.
- **Shared memory.** Both processes map the same pages of RAM. Nothing is copied, so it's the right choice for large data (a video frame is megabytes). But writing to memory notifies nobody, so it needs a separate way to say "new data is there" (an eventfd, below). And the reader must remember that the writer can change those bytes at any moment, even while the reader is checking them: if the reader checks "length = 100" and then reads the length again to use it, a hostile writer can change it to a million in between. So the reader copies any value it validates into its own memory first, and uses only the copy.

**What good OS-provided IPC adds.** Plain bytes can't do two things:

- **Kernel-verified caller identity.** The kernel records who connected (process ID, user ID) and gives that to the server. A message body saying "I am the Settings app" proves nothing, because the sender wrote it. The kernel's record can't be forged, because the kernel copies it from the caller's own process credentials, which live in kernel memory that the caller can't write.
- **Handle passing.** A process can send another process an open file, connection or memory region. The receiver gets its own working reference to that same object, and holding it is the permission to use it. This makes the handle a **capability**. The kernel checked permission once, when the object was first opened; after that, anyone the holder chooses to give the handle to can use it, and nobody else can name it.

Every major OS has both: Mach ports on macOS and iOS (XPC is built on them), ALPC on Windows, Binder on Android.

**Design rules to state out loud.**

1. **Pass capabilities, not names.** If a privileged service checks "may this app read `/data/photo.jpg`?" and then opens the path itself, an attacker can swap the file between the check and the open (a **time-of-check-to-time-of-use** race). If instead the service opens the file and hands the app the open handle, there is nothing left to swap.
2. **Take identity from the kernel**, never from the message body.
3. **Version the message format** and keep old fields working, because old and new programs will talk to each other after a partial update (Chapter 3's rules about stable interfaces apply to user space too).
4. **Every call has a timeout, and every queue a size limit.** If the other side dies mid-call, you get a "peer died" notification or a closed connection, never a hang. A queue without a limit lets one slow reader eat all memory.
5. **Separate control from data.** Small RPC messages for commands; shared memory for bulk data (18.5).

### In Linux

Linux has several IPC mechanisms. Each is explained in a sentence below the table.

| Mechanism | Use it for | Key property |
| --- | --- | --- |
| Pipe, `eventfd` | A byte stream; a wakeup | Simple; no caller identity |
| Unix domain socket | Local RPC between services | Kernel-verified caller identity; can pass fds |
| `memfd_create` + seals | Large buffers shared with a less-trusted peer | Seals stop the peer from shrinking or changing memory you're reading |
| D-Bus | A system-wide service bus with access policy | Central broker; flexible but slow; for control, not data |
| Binder (Android) | Object-oriented RPC across many processes | Kernel-tracked object references, caller identity, death notices, one copy per call |

- A **pipe** is a one-way byte channel with a read end and a write end, each an fd. An **`eventfd`** is an fd that holds a counter; writing adds to it and wakes anyone waiting to read. You know it as the doorbell under KVM's ioeventfd and irqfd.
- A **Unix domain socket** is a socket whose address is a path in the file system (such as `/run/mic.sock`) instead of an IP address and port. It only reaches processes on the same machine. Both ends are kernel objects created by the two processes' own system calls, so the kernel knows exactly which process is on each end.
- **D-Bus** is a message bus: one broker process (`dbus-daemon` or `dbus-broker`) that every service connects to. Services register names, and the broker routes calls and checks a policy file of who may call what. Every message goes sender → broker → receiver, which is two socket hops, so twice the copies and wakeups of a direct socket, and all traffic queues behind one process. That's fine for control messages and too slow for data.
- **Binder** is Android's IPC, implemented as a kernel driver. Each process maps a receive area from the driver into its memory. On a call, the kernel copies the message straight from the sender into the receiver's mapped area ([LWN](https://lwn.net/Articles/466304/)). A socket copies twice (sender into a kernel buffer, then kernel buffer into the receiver, because the receiver's memory isn't known until it calls `recv()`). Binder knows the receiver's buffer in advance because the receiver mapped it, so one copy is enough. Binder also tracks references to objects across processes, tells you when the process behind an object dies, and passes the caller's identity with each call.

You've used most of these from the VMM side: **vhost-user** is a Unix socket over which the VMM passes the guest-RAM memfd and the kick and call eventfds to a backend process. The calls to know by name:

- **`SO_PEERCRED`** is a socket option (read with `getsockopt()`) on a connected Unix socket. It returns the peer's PID, user ID and group ID as the kernel recorded them when the peer called `connect()` ([unix(7)](https://man7.org/linux/man-pages/man7/unix.7.html)). The weakness is the PID. PIDs come from a limited range and are reused once freed, so if the peer exits and a new process gets that number, a later check like "read `/proc/<pid>/` to see what this app is" looks at the wrong process.
- **`SO_PEERPIDFD`** (Linux 6.5 and later ([Linux 6.5 notes](https://kernelnewbies.org/Linux_6.5))) fixes that by returning a **pidfd**: a file descriptor that refers to one exact process. The pidfd points at the process object itself, not at a number, so if that process exits the pidfd goes stale instead of silently pointing at a newcomer.
- **`SCM_RIGHTS`** is a type of control message you attach to `sendmsg()` on a Unix socket. It carries open file descriptors: the kernel installs a new fd in the receiver that refers to the same open file, pipe or socket. The receiver usually gets a different number than the sender used: each process has its own fd table, and the kernel puts the new entry in the lowest free slot of the *receiver's* table.
- **`memfd_create()`** creates an anonymous file that lives only in memory. You can `mmap()` it, size it with `ftruncate()`, and pass its fd to another process, which maps the same pages. **File seals** are locks you add to such a file with `fcntl(F_ADD_SEALS)` and that nobody, including you, can remove. They have to be permanent to be useful: the reader trusts a seal only because the writer has no way to take it off later. `F_SEAL_SHRINK` forbids making it smaller, `F_SEAL_GROW` forbids making it bigger, `F_SEAL_WRITE` forbids all writes, and `F_SEAL_FUTURE_WRITE` forbids new writable mappings while letting the creator keep its own. Sealing only works if you created the file with `MFD_ALLOW_SEALING` ([memfd_create(2)](https://man7.org/linux/man-pages/man2/memfd_create.2.html)). Why it matters: if a peer could shrink the file while you read it, your next access past the new end raises `SIGBUS` (the signal for touching a mapping with no file behind it) and crashes you.

Passing an fd takes a little ceremony. Notice that the fd travels in a separate "control" buffer next to the normal data. At least one normal byte must be sent with it, because on a stream socket the control data is attached to data bytes, and a send of zero bytes transmits nothing ([unix(7)](https://man7.org/linux/man-pages/man7/unix.7.html)):

```c
/* Send one open file descriptor to the peer of a connected Unix socket. */
static int send_fd(int sock, int fd)
{
	char byte = 'F';                        /* must send at least 1 byte */
	struct iovec iov = { .iov_base = &byte, .iov_len = 1 };
	union {                                 /* correctly aligned buffer */
		struct cmsghdr align;
		char buf[CMSG_SPACE(sizeof(int))];
	} u;
	struct msghdr msg = {
		.msg_iov = &iov, .msg_iovlen = 1,
		.msg_control = u.buf, .msg_controllen = sizeof(u.buf),
	};
	struct cmsghdr *c = CMSG_FIRSTHDR(&msg);

	c->cmsg_level = SOL_SOCKET;
	c->cmsg_type = SCM_RIGHTS;              /* "this carries open fds" */
	c->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c), &fd, sizeof(int));
	return sendmsg(sock, &msg, 0) == 1 ? 0 : -1;
}
```

**One example all the way through: the microphone broker** (section 12.5, Figure 12.7). An app wants the microphone, but apps must never open the audio device directly.

1. The app connects to the broker's Unix socket at `/run/mic.sock`.
2. The broker reads `SO_PEERPIDFD` (and the user ID and SELinux label, the app's security type; Chapter 8) to learn, from the kernel, exactly who is calling.
3. The broker checks policy and, if needed, asks the compositor to show a consent prompt (only the compositor can draw a prompt the app can't fake; 18.5).
4. The broker asks the audio service to start a capture stream. The audio service creates a pipe and keeps the write end.
5. The broker sends the pipe's read end to the app with `SCM_RIGHTS`. The app now reads audio from an fd, and never touched the device.
6. To revoke access, the audio service closes the write end. A pipe whose write end is closed returns end-of-file to its reader, so the app's next read returns EOF. The app has no path or name it could reopen, because all it ever had was the fd.

```mermaid
sequenceDiagram
    participant A as App
    participant K as Kernel
    participant B as Mic broker
    participant S as Audio service
    A->>K: connect("/run/mic.sock")
    K->>B: new connection + caller's identity (pidfd, UID)
    B->>B: check policy and consent
    B->>S: start capture for this app
    S->>B: read end of a pipe (fd)
    B->>K: sendmsg with SCM_RIGHTS(fd)
    K->>A: new fd in the app's table
    S-->>A: audio bytes through the pipe
    Note over S,A: Revoke: the service closes the write end, the app reads EOF
```

*Figure 18.2: the identity comes from the kernel, not the app, and the permission is the fd itself. The broker never handles audio data.*

**What it costs and how you'd notice.** Every message costs a system call, a copy and often a thread wakeup on the other side, a few microseconds each. A chatty design (hundreds of small calls per frame) shows up as CPU time in the kernel and in context switches (`perf`, Chapter 5). A missing timeout shows up as a UI that freezes when a service hangs.

## 18.3 Logging, crash handling and symbolication

### The concept

**Logging.** A good log record is **structured** (`key=value` fields, so tools can filter it), carries a timestamp from a clock that never jumps (18.4; if the clock jumped back an hour, later lines would sort before earlier ones), and a **boot ID** (a random number chosen at each boot, so you can tell which boot a line came from). Each source is **rate-limited**: one chatty service can't flood the log, push out useful lines or wear out the flash storage (flash survives a limited number of writes). Recent logs sit in a ring buffer in RAM (a fixed-size buffer that overwrites its oldest entries; section 16.4) and are written to flash in batches.

**What a crash is.** When a program does something the CPU or OS refuses, such as reading an address that isn't mapped, the kernel sends it a **signal**: an asynchronous notification that, for these cases, kills the process by default. `SIGSEGV` is an invalid memory access, `SIGABRT` is the program aborting itself (often a failed assertion), `SIGBUS` is a bad access to a mapped file, `SIGILL` is an illegal instruction.

**Why a separate handler.** The crashed process can't be trusted to report on itself: its memory may be corrupt, its heap locks may be held. So something *outside* it captures its state.

**The pieces.**

- A **core dump** is a copy of the process's whole memory at the moment of the crash. It's complete but can be hundreds of megabytes: too big to upload from a phone, and full of user data.
- A **minidump** is the small alternative: CPU registers, the stack memory of each thread, the list of loaded program and library files with their build IDs, and a few bytes around the faulting address. It's tens or hundreds of KB because it leaves out the heap, which is most of a process's memory and most of its user data, while the stacks it keeps are usually small and hold exactly the call chain you need. This is the Breakpad/Crashpad approach used by Chrome.
- A **build ID** is a hash the linker computes over the program and stores inside the file. The hash depends on the program's bytes, so two builds of the same source with different compilers or flags get different IDs, and the ID names the exact file. A version string can't do that: two builds both labelled "1.2" can have different code at the same address.
- **Symbols** are the tables that map addresses to function names and source lines. Shipped programs are **stripped** (symbols removed), because symbol and debug tables are often larger than the code itself and also reveal the program's internals. The full, unstripped copy stays on the build server, indexed by build ID.
- **Unwinding** is recovering the chain of calls ("`main` called `connect_ap` called `parse_config`, which crashed") from a raw stack. The stack is just bytes: return addresses mixed with local variables, with nothing marking where one function's part (its **frame**) ends. So unwinding needs either **frame pointers** (one CPU register kept pointing at the current function's stack frame, making a linked list of frames) or **unwind tables** (compiler-generated data that describes each function's frame layout).
- **Symbolication** is the last step: turning each address in the unwound chain into a function name and line using the right build's symbols.

**One example all the way through.** The Wi-Fi manager from 18.1 reads a corrupt config and dereferences a bad pointer.

1. The CPU faults on the bad address; the kernel sends `SIGSEGV`.
2. Instead of just dying, the process is handed to a crash helper running as a separate process (how that happens differs per OS; see below).
3. The helper reads the dead process's registers and stacks and writes a minidump: program counter `0x5581_2c4a`, the stack bytes, and "`wifi-manager` build ID `3f9a…`, loaded at `0x5581_0000`".
4. The helper scrubs anything that looks like user data and saves the minidump. The upload happens later, on Wi-Fi and while charging, with a daily cap, because cellular data costs the user money, the radio costs battery, and a crash loop would otherwise upload thousands of copies of the same report.
5. The server looks up build ID `3f9a…` and finds the unstripped file. Programs are loaded at a random address on each run (a defence called ASLR), so the raw address means nothing by itself; the offset inside the file is what's stable: `0x5581_2c4a − 0x5581_0000 = 0x2c4a`. The server looks up `0x2c4a` in the symbols, unwinds the stack the same way for each caller, and prints `parse_config() at config.c:212`.
6. The server groups this crash with others that have the same top frames (the **signature**), because a million reports are unreadable but "bug X, 40,000 devices" is a priority list. It alerts if a signature's count jumps after a release.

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

*Figure 18.3: the device ships stripped binaries and uploads only a minidump; symbols never leave the server. Apple's crash reports and Android's tombstones follow the same split.*

**Kernel crashes** are harder: when the kernel itself dies, no user-space helper is left to run. Two options: keep the last kernel log in a reserved region of RAM that survives a warm reboot (a reboot that doesn't cut power; RAM holds its data as long as it's powered, so if the next boot doesn't clear that region, the log is still there) and read it on the next boot, or have a second, standby kernel loaded in advance that takes over and saves memory. Section 12.4 has the full pipeline design.

**Privacy-preserving telemetry** (named in the OS posting). Telemetry is the counters and reports a device sends home. Send crash signatures and counts, not user content. Scrub stack memory and file paths, which can contain names. Aggregate on the device. Two techniques worth naming: **k-anonymity** means only reporting a value once at least k devices share it, so no single user stands out; **differential privacy** means adding calibrated random noise to each report, so the totals are accurate but no single report reveals its user. Add consent, a fixed retention period, and a view where the user can see what's sent.

**What it costs and how you'd notice.** Unwinding without frame pointers or unwind tables gives truncated or wrong stacks ("crash in `??`"). Missing symbols for a build show up as unsymbolicated crashes on the server. An unscrubbed dump is a privacy incident.

### In Linux

1. **On a Linux distribution**, when a signal kills a process, the kernel checks **`core_pattern`**, a setting at `/proc/sys/kernel/core_pattern` that says where core dumps go. If it starts with `|`, the kernel starts the named program and pipes the core dump to its standard input. On systemd systems that program is `systemd-coredump`, which stores the dump and logs a stack trace ([kernel sysctls](https://docs.kernel.org/admin-guide/sysctl/kernel.html)). `coredumpctl list` shows recent crashes.
2. **Android doesn't use `core_pattern` for this.** Its dynamic linker (the code that loads libraries into every new process) installs signal handlers for the crash signals in every process. On a crash, the handler starts a helper called `crash_dump`, which attaches to the dying process from outside, writes a short summary to the system log (logcat) and a full report, a **tombstone**, to `/data/tombstones/` ([AOSP](https://source.android.com/docs/core/tests/debug)).
3. The build ID lives in an ELF note section called `.note.gnu.build-id` (ELF is the Linux executable file format; `readelf -n prog` prints it). **`debuginfod`** is a small HTTP server that hands out symbol files by build ID, so debuggers and crash tools can fetch exactly the right symbols.
4. Fedora 38 and Ubuntu 24.04 turned frame pointers back on by default, because profilers and crash tools need cheap, reliable stacks. The cost is one CPU register permanently reserved for the frame pointer, so the compiler has one fewer for variables; that costs at most a few percent of performance.
5. **Kernel crashes:** **pstore** is a kernel interface for saving logs somewhere that survives a reboot, and **ramoops** is its back end that uses a reserved region of RAM. After the reboot, the last kernel messages appear as files under `/sys/fs/pstore/`. **kdump** is the heavier option: at boot, a second "capture" kernel is loaded into reserved memory; when the main kernel panics, the capture kernel boots and saves the old kernel's memory as a file. The capture kernel's memory must be reserved at boot and left unused, because a crashed kernel can't be trusted to allocate memory for it; that's typically hundreds of MB, which is expensive on a device.

**As a VMM engineer:** it's the pipeline you use for VMM core dumps on servers, with new constraints (upload cost, flash wear, privacy), so the dump gets smaller and scrubbed.

## 18.4 Time

### The concept

**What it is.** A device keeps several clocks at once because "time" is three different questions with different correct answers:

- **"How long did this take?"** needs a clock that only moves forward at a steady rate and never jumps. Whether it counts while the device is suspended depends on the clock.
- **"How long since X, counting sleep?"** ("has the user been away 24 hours?") needs a clock that keeps counting through suspend.
- **"What time is it?"** is **wall-clock time**, for showing to people and for talking to servers about dates. It **can jump**, forward or backward.

**Why wall time jumps.** The device keeps time by counting the ticks of a quartz crystal, and a typical crystal is off by tens of parts per million: 20 ppm × 86,400 seconds a day ≈ 1.7 seconds of drift a day. So the OS corrects the clock from the network using **NTP** (Network Time Protocol: ask a time server what time it is, and adjust for how long the answer took to arrive). There are two ways to apply a correction:

- **Slewing** runs the clock slightly fast or slow until it catches up, so it never jumps. But it's slow: Linux lets NTP change the clock's rate by at most 500 ppm, i.e. 0.5 ms per second ([adjtimex(2)](https://man7.org/linux/man-pages/man2/adjtimex.2.html) allows a rate change of up to 32,768,000 units of 1/65,536 ppm, and 32,768,000 / 65,536 = 500). Fixing a 1-hour error that way would take 3,600 s / 0.0005 = 7.2 million seconds, about 83 days.
- **Stepping** sets the clock straight to the right value. It's used for big errors, such as a first sync after the battery died, and it's a jump, forward or backward.

The user can also set the clock by hand, which is another step. (Changing the time zone doesn't move it: the clock counts UTC, and the time zone is applied only when it's displayed.)

During suspend, the CPU and its tick counters are powered off, so nothing in the CPU knows how long the sleep lasted. On resume, the OS reads the **RTC** (real-time clock: a small battery-backed clock chip that keeps running while the rest of the device is off) and moves wall time forward by the difference.

Android exposes the same split to apps: `SystemClock.uptimeMillis()` stops in deep sleep, `elapsedRealtime()` keeps counting, and `System.currentTimeMillis()` is wall time ([SystemClock](https://developer.android.com/reference/android/os/SystemClock)).

**One example all the way through: the classic timeout bug.** At 12:00:00 by wall clock, a service sends a network request with a 30-second timeout, computed as "give up when wall time reaches 12:00:30".

1. 10 seconds later, NTP discovers the clock is 1 hour fast and steps it back to 11:00:10.
2. The service now waits until wall time reaches 12:00:30, which is an hour away. The request hangs for an hour.
3. Had NTP stepped the clock *forward* instead, the timeout would have fired immediately.
4. The fix: compute the deadline on a monotonic clock ("now + 30 s" on a clock that never jumps). NTP steps only ever change wall time, so the deadline stays 30 real seconds away.

**A second example: suspend.** A chat app wants to refresh if the user has been away more than 24 hours. If it measures with a clock that stops during suspend, a phone that spent 23 of those hours asleep reports 24 − 23 = 1 hour away, and the refresh never happens. It needs the clock that counts through suspend.

**The time daemon's job.** Keep the RTC in sync, use authenticated time sync (**NTS**, Network Time Security, so an attacker on the network can't feed you a false time) where possible, and cap how far one correction may move the clock, so a single bad or spoofed answer can't throw it off by days.

### In Linux

Programs read clocks with `clock_gettime(clock_id, &ts)`; the clock ID picks which clock ([clock_gettime(2)](https://man7.org/linux/man-pages/man2/clock_gettime.2.html)).

| Clock | Use it for | Across suspend | Can jump? |
| --- | --- | --- | --- |
| `CLOCK_MONOTONIC` | Timeouts, intervals | Stops | No (NTP may slew its rate) |
| `CLOCK_BOOTTIME` | "How long since X", including sleep | Keeps counting | No |
| `CLOCK_REALTIME` | Display, log timestamps for humans | Keeps counting | Yes: NTP or the user can step it |
| `CLOCK_BOOTTIME_ALARM` | A timer that **wakes the device** from suspend | Keeps counting, fires through suspend | No |

- **`CLOCK_MONOTONIC`** counts from some unspecified point at boot. It never jumps, but it doesn't count time spent suspended. That's deliberate: it measures time the system was actually running, so a "heartbeat every 5 seconds" watchdog doesn't fire the instant the device wakes from an hour asleep, just because nobody could send a heartbeat while everything was frozen.
- **`CLOCK_BOOTTIME`** is identical to `CLOCK_MONOTONIC` except that it also includes time spent suspended.
- **`CLOCK_REALTIME`** is wall time, in seconds since 1970. It's the one that steps.
- **`CLOCK_BOOTTIME_ALARM`** can only be used for timers, for example through `timerfd_create()` (which makes a timer you wait on as an fd). When it expires during suspend, it wakes the whole device. Because that costs battery, creating one needs the `CAP_WAKE_ALARM` privilege ([timerfd_create(2)](https://man7.org/linux/man-pages/man2/timerfd_create.2.html)).

![Figure 18.4: three clocks across a suspend](../figures/fig-18-1-clocks-across-suspend.svg)

*Figure 18.4: during suspend, MONOTONIC freezes, BOOTTIME keeps counting, and REALTIME follows the wall clock and can jump when NTP corrects it.*

The right pattern for the timeout example:

```c
struct timespec now;
clock_gettime(CLOCK_MONOTONIC, &now);      /* never jumps */
deadline_ns = now.tv_sec * 1000000000LL + now.tv_nsec + 30LL * 1000000000;
```

**What it costs and how you'd notice.** Bugs from the wrong clock show up only after a time sync, a manual clock change or a long suspend, so they look random. Grep for `CLOCK_REALTIME`, `time()` and `gettimeofday()` near any code that computes a timeout.

**As a VMM engineer:** a paused and resumed guest has the same problem as a suspended device: wall time moved while it wasn't running, and the guest has to catch up.

## 18.5 Graphics and input: the kernel/user boundary

### The concept

**How a pixel gets to the screen.** The display path has the same parts on every OS:

- **Buffers.** Each app draws its window into a **frame buffer**, a block of memory holding one image's pixels (a 1920×1080 image has about 2.07 million pixels; at 4 bytes per pixel, one each for red, green, blue and transparency, that's about 8.3 MB). Drawing is usually done by the **GPU** (the graphics processor, which runs many small calculations in parallel).
- **Compositor.** A privileged process combines all windows into the one image the user sees. It also decides which window is on top and which window gets each touch. Because only it decides what's on screen, it's the only process that can draw a trustworthy consent prompt (section 12.5). Android's compositor is SurfaceFlinger, Windows' is the DWM, macOS's is WindowServer.
- **Display controller.** A hardware block that reads image(s) from memory and sends them to the panel, line by line, at a fixed **refresh rate**: 60 Hz means a new image every 1000 ms / 60 = 16.7 ms, 120 Hz every 8.3 ms. The rate is fixed because the panel's timing is: it expects each line at a precise moment. Sending the image to the panel is called **scanout**.
- **Vblank.** Between two scanouts there's a short gap, the **vertical blank**. Scanout sends the image to the panel line by line from the top, so if you switch to a new image in the middle of a scanout, the lines already sent came from the old image and the rest come from the new one. The top of the screen shows the old frame and the bottom the new, with a visible line between them called **tearing**. During vblank no line is being sent, so that's the only moment a switch is invisible. The usual set-up is **double buffering**: the display shows buffer A while the app draws into buffer B, because drawing into the buffer being shown would put half-drawn images on screen. At vblank the display switches to B (a **page flip**), and A becomes the one to draw into next.

**Why direct scanout exists.** Composition costs: the compositor (with the GPU) reads every window and writes a new full-screen image, every frame. Writing alone is 8.3 MB × 60 frames ≈ 500 MB per second at 1080p 60 Hz, before counting the reads, and moving data through memory is one of the biggest power costs in a phone. But most display controllers have several **hardware planes** (also called overlays): each plane reads its own buffer and the controller blends them as it scans out, for free. If a window, say a full-screen video, can be given its own plane, the compositor skips copying it. That's **direct scanout**: less memory traffic and less power, because those pixels are read once (by the display) instead of read, written and read again, and less latency, because the composition step is skipped. Planes are few (often 2 to 8) and each has limits on format and scaling, so not every window can get one. Android's Hardware Composer (HWC) makes exactly this decision every frame: which layers go on planes, which get composed by the GPU.

**All-or-nothing updates.** If the compositor changes three planes for the next frame, all three must take effect at the same vblank. If the changes were applied one by one, a vblank could fall between them, and the user would see a frame where the video moved but its border didn't.

**Zero-copy sharing with fences.** The same buffer is passed, as a handle, between the camera, the GPU, the video decoder and the display; it's never copied. The catch: the GPU works asynchronously. When an app says "render this", the call returns at once, because it only queues commands, and the GPU may finish 5 ms later. If the display read the buffer right away it would show a half-drawn image. So a **fence** travels with the buffer: an object that gets "signalled" when the producer has finished writing. The display waits on the fence, so it waits for exactly that work. The alternative, a CPU thread blocking until "the GPU is idle", would waste that thread's time and wait for unrelated work too.

**Frame pacing.** The compositor tells each app when to start its next frame, so the app renders once per refresh instead of as fast as possible (which would waste power on frames nobody sees).

**Input-to-photon latency** (the OS posting names "input latency" and "UI performance") is the time from a finger touching the glass to the changed pixels lighting up. It's a sum of stages, and several stages are just waiting for the next frame boundary.

**One example all the way through: tapping a button** on a 60 Hz phone.

1. **Touch scan.** The touch controller scans the panel periodically (say, 120 times a second, every 1000 / 120 = 8.3 ms). A touch that lands just after a scan waits for the next one, so it's noticed up to ~8 ms after it happened.
2. **Interrupt and driver.** The controller raises an interrupt; the kernel's touch driver reads the coordinates and publishes an input event. About 1 ms.
3. **Dispatch.** The input library and compositor decide which window was touched and send the event to that app. About 1 ms.
4. **App waits for its next frame.** The app only draws when the compositor says "start the next frame", and the touch can land anywhere inside the current 16.7 ms frame, so the event waits between 0 and 16.7 ms: on average half a frame, about 8 ms.
5. **App renders** the highlighted button with CPU and GPU, then submits the buffer with a fence. About 8 ms.
6. **Compositor composes** the new frame (or puts the app's buffer straight on a plane). About 3 ms.
7. **Wait for vblank** to flip to the new image. Composition finishes at an arbitrary point in the frame, so this is again 0 to 16.7 ms, on average another half frame.
8. **Scanout and pixel response.** The panel is updated top to bottom over about one frame, ~16 ms, so a button in the middle of the screen is reached about 8 ms in; the pixel itself then takes a moment to change. The button lights up ~9 ms after the flip.

![Figure 18.5: input-to-photon latency budget](../figures/fig-18-2-input-to-photon.svg)

*Figure 18.5: an illustrative budget at 60 Hz. The two waits for a frame boundary are as large as all the real work; missing one vblank adds a full 16.7 ms.*

**What it costs and how you'd notice.** If rendering or composition isn't done by a vblank, nothing new can be shown until the next one, so the old image stays up for another 16.7 ms. That's a **dropped frame**, and the user sees a stutter ("jank").

- **Measure:** film a finger and the screen with a high-speed camera for the end-to-end number, then attribute it to stages with trace points (timestamped events) at each stage.
- **Reduce:** raise the touch scan rate only while a finger is down (scanning faster shortens step 1 but costs power, so do it only when it matters). Start composition as late in the frame as possible, so a buffer that finished just before still makes it into this frame. Use overlay planes to skip step 6. Tell the CPU scheduler the render thread needs a fast core, so step 5 is short.

**As a VMM engineer:** "I'd treat latency as a budget: measure end to end, break it into stages with trace points, then attack the biggest wait. Here the biggest waits are frame boundaries."

### In Linux

**DRM** (Direct Rendering Manager) is the kernel subsystem for GPUs and displays. Each GPU or display device appears as a file under `/dev/dri/`, and user space talks to it with `ioctl()` calls (the catch-all system call for device-specific commands, the same one you use to drive KVM). **KMS** (kernel mode setting) is the display half of DRM: the part that configures resolution, refresh rate and which buffers are shown ([KMS docs](https://docs.kernel.org/gpu/drm-kms.html)). Only one process at a time, the **DRM master** (normally the compositor), may change what's displayed, because two processes setting the screen independently would fight and because the screen is where trusted UI lives. Apps that only need to render use a separate **render node** (`/dev/dri/renderD128`), which gives GPU access but no control of the screen.

KMS models the display hardware as a pipeline of objects:

- A **framebuffer** is a buffer of pixels registered with KMS, with its size and pixel format.
- A **plane** is one hardware layer: it scans out one framebuffer at a position and scale. Every display has a **primary** plane; many also have a **cursor** plane and some **overlay** planes.
- A **CRTC** (the name comes from old cathode-ray-tube controllers) blends its planes into one image and generates the timing for one display, including vblank. One CRTC per active display.
- An **encoder** converts the CRTC's pixel stream into a specific signal type, such as DSI (the usual phone-panel interface) or HDMI.
- A **connector** is the physical output the panel or monitor is attached to.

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

*Figure 18.6: buffers go onto planes, the CRTC blends the planes for one display, and the encoder and connector turn that into a signal on a wire.*

- **Atomic modesetting** is how the compositor changes the display. It builds one request listing every property it wants to change (this framebuffer on that plane, at this position, on this CRTC) and submits it with one `ioctl`. With the flag `DRM_MODE_ATOMIC_TEST_ONLY`, the kernel just answers "would this work on this hardware?" without applying anything, which is how a compositor asks "can this video go on an overlay plane?". It has to ask, because whether a plane can take a given buffer depends on hardware limits (pixel formats, scaling, memory bandwidth) that only the driver knows. A real commit is applied all or nothing at the next vblank, and the kernel can send an event when it has taken effect, so the compositor knows when the old buffers are no longer on screen and may be reused.
- **`dma-buf`** is the kernel's object for sharing one buffer between devices and processes without copying. The exporter (say, the video decoder's driver) gives user space an fd for the buffer; that fd can be passed to another process with `SCM_RIGHTS` and imported by another device's driver (the GPU or display), which then reads the same memory ([dma-buf](https://docs.kernel.org/driver-api/dma-buf.html)). Making it an fd is what lets every existing tool work on it: it can be passed with `SCM_RIGHTS`, and the memory stays alive until the last holder closes its fd, so no process frees a buffer another device is still reading. It's the device-world version of your guest-RAM memfd shared with a vhost backend.
- **Fences:** a **`dma_fence`** is the kernel object for "this piece of device work will complete". Drivers signal it when, for example, the GPU finishes a render. It's exported to user space as a **`sync_file`**, an fd you can pass along with a buffer and wait on with `poll()`. With **explicit sync**, the fence travels with the buffer through each process, so each consumer knows exactly what to wait for. The older alternative, implicit sync, has the kernel track fences hidden inside the buffer; it works, but user space can't see or control what is being waited on, which makes latency harder to reason about.

**Wayland** ([docs](https://wayland.freedesktop.org/docs/html/)) is the protocol between apps and the compositor on Linux desktops and many embedded devices; apps connect over a Unix socket. Each app renders into its own buffers (often dma-bufs), attaches one to its `wl_surface` (the protocol object for its window), and calls commit. The compositor combines all surfaces, ideally putting a buffer straight onto an overlay plane. A **frame callback** is a one-shot notice from the compositor meaning "now is a good time to draw your next frame": that's frame pacing.

Here is one frame of the tap example as messages between the pieces:

```mermaid
sequenceDiagram
    participant App
    participant Comp as Compositor
    participant KMS as Kernel (DRM/KMS)
    participant Disp as Display hardware
    Comp->>App: frame callback: draw now
    App->>App: render into buffer B (GPU)
    App->>Comp: attach buffer B + fence, commit
    Comp->>KMS: atomic commit: plane shows buffer B
    KMS->>KMS: wait for the fence to signal
    Disp->>KMS: vblank
    KMS->>Disp: flip to buffer B
    KMS->>Comp: flip done, buffer A is free again
```

*Figure 18.7: a buffer handed over with a fence. Nobody copies pixels, and the flip happens only at a vblank.*

**The input path in Linux.**

1. The touch controller raises an interrupt.
2. The kernel's touch driver reads the coordinates and reports them through **evdev**, the kernel's generic input-event interface. Each input device appears as a file `/dev/input/eventN`, and reading it returns small records like "X position = 512, Y position = 900, end of this report" ([input subsystem](https://docs.kernel.org/input/input.html)). `evtest` prints them live.
3. **libinput**, a user-space library the compositor uses, turns raw events into gestures and rejects accidental palm touches.
4. The compositor picks the window under the finger and sends the event to that app over Wayland.
5. The app renders; the compositor composes; KMS flips at the next vblank (Figure 18.7).

For latency work, trace points come from ftrace (the kernel's built-in tracer) and Perfetto (Android's system-wide tracing tool, which puts kernel and app events on one timeline); both are in Chapter 5. The "fast core" hint is **`uclamp`** (utilisation clamping): a setting on a thread or group that tells the CPU scheduler to treat it as needing at least a given level of CPU performance, so it runs on a big core at a high frequency even if it looks lightly loaded (section 6.10).

## 18.6 Boot integrity, keys and secure storage

### The concept

Two building blocks first. A **hash** (for example SHA-256) is a short fingerprint of some data: change one bit of the data and the hash changes completely, and nobody can construct different data with the same hash, because the function is designed so that the only way to find a match is blind trial, which for a 256-bit hash would take far longer than the age of the universe. A **digital signature** is made by the vendor with a **private key** it keeps secret; anyone holding the matching **public key** can check that the data was signed by the vendor and hasn't changed since. Making a signature needs the private key, but checking one needs only the public key, so the public key can be built into every device without letting anyone sign.

**Verified boot.**

- **What it is.** Each boot stage checks the next stage's signature before running it, and refuses if the check fails.
- **Why it exists.** Without it, malware that writes itself into the kernel or system files survives reboots and runs before any security software can stop it.
- **How it works, step by step.**
  1. The **boot ROM**, code burned into the chip at the factory that can't be changed, holds (a hash of) the vendor's public key. It's the **root of trust**: an attacker who controls the flash still can't change the ROM, so the very first check always runs, and everything after it is trusted only because this first check passed.
  2. The ROM loads the bootloader from flash, checks its signature, and runs it only if it's valid.
  3. The bootloader checks the kernel's signature the same way. Because the bootloader was itself verified, its check can be trusted: this is a **chain of trust**, each link vouched for by the one before.
  4. The system image is gigabytes. Reading and hashing all of it at boot would add seconds to every boot, and it would only prove the image was good at that moment, not when a block is read an hour later. So it's covered by a **hash tree**: every 4 KB data block has a hash; those hashes are packed into 4 KB blocks, which are hashed again; and so on up to a single **root hash**. Only the root hash is signed. A 32-byte SHA-256 hash means 4096 / 32 = 128 hashes fit in one block, so a 4 GB image (about 1 million blocks) needs 1,048,576 / 128 = 8,192 hash blocks, then 64, then 1: three levels. Each data block is checked when it's read, against the path of hashes up to the signed root. A tampered block fails its check at the moment it's used.
  5. If any check fails, the device stops, or, on devices with two copies of the system (**A/B slots**), boots the other, known-good copy.
- **Rollback protection.** An attacker could install an *old*, properly signed version with a known security hole. So each image carries a version number, and the device keeps a **rollback counter** in tamper-resistant storage. Images with a version below the counter are refused. The counter can only go up, because if software could lower it, the attacker would lower it first and then install the old image.

**Measured boot.**

- **What it is.** Each stage records a hash of the next stage in special hardware *before* running it. It blocks nothing.
- **Why it exists.** Verified boot is a yes/no gate inside the device. Measured boot produces evidence that someone else can check, later.
- **How it works.** The hardware has registers that can't be set to a value, only **extended**: new value = hash(old value + new measurement). So the final value depends on every measurement, in order. No software can rewind it to fake a clean history: the registers are cleared only by a hardware reset, which restarts the boot and re-measures from the beginning, and to steer the register to a chosen "clean" value an attacker would need to find an input with a chosen hash, which a hash function makes infeasible.
- **What it enables.** **Attestation**: the hardware signs the register values with a key that never leaves it, and a remote server checks them ("this device booted the official kernel"). Compromised software can't forge the report, because it can't get the signing key. **Sealing**: a secret is locked so the hardware releases it only when the registers hold the same values as when it was sealed. A disk key sealed to "official OS" can't be unlocked by a modified OS, because the modified OS hashes differently, so the registers end with different values.

See section 8.6 for more of the mechanics.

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

*Figure 18.8: verified boot is a gate at each arrow; measured boot is a log at each arrow that someone else checks later.*

**Keys.**

- **Where keys live.** Device keys are generated and kept inside hardware the main OS can't read: a **TEE** (an isolated mode of the CPU, such as Arm TrustZone, running a small trusted OS), a **secure element** (a separate tamper-resistant chip, like the one in a bank card), or a **TPM** (trusted platform module: a standard security chip on PCs and servers that holds keys and the measurement registers). The OS gets a handle and can ask "sign this" or "decrypt this", but never sees the key. Apple's Secure Enclave and Android's Keystore work this way. Why: if the OS is compromised, the attacker can use the key while they're on the device but can't copy it off.
- **Bind keys to the boot state and the rollback counter,** the same idea as sealing: the hardware refuses to use the key unless the device booted signed, current software, so an unlocked or downgraded OS can't use them.
- **Storage encryption keys should be hardware-wrapped.** Phones encrypt data with an **inline crypto engine**: hardware in the storage controller that encrypts data on its way to flash. Doing it there saves CPU time, since every byte written or read is encrypted anyway. The OS hands it the key only in **wrapped** form (encrypted with a key that only the hardware knows), so the raw key never appears in OS memory, where a kernel bug could leak it (section 17.5).
- **Give each service only its own secrets,** so an attacker who takes over one service gets that service's keys and no others.

**Least privilege in practice:** each service runs as its own user ID with its own security label (a MAC domain: mandatory access control, rules the service can't change; Chapter 8), behind a system-call filter, and almost nothing runs as root.

### In Linux

- **Verified boot:** **dm-verity** is the kernel's implementation of the hash tree: a device-mapper target (a virtual disk layered over a real one) that checks every block against the tree as it's read and fails the read if it doesn't match. The program reading gets an I/O error instead of tampered data, so modified code is never executed. On Android, the root hash comes from the signed `vbmeta` partition, which also holds the rollback index (sections 8.6 and 17.5).
- **Measured boot:** on PCs and servers, the TPM's extend-only registers are called **PCRs** (platform configuration registers). Devices without a TPM can use **DICE** (Device Identifier Composition Engine), a hardware scheme where each boot stage gets an identity key derived from the previous stage's secret and a hash of itself, so a changed stage gets a different identity. **IMA** (Integrity Measurement Architecture) is a kernel feature that extends measurement past boot: by policy, it hashes files such as programs when they're executed or opened and extends a TPM PCR with the hash.
- **Keys:** Android's **Keystore** is the system service apps use for keys; it's backed by **KeyMint**, the key-handling program that runs inside the TEE. Inside Linux itself, the kernel **keyring** is a kernel facility that holds keys the kernel needs, for example file-encryption keys for fscrypt (per-file encryption) or dm-crypt (whole-disk encryption), so they don't have to pass through user space on every use.
- **For VMs:** a VMM can give a guest a virtual TPM (for example swtpm, a software TPM emulator), so the guest's own boot can be measured and attested.

## 18.7 Observability beyond ftrace and perf

### The concept

Two kinds of evidence:

- **Tracing** records every event of interest ("frame started", "packet received") with a timestamp, into a buffer, and you read the timeline afterwards. It answers "what happened, in what order, and how long did each step take?". Cost: proportional to the number of events, because each one writes a record.
- **Sampling** interrupts each CPU periodically (say 1,000 times a second), records what it's running, and counts. It answers "where does the time go on average?". Cost: fixed by the sample rate, however busy the system is. But rare events are missed: at 1,000 samples a second, samples are 1 ms apart, so a 0.1 ms stall that happens once has only about a 0.1 / 1 = 10% chance of being sampled at all.

On a device the hard part is putting app, service and kernel events on **one timeline** with one clock, so you can see that the dropped frame came from the render thread waiting in the kernel for a page of memory to be read from flash (a page fault; Chapter 1). Without one clock, events from different sources can't be put in order.

**Regression detection.** A regression is a build that's worse than the last one. Run the same workload on each build on real hardware, keep the full distribution (not only the mean: users notice the worst frames, not the average one, so a slower 99th percentile is a jank regression even if the average is unchanged), and alert on significant changes in latency, memory, power and boot time. The posting asks for "automated regression detection" and "energy regression prevention", so describe the gate, not only the tools.

### In Linux

The OS posting lists **LTTng** and **SystemTap** next to ftrace, perf and eBPF (Chapter 5 explains those three). Know what each is for:

- **LTTng** (Linux Trace Toolkit: next generation) records kernel and user-space events into per-CPU ring buffers with very low overhead, for long captures you analyse afterwards (with a viewer such as Trace Compass), with both kinds of events on one timeline.
- **SystemTap** compiles a script into a kernel module that attaches to probe points. It's powerful but heavy: every script has to be compiled for the exact running kernel. **eBPF** (small verified programs the kernel runs at hook points, used through tools like `bpftrace`) now does most of the same jobs more safely, because the kernel checks the program before running it.

## Self-test

1. What three things must the first user-space process do, and why each?
   <details><summary>Answer</summary>Never exit (if PID 1 dies the kernel panics); reap orphaned processes it inherits (or zombies use up PIDs); start, restart and stop services by policy.</details>
2. What is a zombie process, and how does it differ from an orphan?
   <details><summary>Answer</summary>A zombie has exited but its parent hasn't collected its exit status with <code>wait()</code>, so its process-table entry remains. An orphan is still running but its parent died; it is re-parented to init.</details>
3. Why isn't "the process started" good enough as readiness?
   <details><summary>Answer</summary>A process can exist before it can serve (loading, opening sockets), so dependents' first requests fail. The service signals readiness explicitly; in systemd, <code>Type=notify</code> and <code>sd_notify("READY=1")</code>.</details>
4. A service crashes every 2 seconds at boot. What stops it from draining the battery?
   <details><summary>Answer</summary>A restart limit: after N starts in a window it stays failed and escalates. In systemd, <code>StartLimitIntervalSec=</code> and <code>StartLimitBurst=</code> (defaults: 5 in 10 s), with <code>OnFailure=</code>.</details>
5. What two things should OS-level IPC give you that plain messages can't?
   <details><summary>Answer</summary>Kernel-verified caller identity, and handle passing (sending an open file, socket or memory region, which acts as a capability).</details>
6. Why is "pass the open file, not its path" safer?
   <details><summary>Answer</summary>A path can be swapped between the permission check and the open (a time-of-check-to-time-of-use race). An open handle refers to exactly one object, and holding it is the permission.</details>
7. How does a Unix-socket server learn who's calling, safely?
   <details><summary>Answer</summary>From the kernel: <code>SO_PEERCRED</code> (PID, UID, GID recorded at connect time), or <code>SO_PEERPIDFD</code> to get a pidfd that can't be fooled by PID reuse. Never from the message body.</details>
8. Why seal a memfd before sharing it?
   <details><summary>Answer</summary>So the peer can't truncate it (your next access past the end would raise <code>SIGBUS</code>) or change it while you're reading it.</details>
9. Walk a native crash from signal to a symbolicated stack.
   <details><summary>Answer</summary>Signal → a crash helper outside the process takes over (a <code>core_pattern</code> pipe on a Linux distribution; <code>crash_dump</code> on Android) → minidump with registers, stacks and build IDs → scrub and upload later → the server finds the unstripped binary by build ID, unwinds and symbolicates → grouped by signature.</details>
10. Which clock for a 30-second network timeout, and which for "has the user been away 24 hours, including sleep"? Why not wall time?
    <details><summary>Answer</summary><code>CLOCK_MONOTONIC</code>; <code>CLOCK_BOOTTIME</code>. Wall time (<code>CLOCK_REALTIME</code>) can be stepped by NTP or the user, so the timeout would fire early or hang.</details>
11. What is vblank, and why are buffers switched only then?
    <details><summary>Answer</summary>The gap between two scanouts of the screen. Switching mid-scanout shows parts of two images (tearing).</details>
12. What does a compositor do, and what is direct scanout?
    <details><summary>Answer</summary>It combines all windows into the displayed frame and routes input. Direct scanout puts an app's buffer straight onto a hardware plane, skipping the composition copy: less latency and power.</details>
13. Name the KMS objects from buffer to panel, and say what an atomic commit guarantees.
    <details><summary>Answer</summary>Framebuffer → plane → CRTC → encoder → connector. All changes apply together at a vblank or none do, and the commit can be tested without applying it.</details>
14. Why do fences matter for latency?
    <details><summary>Answer</summary>GPU work finishes asynchronously. A fence lets the display wait for exactly the work it needs, without the CPU blocking or guessing.</details>
15. Where does input latency come from, and how would you measure it?
    <details><summary>Answer</summary>Touch scan, driver, dispatch, wait for the app's next frame, render, composition, wait for vblank, scanout. Measure end to end with a high-speed camera, then attribute with trace points.</details>
16. Verified vs measured boot in one sentence each.
    <details><summary>Answer</summary>Verified boot refuses to run code whose signature doesn't check. Measured boot records hashes of what ran in extend-only registers, so it can be attested and secrets sealed to it.</details>
17. Where should the disk-encryption key live?
    <details><summary>Answer</summary>In hardware, wrapped, used by the inline crypto engine; never in OS memory in raw form.</details>
18. Tracing or sampling for "why did this one frame drop?"
    <details><summary>Answer</summary>Tracing: you need the exact sequence and timing of events around that frame, which sampling would likely miss.</details>
