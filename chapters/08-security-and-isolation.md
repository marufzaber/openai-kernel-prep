# Chapter 8: Security and isolation

The OS Engineer posting asks you to design secure boot integration, sandboxing and secure storage, and it requires OS security fundamentals: isolation, privilege separation and secure IPC. Your hypervisor-escape research gives you the attacker's view. This chapter is the defender's toolbox inside one kernel.

## 8.1 Start from the threat model

Name the attacker before naming a mechanism.

| Attacker | Example on an AI device | Main defences |
| --- | --- | --- |
| Malicious content | A web page or document that hijacks the agent or exploits a parser | Sandboxing, least privilege, memory safety |
| Malicious or buggy app | Code that tries to reach other apps' data or the mic | Per-app identity, mandatory access control, permission broker |
| Network attacker | Tampered update or traffic | Signed updates, TLS, rollback protection |
| Physical attacker | A lost or stolen device | Verified boot, encrypted storage, hardware-held keys |

The design stance: assume the process that handles untrusted input will be compromised, and decide in advance what it can then reach.

## 8.2 The building blocks

| Mechanism | What it limits |
| --- | --- |
| UIDs and file modes | Who owns what. Giving each app its own UID is the base of the Android model. |
| Capabilities | Splits root into about 40 separate privileges, such as `CAP_NET_ADMIN` |
| Namespaces | What a process can **see**. Eight kinds: mount, PID, network, UTS, IPC, user, cgroup, time. |
| cgroups v2 | How much it can **use**: CPU, memory, I/O, process count |
| seccomp-bpf | Which system calls it can **make**, shrinking the kernel's attack surface |
| LSMs (SELinux, AppArmor) | Mandatory access control: policy the process can't change, even as root |
| Landlock | Lets an unprivileged process restrict its own file access |
| `no_new_privs` | `exec` can never grant more privilege (no setuid escalation) |
| A virtual machine | Gives the workload its own kernel, so a kernel exploit isn't an escape |

A container is namespaces, cgroups, seccomp, dropped capabilities and an LSM profile applied together. Every container still shares the host kernel, so one kernel bug can defeat all of it. That's the argument for a VM boundary around the riskiest workloads.

## 8.3 seccomp

