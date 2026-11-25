# Chapter 8: Security and isolation

> **Why it matters:** the OS Engineer posting requires OS security fundamentals (isolation, privilege separation, secure communication between processes) and names several Linux security tools as a plus; all of them are explained in this chapter. It also asks you to design sandboxing and secure storage. Expect this in the systems-design round ("sandbox an agent that runs untrusted code") and as follow-ups in kernel deep-dives ("how would an attacker abuse this driver command?").

## At a glance

A phone or an AI device runs a lot of code it can't fully trust: apps from a store, web pages and documents from the internet, and scripts that an on-device agent downloads and runs. Security on such a device is mostly about **isolation**: making sure that when one piece of code is broken into, the damage stays inside it.

The chapter tells that story in nine steps:

- **Decide who you're defending against.** Write down the attacker: a malicious web page, a malicious app, someone on the network, or a thief holding the device. Then assume the code that reads untrusted input (an image decoder, a script runner) *will* be taken over, and ask what it can reach afterwards. This written-down list is a **threat model**.
- **Give each piece of code as little power as possible.** Split a program in two: a big part that handles untrusted data and has almost no rights, and a small trusted helper, called a **broker**, that does sensitive things for it after checking each request. This is **least privilege** applied as **privilege separation**.
- **The kernel is the guard.** The **kernel** is the core of the operating system: the one program that runs with full hardware privilege and that every other program must ask (through a **system call**) to open a file, send a packet or start a process. Because every request passes through it, the kernel is where access is checked. It also means one bug in the kernel breaks every wall built on top of it.
- **An OS sandbox limits four things about a process.** What it can **see** (which files, processes and network interfaces even exist for it), how much it can **use** (memory, CPU), which kernel services it can **ask for** (which system calls), and which files and devices it may **touch**. Linux has a separate mechanism for each, and you combine them.
- **Two styles of permission check.** In **discretionary access control (DAC)**, the owner of a file decides who may use it, and an all-powerful administrator account can override everything. In **mandatory access control (MAC)**, a system-wide policy decides, and nobody, not even the administrator, can change or bypass it at run time.
- **A handle you already hold is the permission.** Once a process holds an open file (a handle), it can use it without being asked again who it is. Good communication between processes passes these handles, and learns who the caller is from the kernel, never from what the caller claims.
- **Check the software itself at boot.** None of the above helps if the OS was tampered with. **Verified boot** checks a digital signature on every piece of software before running it, starting from code burned into the chip. **Measured boot** records what ran so a server can check it later.
- **Assume bugs remain, and make them hard to use.** An **exploit** turns a bug into control of the machine in several steps. Each **exploit mitigation** breaks one of those steps.
- **The strongest wall is a virtual machine.** A process sandbox shares the kernel with everything else, so one kernel bug escapes it. A virtual machine has its own kernel, so the riskiest code runs in one.

### Key terms

- **Kernel** — the core of the OS. It runs in the CPU's privileged mode, owns all hardware and memory, and decides what every other program may do.
- **User space** — everything that isn't the kernel: apps, daemons, your VMM. It runs in the CPU's unprivileged mode and can't touch hardware or other programs' memory directly.
- **System call** — the way a user-space program asks the kernel to do something: it puts a call number and arguments in registers and executes a special instruction that switches the CPU into the kernel. `open` and `read` are system calls, and so is `ioctl`, the catch-all call for device-specific commands that your VMM uses for every KVM request.
- **Process** — a running program with its own memory and its own security identity. The kernel checks every system call against that identity.
- **Threat model** — a written statement of who the attacker is, what they control, and what they want. You choose defences from it.
- **Least privilege** — each piece of code gets only the rights its job needs, so that taking it over gains the attacker little.
- **Privilege separation** — splitting a program into an unprivileged part that handles risky input and a small privileged part (a **broker**) that performs checked, sensitive actions for it.
- **Sandbox** — a process whose view, resources, system calls and access are all restricted, so that compromising it gains little.
- **Access control** — the check "may this process do this operation on this object?". **DAC** lets an object's owner decide; **MAC** applies a fixed system policy that nobody can override.
- **Superuser (root)** — the administrator identity that bypasses ordinary permission checks. Linux splits its power into smaller pieces called **capabilities**.
- **Capability** (general sense) — an unforgeable token that both names an object and grants rights on it. An open file handle is one.
- **IPC (inter-process communication)** — any way two processes exchange messages, such as a socket.
- **Verified boot** — each boot stage checks the signature of the next before running it, back to code that can't be changed.
- **Measured boot** — each boot stage records a fingerprint (a hash) of the next one, so the device can later prove what it ran.
- **Exploit / mitigation** — an exploit is the technique that turns a bug into control. A mitigation makes one step of that technique fail.
- **Virtual machine (VM)** — a whole guest OS, with its own kernel, running on a hypervisor. You know this side well.

The figure below shows how one request passes several of these checks. Each check catches a different mistake, so one wrong setting isn't fatal.

```mermaid
flowchart LR
  P["Sandboxed process<br/>asks to open /data/x"] --> S{"System-call filter:<br/>may it call open at all?"}
  S -- no --> K1["Error or killed"]
  S -- yes --> N["Private view:<br/>which /data does this<br/>process even see?"]
  N --> D{"Owner check (DAC):<br/>owner and permission bits"}
  D -- no --> K2["Permission denied"]
  D -- yes --> L{"System policy (MAC):<br/>may this kind of process<br/>open this kind of file?"}
  L -- no --> K3["Denied + logged"]
  L -- yes --> C["Quota: charge the<br/>memory and I/O it uses"]
  C --> O["File opened"]
```
*Figure 8.1: one request, several independent gates. Sections 8.2 to 8.5 explain each gate and give its Linux name.*

## 8.1 Threat model on a device

### The concept

**What a threat model is.** A threat model is a short list of who might attack the system, what they control, and what they want. You write it before choosing any mechanism, because the mechanism depends on the attacker: encryption does nothing against a malicious app, and a sandbox does nothing against a thief with a soldering iron. Interviewers listen for this order: attacker first, then defence.

The four attackers that matter on a consumer AI device:

| Attacker | What they control | Example on an AI device | Main defences |
| --- | --- | --- | --- |
| Malicious content | Bytes your code reads | A web page that hijacks the agent, or a crafted image that crashes the decoder in a useful way | Sandbox the code that reads it; least privilege; memory-safe languages |
| Malicious or buggy app | Code running on the device | An app that tries to read other apps' data or open the microphone | A separate identity per app; mandatory policy; a broker for sensitive things |
| Network attacker | Traffic to and from the device | A tampered update download | Signed updates; encrypted connections (TLS); refusing old versions |
| Physical attacker | The device itself | A stolen phone; someone reading the flash chip directly | Verified boot; encrypted storage; keys kept in secure hardware |

**Assume compromise.** The working rule is: assume the process that parses untrusted input will be taken over, because parsers are large and bugs are common. Then ask "what can that process open, call or talk to now?" and make the answer "almost nothing".

**Privilege separation, step by step.** Say a messaging app shows image previews. Decoding images is risky; showing the user's contacts is sensitive. A privilege-separated design looks like this:

1. The app starts a separate **decoder process** that has no network, no access to the user's files and permission to make only the dozen or so system calls decoding needs.
2. The main app reads the image bytes and sends them to the decoder over a pipe or socket.
3. The decoder returns pixels. If a crafted image takes over the decoder, the attacker holds a process that can't open files or the network.
4. When the decoder needs something sensitive (say, a font file), it asks the **broker** (here the main app). The broker checks the request against a rule ("fonts only") and hands back an open handle to that one file.

Chrome's renderer processes, Android's per-app sandboxes and iOS's app sandbox all follow this shape. The cost is extra processes (memory) and extra messages (latency), which is why you split only where untrusted data enters.

**The reference monitor.** Security textbooks name three properties that whatever enforces access (the **reference monitor**) must have:

- **Always invoked:** there is no path to the object that skips the check.
- **Tamper-proof:** the things it guards can't modify it.
- **Small enough to verify:** you can actually convince yourself it's correct.

