# Chapter 8: Security and isolation

> **Why it matters:** the OS Engineer posting requires OS security fundamentals (isolation, privilege separation, secure IPC) and prefers SELinux, seccomp, cgroups and secure boot; it also asks you to design sandboxing and secure storage. Expect it in the systems-design round ("sandbox an agent that runs untrusted code") and as follow-ups in kernel deep-dives ("how would an attacker abuse this ioctl?").

## At a glance

**The concepts (any OS):**

- **Threat model first.** Name the attacker (malicious content, malicious app, network, physical thief) and assume the process that parses untrusted input *will* be compromised. Then decide what it can reach afterwards.
- **Least privilege and privilege separation:** split a program so the part touching untrusted data has almost no rights, and the part with rights is small and checks every request. Browsers, phones and well-built VMMs are all designed this way.
- **The kernel is the reference monitor.** Every access a process makes goes through it, so it must check every access, be tamper-proof, and be small enough to trust. One kernel bug therefore breaks every isolation built on top of it.
- **Four questions an OS sandbox answers:** what a process can **see** (a private view of names), how much it can **use** (resource quotas), which kernel entry points it can **call** (a system-call filter), and which objects it may **touch** (access control).
- **Two kinds of access control.** **Discretionary** (DAC): an object's owner sets its permissions, and an all-powerful superuser bypasses them. **Mandatory** (MAC): a system-wide policy that no process, not even the superuser, can change or bypass.
- **Handles are capabilities.** An open handle to one object is unforgeable proof of permission. Secure IPC takes the caller's identity from the kernel and passes handles, never names to re-check.
- **Chain of trust at boot.** **Verified boot** refuses to run anything unsigned, from a key fixed in hardware up to every block of the system image. **Measured boot** records what ran so a server can check it later. **Rollback protection** stops a validly signed but older, vulnerable image.
- **Exploit mitigations each break one step** of an attack: hide where the kernel is, stop the kernel from running or reading user memory, protect return addresses and function pointers.
- **A process sandbox shares the kernel; a VM doesn't.** One kernel bug escapes every process-level control at once. A VM boundary survives it, which is why the riskiest code runs in a VM.

**In Linux:**

- The four questions map to **namespaces** (see), **cgroups** (use), **seccomp** (call), and file modes + **capabilities** + **SELinux** (touch).
- Root is split into ~40 **capabilities**; `CAP_SYS_ADMIN` is nearly root. A seccomp filter sees only raw syscall numbers and arguments, so it must check the architecture first.
- **dm-verity** verifies the system image block by block against a signed hash tree. Secure IPC uses `SO_PEERCRED` (kernel-supplied caller identity) and `SCM_RIGHTS` (passing open file descriptors).

```mermaid
flowchart LR
  P["Sandboxed process<br/>asks to open /data/x"] --> S{"System-call filter:<br/>may it call open at all?"}
  S -- no --> K1["Error or killed"]
  S -- yes --> N["Private view:<br/>which /data does this<br/>process even see?"]
  N --> D{"DAC: owner and mode bits<br/>(or a privilege override)"}
  D -- no --> K2["Permission denied"]
  D -- yes --> L{"MAC policy:<br/>may this kind of process<br/>open this kind of file?"}
  L -- no --> K3["Denied + audit log"]
  L -- yes --> C["Quota: charge the<br/>memory / I/O it uses"]
  C --> O["File opened"]
```
*Figure 8.1: one request passes several independent gates. Each covers a different failure, so one mistake isn't fatal. In Linux the gates are seccomp, namespaces, DAC, SELinux and cgroups.*

## 8.1 Threat model on a device

### The concept

A **threat model** says who the attacker is, what they control, and what they want. Name it before naming any mechanism; the interviewer is listening for that order.

| Attacker | Example on an AI device | Main defences |
| --- | --- | --- |
| Malicious content | A web page or document that hijacks the agent or exploits a media parser | Sandbox the parser, least privilege, memory-safe code |
| Malicious or buggy app | Code that tries to read other apps' data or open the mic | Per-app identity, mandatory access control, a permission broker |
| Network attacker | Tampered update or traffic | Signed updates, TLS, rollback protection |
| Physical attacker | Lost or stolen device; probes the flash | Verified boot, encrypted storage, keys in hardware |

**The design stance:** assume compromise. If the process that decodes an image is exploited, what can it then open, call or talk to? Make that answer "almost nothing".

