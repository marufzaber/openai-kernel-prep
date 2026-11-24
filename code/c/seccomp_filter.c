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