For processes, the kernel plays this role: every file open, every network packet and every process start goes through a system call. That is the root reason a kernel exploit is "game over" for every process-level sandbox (section 8.8): the attacker now *is* the reference monitor.

### In Linux

Linux has no single "sandbox" switch. You build a sandbox by combining independent mechanisms, one per gate in Figure 8.1. The names in the middle column are just labels for now; sections 8.2 to 8.5 explain each one from scratch:

| Question | Linux mechanism | Section |
| --- | --- | --- |
| Who is this process? What may its owner identity do? | User IDs, permission bits, capabilities | 8.2 |
| What can it see? How much can it use? | Namespaces, cgroups | 8.3 |
| Which system calls may it make? | seccomp | 8.4 |
| Which objects may it touch, whatever its identity? | SELinux (or another security module) | 8.5 |

**As a VMM engineer:** you already work in this model. The guest is the untrusted input, and the VMM's device emulation is the parser. crosvm (the ChromeOS VMM) runs each virtio device in its own sandboxed process, and Firecracker's *jailer* wraps each VMM process in the Linux mechanisms above before it starts. This chapter is that toolbox, applied to apps and agents on a device.

## 8.2 Identity: users, permissions and capabilities

### The concept

**What access control is.** Access control is the decision "may this **subject** do this operation on this **object**?" A subject is a process acting for some identity (a user, an app). An object is something it might use: a file, a device, a network socket.

**Why it exists.** Without it, any program could read any file, including other apps' data and the system's keys. Isolation between apps starts here.

**How it's stored.** Picture a big table: one row per subject, one column per object, and in each cell the operations allowed. No system stores the whole table. They store it one of two ways:

- **Access control lists (ACLs)** store each *column* with its object: "this file may be read by users A and B." The OS checks the list when you open the object by name.
- **Capabilities** store each *row* with its subject, as a set of unforgeable tokens. Each token names one object and the rights on it, and holding the token *is* the permission.

An **open file handle** is the everyday example of a capability. When you open a file, the kernel checks the file's ACL (its permission bits) once and gives you a handle. After that, reads and writes through the handle are not re-checked against your identity. If you hand that handle to another process, it can use the file too, even if it couldn't have opened it by name.

**Discretionary access control (DAC)** is the familiar model. Every file has an owner, and the owner chooses who may read or write it ("discretionary" because it's at the owner's discretion). Almost every OS also has a **superuser** (administrator) account that bypasses these checks entirely.

**Why the superuser is a problem.** One identity with unlimited power means one compromised program running as that identity owns the machine. A web server that only needs to listen on port 80 should not also be able to load kernel code. So modern OSes split the superuser's power into separate **privileges** (Windows keeps them in each process's access token, such as "debug programs"; Linux calls them capabilities, below). A process should hold only the privileges its job needs, and drop them as early as possible.

**Phones use identities differently from desktops.** On a laptop, all your programs run as *you*, so any program can read any of your files. On Android, **each app gets its own user identity**, so ordinary file permissions already keep apps out of each other's data, with no extra mechanism.

### In Linux

**User and group IDs.** Every process carries a numeric **user ID (UID)** and **group ID (GID)**. Every file stores an owner UID, an owner GID and nine **permission bits**: read, write and execute for the owner, the group and everyone else. You see them in `ls -l`:

```text
-rw-r----- 1 u0_a123 u0_a123  4096 Nov 25 10:00 notes.db
```

Read it as: owner `u0_a123` may read and write, its group may read, others get nothing. On Android, `u0_a123` is one app's own UID: app UIDs start at 10000, so app number 123 gets UID 10123, and the range below 10000 stays reserved for system services so an app can never collide with one. Because no other app runs as 10123, and "others" get no access, no other app can open this file.

**`struct cred`.** Inside the kernel, every running thread (the kernel calls each one a **task**) points to a `struct cred`: the kernel's record of that task's identity. It holds the UIDs and GIDs, the capability sets described below and the mandatory-access-control label described in section 8.5. Every permission check in the kernel reads it, so "changing a process's identity" means installing a new `cred`. Exploits often aim to overwrite it (section 8.7).

**Root.** UID 0, **root**, is the Linux superuser: the kernel skips DAC checks for it. Linux splits root's power into about 40 **capabilities** (here meaning named privileges, not the general token idea above) ([capabilities(7)](https://man7.org/linux/man-pages/man7/capabilities.7.html)). A few examples:

- `CAP_NET_BIND_SERVICE` lets a process listen on network ports below 1024.
- `CAP_NET_ADMIN` lets it configure network interfaces, routes and firewalls.
- `CAP_SYS_PTRACE` lets it debug, and so read and modify, other users' processes.
- `CAP_SYS_ADMIN` is a catch-all covering mounting filesystems and dozens of other things. It's so broad that holding it is nearly the same as being root.

When kernel code needs a privilege, it calls `capable(CAP_X)`, a function that asks "does the current task's identity include capability X?" and returns true or false.

**Capability sets.** Each task has several sets of capabilities. Two matter for interviews:

- **Effective:** the capabilities the kernel checks right now.
- **Bounding:** a ceiling. No later program the process starts can gain a capability outside it, and once removed, a capability can't be put back. It has to be one-way, because a ceiling that the process itself could raise again would stop nothing once the process is compromised.

(There are also *permitted*, *inheritable* and *ambient* sets, which control what survives starting a new program. Nice to know.)

**Starting a program, and why it's a privilege risk.** A process starts a new program with the `execve()` system call: the kernel throws away the process's current program and loads a new one from a file, keeping the same process ID. Usually the new program runs with the same identity as before. The exception is a **setuid** program: an executable file with a special mode bit that makes it run as the *file's owner* rather than as the caller. `passwd` is setuid root so that an ordinary user can update the password database. Setuid programs are therefore a path from "no privilege" to "root", and a bug in one is a classic way to escalate.

**`no_new_privs`.** This is a per-process flag, set with `prctl(PR_SET_NO_NEW_PRIVS, 1)`, that tells the kernel: "no `execve()` from now on may give this process more privilege than it has." Once set, it can't be cleared, because attacker code running in the process would simply clear it. Child processes inherit it, because otherwise the sandbox could escape by starting a child and having the child run the setuid program. With the flag set, the setuid bit is simply ignored, which is the whole point: starting a program can no longer raise privilege. Sandboxes set it first, and it's also a precondition for installing a system-call filter (section 8.4).

```mermaid
flowchart TB
  A["Process running as UID 10123<br/>calls execve(&quot;/usr/bin/passwd&quot;)"] --> Q{"no_new_privs set?"}
  Q -- no --> R["File is setuid root:<br/>new program runs as UID 0<br/>with capabilities"]
  Q -- yes --> S["setuid bit ignored:<br/>new program still runs<br/>as UID 10123, no extra rights"]
```
*Figure 8.2: starting a setuid program normally raises privilege; with `no_new_privs` it never can, which is why every sandbox sets that flag first.*

**Interview angle:** "Your daemon needs to listen on port 80 and nothing else. How do you run it?" Not as root. Give it its own UID, grant only `CAP_NET_BIND_SERVICE`, set `no_new_privs`, and empty the bounding set of everything else. If it's taken over, the attacker gets one unprivileged UID that can bind low ports.

## 8.3 Private views and resource limits: what you see, what you use

### The concept

These are two separate isolation problems, solved by two separate mechanisms.

**Private views (what a process can see).**

- **What it is:** giving a process its own private copy of one of the OS's global name tables, such as the list of process IDs, the filesystem tree or the set of network interfaces.
- **Why it exists:** a process can't attack what it can't name. If the sandbox's process list contains only its own processes, it can't send signals to, or debug, anything else. If its network table has no interfaces, it has no network.
- **How it works:** the OS keeps one table per *view* instead of one global table, and each process points to the view it belongs to. When the process asks "open `/data/x`" or "list processes", the kernel looks the name up in that process's view.
- **Other OSes:** FreeBSD jails, Solaris zones and Windows silos do the same. It's the basis of every **container** (a group of processes that share private views and limits, but still run on the host's kernel).

**Resource limits (what a process can use).**