**Privilege separation** turns that stance into an architecture. Split the program into a small **privileged** part (a *broker*) and a large **unprivileged** part that handles untrusted data. The unprivileged part asks the broker over IPC for anything sensitive, and the broker checks each request. Chrome's renderer processes, Android's per-app sandboxes and iOS's app sandbox all follow this shape.

**The reference monitor.** Classic OS security names three properties for whatever enforces access: it is **always invoked** (no path around it), **tamper-proof** (the thing it guards can't modify it), and **small enough to verify**. For processes, the kernel plays this role. That's the root reason a kernel exploit is game over for every process-level sandbox (8.8).

### In Linux

There's no single "sandbox" feature. You compose one from independent mechanisms, one per question in Figure 8.1, and each of the next sections covers one of them.

**As a VMM engineer:** you already work in this model. The guest is the untrusted input; the VMM's device emulation is the parser. crosvm runs each virtio device in its own sandboxed process, and Firecracker's *jailer* wraps each VMM in namespaces, a cgroup, a chroot and a seccomp filter. This chapter is that toolbox, applied to apps and agents on a device.

## 8.2 Identity: users, permissions and capabilities

### The concept

Access control decides whether a **subject** (a process acting for some identity) may perform an operation on an **object** (a file, device, socket). Picture a matrix: subjects as rows, objects as columns, allowed operations in each cell. Real systems store it one of two ways:

- **Access control lists (ACLs)** store a column with each object: "this file may be read by users A and B." The check happens when you open by name.
- **Capabilities** store a row with each subject: an unforgeable token that names one object and the rights on it. Holding it *is* the permission. An open file handle is a capability: once you hold it, nobody rechecks your identity on each read.

**Discretionary access control (DAC)** is the familiar model: every file has an owner, and the owner sets who may read or write it. Most OSes also have a **superuser** who bypasses DAC entirely. That's too much power in one identity, so modern OSes split it into separate **privileges** (Windows: privileges such as "debug programs" in a process's access token; Linux: capabilities, below). A process should hold only the privileges its job needs, and drop them as early as possible.

Phones use identity in a way desktops don't: **each app gets its own user identity**, so ordinary file permissions already keep apps out of each other's data.

### In Linux