A seccomp filter is a small classic-BPF program that the kernel runs on every system call the process makes ([docs](https://docs.kernel.org/userspace-api/seccomp_filter.html)).

- It sees the syscall number, the architecture and the six argument registers. It can't follow pointers, so it can't filter on a path string. That limitation is also what makes it immune to time-of-check races.
- It returns an action. From highest precedence: kill process, kill thread, trap (`SIGSYS`), return an errno, notify a supervisor, trace, log, allow.
- Filters are inherited across `fork` and `exec`, and a process can only add filters, never remove them.
- Installing one needs `no_new_privs` or `CAP_SYS_ADMIN`.
- **Always check the architecture first.** The same number is a different system call under another ABI.
- With `SECCOMP_RET_USER_NOTIF`, a supervisor process receives the call and can perform it on the sandbox's behalf. Container managers use this to emulate privileged calls.

File: [`code/c/seccomp_filter.c`](../code/c/seccomp_filter.c)

```c
/* seccomp-bpf: make mkdirat() fail with EPERM, allow everything else. */
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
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
	return 0;
}
```

Output: `mkdirat: Operation not permitted`, then `getpid still works: 1`. A real sandbox inverts this: allow a short list and kill on everything else.

## 8.4 SELinux in two minutes

- Every process and every object (file, socket, device, IPC endpoint) carries a label. The part that matters most is the **type**, such as `untrusted_app` or `sysfs`.
- Policy is a list of rules of the form `allow source_type target_type:class { permissions };`. Anything not allowed is denied.
- A process changes type only through a declared **domain transition** when it executes a specific program.
- A denial is logged like this: `avc: denied { read } for pid=1234 scontext=u:r:untrusted_app:s0 tcontext=u:object_r:sysfs:s0 tclass=file`. Read it as "source type tried this permission on that target type and class".
- seccomp and SELinux complement each other. seccomp decides which system calls exist for a process. SELinux decides which objects those calls may touch, including which ioctl commands on which device.

The property to state: under mandatory access control, root isn't all-powerful. A compromised root daemon is still confined to its domain.

## 8.5 Verified boot and storage

![Figure 8.1: verified boot chain · 5 stages](../figures/fig-8-1-verified-boot.png)

Figure 8.1. Integrity is checked link by link at boot. User data is the one stage protected by encryption instead of a signature, because it changes.

- **Verified boot:** each stage checks a signature on the next before running it. The first key's hash is burned into one-time-programmable fuses, so the chain starts from something software can't alter.
- **dm-verity** extends the chain to every block of the read-only system image. A hash tree covers the device, the kernel is given the trusted root hash, and each block is verified on read. A mismatch fails the read, or restarts or panics the device, depending on the mode ([docs](https://docs.kernel.org/admin-guide/device-mapper/verity.html)).
- dm-verity gives integrity, not secrecy, and only for read-only data. Optional forward error correction repairs flash corruption, at about 0.8% space overhead with the usual settings.
- **Rollback protection:** a monotonic version counter in tamper-resistant storage stops an attacker from installing an old, validly signed image with known bugs.
- **Verified vs. measured boot:** verified boot refuses to run bad code. Measured boot records what ran, so the device can later prove its state to a server (attestation).
- **User data** is writable, so it's protected by encryption: `fscrypt` for per-file keys, or `dm-crypt` for a whole partition.
- **Keys** live in hardware the main OS can't read: a trusted execution environment in Arm TrustZone, or a separate secure element. They're bound to the device and the user's credential, and guess attempts are rate-limited by that hardware.

## 8.6 Hardening the kernel itself

- **Make exploitation harder:** KASLR, stack protector, non-executable data and read-only code, and blocking kernel access to user memory (SMAP on x86, PAN on arm64).
- **Control-flow integrity:** kCFI checks indirect call targets. On arm64, pointer authentication (PAC) signs return addresses, BTI restricts branch targets, and a shadow call stack keeps return addresses out of reach.
- **Memory tagging:** MTE catches use-after-free and overflows probabilistically (Chapter 5).
- **Shrink the surface:** compile out unused drivers and system calls, ship without debugfs, disable unprivileged BPF and unprivileged userfaultfd, sign modules, and enable kernel lockdown.

## 8.7 Worked design: sandbox for an agent that runs untrusted code

Layer the mechanisms so each one covers a different failure:

1. **Identity:** a dedicated UID and SELinux domain per sandbox instance.
2. **View:** new mount, PID, network and IPC namespaces. Read-only system files, a private tmpfs for scratch, no network by default.
3. **Syscalls:** a seccomp allow-list, with `no_new_privs`.
4. **Resources:** a cgroup with `memory.max`, `pids.max` and `cpu.max`, so a runaway task can't starve the UI.
5. **Broker:** anything privileged (opening a user file, a network request) goes through a broker process over IPC, which applies policy and user consent.
6. **Escalate to a VM** for the highest-risk work. A protected VM costs tens of megabytes and a slower start, and buys a boundary that survives a kernel exploit.

For **secure IPC**, the broker must identify its caller from credentials the kernel supplies (`SO_PEERCRED` on a Unix socket, or the caller UID and SELinux context that Binder provides). It never trusts an identity the message claims, and it validates every field as hostile input.

|  | Process sandbox | Virtual machine |
| --- | --- | --- |
| Shared with the host | The whole kernel | A small hypervisor and a few virtual devices |
| Attack surface | The allowed system calls | Hypercalls and device emulation |
| Memory overhead | Small | A guest kernel plus its page cache |
| Start time | Milliseconds | Longer; depends on guest boot |
| Survives a kernel exploit | No | Yes |

## Self-test

1. **Namespaces, cgroups, seccomp: one word each?** See, use, call.
2. **Why must a seccomp filter check the architecture?** Syscall numbers differ between ABIs, so a filter written for one can be bypassed through another.
3. **Why can't seccomp filter on a file name?** It only sees register values and can't dereference the pointer.
4. **What does dm-verity not protect?** Confidentiality, and anything writable.
5. **What is rollback protection?** A stored minimum version that makes the bootloader refuse older signed images.
6. **Container or VM for untrusted code?** A container shares the kernel, so a kernel bug escapes it. A VM adds a boundary that doesn't depend on the host kernel's system-call surface.
7. **How does a service know who is calling it?** From kernel-supplied peer credentials, never from the message contents.