- **What it is:** putting processes into groups and giving each group a quota of memory, CPU time, number of processes and disk I/O, plus counters of what it used.
- **Why it exists:** without quotas, one runaway task can starve the user interface of CPU, or use so much memory that the OS has to kill something important. A **fork bomb** (a program that creates processes in a loop) can fill the process table.
- **How it works:** every time a process in the group allocates memory, runs on a CPU or creates a child, the OS charges it to the group. When the group hits its limit, the OS slows it down, refuses the request, or kills a process *inside that group* rather than somewhere else.
- **Other OSes:** Windows calls these job objects.

Neither mechanism limits *which kernel code* a process can reach; that's section 8.4.

### In Linux

**Namespaces.** A **namespace** gives a process its own instance of one kind of global resource. A new process inherits its parent's namespaces, so programs see the normal system unless someone deliberately sets up a new view: isolation is opt-in, and nothing changes for ordinary programs. You create new ones with the `clone()` system call (start a child) or `unshare()` (move the caller) using `CLONE_NEW*` flags, and join an existing one with `setns()`.

| Namespace | What gets a private copy | Example inside a sandbox |
| --- | --- | --- |
| Mount | The filesystem tree (which filesystems are mounted where) | Read-only system files, a private empty `/tmp` |
| PID | Process ID numbers | The sandbox's first process is PID 1; it can't see or signal host processes |
| Network | Network interfaces, routes, ports, firewall rules | Only the loopback interface: no network at all |
| User | UID and GID numbers, and capabilities | UID 0 ("root") inside is an ordinary unprivileged UID outside |
| IPC | Older inter-process mechanisms (System V shared memory, POSIX message queues) | Can't attach to host shared memory by name |
| UTS | Hostname | Cosmetic |
| Cgroup | Which part of the cgroup tree (below) is visible | Can't see host groups |
| Time | Offsets for the clocks that count time since boot | Mostly for saving and restoring containers |

**One example, step by step.** On a system that allows unprivileged user namespaces, try:

```sh
unshare --user --map-root-user --net --pid --fork --mount-proc sh
```

1. `unshare` creates a new user namespace and writes a one-line translation table, "UID 0 inside = my UID outside", into the namespace's `uid_map`. So `id -u` prints `0`. Whenever the process touches something that belongs to the host, such as a host file, the kernel translates its UID back through that table and checks the *outside* UID, which is why "root" inside gains nothing outside.
2. It creates a new network namespace. `ip link` inside shows only `lo` (loopback), and that interface is down: no network.
3. It creates a new PID namespace and forks `sh` as PID 1 there, then mounts a fresh `/proc` (`--mount-proc` also implies a new mount namespace). `ps` inside shows only `sh` and `ps`.
4. Seen from the host, the same `sh` has an ordinary PID such as 4242 and an ordinary UID.

**Cgroups.** A **cgroup** (control group) is a named group of processes with resource limits. In cgroup v2, the version modern systems use, all groups form one tree of directories under `/sys/fs/cgroup`, and every process belongs to exactly one node. Each **controller** (memory, CPU, PIDs, I/O) enforces one kind of limit through files in that directory. Putting a process in a group is just writing its PID into a file:

```sh
cd /sys/fs/cgroup
echo "+memory +pids +cpu" > cgroup.subtree_control   # let children use these controllers
mkdir agent-sandbox
echo 512M          > agent-sandbox/memory.max
echo 64            > agent-sandbox/pids.max
echo "50000 100000" > agent-sandbox/cpu.max          # 50 ms of CPU per 100 ms: half a CPU
echo $PID          > agent-sandbox/cgroup.procs      # move the process in; children start in their parent's group
```