- Every task carries a `struct cred` (a task's security identity: its user and group IDs, capability sets and SELinux label). Every security check reads it.
- DAC is the classic Unix owner UID, group and `rwx` bits. Android assigns each app its own UID.
- **Root** (UID 0) bypasses DAC, but Linux splits root into about 40 **capabilities**: `CAP_NET_ADMIN` (configure networking), `CAP_SYS_PTRACE` (debug other processes), `CAP_SYS_ADMIN` (a grab-bag so large it's nearly root). The kernel checks one with `capable()` (asks "does the current task hold capability X?").
- A process has several capability sets. The two that matter: **effective** (what's checked right now) and **bounding** (a ceiling that no later `exec` can exceed).
- **`no_new_privs`** (set with `prctl(PR_SET_NO_NEW_PRIVS)`, a one-way flag inherited by children) guarantees that `exec` can never grant more privilege, so setuid binaries can't escalate. Sandboxes set it first.

**Interview angle:** "Your daemon needs to bind port 80 and nothing else." Don't run it as root; run it as its own UID with only `CAP_NET_BIND_SERVICE`, `no_new_privs`, and an otherwise empty bounding set.

## 8.3 Private views and resource limits: what you see, what you use

### The concept

Two separate isolation problems:

- **What a process can see.** The OS has global name tables: process IDs, the filesystem tree, network interfaces, hostnames. Give a process its **own private copy of a name table** and it can't even name things outside it, let alone attack them. FreeBSD jails, Solaris zones and Windows silos do this; it's the basis of every container.
- **What a process can use.** Group processes and give the group **quotas** for memory, CPU, process count and I/O, plus accounting so you know who used what. Without quotas, a runaway task starves the UI or triggers a device-wide out-of-memory kill. Windows calls these job objects.

Neither one restricts *which kernel code* the process can reach; that's 8.4.

### In Linux

A **namespace** gives a process its own view of one kind of global resource. You create them with `clone()` or `unshare()` using `CLONE_NEW*` flags, and join one with `setns()`.

| Namespace | Isolates | Example inside a sandbox |
| --- | --- | --- |
| Mount | The filesystem tree | Read-only system image, private `/tmp` |
| PID | Process IDs | The sandbox's init is PID 1; it can't see or signal host processes |
| Network | Interfaces, routes, ports, firewall | Only loopback: no network at all |
| User | UID/GID numbers and capabilities | Root inside = an unprivileged UID outside |
| IPC | System V IPC, POSIX message queues | No shared memory with the host by name |
| UTS | Hostname | Cosmetic |
| Cgroup | Which part of the cgroup tree is visible | Can't see host cgroups |
| Time | Offsets for the monotonic and boot clocks | Mostly for checkpoint/restore |

A **cgroup** (control group) is a node in one tree under `/sys/fs/cgroup` (cgroup v2). Every process belongs to exactly one node, and controllers limit what the node's processes consume together:

`memory.max`/`memory.high` (section 1.9), `cpu.max`/`cpu.weight` (section 6.10), plus `pids.max` (fork-bomb limit), `io.max` (I/O bandwidth) and `cgroup.freeze` (stop every task in the group).

```mermaid
flowchart TB
  subgraph HOST["One host kernel"]
    direction LR
    subgraph NS["Sandbox's namespaces (what it SEES)"]
      direction TB
      P1["PID ns: sandbox init = PID 1<br/>(host sees PID 4242)"]
      M1["Mount ns: read-only /system,<br/>private tmpfs /tmp"]
      N1["Net ns: loopback only"]
      U1["User ns: UID 0 inside =<br/>UID 100000 outside"]
    end
    subgraph CG["cgroup v2 tree (what it may USE)"]
      direction TB
      R["/sys/fs/cgroup"] --> SYS["system.slice<br/>(daemons)"]
      R --> APPS["apps"]
      APPS --> FG["foreground<br/>cpu.weight=1000"]
      APPS --> SBX["agent-sandbox<br/>memory.max=512M<br/>pids.max=64<br/>cpu.max=50000 100000"]
    end
  end
```
*Figure 8.2: namespaces change what a process can see; cgroups cap what it can consume. Both are just attributes of tasks in the same kernel.*

**User namespaces** deserve a warning. They let an *unprivileged* process become "root" inside its own namespace, holding capabilities over resources that namespace owns. That makes rootless containers possible, but it also exposes large amounts of kernel code (network configuration, filesystem mounting) to unprivileged users, and it has been a steady source of exploitable kernel bugs. A device usually lets only the system's sandbox launcher create them.

**Interview angle:** "Namespaces, cgroups, seccomp in one word each?" See, use, call.

## 8.4 System-call filtering: which kernel entry points exist

### The concept

The system-call interface is the kernel's **attack surface**: every call a process can make is kernel code an attacker can feed crafted input. A parser process needs a dozen calls, not hundreds. So the OS lets a process install a **filter** that is checked at every system-call entry and allows, denies or kills based on the call number and its argument values.

Two properties of any such filter:

- **It sees register values, not memory.** It can compare an argument to a constant, but can't read a path string behind a pointer. That's a limitation, and also why the check can't be fooled by memory changing after it ran (a *time-of-check/time-of-use*, or TOCTOU, race).
- **It's one-way.** A process can tighten its own filter but never loosen it, and children inherit it.

Other OSes: OpenBSD's `pledge()` declares coarse groups of allowed calls; macOS and iOS apply sandbox profiles in the kernel; Windows can block a process from the whole graphics system-call table.

### In Linux

**seccomp-bpf** is the filter. It's a small classic-BPF program the kernel runs at the start of every system call the process makes ([docs](https://docs.kernel.org/userspace-api/seccomp_filter.html)).

- **Input:** `struct seccomp_data` (the filter's only input: syscall number, architecture, instruction pointer and the six raw argument values).
- **Output: an action**, highest precedence first: kill process, kill thread, trap (`SIGSYS`), return an errno, notify a supervisor, trace, log, allow. If several filters are stacked, the strictest answer wins.
- **Installing one** requires `no_new_privs` (or `CAP_SYS_ADMIN`), so a filter can't be used to confuse a setuid program.

```mermaid
flowchart LR
  E["System call entry"] --> A{"arch == native ABI?"}
  A -- no --> K["KILL_PROCESS"]
  A -- yes --> X{"x86-64 only:<br/>nr has x32 bit 0x40000000?"}
  X -- yes --> K
  X -- no --> L{"nr in the allow-list?"}
  L -- yes --> AL["ALLOW: kernel runs the call"]
  L -- "needs a decision" --> U["USER_NOTIF: supervisor<br/>decides or acts on its behalf"]
  L -- no --> D["ERRNO(EPERM) or KILL"]
```
*Figure 8.3: a filter is a decision tree on the syscall number. The architecture checks come first because the same number means different calls under different ABIs.*

**The pitfall.** Syscall numbers are per-ABI: on x86-64, number 2 is `open`, but a 32-bit call with number 2 is `fork`. A filter must check `arch` before trusting `nr`. x86-64 has a second trap: **x32** system calls report the same `AUDIT_ARCH_X86_64` but set bit 30 of `nr`, so a deny-list that only compares `nr` can be bypassed with `nr | 0x40000000`. Deny-lists must check the architecture *and* the x32 bit; allow-lists are safer anyway.

This demo denies `mkdirat()` with `EPERM`, kills foreign ABIs and x32 calls, and checks that the x32 alias really dies.

File: [`code/c/seccomp_filter.c`](../code/c/seccomp_filter.c)

```c
struct sock_filter filter[] = {
	/* 1. Kill on a foreign ABI: syscall numbers differ per arch. */
	BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
	BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
	/* 2. Dispatch on the syscall number. */
	BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
	/* x86-64 only: kill x32 calls (bit 30 set), or nr | 0x40000000 skips the rule below */
	BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1),
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
	BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_mkdirat, 0, 1),
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
};
struct sock_fprog prog = { .len = ARRAY_SIZE(filter), .filter = filter };

prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);        /* required unless CAP_SYS_ADMIN */
syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog);
/* now: mkdirat() fails with EPERM, getpid() works, x32 mkdirat dies with SIGSYS */
```

The full file also builds on arm64 and tests that the x32 alias really dies. A real sandbox inverts the logic: allow a short list and kill on everything else. In practice you'd write it with **libseccomp**, or as config (`SystemCallFilter=` in systemd, Chapter 18), not raw BPF.

**`SECCOMP_RET_USER_NOTIF`** (the "notify a supervisor" action) forwards the call to a supervisor process, which can perform it on the sandbox's behalf; container managers use it to emulate `mount`. If the supervisor reads arguments from the sandbox's memory, it's back in TOCTOU territory: the sandbox can change the memory after the check.

## 8.5 Mandatory access control

### The concept

**Mandatory access control (MAC)** is a policy set by the system that no process can change, even the superuser. It exists because DAC fails in exactly the case you care about: a compromised privileged daemon can do anything its identity can, and the superuser can do everything.

The common form is **type enforcement**:

1. **Every subject and object gets a label**, such as `media_parser` for a process or `user_photos` for a set of files. A process's label is its **domain**.
2. **Policy is an allow-list** of (domain, object type, operation) rules. Anything not listed is denied, for every user including the superuser.
3. **Domains change only at program start**, through rules saying "when this domain runs that program, the new process gets this domain."
4. **The checks sit inside the kernel**, at every security-relevant operation, so they're always invoked (the reference monitor of 8.1).

Other OSes: iOS and macOS confine every app with a kernel sandbox profile; Windows marks processes and objects with **integrity levels** so a low-integrity process (a browser tab) can't write to higher-integrity objects.

### In Linux

MAC plugs in through **LSMs** (Linux Security Modules): hooks at every security-relevant point in the kernel, such as `security_file_open()` (the LSM hook called when any file is opened), where a module can say no. Android and most consumer devices use **SELinux**:

- Labels look like `u:r:untrusted_app:s0:c512,c768`; the part that matters most is the **type** (`untrusted_app`).
- Domain transitions happen on `exec`: when `init` executes a file labelled `sensord_exec`, the new process enters domain `sensord`.
- **`neverallow` rules** are compile-time assertions ("no app domain may ever write to `/system`"); a policy that violates one doesn't build.
- **Enforcing vs. permissive:** permissive mode logs denials without blocking. It's for developing policy, never for shipping.

Policy for a sensor daemon, in Android's policy language (the macros expand to type and allow rules):

```text
type sensord, domain;
type sensord_exec, exec_type, file_type;
init_daemon_domain(sensord)          # init runs sensord_exec -> process gets domain sensord

allow sensord sensor_device:chr_file { open read ioctl };
allowxperm sensord sensor_device:chr_file ioctl { 0x7301 0x7302 };   # only these ioctl commands
```

A denial in the log:

```text
avc: denied { read } for pid=1234 comm="sensord" name="calib" scontext=u:r:sensord:s0 tcontext=u:object_r:sysfs:s0 tclass=file permissive=0
```

Read it as: domain `sensord` tried `read` on a `file` of type `sysfs` and was blocked. Fix it by labelling that sysfs file with its own type and allowing only that, never by allowing all of `sysfs`.

**How the layers fit:** seccomp decides which system calls exist; SELinux decides which objects those calls may touch, down to individual ioctl commands. Android apps get both, plus a per-app UID and per-app categories (the `c512,c768` part) that keep apps out of each other's files even within the same domain.

Other LSMs you may be asked about: **AppArmor** (path-based profiles, Ubuntu), **Landlock** (an unprivileged process restricts its own file and network access, no admin policy needed), **Yama** (restricts `ptrace` to a process's descendants), **lockdown** (stops even root from modifying the running kernel: no `/dev/mem`, no unsigned modules).

## 8.6 Verified boot, integrity of the system image, and measured boot

### The concept

Every protection above assumes the OS itself is genuine. Boot security establishes that.

- **Chain of trust.** Each boot stage checks a cryptographic signature on the next before running it. The first stage is a **root of trust**: code in ROM that can't be changed, trusting a public-key hash burned into **one-time-programmable fuses**. If a check fails, the device refuses that image or boots a recovery copy.
- **Integrity of a large image.** The system image is gigabytes, too big to hash at every boot. Use a **hash tree** (Merkle tree): hash every block, hash the hashes, up to one root hash, and sign only the root. Then check each block lazily, when it's read.
- **Rollback protection.** An old image is still validly signed, and it has known bugs. Each image carries a version; the device stores a minimum allowed version in tamper-resistant storage and refuses anything lower.
- **Measured boot** answers a different question. Instead of refusing, each stage **records** a hash of the next stage in hardware that can only be appended to. The device can later prove what ran (**attestation**), and secrets can be **sealed** so they unlock only for that exact boot state.
- **Writable user data** can't be signed because it changes, so it's **encrypted** instead, with keys held in secure hardware.

![Figure 8.4: verified boot chain](../figures/fig-8-1-verified-boot.png)
*Figure 8.4: integrity is checked link by link. User data is the one stage protected by encryption instead of a signature, because it changes.*

**One-line contrast:** verified boot *prevents* running bad code; measured boot *proves* what code ran. Devices use both. iPhones, Android phones and Chromebooks all ship verified boot rooted in ROM.

### In Linux

**dm-verity** (a device-mapper target that verifies each block of a read-only device against a hash tree) extends the chain past the kernel to every block of the system image ([docs](https://docs.kernel.org/admin-guide/device-mapper/verity.html)):

1. At build time, hash every 4 KB data block (SHA-256, 32 bytes each). Pack 128 hashes into each 4 KB hash block, then hash those, and so on up to one **root hash**.
2. The root hash is signed as part of the boot image metadata (on Android, in `vbmeta`) and handed to the kernel, which is already trusted.
3. On each read, the kernel hashes the data block and checks it against its parent hash block, which is itself checked up to the root. Verified hash blocks are cached, so most reads cost one hash.
4. A mismatch fails the read with an I/O error, or restarts the device, depending on the configured mode.

![Figure 8.5: dm-verity hash tree](../figures/fig-8-5-dm-verity-tree.svg)
*Figure 8.5: a 4 GB image has a hash tree of about 32 MB (0.8%). Changing any data byte changes a leaf hash, which no longer matches its signed ancestors.*

- dm-verity gives **integrity, not secrecy**, and only for read-only data. That's why the system image is read-only and updates replace it whole (section 12.1).
- Optional **forward error correction** repairs a few corrupted flash blocks instead of failing the read.
- **Rollback index:** Android's bootloader stores the minimum in fuses or an RPMB partition (a replay-protected area of flash only the secure world can write). Raise it only after a new image has booted successfully (section 12.1).
- **Measured boot:** on PCs and servers the record goes into a TPM's *Platform Configuration Registers* with an "extend" operation: `PCR_new = SHA256(PCR_old || hash(next stage))`. Devices without a TPM use **DICE**, where each stage derives the next stage's secret from its own secret and the next stage's hash.
- **User data:** `fscrypt` (per-directory keys, so each user's files unlock only with their credential) or `dm-crypt` (a whole partition). Keys live in a TEE (TrustZone) or secure element, bound to the verified boot state and the user's credential, with hardware-enforced limits on guesses. Chapters 17 and 18 cover storage encryption and key handling.

## 8.7 Exploit mitigations in the kernel

### The concept

To pick mitigations, know what a kernel exploit does. Each mitigation breaks one step; none removes the bug.

```mermaid
flowchart LR
  B["1. Bug<br/>use-after-free,<br/>overflow"] --> I["2. Find the kernel<br/>leak an address"]
  I --> C["3. Corrupt memory<br/>function pointer,<br/>return address, creds"]
  C --> H["4. Hijack<br/>run attacker's choice<br/>of code or data"]
  H --> E["5. Escalate<br/>root, then escape<br/>the sandbox"]
  B -.- M1["Memory-safe code,<br/>fuzzing, sanitizers,<br/>memory tagging"]
  I -.- M2["Randomised layout,<br/>hide kernel pointers"]
  C -.- M3["Stack canaries,<br/>checked user copies,<br/>heap hardening"]
  H -.- M4["No exec/access of user<br/>memory, CFI, signed<br/>return addresses"]
  E -.- M5["Syscall filter, MAC,<br/>VM boundary"]
```
*Figure 8.6: each mitigation breaks one step. Attackers who can't hijack control flow switch to data-only attacks (e.g. overwrite their own credentials), which is why steps 1 and 5 still matter.*

The generic ideas, all of which Windows, macOS and Linux kernels use in some form:

- **Randomise the layout** so the attacker doesn't know where kernel code and data are. One leaked pointer defeats it, so also hide kernel addresses from logs and `/proc`-style interfaces.
- **Code is read-only, data is non-executable,** so injected bytes can't run.
- **The kernel can't execute or casually read user memory.** The CPU faults if it tries, except inside the few routines that copy to and from user buffers on purpose.
- **Protect return addresses** with a random canary checked before return, a shadow copy of the return stack, or a cryptographic signature on the pointer.
- **Control-flow integrity (CFI)** checks every indirect call lands on a function of the expected type.
- **Shrink the attack surface,** because the cheapest bug to defend against is unreachable code.

### In Linux

| Mitigation | Stops the attacker from... | x86-64 | arm64 |
| --- | --- | --- | --- |
| KASLR | Knowing where kernel code and data are | `CONFIG_RANDOMIZE_BASE` | Same; needs a random seed from the bootloader |
| Non-executable data, read-only code | Writing shellcode into kernel memory and running it | NX | XN/PXN |
| Supervisor-mode execution prevention | Making the kernel jump into code in user memory | SMEP | PXN on all user pages |
| Supervisor-mode access prevention | Making the kernel read fake structures from user memory | SMAP | PAN |
| Stack protector | Overwriting a return address with a stack overflow | `CONFIG_STACKPROTECTOR_STRONG` | Same |
| Backward-edge CFI | Overwriting return addresses (ROP) | none in the kernel (shadow stacks cover user space) | PAC, `CONFIG_SHADOW_CALL_STACK` |
| Forward-edge CFI | Pointing a function pointer at arbitrary code | kCFI, IBT | kCFI (`CONFIG_CFI_CLANG`), BTI |
| Hardened usercopy | Over-copying a heap object to or from user space | `CONFIG_HARDENED_USERCOPY` | Same |
| Memory tagging | Using freed or out-of-bounds memory at all | none | MTE |

- **KASLR** (kernel address space layout randomisation) loads the kernel at a random address each boot. Pair it with `kptr_restrict` (hides kernel addresses in `/proc` and logs) and `dmesg_restrict`.
- **SMEP/SMAP and PXN/PAN** make the CPU fault if kernel code executes, or reads/writes, user memory. The kernel legitimately touches user memory only inside `copy_from_user()` and `copy_to_user()` (the only sanctioned way to read or write a user pointer; they check the address range and handle faults), which open access briefly and close it again.
- **kCFI** compares a type hash stored before the target function with the one the caller expects. **PAC** (Arm pointer authentication) signs return addresses with a secret key. **BTI** makes indirect branches fault unless they land on a marked "landing pad" instruction.
- **What ships on phones (2025–26).** Android's GKI arm64 kernel builds in kCFI (`CONFIG_CFI_CLANG`), the shadow call stack, hardened usercopy, KFENCE and hardware-tag KASAN; pointer authentication is on by default on CPUs that have it. **MTE** is supported from Pixel 8 (Tensor G3) on, but off by default: a developer option, and turned on by Android 16's opt-in **Advanced Protection** mode. Apple went further: on iPhone 17 / A19, **Memory Integrity Enforcement** runs Enhanced MTE in synchronous mode, always on, for the kernel and over 70 user-space processes, together with type-segregated allocators ([Apple](https://security.apple.com/blog/memory-integrity-enforcement/)). The trade-off to state: synchronous tag checks catch the bad access at the faulting instruction (exploit-proof) but cost more; asynchronous mode is cheaper but reports later, which is fine for finding bugs and weaker against exploits.
- **Hardened usercopy** makes `copy_*_user` check that the kernel buffer lies entirely inside one heap object (or the current stack frame), turning a wrong length into a clean failure instead of an overflow or leak.
- **Attack-surface knobs:** build out unused drivers and filesystems, don't ship debugfs, disable unprivileged BPF and unprivileged `userfaultfd`, restrict user namespaces and io_uring (section 3.5), require signed modules, and enable lockdown.
- **`mseal()`** (6.10) lets a process seal a mapping so it can't later be unmapped, remapped or have its protections changed, which stops an attacker from making read-only code or data writable. It was added by Google with Chrome's JIT in mind. Nice to know.

**Interview angle:** "KASLR is on; are we safe?" No: one info leak defeats it. It raises the cost of exploitation; it doesn't remove bugs. Defence in depth means attack-surface reduction, memory-safety tooling (KASAN, fuzzing, Rust for new drivers, Chapter 10) and a sandbox that limits the damage.

## 8.8 Designing a sandbox for an app or an untrusted agent workload

### The concept

Prompt: "An on-device agent downloads and runs code (a script, a tool, a plugin). Sandbox it." Layer controls so each covers a different failure, then route everything sensitive through a broker:

1. **Identity.** A fresh identity and its own MAC domain per sandbox instance, so both DAC and MAC separate it from apps and from other sandboxes.
2. **View.** A private view of files, processes and network: read-only system files, private scratch space, no network by default.
3. **Kernel entry points.** No privileges, and a system-call allow-list sized to what the runtime actually uses.
4. **Resources.** Quotas on memory, CPU and process count, so a runaway task can't starve the UI.
5. **A broker for everything privileged.** Opening a user file, a network request, the microphone: the sandbox asks a broker over IPC; the broker checks policy and user consent, then passes back a handle for exactly that one resource. Section 12.5 designs the broker; section 18.2 covers the IPC.
6. **Escalate to a VM for the riskiest work.** A lightweight VM costs tens of megabytes and a slower start, and buys a boundary that survives a kernel exploit.

```mermaid
flowchart LR
  subgraph SBX["Sandbox: own identity + MAC domain"]
    A["Agent code<br/>(untrusted)"]
  end
  A -- "allowed syscalls only" --> KER["Kernel"]
  A -- "request over IPC" --> BR["Broker<br/>(small, trusted)"]
  BR -- "who is calling?<br/>(answer from kernel)" --> KER
  BR -- "ask user if needed" --> UI["Consent UI"]
  BR -- "returns a handle for<br/>one file / stream" --> A
  CG["Quotas:<br/>memory, CPU, processes"] -.-> SBX
```
*Figure 8.7: the sandbox can do little by itself; everything sensitive goes through a broker that checks who is asking and hands back a narrowly scoped handle.*

**Secure IPC rules.** The broker learns its caller's identity from the kernel, never from what the message claims, and parses every field as hostile input. It hands back **handles as capabilities**: an open handle grants exactly that object with no name to re-resolve, so there's no TOCTOU race between the check and the use.

**Process sandbox or VM?**

|  | Process sandbox | Virtual machine |
| --- | --- | --- |
| Shared with the host | The whole kernel | A small hypervisor and a few virtual devices |
| Attack surface | The allowed system calls | Hypercalls and device emulation |
| Memory overhead | Small | A guest kernel plus its page cache |
| Start time | Milliseconds | Longer; depends on guest boot |
| Survives a kernel exploit | No | Yes |

### In Linux

The six steps become:

1. A fresh UID and SELinux domain.
2. New mount, PID, network and IPC namespaces; a private tmpfs.
3. `no_new_privs`, all capabilities dropped, a seccomp allow-list recorded in testing (`strace -c` or the seccomp log action). `ptrace`, `bpf`, `mount`, `keyctl` and `userfaultfd` are out.
4. A cgroup with `memory.max`, `pids.max` and `cpu.max`.
5. A broker on a Unix socket or Binder. It reads the caller's identity with `SO_PEERCRED` (UID, GID and PID of the peer at connect time, recorded by the kernel; `SO_PEERPIDFD` avoids PID reuse), or from the caller UID and SELinux context Binder attaches to every call. It passes open file descriptors back with `SCM_RIGHTS` (a `sendmsg()` control message that copies fds into the receiver).
6. On Android, a protected VM under pKVM for the riskiest code.

You've seen fds-as-capabilities in KVM: the VM and vCPU file descriptors *are* the permission to drive that VM.

**As a VMM engineer, say it like this:** "A process sandbox is only as strong as the host kernel's syscall surface; a VM moves the boundary to the hypervisor and a handful of virtio devices, which I've spent years hardening from the VMM side. I'd use a process sandbox by default for latency and memory, and a VM for code we didn't write."

## Self-test

1. What three properties must a reference monitor have, and why does that make kernel bugs so serious?
   <details><summary>Answer</summary>Always invoked, tamper-proof, small enough to verify. The kernel is the reference monitor for every process, so a kernel exploit bypasses every process-level control at once.</details>
2. DAC vs MAC in one sentence each?
   <details><summary>Answer</summary>DAC: the object's owner sets permissions, and the superuser bypasses them. MAC: a system-wide policy nobody, including the superuser, can change or bypass.</details>
3. ACL vs capability?
   <details><summary>Answer</summary>An ACL is stored with the object and checked against the caller's identity at open time. A capability is an unforgeable token held by the subject; holding it is the permission (an open file handle is one).</details>
4. Namespaces, cgroups, seccomp, SELinux: one phrase each?
   <details><summary>Answer</summary>What it can see; how much it can use; which syscalls it can make; which objects it may touch.</details>
5. Why must a seccomp filter check the architecture, and what's the extra check on x86-64?
   <details><summary>Answer</summary>Syscall numbers differ per ABI, so a filter for one ABI is bypassed through another. On x86-64, x32 calls report `AUDIT_ARCH_X86_64` but set bit 30 of `nr`; reject `nr >= 0x40000000` or a deny-list can be skipped.</details>
6. Why can't a system-call filter check a file name?
   <details><summary>Answer</summary>It sees only raw register values and can't dereference pointers. (That also makes it immune to memory being changed after the check.)</details>
7. Under SELinux, can a compromised root daemon read app data?
   <details><summary>Answer</summary>Only if its domain is allowed to. MAC policy applies to root too; the daemon stays confined to its domain.</details>
8. How do you read `avc: denied { read } ... scontext=u:r:sensord:s0 tcontext=u:object_r:sysfs:s0 tclass=file`?
   <details><summary>Answer</summary>Domain `sensord` tried to `read` a `file` of type `sysfs` and was denied. Fix by giving that file its own type and allowing only that.</details>
9. How do you verify a 4 GB system image without hashing it at boot?
   <details><summary>Answer</summary>A hash tree with a signed root hash; each block is hashed when read and checked against its (cached) ancestors. In Linux, dm-verity.</details>
10. What does a hash-tree-verified image not protect?
    <details><summary>Answer</summary>Confidentiality, and anything writable (user data needs encryption instead).</details>
11. Verified vs measured boot?
    <details><summary>Answer</summary>Verified refuses to run unsigned code. Measured records hashes of what ran so it can be attested to a server and secrets sealed to it.</details>
12. What is rollback protection and when do you bump the counter?
    <details><summary>Answer</summary>A stored minimum version that makes the bootloader refuse older signed images. Bump it only after the new image has booted and been committed.</details>
13. What do SMAP/PAN prevent, and how does the kernel still read user buffers?
    <details><summary>Answer</summary>The kernel accidentally (or under attack) dereferencing user memory. `copy_from_user()`/`copy_to_user()` open access briefly with range checks and fault handling.</details>
14. KASLR is enabled. Why isn't that enough?
    <details><summary>Answer</summary>One leaked kernel pointer reveals the offset. It raises cost; bugs still need fixing, and damage needs limiting by sandboxing.</details>
15. Container or VM for untrusted agent code?
    <details><summary>Answer</summary>A container shares the kernel, so one kernel bug escapes it. A VM's boundary is the hypervisor and a few virtual devices, and survives a kernel exploit, at the cost of memory and start time.</details>
16. How does a broker know who's calling?
    <details><summary>Answer</summary>From kernel-supplied credentials (`SO_PEERCRED`/`SO_PEERPIDFD`, Binder's caller UID and SELinux context), never from the message.</details>
17. Memory tagging in synchronous vs asynchronous mode: which would you ship, and where?
    <details><summary>Answer</summary>Synchronous faults on the exact bad access, so a tag mismatch can't be exploited, at a performance cost; asynchronous reports the mismatch later (e.g. at the next kernel entry), which is cheap and good for finding bugs in the field but leaves a window for an exploit. Apple ships synchronous EMTE always-on for the kernel and key processes on A19; Android leaves MTE opt-in (developer option, Advanced Protection).</details>
