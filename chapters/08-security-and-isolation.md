# Chapter 8: Security and isolation

> **Why it matters:** the OS Engineer posting requires OS security fundamentals (isolation, privilege separation, secure IPC) and prefers SELinux, seccomp, cgroups and secure boot; it also asks you to design sandboxing and secure storage. Expect it in the systems-design round ("sandbox an agent that runs untrusted code") and as follow-ups in kernel deep-dives ("how would an attacker abuse this ioctl?").

## At a glance

- **Threat model first.** Name the attacker (malicious content, malicious app, network, physical thief) and assume the process that parses untrusted input *will* be compromised. Then decide what it can reach afterwards.
- **Privilege separation:** split a program so the part touching untrusted data has almost no rights, and the part with rights is small and checks every request. Browsers, Android and every good VMM (crosvm, Firecracker) are built this way.
- **Four questions, four mechanisms:** what a process can **see** (namespaces), how much it can **use** (cgroups), which system calls it can **make** (seccomp), which objects it may **touch** (file permissions, capabilities, SELinux).
- **Capabilities** split root into ~40 separate powers (`CAP_NET_ADMIN`, `CAP_SYS_ADMIN`...). Drop all you don't need; `CAP_SYS_ADMIN` is nearly root.
- **seccomp-bpf** runs a tiny filter on every system call, seeing only the number, the architecture and six raw argument values. It can't read strings behind pointers. Always check the architecture (and on x86-64, the x32 bit) first.
- **SELinux** labels every process and object with a type and allows only what policy lists. Root is not all-powerful under it: a hijacked root daemon stays confined to its domain.
- **Verified boot** refuses to run anything unsigned, from a key burned into fuses up to every block of the system image (**dm-verity** hash tree). **Measured boot** records hashes of what ran so a server can check it later (attestation). One blocks, the other proves.
- **Rollback protection:** a hardware-held minimum version stops an attacker from installing an older, validly signed, vulnerable image.
- **Exploit mitigations each break one step** of a kernel exploit: KASLR (find the kernel), SMEP/PXN (run user memory as kernel code), SMAP/PAN (read attacker data from user memory), stack protector and shadow stacks/PAC (overwrite return addresses), CFI (hijack function pointers), hardened usercopy (overflow via `copy_*_user`).
- **A container shares the kernel**, so one kernel bug escapes every namespace, seccomp filter and LSM at once. A VM boundary survives a kernel exploit; that's why the riskiest workloads go in a VM.
- **Secure IPC:** take the caller's identity from the kernel (`SO_PEERCRED`, Binder), never from the message, and hand out file descriptors as capabilities instead of names.

```mermaid
flowchart LR
  P["Sandboxed process<br/>calls openat(&quot;/data/x&quot;)"] --> S{"seccomp:<br/>is openat allowed?"}
  S -- no --> K1["EPERM or killed"]
  S -- yes --> N["Namespaces:<br/>which /data does this<br/>process even see?"]
  N --> D{"DAC: UID and file mode<br/>(or a capability override)"}
  D -- no --> K2["EACCES"]
  D -- yes --> L{"LSM (SELinux):<br/>may this domain open<br/>this type?"}
  L -- no --> K3["EACCES + avc: denied log"]
  L -- yes --> C["cgroups charge the<br/>memory / I/O it uses"]
  C --> O["File opened"]
```
*Figure 8.1: one system call passes several independent gates. Each layer covers a different failure; a sandbox stacks them so one mistake isn't fatal.*

## 8.1 Threat model on a device

A **threat model** says who the attacker is, what they control, and what they want. Name it before naming any mechanism; the interviewer is listening for that order.

| Attacker | Example on an AI device | Main defences |
| --- | --- | --- |
| Malicious content | A web page or document that hijacks the agent or exploits a media parser | Sandbox the parser, least privilege, memory-safe code |
| Malicious or buggy app | Code that tries to read other apps' data or open the mic | Per-app identity, SELinux, a permission broker |
| Network attacker | Tampered update or traffic | Signed updates, TLS, rollback protection |
| Physical attacker | Lost or stolen device; probes the flash | Verified boot, encrypted storage, keys in hardware |

**The design stance:** assume compromise. If the process that decodes an image is exploited, what can it then open, call or talk to? Make that answer "almost nothing".