What each limit does when hit ([docs](https://docs.kernel.org/admin-guide/cgroup-v2.html)):

- **`memory.max`** is a hard cap. When the group reaches it, the kernel first tries to free memory belonging to the group (dropping cached file data, swapping). If it can't get under the cap, it runs the out-of-memory killer *inside the group*, killing one of the group's processes and nothing else. It kills inside the group because the limit is the group's: killing a process elsewhere wouldn't lower this group's usage. You'd notice an `oom_kill` count rising in `memory.events`.
- **`memory.high`** is a soft cap. Going over it never kills anything. Instead the group's processes are slowed down and pushed to free memory. Use it to throttle before the hard cap (section 1.9).
- **`pids.max`** caps the number of processes and threads. When reached, `fork()` and `clone()` fail with `EAGAIN`, which stops a fork bomb cold.
- **`cpu.max`** is "maximum microseconds of CPU per period". With `50000 100000`, the group may run for 50,000 µs (50 ms) in every 100,000 µs (100 ms) window: 50/100 = half of one CPU on average. Once it has used its 50 ms, it waits for the next window, so a task in it can stall for up to 50 ms. That is fine for a background agent and bad for anything drawing frames. `cpu.stat` counts how often the group was throttled this way. `cpu.weight` instead shares CPU proportionally when there's contention (section 6.10).
- **`io.max`** caps disk bandwidth or operations per second. **`cgroup.freeze`** stops every task in the group at once, useful for pausing a background app.

```mermaid
flowchart TB
  subgraph HOST["One host kernel"]
    direction LR
    subgraph NS["Sandbox's namespaces (what it SEES)"]
      direction TB
      P1["PID namespace:<br/>its first process is PID 1<br/>(host sees PID 4242)"]
      M1["Mount namespace:<br/>read-only /system,<br/>private empty /tmp"]
      N1["Network namespace:<br/>loopback only"]
      U1["User namespace: UID 0 inside =<br/>UID 100000 outside"]
    end
    subgraph CG["cgroup v2 tree (what it may USE)"]
      direction TB
      R["/sys/fs/cgroup"] --> SYS["system<br/>(daemons)"]
      R --> APPS["apps"]
      APPS --> FG["foreground<br/>cpu.weight=1000"]
      APPS --> SBX["agent-sandbox<br/>memory.max=512M<br/>pids.max=64<br/>cpu.max=50000 100000"]
    end
  end
```
*Figure 8.3: namespaces change what a process can see; cgroups cap what it can consume. Both are just attributes the kernel attaches to each process; there is still only one kernel.*

**User namespaces deserve a warning.** They let an *unprivileged* process become "root" inside its own namespace, holding capabilities over the resources that namespace owns (its own network stack, its own mounts). That's what makes containers without real root possible. The price is that large amounts of kernel code, such as network configuration and filesystem mounting, become reachable by any user. That code was written when only real root could call it, so it was never hardened against hostile callers, and it has been a steady source of exploitable kernel bugs. So devices usually let only the system's sandbox launcher create them. Recent Ubuntu releases, for example, block unprivileged user namespaces by default through AppArmor (section 8.5); on this book's test machine the `unshare` example above fails with "Operation not permitted" for that reason.

**Interview angle:** "Namespaces, cgroups, seccomp in one word each?" See, use, call.

## 8.4 System-call filtering: which kernel entry points exist

### The concept

**What it is.** A system-call filter is a small rule set, attached to a process, that the kernel runs at the start of every system call that process makes, and that answers "allow", "fail with an error" or "kill the process".

**Why it exists.** The system-call interface is the kernel's **attack surface**: every call a process can make is kernel code that an attacker can feed crafted arguments. Linux has several hundred system calls; an image decoder needs perhaps a dozen (read, write, allocate memory, exit). Every call you remove is kernel code the attacker can no longer reach, including any bugs in it.

**When it runs.** On every system call, before the kernel does any work for it. A process installs the filter on itself, usually right after it starts and before it reads any untrusted input.

**How it works, following one example.** A decoder process has a filter that allows `read`, `write`, `mmap` and `exit`, and kills on anything else.

1. The decoder is taken over by a malicious image. The attacker's code tries to open `/data/photos` by issuing the `openat` system call.
2. The CPU enters the kernel. Before looking at the path, the kernel runs the process's filter with the system-call number and the raw argument values.
3. The filter sees that the number is `openat`, which isn't on the allow-list, and returns "kill".
4. The kernel kills the process. `openat` never ran, so no file-system code was exposed.

Two properties of any such filter:

- **It sees register values, not memory.** It can compare an argument with a constant ("flags must not include write"), but it can't follow a pointer to read a path string. That's a limitation. It's also a strength: it can't be fooled by a **time-of-check-to-time-of-use (TOCTOU) race**, where a program passes a pointer to an innocent string, lets the check approve it, and then has a second thread swap the string for `/etc/shadow` before the kernel reads it.
- **It's one-way.** A process can add stricter filters but never remove or loosen one, because the code that would remove it is exactly the attacker's code. Child processes inherit them, for the same reason `no_new_privs` is inherited: otherwise starting a child would escape.

Other OSes: OpenBSD's `pledge()` declares coarse groups of allowed calls ("stdio", "rpath"). macOS and iOS apply sandbox profiles inside the kernel. Windows can block a process from the whole graphics system-call table.

### In Linux

**seccomp** ("secure computing") is Linux's system-call filter, and its programmable form is called **seccomp-bpf** ([docs](https://docs.kernel.org/userspace-api/seccomp_filter.html)).

**BPF** here means classic BPF (Berkeley Packet Filter): a tiny instruction set, originally made for filtering network packets, that the kernel can run safely. A classic BPF program can only jump forward, so it can't loop, and a program of at most 4,096 instructions therefore finishes in at most 4,096 steps. That bound matters because the filter runs on every system call: the kernel can accept a filter from an unprivileged process knowing it can't hang the kernel. The kernel also checks the program before accepting it. A seccomp filter is one such program.

- **Its only input** is `struct seccomp_data`, a small record the kernel fills in for each call: the system-call number (`nr`), the architecture (`arch`), the address of the calling instruction, and the six argument values as raw numbers. There are no pointers to follow.
- **Its output is an action.** From strongest to weakest: kill the whole process, kill the thread, send the signal `SIGSYS` (which the process can catch), fail the call with a chosen error number such as `EPERM`, notify a supervisor process (below), let a debugger decide, log and allow, allow. If several filters are stacked, all run, and the strongest action wins. It has to be that way round: if the newest filter won, a compromised process could install an "allow everything" filter on top and undo the sandbox.
- **Installing one** requires `no_new_privs` (section 8.2) or `CAP_SYS_ADMIN`. Otherwise a sandboxed process could install a strange filter and then run a setuid program, whose privileged code would misbehave when calls it relies on suddenly fail.

**The architecture pitfall.** A Linux kernel can accept system calls from more than one **ABI** (application binary interface: the convention for which instruction enters the kernel, which registers hold the arguments and which number means which call). A 64-bit x86 kernel can accept native 64-bit calls, old 32-bit calls and **x32** calls (64-bit registers with 32-bit pointers), and the numbers differ: in the 64-bit ABI number 2 is `open`, but in the 32-bit ABI number 2 is `fork`. So a filter must check `arch` before trusting `nr`.

x86-64 has a second trap. x32 calls report the same `arch` value as native 64-bit calls (`AUDIT_ARCH_X86_64`) but set bit 30 of the number. A deny-list that only says "deny `nr == mkdirat`" can be bypassed by calling `mkdirat | 0x40000000`. So a deny-list must reject any number with bit 30 set. Allow-lists, which kill everything not listed, are safer anyway.

```mermaid
flowchart LR
  E["System call entry"] --> A{"arch is the<br/>native ABI?"}
  A -- no --> K["Kill process"]
  A -- yes --> X{"x86-64 only:<br/>bit 30 set in nr<br/>(an x32 call)?"}
  X -- yes --> K
  X -- no --> L{"nr in the allow-list?"}
  L -- yes --> AL["Allow: kernel runs the call"]
  L -- "needs a decision" --> U["Notify a supervisor:<br/>it decides or acts<br/>on the sandbox's behalf"]
  L -- no --> D["Fail with EPERM, or kill"]
```
*Figure 8.4: a filter is a decision tree on the system-call number. The architecture checks come first because the same number means different calls under different ABIs.*

This demo denies `mkdirat()` with `EPERM`, kills foreign ABIs and x32 calls, and lets everything else through. Notice the order: architecture, then the x32 bit, then the call number.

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

The full file also builds on arm64 and tests that the x32 alias really dies. A real sandbox inverts the logic: allow a short list and kill on everything else. In practice you'd write it with **libseccomp** (a C library that generates the BPF from readable rules), or as configuration (`SystemCallFilter=` in a systemd service file, Chapter 18), not raw BPF.

**How you'd notice it.** A process killed by its filter dies with `SIGSYS`, and with kernel auditing on, a `type=SECCOMP` record names the call number. `grep Seccomp /proc/<pid>/status` prints `2` for a process running under a filter. To build an allow-list, run the program under `strace -c`, which counts every system call it makes, or install the filter with the "log" action first and read the log.

**Notifying a supervisor.** The `SECCOMP_RET_USER_NOTIF` action pauses the calling thread and forwards the call to a separate supervisor process, which can refuse it or perform it on the sandbox's behalf. Container managers use it to emulate `mount` for containers that aren't allowed to mount. The trap: if the supervisor reads arguments from the sandbox's memory (say, a path), it's back to the TOCTOU race above, because another sandbox thread can change that memory after the check.

## 8.5 Mandatory access control

### The concept

**What it is.** Mandatory access control (MAC) is a system-wide access policy, loaded at boot, that no process can change or bypass, including the superuser.

**Why it exists.** DAC (section 8.2) fails in exactly the case you care about. A compromised daemon can do anything its identity allows, and if it runs as root, that's everything. MAC adds a second check that depends on *what kind of program* is asking, not on *which user* it runs as.

**The common form, type enforcement:**

1. **Every subject and object gets a label.** A process might be labelled `media_parser`; the user's photo files might be labelled `user_photos`. A process's label is called its **domain**; a file's label is its **type**.
2. **The policy is an allow-list** of rules of the form "domain D may do operation O on objects of type T". Anything not listed is denied, for every user, including root.
3. **Domains change only when a program starts.** Rules say "when a process in domain A starts the program file labelled X, the new process runs in domain B". A process can't just switch domains, because a domain describes *which program* is running: at program start the kernel knows exactly which file, with which label, is being loaded, whereas a running process asking to switch could be attacker code asking for more power.
4. **The checks sit inside the kernel**, at every security-relevant operation, so they're always invoked (the reference-monitor property of section 8.1).

**One example, step by step.** A media-parsing daemon runs as root in domain `media_parser`. A crafted video takes it over.

1. The attacker's code calls `open("/data/photos/img1.jpg")`.
2. DAC is checked first. The caller is root, so DAC allows it.
3. The kernel then asks the MAC policy: may domain `media_parser` read files of type `user_photos`? There is no such rule.
4. The open fails with "permission denied", and the kernel logs the denial. Root was not enough.

Other OSes: iOS and macOS confine every app with a kernel sandbox profile. Windows labels processes and objects with **integrity levels**, so a low-integrity process (a browser tab) can't write to higher-integrity objects.

### In Linux

**LSM hooks.** MAC plugs into Linux through the **Linux Security Modules (LSM)** framework: a set of hook functions placed at every security-relevant point in the kernel, where a loaded security module gets a chance to say no. For example, `security_file_open()` is the hook called whenever any file is opened, after the normal DAC check. Several modules can be stacked; most consumer devices use **SELinux**, and Android requires it.

**SELinux labels.** An SELinux label (a **security context**) has four or five colon-separated parts: user, role, type, sensitivity level and optional categories. On Android an app process looks like `u:r:untrusted_app:s0:c512,c768`:

- `u` and `r` are the SELinux user and role. On Android they're nearly always these fixed values, and files use the role `object_r`.
- `untrusted_app` is the **type** (for a process, its domain). Almost all policy rules are about types.
- `s0` is the sensitivity level, unused on Android beyond this default.
- `c512,c768` are **categories**. Every third-party app runs in the same `untrusted_app` domain, so types alone can't tell two apps apart. Android therefore gives each app its own pair of categories, derived from its UID, and the policy only lets a process open files whose categories match its own. Two apps in the same domain still can't open each other's files.

**What happens on a check, step by step.** Checks happen on nearly every file open, read and socket operation, and searching the full policy each time would be slow. So SELinux remembers recent decisions in the **access vector cache (AVC)**, a lookup table keyed by (source type, target type, object class), which turns most checks into one hash-table lookup. That's why its denials are logged with the prefix `avc:`.

```mermaid
sequenceDiagram
  participant P as Process<br/>(domain sensord)
  participant K as Kernel open() path
  participant L as SELinux hook
  participant A as Decision cache (AVC)
  participant Pol as Loaded policy
  P->>K: open("/sys/.../calib", O_RDONLY)
  K->>K: DAC check: owner and mode bits
  K->>L: security_file_open()
  L->>A: may sensord read a sysfs file?
  A->>Pol: cache miss: look up the rules
  Pol-->>A: no allow rule
  A-->>L: denied (and cached)
  L-->>K: -EACCES, write "avc: denied" to the log
  K-->>P: open() fails: Permission denied
```
*Figure 8.5: SELinux is a second check that runs after the normal owner-and-mode check. Most checks hit the cache; the first miss consults the policy.*

**Domain transitions** happen on `execve()`. When `init` (the first user-space process, which starts system daemons) executes a file labelled `sensord_exec`, the policy says the new process enters domain `sensord`.

**`neverallow` rules** are assertions checked when the policy is compiled: "no app domain may ever write to system files". A policy that violates one doesn't build, so a careless rule added later is caught before it ships.

**Enforcing vs. permissive.** In permissive mode SELinux logs what it would deny but allows it. That's for developing a new policy, because you see every missing rule at once instead of one crash at a time. It's never for shipping, because a permissive policy enforces nothing. `getenforce` prints the current mode.

Policy for a sensor daemon, in Android's policy language. The macros expand to plain type and allow rules; `allowxperm` restricts which `ioctl` command numbers are allowed. (`ioctl` is the catch-all system call for device-specific commands on an open file, the same call your VMM uses for every KVM request.)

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

Read it as: a process in domain `sensord` (`scontext`, the source) tried to `read` an object of class `file` whose type is `sysfs` (`tcontext`, the target), and it was blocked (`permissive=0`). The right fix is to give that one sysfs file its own type and allow only that. Allowing `sensord` to read all of `sysfs` would quietly hand it hundreds of unrelated files.

**How the layers fit.** seccomp decides which system calls exist at all. SELinux decides which objects those calls may touch, down to individual `ioctl` commands. Android apps get both, plus a per-app UID and per-app categories.

Other security modules you may be asked about:

- **AppArmor** confines programs with profiles written as file paths ("this program may read `/etc/foo`") instead of labels. Ubuntu and SUSE use it.
- **Landlock** lets an *unprivileged* process restrict its own file access (and, in newer kernels, some network access), with no administrator policy. It's useful for an app sandboxing its own helper.
- **Yama** restricts `ptrace` (the debugging system call that can read and write another process's memory) so a process may debug only its own descendants.
- **Lockdown** stops even root from modifying the running kernel: no writing raw physical memory through `/dev/mem`, no loading unsigned kernel modules.

## 8.6 Verified boot, integrity of the system image, and measured boot

### The concept

Every protection above assumes the OS itself is genuine. If an attacker can replace the kernel or the SELinux policy on flash, the sandboxes are fiction. Boot security establishes that the code running is the code the vendor shipped.

**Two tools it builds on.**

- A **hash** (for example SHA-256) is a short fingerprint of any amount of data, 32 bytes for SHA-256. Changing one bit of the data changes the hash completely, and nobody can find different data with the same hash: there are 2^256 possible values, and the function is designed so that searching is the only way, which would take far longer than the age of the universe.
- A **digital signature** lets a vendor vouch for data. The vendor signs the data's hash with a **private key** that never leaves its build servers. The device holds the matching **public key**, which can check a signature but can't create one.

**Verified boot (the chain of trust).**

- **What it is:** each boot stage checks the signature of the next stage before running it.
- **Why it exists:** so that malware written to flash, by an app or by someone with physical access, is refused at the next boot instead of running with full privilege.
- **Where it starts:** the first code to run is the **boot ROM**, which is baked into the chip and can't be changed. It trusts a hash of the vendor's public key that the factory burns into **one-time-programmable fuses** (bits that can be set once and never cleared). Fuses store a hash rather than the key itself because fuse bits are scarce: a SHA-256 hash is 32 bytes, while an RSA-4096 public key is 512 bytes. The key travels with the bootloader on flash, and the ROM accepts it only if its hash matches the fuses. Together the ROM and fuses form the **root of trust**: the one thing the device trusts without checking, which is acceptable only because nobody can change it after the factory.

How it works on power-on, following one boot:

1. The boot ROM reads the bootloader from flash, checks that the bootloader's public key matches the hash in the fuses, and checks the bootloader's signature with it. Only then does it jump to the bootloader.
2. The bootloader checks the signature on the kernel and on a small signed metadata block that lists what the rest of the system should look like.
3. The bootloader checks the image's version number against a stored minimum (rollback protection, below), then starts the kernel.
4. The kernel checks each block of the system image as it's read (the hash tree, below).
5. If any check fails, the device refuses to boot that image, falls back to a second copy, or shows a warning.

**Checking a large image cheaply: a hash tree.** The system image is gigabytes, too big to hash completely at every boot. Instead, build a **hash tree** (Merkle tree): hash every block, put those hashes in blocks and hash *those*, and so on up to one **root hash**. Sign only the root. Then check each block lazily, the first time it's read: hash it and compare with its parent, and the parent with *its* parent, up to the signed root.

Why this catches any change: if an attacker modifies one data block, its hash no longer matches the entry in its parent. To hide that, they'd have to change the parent, which changes the parent's hash, and so on up to the root. The root is signed, and they can't produce a new signature without the vendor's private key. Why it's cheap: only blocks that are actually read get hashed, and hashing 4 KB takes microseconds, so boot doesn't wait for gigabytes of hashing.

**Rollback protection.** An old image is still validly signed, and it may have known holes. So each image carries a version number, and the device keeps a minimum allowed version in storage that software can only increase (if software could lower it, an attacker would lower it first). The bootloader refuses anything older.

**Measured boot** answers a different question. Instead of refusing, each stage **records** ("measures") a hash of the next stage into special hardware registers that can only be appended to, never reset until reboot. Later:

- **Attestation:** the device can prove to a server what it booted. The hardware signs the recorded values with a key it never reveals, and the server compares them with known-good values.
- **Sealing:** a secret can be locked so the hardware releases it only if the recorded values match. A disk key sealed to "the genuine OS booted" can't be unlocked from a tampered one.

**Writable user data** can't be signed, because it changes all the time. So it's **encrypted** instead, with keys held in secure hardware and tied to both the boot state and the user's passcode.

```mermaid
flowchart LR
  ROM["Boot ROM<br/>can't be changed;<br/>key hash in fuses"] -- "checks signature" --> BL["Bootloader<br/>checks signature<br/>and minimum version"]
  BL -- "checks signature" --> K["Kernel<br/>holds the signed<br/>root hash"]
  K -- "checks each block<br/>as it's read" --> SYS["System image<br/>read-only"]
  K -- "unlocks with keys from<br/>secure hardware" --> UD["User data<br/>encrypted, not signed"]
```
*Figure 8.6: integrity is checked link by link from code that can't be changed. User data is the one stage protected by encryption instead of a signature, because it changes.*

**One-line contrast:** verified boot *prevents* running bad code; measured boot *proves* what code ran. Devices use both. iPhones, Android phones and Chromebooks all ship verified boot rooted in ROM.

### In Linux

**dm-verity.** The **device mapper** is a Linux framework that creates a virtual block device (a disk-like device) on top of a real one and transforms every read or write that passes through it. **dm-verity** is the device-mapper target that checks each block of a read-only device against a hash tree before returning it ([docs](https://docs.kernel.org/admin-guide/device-mapper/verity.html)). It extends the chain of trust past the kernel to every block of the system image:

1. At build time, hash every 4 KB data block with SHA-256 (32 bytes each). A 4 KB hash block holds 4096 / 32 = 128 hashes. For a 4 GB image: 4 GB / 4 KB = 1,048,576 data blocks, whose hashes fill 1,048,576 / 128 = 8,192 hash blocks (32 MB). Those need 8,192 / 128 = 64 blocks one level up, which fit in 1 block above that, whose hash is the **root hash**. The whole tree is about 32 MB, 0.8% of the image.
2. The root hash is signed as part of the boot image metadata (on Android, in the `vbmeta` partition that the bootloader verifies) and handed to the kernel, which is already trusted.
3. When a program reads a file, the kernel reads the data block, hashes it, and compares it with the entry in its parent hash block. That hash block is itself checked against its parent, up to the root. Verified hash blocks stay cached, so most reads cost one hash.
4. A mismatch fails the read with an I/O error, or restarts the device, depending on the configured mode.

![Figure 8.7: dm-verity hash tree](../figures/fig-8-5-dm-verity-tree.svg)
*Figure 8.7: a 4 GB image has a hash tree of about 32 MB (0.8%). Changing any data byte changes a leaf hash, which no longer matches its signed ancestors.*

- dm-verity gives **integrity, not secrecy**, and only for read-only data. That's why the system image is read-only and updates replace it whole (section 12.1).
- Optional **forward error correction** stores a little extra data so a few corrupted flash blocks can be repaired instead of failing the read.
- **Rollback index:** Android's bootloader stores the minimum version in fuses or in an **RPMB** partition (a replay-protected area of flash that only the secure hardware can write, so a normal-world attacker can't lower it). Raise it only after the new image has booted successfully. If you raised it first and the new image then failed to boot, the device would refuse the old, working image too, and couldn't boot at all (section 12.1).

**Measured boot.** On PCs and servers, the recording hardware is a **TPM** (Trusted Platform Module: a small security chip, or firmware acting like one). It has **Platform Configuration Registers (PCRs)** that can only be "extended":

`PCR_new = SHA256(PCR_old || hash(next stage))`

Following one boot: the PCR starts at all zeros. Firmware extends it with the bootloader's hash, the bootloader extends it with the kernel's hash, and so on. The final value depends on every stage *and their order*. No software can set it to a chosen value, because "extend" is the only way to write a PCR: to reach a target value you'd need to find an input whose hash produces it, which is exactly what a secure hash makes infeasible.

```mermaid
flowchart LR
  Z["PCR = 0000..."] -- "extend with<br/>hash(bootloader)" --> A["PCR = H(0 || h_BL)"]
  A -- "extend with<br/>hash(kernel)" --> B["PCR = H(prev || h_K)"]
  B -- "extend with<br/>hash(next stage)" --> C["Final PCR<br/>signed in an attestation<br/>or used to unseal a key"]
```
*Figure 8.8: each stage folds its successor's hash into the register. A different kernel gives a different final value, so a sealed key won't unlock.*

Devices without a TPM often use **DICE** (Device Identifier Composition Engine, an industry standard), where each stage derives the next stage's secret from its own secret and the next stage's hash, so a modified stage simply gets a different secret.

**User data encryption.**

- **fscrypt** encrypts individual directories with their own keys, so each user's files unlock only with that user's credential. Android uses it for app and user data.
- **dm-crypt** is the device-mapper target that encrypts a whole partition with one key.
- The keys live in a **TEE** (Trusted Execution Environment: on Arm, the TrustZone "secure world", a hardware-isolated mode running its own small OS whose memory the normal kernel can't read) or in a separate **secure element** chip. The keys are bound to the verified boot state and the user's passcode, and the hardware limits how fast passcodes can be guessed. Chapters 17 and 18 cover storage encryption and key handling.

## 8.7 Exploit mitigations in the kernel

### The concept

**What an exploit is.** An exploit is the technique that turns a bug into control: the bug lets the attacker corrupt something, and the exploit arranges for that corruption to make the kernel do the attacker's bidding. Mitigations don't remove bugs; each one makes one step of the exploit fail or much harder. To pick mitigations, you need to know the steps.

**The steps of a typical kernel exploit, following one example.** An unprivileged app finds a bug in a driver's `ioctl` handler.

1. **The bug.** Most kernel exploits start from a **memory-safety bug**. A **buffer overflow** writes past the end of an array into whatever sits next to it. A **use-after-free** keeps using memory after it was freed, by which time something else may live there. In our example, the handler frees an object but keeps a pointer to it.
2. **Find the kernel.** To overwrite something useful, the attacker needs to know where kernel code and data are. They look for an **information leak**: any path that copies a kernel address out to user space.
3. **Corrupt memory.** The attacker makes the kernel allocate an object they control in the freed slot, so the stale pointer now points at attacker-chosen bytes. Targets include a **function pointer** (an address the kernel will later call), a **return address** on the stack (where a function jumps back to when it finishes), or the attacker's own `cred` record.
4. **Hijack.** When the kernel calls through the corrupted pointer, it runs code of the attacker's choosing. Since data pages can't be executed (below), attackers reuse existing kernel code: **return-oriented programming (ROP)** chains small existing snippets that each end in a "return" instruction, steering execution by writing a fake list of return addresses.
5. **Escalate.** The usual goal is to set the attacker's UIDs to 0 and clear their sandbox restrictions, then escape to the rest of the device.


The generic mitigations, all of which the Windows, macOS and Linux kernels use in some form:

- **Randomise the layout** so the attacker doesn't know where kernel code and data are. One leaked address defeats it, so also hide kernel addresses from logs and diagnostic files.
- **Code is read-only and data is non-executable,** so bytes the attacker writes into memory can't be run as instructions.
- **The kernel can't execute or casually read user memory.** The CPU faults if it tries, except inside the few routines that copy to and from user buffers on purpose. Otherwise an attacker could build fake kernel structures, or code, in their own memory and point the kernel at them.
- **Protect return addresses**, with a random value (a **canary**) placed before them and checked before returning, a separate shadow copy of return addresses, or a cryptographic signature stored in the pointer itself.
- **Control-flow integrity (CFI)**: check before every indirect call or jump that the target is a legitimate function of the expected type.
- **Shrink the attack surface,** because the cheapest bug to defend against is code the attacker can't reach.

```mermaid
flowchart LR
  B["1. Bug<br/>use-after-free,<br/>overflow"] --> I["2. Find the kernel<br/>leak an address"]
  I --> C["3. Corrupt memory<br/>function pointer,<br/>return address,<br/>identity record"]
  C --> H["4. Hijack<br/>run attacker's choice<br/>of existing code"]
  H --> E["5. Escalate<br/>become root, then<br/>escape the sandbox"]
  B -.- M1["Memory-safe code,<br/>bug-finding tools"]
  I -.- M2["Randomised layout,<br/>hide kernel addresses"]
  C -.- M3["Canaries before<br/>return addresses"]
  H -.- M4["Kernel can't run or read<br/>user memory; check every<br/>indirect jump and return"]
  E -.- M5["System-call filter,<br/>MAC policy,<br/>VM boundary"]
```
*Figure 8.9: each mitigation breaks one step. Attackers who can't hijack control flow switch to **data-only attacks** (for example overwriting their own identity record without running any code), which is why steps 1 and 5 still matter.*

### In Linux

| Mitigation | Stops the attacker from... | x86-64 | arm64 |
| --- | --- | --- | --- |
| KASLR | Knowing where kernel code and data are | `CONFIG_RANDOMIZE_BASE` | Same; needs a random seed from the bootloader |
| Non-executable data, read-only code | Writing instructions into kernel memory and running them | NX | XN/PXN |
| Supervisor-mode execution prevention | Making the kernel jump into code in user memory | SMEP | PXN on all user pages |
| Supervisor-mode access prevention | Making the kernel read fake structures from user memory | SMAP | PAN |
| Stack protector | Overwriting a return address with a stack overflow | `CONFIG_STACKPROTECTOR_STRONG` | Same |
| Backward-edge CFI | Overwriting return addresses (ROP) | none in the kernel (shadow stacks cover user space) | PAC, `CONFIG_SHADOW_CALL_STACK` |
| Forward-edge CFI | Pointing a function pointer at arbitrary code | kCFI, IBT | kCFI (`CONFIG_CFI_CLANG`), BTI |
| Hardened usercopy | Over-copying a heap object to or from user space | `CONFIG_HARDENED_USERCOPY` | Same |
| Memory tagging | Using freed or out-of-bounds memory at all | none | MTE |

(`CONFIG_*` names are kernel build options: features you switch on when compiling the kernel.)

What each name means:

- **KASLR** (kernel address space layout randomisation) loads the kernel at a different random address every boot, so addresses an attacker hard-codes are wrong. Its weakness is that the whole kernel image moves by *one* offset: if the attacker leaks the address of any one known function, leaked address minus normal address = the offset, and now they know where everything is. Pair it with the `kptr_restrict` and `dmesg_restrict` settings (files under `/proc/sys/kernel/`), which hide kernel addresses in `/proc` files and keep unprivileged users from reading the kernel log, the two classic leak sources.
- **NX / XN** ("no execute" / "execute never") are page-table bits that make the CPU refuse to run instructions from a page. The kernel sets them on all its data.
- **SMEP and SMAP** (x86) and **PXN and PAN** (Arm) are CPU features that make the CPU fault if kernel code executes user memory (SMEP, PXN) or reads or writes it (SMAP, PAN). The kernel touches user memory legitimately only inside `copy_from_user()` and `copy_to_user()`. These are the only sanctioned ways to read or write through a pointer a user program passed in: they check that the address really is in user space, briefly open access, copy, close access again, and return an error instead of crashing if the address is bad.
- **The stack protector** has the compiler place a random canary between local arrays and the return address, and check it before the function returns. An overflow writes bytes in order, upward from the array, so to reach the return address it must first overwrite the canary, and the attacker doesn't know the random value to write back. The check fails and the kernel panics instead of returning to the attacker's address.
- **The shadow call stack** (arm64) keeps a second copy of every return address on a separate stack and returns using that copy. An overflow of a local array runs over the normal stack, which holds the arrays; the shadow stack is somewhere else in memory, at an address kept in a dedicated register rather than on the stack, so the overflow can't reach it.
- **PAC** (Arm pointer authentication) signs a return address with a secret key, storing the signature in the pointer's unused top bits, and checks it before use. Those top bits are free because a 64-bit pointer has far more bits than the address space uses (a 48-bit address space leaves up to 16 spare). The key lives in CPU registers that the attacker's code can't read, so they can't compute a valid signature for an address of their choosing, and a forged address fails the check.
- **kCFI** (kernel control-flow integrity, built with the Clang compiler) stores a hash of each function's type just before the function. Before an indirect call, the caller checks that hash against the type it expects, so a hijacked function pointer can't land on an arbitrary function. **IBT** (Intel) and **BTI** (Arm) are the hardware version: an indirect jump faults unless it lands on a special "landing pad" instruction at a function start.
- **Hardened usercopy** makes `copy_to_user()` and `copy_from_user()` check that the kernel buffer lies entirely inside one heap object (or the current stack frame). The check is possible because the kernel's allocator knows the size of every object it handed out. A wrong length, which would otherwise copy a neighbouring object out to the attacker or overwrite it, becomes a clean failure.
- **MTE** (Arm Memory Tagging Extension) gives every 16 bytes of memory a 4-bit tag, and stores a tag in the unused top bits of every pointer. The allocator gives each new object a tag and retags it when freed. A load or store whose pointer tag doesn't match the memory's tag faults. A stale pointer still carries the old tag after the memory is freed and retagged, so using it faults. With 4 bits there are 16 tags, so a random mismatch is caught 15 times in 16; allocators can also choose tags so that neighbouring objects always differ, which makes a linear overflow into the next object always caught.

**Tools that find bugs before attackers do.** **KASAN** (kernel address sanitizer) checks every memory access in a debug build; its hardware-tag mode uses MTE and is cheap enough for some production use. **KFENCE** is a low-overhead detector that guards a random sample of allocations, cheap enough to run on shipping devices. **Fuzzing** (feeding random, coverage-guided system calls, as syzkaller does) finds the bugs in the first place.

**What ships on phones (2025–26).** Android's GKI arm64 kernel builds in kCFI (`CONFIG_CFI_CLANG`), the shadow call stack, hardened usercopy, KFENCE and hardware-tag KASAN; pointer authentication is on by default on CPUs that have it. **MTE** is supported from Pixel 8 (Tensor G3) on, but off by default: a developer option, and turned on by Android 16's opt-in **Advanced Protection** mode. Apple went further: on iPhone 17 / A19, **Memory Integrity Enforcement** runs Enhanced MTE in synchronous mode, always on, for the kernel and over 70 user-space processes, together with type-segregated allocators ([Apple](https://security.apple.com/blog/memory-integrity-enforcement/)).

The trade-off to state: in **synchronous** mode, a tag mismatch faults on the exact bad instruction, so the access never completes and can't be exploited, but every access pays for the check. In **asynchronous** mode, mismatches are only recorded and reported later (for example at the next entry into the kernel). That's cheaper and fine for finding bugs in the field, but it leaves a window in which an exploit can act.

**Shrinking the attack surface in Linux.** Each of these removes a large, bug-prone path from what an unprivileged app can reach:

- Build out unused drivers and filesystems.
- Don't ship **debugfs**, the kernel's debugging filesystem, which exposes internal state with little hardening.
- Disable **unprivileged BPF** (letting any user load the extended BPF programs that can run inside the kernel) and unprivileged **userfaultfd** (letting a program handle page faults for its own memory, which attackers use to pause the kernel at a chosen moment).
- Restrict user namespaces (section 8.3) and **io_uring** (a fast asynchronous I/O interface with a large, frequently patched implementation; section 3.5).
- Require signed kernel modules, and enable lockdown (section 8.5).
- Nice to know: **`mseal()`** (Linux 6.10) lets a process seal a memory mapping so it can't later be unmapped, remapped or have its protections changed. That stops an attacker from making read-only code or data writable. Google added it with Chrome's JIT compiler in mind.

**Interview angle:** "KASLR is on; are we safe?" No: one leaked address reveals the random offset, and then everything is where it always was. KASLR raises the cost of an exploit; it doesn't remove bugs. Defence in depth means shrinking the attack surface, memory-safety tooling (KASAN, fuzzing, Rust for new drivers, Chapter 10), and a sandbox that limits the damage when everything else fails.

## 8.8 Designing a sandbox for an app or an untrusted agent workload

### The concept

Prompt: "An on-device agent downloads and runs code (a script, a tool, a plugin). Sandbox it." Layer controls so that each covers a different failure, then route everything sensitive through a broker:

1. **Identity.** A fresh identity and its own MAC domain for each sandbox instance, so both owner checks and the system policy separate it from apps and from other sandboxes.
2. **View.** A private view of files, processes and network: read-only system files, private scratch space, no network by default.
3. **Kernel entry points.** No privileges at all, and a system-call allow-list sized to what the script runtime actually uses.
4. **Resources.** Quotas on memory, CPU and number of processes, so a runaway task can't starve the user interface.
5. **A broker for everything privileged.** Opening a user file, a network request, the microphone: the sandbox asks a broker over IPC. The broker checks policy and user consent, then passes back a handle to exactly that one resource. Section 12.5 designs the broker; section 18.2 covers the IPC.
6. **Escalate to a VM for the riskiest work.** A lightweight VM costs tens of megabytes and a slower start, and buys a boundary that survives a kernel exploit.

**Following one example through.** The agent downloads a script that, among useful work, tries to upload the user's photos.

1. The script calls `open("/data/photos/...")`. The path doesn't exist in its private file view, so the open fails with "no such file".
2. It tries to open a network socket. It has no network interface, so the connection fails.
3. It tries an unusual system call to probe for kernel bugs. The filter kills it.
4. Its legitimate task needs one photo the user picked. It asks the broker "give me the photo the user selected". The broker learns from the kernel which sandbox is asking, shows a consent prompt, and returns an open handle to that one file, read-only.
5. If the script loops allocating memory, the memory quota kills it, not the camera app.

```mermaid
flowchart LR
  subgraph SBX["Sandbox: own identity + MAC domain"]
    A["Agent code<br/>(untrusted)"]
  end
  A -- "allowed system calls only" --> KER["Kernel"]
  A -- "request over IPC" --> BR["Broker<br/>(small, trusted)"]
  BR -- "who is calling?<br/>(answer from kernel)" --> KER
  BR -- "ask user if needed" --> UI["Consent UI"]
  BR -- "returns a handle for<br/>one file or stream" --> A
  CG["Quotas:<br/>memory, CPU, processes"] -.-> SBX
```
*Figure 8.10: the sandbox can do little by itself; everything sensitive goes through a broker that checks who is asking and hands back a narrowly scoped handle.*

**Secure IPC rules.**

- **Learn the caller's identity from the kernel, never from the message.** A message saying "I am the camera app" proves nothing; the kernel's record of which process sent it does.
- **Parse every field as hostile input.** The broker is privileged, so a parsing bug in it is a privilege escalation.
- **Hand back handles, not names.** If the broker checks a path and returns the path, the sandbox can swap what the path points to between the check and the open (TOCTOU). If the broker opens the file and returns the open handle, the check and the use refer to the same object.

**Process sandbox or VM?**

|  | Process sandbox | Virtual machine |
| --- | --- | --- |
| Shared with the host | The whole kernel | A small hypervisor and a few virtual devices |
| Attack surface | The allowed system calls | Hypercalls and device emulation |
| Memory overhead | Small | A guest kernel plus its own file cache |
| Start time | Milliseconds | Longer; depends on guest boot |
| Survives a kernel exploit | No | Yes |

### In Linux

The six steps become:

1. A fresh UID and its own SELinux domain.
2. New mount, PID, network and IPC namespaces, with a private in-memory filesystem (`tmpfs`) for scratch space.
3. `no_new_privs`, all capabilities dropped, and a seccomp allow-list recorded in testing (`strace -c` or the seccomp log action). `ptrace`, `bpf`, `mount`, `keyctl` and `userfaultfd` are always out.
4. A cgroup with `memory.max`, `pids.max` and `cpu.max`.
5. A broker reached over a Unix-domain socket or Binder:
   - **Binder** is Android's IPC mechanism, a kernel driver that delivers calls between processes. The kernel attaches the caller's UID, PID and SELinux context to every call, so the receiver can trust them.
   - On a **Unix-domain socket**, the broker asks the kernel for its peer's identity with the `SO_PEERCRED` socket option, which returns the UID, GID and PID the kernel recorded when the peer connected. A PID can be reused after a process exits, so `SO_PEERPIDFD` instead returns a **pidfd**: a file descriptor that refers to that exact process and can't be confused with a later one.
   - The broker passes open files back with **`SCM_RIGHTS`**: a control message attached to `sendmsg()` that makes the kernel install copies of the sender's file descriptors into the receiver. This is how a handle travels between processes.
6. On Android, a protected VM under **pKVM** (Android's hypervisor mode, in which the host kernel can't read guest memory; Chapter 4) for the riskiest code.

You've seen file descriptors as capabilities in KVM: the VM and vCPU file descriptors *are* the permission to drive that VM, and passing one to another process passes that power.

**As a VMM engineer, say it like this:** "A process sandbox is only as strong as the host kernel's system-call surface; a VM moves the boundary to the hypervisor and a handful of virtio devices, which I've spent years hardening from the VMM side. I'd use a process sandbox by default for latency and memory, and a VM for code we didn't write."

## Self-test

1. What three properties must a reference monitor have, and why does that make kernel bugs so serious?
   <details><summary>Answer</summary>Always invoked, tamper-proof, small enough to verify. The kernel is the reference monitor for every process, so a kernel exploit bypasses every process-level control at once.</details>
2. DAC vs MAC in one sentence each?
   <details><summary>Answer</summary>DAC: the object's owner sets permissions, and the superuser bypasses them. MAC: a system-wide policy nobody, including the superuser, can change or bypass.</details>
3. ACL vs capability (in the general, token sense)?
   <details><summary>Answer</summary>An ACL is stored with the object and checked against the caller's identity at open time. A capability is an unforgeable token held by the subject; holding it is the permission (an open file handle is one).</details>
4. What is a setuid program, and what does `no_new_privs` do to it?
   <details><summary>Answer</summary>An executable that runs as its file's owner (often root) instead of the caller. With `no_new_privs` set, the setuid bit is ignored, so starting a program can never raise privilege.</details>
5. Namespaces, cgroups, seccomp, SELinux: one phrase each?
   <details><summary>Answer</summary>What it can see; how much it can use; which system calls it can make; which objects it may touch.</details>
6. A process in a cgroup hits `memory.max`. What happens, and how would you notice?
   <details><summary>Answer</summary>The kernel tries to reclaim memory from the group; if it can't, it runs the out-of-memory killer inside that group only. The `oom_kill` counter in `memory.events` goes up.</details>
7. Why must a seccomp filter check the architecture, and what's the extra check on x86-64?
   <details><summary>Answer</summary>System-call numbers differ per ABI, so a filter written for one ABI is bypassed through another. On x86-64, x32 calls report `AUDIT_ARCH_X86_64` but set bit 30 of `nr`; reject `nr >= 0x40000000` or a deny-list can be skipped.</details>
8. Why can't a system-call filter check a file name, and what's the upside?
   <details><summary>Answer</summary>It sees only raw register values and can't follow pointers. The upside is that it can't be fooled by a TOCTOU race where memory changes after the check.</details>
9. Under SELinux, can a compromised root daemon read app data?
   <details><summary>Answer</summary>Only if its domain is allowed to. MAC policy applies to root too; the daemon stays confined to its domain.</details>
10. How do you read `avc: denied { read } ... scontext=u:r:sensord:s0 tcontext=u:object_r:sysfs:s0 tclass=file`?
    <details><summary>Answer</summary>Domain `sensord` tried to `read` a `file` of type `sysfs` and was denied. Fix by giving that file its own type and allowing only that.</details>
11. How do you verify a 4 GB system image without hashing it at boot?
    <details><summary>Answer</summary>A hash tree with a signed root hash; each block is hashed when read and checked against its (cached) ancestors. In Linux, dm-verity.</details>
12. What does a hash-tree-verified image not protect?
    <details><summary>Answer</summary>Secrecy (anyone can read it), and anything writable (user data needs encryption instead).</details>
13. Verified vs measured boot?
    <details><summary>Answer</summary>Verified refuses to run unsigned code. Measured records hashes of what ran so it can be attested to a server and secrets sealed to it.</details>
14. What is rollback protection and when do you raise the stored minimum?
    <details><summary>Answer</summary>A stored minimum version that makes the bootloader refuse older signed images. Raise it only after the new image has booted and been committed.</details>
15. What do SMAP/PAN prevent, and how does the kernel still read user buffers?
    <details><summary>Answer</summary>The kernel accidentally (or under attack) reading or writing user memory. `copy_from_user()`/`copy_to_user()` open access briefly with range checks and fault handling.</details>
16. KASLR is enabled. Why isn't that enough?
    <details><summary>Answer</summary>One leaked kernel address reveals the offset. It raises cost; bugs still need fixing, and damage needs limiting by sandboxing.</details>
17. Container or VM for untrusted agent code?
    <details><summary>Answer</summary>A container shares the kernel, so one kernel bug escapes it. A VM's boundary is the hypervisor and a few virtual devices, and survives a kernel exploit, at the cost of memory and start time.</details>
18. How does a broker know who's calling, and why return a handle instead of a path?
    <details><summary>Answer</summary>From kernel-supplied credentials (`SO_PEERCRED`/`SO_PEERPIDFD`, Binder's caller UID and SELinux context), never from the message. A handle names the exact object that was checked; a path can be redirected between the check and the use.</details>
19. Memory tagging in synchronous vs asynchronous mode: which would you ship, and where?
    <details><summary>Answer</summary>Synchronous faults on the exact bad access, so a tag mismatch can't be exploited, at a performance cost; asynchronous reports the mismatch later (e.g. at the next kernel entry), which is cheap and good for finding bugs in the field but leaves a window for an exploit. Apple ships synchronous EMTE always-on for the kernel and key processes on A19; Android leaves MTE opt-in (developer option, Advanced Protection).</details>