**Privilege separation** turns that stance into an architecture. Split the program into a small **privileged** part (a *broker*) and a large **unprivileged** part that handles untrusted data. The unprivileged part asks the broker over IPC for anything sensitive, and the broker checks each request.

**As a VMM engineer:** you already work in this model. The guest is the untrusted input; the VMM's device emulation is the parser. crosvm runs each virtio device in its own sandboxed process, and Firecracker's *jailer* wraps each VMM in namespaces, a cgroup, a chroot and a seccomp filter. This chapter is that toolbox, applied to apps and agents on a device.

## 8.2 Identity: users, permissions and capabilities

Every task carries a `struct cred` (a task's security identity: its UIDs and GIDs, capability sets and SELinux label). Every security check reads it.

- **DAC** (discretionary access control) is classic Unix: each file has an owner UID, a group and `rwx` bits, and the owner can change them. Android gives **each app its own UID**, so ordinary file permissions already keep apps out of each other's data.
- **Root** (UID 0) traditionally bypasses all DAC checks. That's too much power in one bit, so Linux splits it into **capabilities**: about 40 independent privileges, such as `CAP_NET_ADMIN` (configure networking), `CAP_SYS_PTRACE` (debug other processes) and `CAP_SYS_ADMIN` (a grab-bag so large it's nearly root).
- The kernel checks a capability with `capable()` (asks "does the current task hold capability X?"), or `ns_capable()` (the same, but relative to a user namespace, 8.3).
- A process has several capability sets. The two that matter: **effective** (what's checked right now) and **bounding** (a ceiling that no later `exec` can exceed).
- **`no_new_privs`** (set with `prctl(PR_SET_NO_NEW_PRIVS)`, a one-way flag inherited by children) guarantees that `exec` can never grant more privilege, so setuid binaries can't escalate. Sandboxes set it first.

**Interview angle:** "Your daemon needs to bind port 80 and nothing else." Don't run it as root; run it as its own UID with only `CAP_NET_BIND_SERVICE`, `no_new_privs`, and an empty bounding set otherwise.

## 8.3 Namespaces and cgroups: what you see, what you use

A **namespace** gives a process its own private view of one kind of global resource. Processes in a new PID namespace see their own PID numbering starting at 1; processes in a new mount namespace see their own filesystem tree. You create them with `clone()` or `unshare()` using `CLONE_NEW*` flags, and join one with `setns()`.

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

- `memory.max` (hard cap: reclaim, then OOM-kill inside the group), `memory.high` (soft cap: throttle and reclaim hard), `memory.min`/`memory.low` (protection from reclaim);
- `cpu.max` (e.g. `50000 100000` = half a CPU), `cpu.weight` (relative share);
- `pids.max` (fork-bomb limit), `io.max` (I/O bandwidth), `cgroup.freeze` (stop every task in the group).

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

**User namespaces** deserve a warning. They let an *unprivileged* process become "root" inside its own namespace, holding capabilities over resources that namespace owns. That's what makes rootless containers possible, but it also exposes large amounts of kernel code (network configuration, filesystem mounting) to unprivileged users, and it has been a steady source of exploitable kernel bugs. A device usually restricts creating them to the system's sandbox launcher.

**Interview angle:** "Namespaces, cgroups, seccomp in one word each?" See, use, call.

## 8.4 seccomp-bpf: which system calls exist

The system-call interface is the kernel's attack surface: every reachable syscall is code an attacker can feed. **seccomp-bpf** shrinks it per process. A **filter** is a small classic-BPF program that the kernel runs at the start of every system call the process makes ([docs](https://docs.kernel.org/userspace-api/seccomp_filter.html)).

- **Input:** `struct seccomp_data` (the filter's only input: syscall number, architecture, instruction pointer and the six raw argument values).
- **It can't follow pointers,** so it can't filter on a path string. That's a limitation, and also why it's immune to an attacker changing memory between check and use.
- **Output: an action**, highest precedence first: kill process, kill thread, trap (`SIGSYS`), return an errno, notify a supervisor (`SECCOMP_RET_USER_NOTIF`), trace, log, allow. If several filters are stacked, the strictest answer wins.
- **One-way:** filters are inherited across `fork` and `exec`, and a process can add filters but never remove them.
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

**The pitfall.** Syscall numbers are per-ABI: on x86-64, number 2 is `open`, but a 32-bit call with number 2 is `fork`. A filter must check `arch` before trusting `nr`. x86-64 has a second trap: **x32** system calls report the same `AUDIT_ARCH_X86_64` but set bit 30 of `nr` (`__X32_SYSCALL_BIT`), so a deny-list that only compares `nr` can be bypassed with `nr | 0x40000000`. Deny-lists must check the architecture *and* the x32 bit; allow-lists are safer anyway.

This demo denies `mkdirat()` with `EPERM`, kills foreign ABIs and x32 calls, and checks that the x32 alias really dies.

File: [`code/c/seccomp_filter.c`](../code/c/seccomp_filter.c)

```c
/* seccomp-bpf: make mkdirat() fail with EPERM, allow everything else. */
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__x86_64__)
#define NATIVE_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define NATIVE_ARCH AUDIT_ARCH_AARCH64
#endif

int main(void)
{
	struct sock_filter filter[] = {
		/* 1. Kill on a foreign ABI: syscall numbers differ per arch. */
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, NATIVE_ARCH, 1, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
		/* 2. Dispatch on the syscall number. */
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
#if defined(__x86_64__)
		/* x32 calls report AUDIT_ARCH_X86_64 but set bit 30 of nr
		 * (__X32_SYSCALL_BIT); without this, nr | 0x40000000 skips the deny rule. */
		BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
#endif
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_mkdirat, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog prog = {
		.len = sizeof(filter) / sizeof(filter[0]),
		.filter = filter,
	};

	/* Required unless the caller has CAP_SYS_ADMIN. */
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) { perror("no_new_privs"); return 1; }
	if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog)) { perror("seccomp"); return 1; }

	if (syscall(SYS_mkdirat, AT_FDCWD, "/tmp/blocked", 0700) < 0)
		printf("mkdirat: %s\n", strerror(errno));
	printf("getpid still works: %d\n", (int)getpid() > 0);

#if defined(__x86_64__)
	/* The x32 alias of mkdirat must not get past the filter. */
	pid_t pid = fork();
	if (pid == 0) {
		syscall(__NR_mkdirat | 0x40000000, AT_FDCWD, "/tmp/blocked", 0700);
		_exit(0);
	}
	int status;
	waitpid(pid, &status, 0);
	int killed = WIFSIGNALED(status) && WTERMSIG(status) == SIGSYS;
	printf("x32 mkdirat: %s\n", killed ? "killed by SIGSYS" : "NOT BLOCKED");
	return !killed;
#else
	return 0;
#endif
}
```

Output on x86-64: `mkdirat: Operation not permitted`, `getpid still works: 1`, `x32 mkdirat: killed by SIGSYS`. A real sandbox inverts the logic: allow a short list and kill on everything else. In practice you'd write it with **libseccomp**, or as config (`SystemCallFilter=` in systemd, Chapter 18), not raw BPF.

**`SECCOMP_RET_USER_NOTIF`** forwards the call to a supervisor process, which can perform it on the sandbox's behalf (container managers use it to emulate `mount`). If the supervisor reads arguments from the sandbox's memory, it's back in time-of-check/time-of-use territory: the sandbox can change the memory after the check.

## 8.5 SELinux and mandatory access control

**Mandatory access control (MAC)** is policy set by the system that a process can't change, even as root. Linux implements it through **LSMs** (Linux Security Modules): hooks at every security-relevant point in the kernel, such as `security_file_open()` (the LSM hook called when any file is opened), where a module like SELinux can say no. Android and most consumer devices use **SELinux**.

1. **Every subject and object has a label.** Processes, files, sockets, devices, Binder endpoints. On Android a label looks like `u:r:untrusted_app:s0:c512,c768`; the part that matters most is the **type** (`untrusted_app`). A process's type is called its **domain**.
2. **Policy is an allow-list** of rules: `allow <source type> <target type>:<class> { permissions };`. Anything not allowed is denied.
3. **Domains change only on `exec`**, through declared **domain transitions**: when `init` executes a file labelled `sensord_exec`, the new process enters domain `sensord`.
4. **`neverallow` rules** are compile-time assertions ("no app domain may ever write to `/system`"); a policy that violates one doesn't build.
5. **Enforcing vs. permissive:** permissive mode logs denials without blocking. It's for developing policy, never for shipping.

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

**How the layers fit:** seccomp decides which system calls exist; SELinux decides which objects those calls may touch, down to individual ioctl commands. Android apps get both, plus a per-app UID and per-app MLS categories (the `c512,c768` part) that keep apps out of each other's files even within the same domain.

Other LSMs you may be asked about: **AppArmor** (path-based profiles, Ubuntu), **Landlock** (an unprivileged process restricts its own file and network access, no admin policy needed), **Yama** (restricts `ptrace` to a process's descendants), **lockdown** (stops even root from modifying the running kernel: no `/dev/mem`, no unsigned modules).

## 8.6 Verified boot, dm-verity and measured boot

**Verified boot** builds a **chain of trust**: each stage checks a cryptographic signature on the next before running it. The first stage is the boot ROM, which can't be changed, and it trusts a public-key hash burned into **one-time-programmable fuses**. If any check fails, the device refuses to boot that image (or boots a recovery slot).

![Figure 8.4: verified boot chain](../figures/fig-8-1-verified-boot.png)
*Figure 8.4: integrity is checked link by link. User data is the one stage protected by encryption instead of a signature, because it changes.*

**dm-verity** extends the chain past the kernel to every block of the read-only system image ([docs](https://docs.kernel.org/admin-guide/device-mapper/verity.html)). The image is too large to hash at boot, so it's verified lazily, one block per read:

1. At build time, hash every 4 KB data block (SHA-256, 32 bytes each). Pack 128 hashes into each 4 KB hash block, then hash those, and so on up to one **root hash**.
2. The root hash is signed as part of the boot image metadata (on Android, in `vbmeta`) and handed to the kernel, which is already trusted.
3. On each read, the kernel hashes the data block and checks it against its parent hash block, which is itself checked up to the root. Verified hash blocks are cached, so most reads cost one hash.
4. A mismatch fails the read with an I/O error, or restarts the device, depending on the configured mode.

![Figure 8.5: dm-verity hash tree](../figures/fig-8-5-dm-verity-tree.svg)
*Figure 8.5: a 4 GB image has a hash tree of about 32 MB (0.8%). Changing any data byte changes a leaf hash, which no longer matches its signed ancestors.*

- dm-verity gives **integrity, not secrecy**, and only for read-only data. That's why the system image is read-only and updates replace it whole (section 12.1).
- Optional **forward error correction** repairs a few corrupted flash blocks instead of failing the read.

**Rollback protection.** An old image is still validly signed, and it has known bugs. Each image carries a **rollback index**; the bootloader stores the minimum allowed index in tamper-resistant storage (fuses or an RPMB partition, a replay-protected area of flash only the secure world can write) and refuses anything lower. Raise the stored minimum only after a new image has booted successfully (section 12.1).

**Measured boot** answers a different question. Instead of refusing, each stage **records** a hash of the next stage before running it. On PCs and servers the record goes into a TPM's *Platform Configuration Registers*, using an append-only "extend" operation: `PCR_new = SHA256(PCR_old || hash(next stage))`. Devices without a TPM use **DICE**, where each stage derives the next stage's secret from its own secret and the next stage's hash. Either way:

- **Attestation:** the device signs its measurements with a hardware key, and a server compares them to known-good values before trusting it.
- **Sealing:** a secret is released only if the measurements match, so a modified OS can't unlock it.

**One-line contrast:** verified boot *prevents* running bad code; measured boot *proves* what code ran. Devices use both.

**User data** is writable, so it gets encryption instead of signatures: `fscrypt` (per-directory keys, so each user's files unlock only with their credential) or `dm-crypt` (a whole partition). The keys live in a TEE (TrustZone) or secure element, bound to the verified boot state and the user's credential, with hardware-enforced limits on guesses. Chapters 17 and 18 cover storage encryption and key handling.

## 8.7 Exploit mitigations in the kernel

To pick mitigations, know what a kernel exploit does. Typical chain:

```mermaid
flowchart LR
  B["1. Bug<br/>use-after-free,<br/>overflow"] --> I["2. Find the kernel<br/>leak an address"]
  I --> C["3. Corrupt memory<br/>function pointer,<br/>return address, cred"]
  C --> H["4. Hijack<br/>run attacker's choice<br/>of code or data"]
  H --> E["5. Escalate<br/>root, then escape<br/>the sandbox"]
  B -.- M1["KASAN in CI, MTE,<br/>Rust, fuzzing"]
  I -.- M2["KASLR,<br/>kptr_restrict"]
  C -.- M3["stack protector,<br/>hardened usercopy,<br/>heap hardening"]
  H -.- M4["SMEP/PXN, SMAP/PAN,<br/>CFI, PAC, shadow stack"]
  E -.- M5["seccomp, SELinux,<br/>VM boundary"]
```
*Figure 8.6: each mitigation breaks one step. Attackers who can't hijack control flow switch to data-only attacks (e.g. overwrite their own `cred`), which is why steps 1 and 5 still matter.*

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

The terms:

- **KASLR** (kernel address space layout randomisation) loads the kernel at a random address each boot. One leaked kernel pointer defeats it, so pair it with `kptr_restrict` (hides kernel addresses in `/proc` and logs) and `dmesg_restrict`.
- **SMEP/SMAP and PXN/PAN** make the CPU fault if kernel code executes, or reads/writes, user-space memory. The kernel legitimately touches user memory only inside `copy_from_user()` and `copy_to_user()` (the only sanctioned way to read or write a user pointer; they check the address range and handle faults), which open access briefly and close it again.
- **Stack protector** puts a random *canary* value between a function's local buffers and its return address and checks it before returning; a linear overflow changes the canary and the kernel panics.
- **CFI** (control-flow integrity) checks every indirect call: kCFI compares a type hash stored before the target function with the one the caller expects. **PAC** (Arm pointer authentication) signs return addresses with a secret key; a forged address fails the check. **BTI** makes indirect branches fault unless they land on a marked "landing pad" instruction.
- **Hardened usercopy** makes `copy_*_user` check that the kernel buffer lies entirely inside one heap object (or the current stack frame), turning a wrong length into a clean failure instead of an overflow or leak.

**Shrink the attack surface,** because the cheapest bug to defend against is unreachable code: build out unused drivers and filesystems, don't ship debugfs, disable unprivileged BPF and unprivileged `userfaultfd`, restrict user namespaces, require signed modules, and enable lockdown.

**Interview angle:** "KASLR is on; are we safe?" No: one info leak defeats it. It raises the cost of exploitation; it doesn't remove bugs. Defence in depth means attack-surface reduction, memory-safety tooling (KASAN, fuzzing, Rust for new drivers, Chapter 10) and a sandbox that limits the damage.

## 8.8 Designing a sandbox for an app or an untrusted agent workload

Prompt: "An on-device agent downloads and runs code (a script, a tool, a plugin). Sandbox it." Layer mechanisms so each covers a different failure:

1. **Identity.** A fresh UID and its own SELinux domain per sandbox instance, so DAC and MAC both separate it from apps and from other sandboxes.
2. **View.** New mount, PID, network and IPC namespaces: read-only system files, a private tmpfs for scratch, no network by default.
3. **System calls.** `no_new_privs`, all capabilities dropped, and a seccomp allow-list sized to what the runtime actually uses (record it in testing with `strace -c` or the seccomp log action). `ptrace`, `bpf`, `mount`, `keyctl` and `userfaultfd` are out.
4. **Resources.** A cgroup with `memory.max`, `pids.max` and `cpu.max`, so a runaway task can't starve the UI or trigger a device-wide OOM.
5. **A broker for everything privileged.** Opening a user file, a network request, the microphone: the sandbox asks a broker over IPC; the broker checks policy and user consent, then passes back a file descriptor for exactly that one resource. section 12.5 designs the broker; section 18.2 covers the IPC.
6. **Escalate to a VM for the riskiest work.** A lightweight VM (on Android, a protected VM under pKVM) costs tens of megabytes and a slower start, and buys a boundary that survives a kernel exploit.

```mermaid
flowchart LR
  subgraph SBX["Sandbox: own UID + SELinux domain"]
    A["Agent code<br/>(untrusted)"]
  end
  A -- "allowed syscalls only<br/>(seccomp)" --> KER["Kernel"]
  A -- "request over<br/>Unix socket" --> BR["Broker<br/>(small, trusted)"]
  BR -- "identity from kernel:<br/>SO_PEERCRED" --> KER
  BR -- "ask user if needed" --> UI["Consent UI"]
  BR -- "returns an fd for<br/>one file / stream" --> A
  CG["cgroup limits:<br/>memory, CPU, pids"] -.-> SBX
```
*Figure 8.7: the sandbox can do little by itself; everything sensitive goes through a broker that checks who is asking and hands back a narrowly scoped file descriptor.*

**Secure IPC rules.** The broker learns its caller's identity from the kernel: `SO_PEERCRED` on a Unix socket (UID, GID and PID of the peer at connect time; `SO_PEERPIDFD` avoids PID reuse), or the caller UID and SELinux context that Binder attaches to every call. It never trusts an identity the message claims, and it parses every field as hostile input. **File descriptors are capabilities:** passing an open fd (`SCM_RIGHTS`) grants exactly that object with no path to re-resolve, so there's no time-of-check/time-of-use race. You've seen this pattern in KVM: the VM and vCPU file descriptors *are* the permission to drive that VM.

**Process sandbox or VM?**

|  | Process sandbox | Virtual machine |
| --- | --- | --- |
| Shared with the host | The whole kernel | A small hypervisor and a few virtual devices |
| Attack surface | The allowed system calls | Hypercalls and device emulation |
| Memory overhead | Small | A guest kernel plus its page cache |
| Start time | Milliseconds | Longer; depends on guest boot |
| Survives a kernel exploit | No | Yes |

**As a VMM engineer, say it like this:** "A process sandbox is only as strong as the host kernel's syscall surface; a VM moves the boundary to the hypervisor and a handful of virtio devices, which I've spent years hardening from the VMM side. I'd use a process sandbox by default for latency and memory, and a VM for code we didn't write."

## Self-test

1. Namespaces, cgroups, seccomp, SELinux: one phrase each?
   <details><summary>Answer</summary>What it can see; how much it can use; which syscalls it can make; which objects it may touch.</details>
2. Why must a seccomp filter check the architecture, and what's the extra check on x86-64?
   <details><summary>Answer</summary>Syscall numbers differ per ABI, so a filter for one ABI is bypassed through another. On x86-64, x32 calls report `AUDIT_ARCH_X86_64` but set bit 30 of `nr`; reject `nr >= 0x40000000` or a deny-list can be skipped.</details>
3. Why can't seccomp filter on a file name?
   <details><summary>Answer</summary>It sees only raw register values and can't dereference pointers. (That also makes it immune to memory being changed after the check.)</details>
4. Under SELinux, can a compromised root daemon read app data?
   <details><summary>Answer</summary>Only if its domain is allowed to. MAC policy applies to root too; the daemon stays confined to its domain.</details>
5. How do you read `avc: denied { read } ... scontext=u:r:sensord:s0 tcontext=u:object_r:sysfs:s0 tclass=file`?
   <details><summary>Answer</summary>Domain `sensord` tried to `read` a `file` of type `sysfs` and was denied. Fix by giving that file its own type and allowing only that.</details>
6. How does dm-verity verify a 4 GB image without hashing it at boot?
   <details><summary>Answer</summary>A hash tree with a signed root hash; each block is hashed when read and checked against its (cached) ancestors.</details>
7. What does dm-verity not protect?
   <details><summary>Answer</summary>Confidentiality, and anything writable (user data needs encryption instead).</details>
8. Verified vs measured boot?
   <details><summary>Answer</summary>Verified refuses to run unsigned code. Measured records hashes of what ran so it can be attested to a server and secrets sealed to it.</details>
9. What is rollback protection and when do you bump the counter?
   <details><summary>Answer</summary>A stored minimum version that makes the bootloader refuse older signed images. Bump it only after the new image has booted and been committed.</details>
10. What do SMAP/PAN prevent, and how does the kernel still read user buffers?
    <details><summary>Answer</summary>The kernel accidentally (or under attack) dereferencing user memory. `copy_from_user()`/`copy_to_user()` open access briefly with range checks and fault handling.</details>
11. KASLR is enabled. Why isn't that enough?
    <details><summary>Answer</summary>One leaked kernel pointer reveals the offset. It raises cost; bugs still need fixing, and damage needs limiting by sandboxing.</details>
12. Container or VM for untrusted agent code?
    <details><summary>Answer</summary>A container shares the kernel, so one kernel bug escapes it. A VM's boundary is the hypervisor and a few virtual devices, and survives a kernel exploit, at the cost of memory and start time.</details>
13. How does a broker know who's calling?
    <details><summary>Answer</summary>From kernel-supplied credentials (`SO_PEERCRED`/`SO_PEERPIDFD`, Binder's caller UID and SELinux context), never from the message.</details>
