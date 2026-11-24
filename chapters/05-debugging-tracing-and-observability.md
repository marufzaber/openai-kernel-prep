# Chapter 5: Debugging, tracing and observability

> **Why it matters:** both postings ask for debugging across the kernel/user boundary, and the OS posting names ftrace, perf, eBPF, bpftrace, LTTng, SystemTap, flame graphs, crash triage and symbolication. Expect it as a scenario ("the device stutters every 30 seconds; what do you do?") in the systems round, and as "read this crash log" in a deep-dive.

## At a glance

**The concepts (any OS):**

- **Method before tools.** Put a number on the symptom, capture it, decide whether the thread was *running*, *waiting for a CPU* or *blocked*, then pick the cheapest tool that can disprove one hypothesis.
- **Three ways to observe a running system.** *Counting* totals events (cheap). *Sampling* interrupts every N events and records where the CPU was (a profile). *Tracing* records every occurrence of an event with a timestamp (a timeline; most detail, most overhead).
- **Two kinds of hook.** A **static** hook is compiled into the OS at a named point: nearly free when off, stable across versions. A **dynamic** probe is a breakpoint planted at run time on almost any instruction: flexible, slower, and tied to one build. Windows (ETW), macOS (DTrace) and Linux all offer both.
- **Per-CPU ring buffers** make tracing cheap: each CPU writes its own buffer without locks, and overwriting the oldest data turns it into a flight recorder.
- **A CPU profile is blind to waiting.** If a thread is slow because it's blocked on a lock, I/O or memory reclaim, sampling shows nothing. Use off-CPU analysis (where and how long threads sleep). Say this out loud in an interview.
- **Safe in-kernel programs** (DTrace's idea, eBPF in Linux) filter and aggregate events inside the kernel, after a checker proves the program can't loop forever or read out of bounds.
- **A kernel crash report** answers *what* (a NULL read at a small address = a field of a NULL struct), *where* (the instruction), *how we got here* (the call stack) and *which crash came first* (debug only that one).
- **Dynamic checkers find bugs before users do:** the kernel versions of ASan, TSan and LeakSanitizer, plus a lock-order checker that predicts deadlocks. Hardware memory tagging is cheap enough to ship.
- **Watchdogs turn hangs into evidence:** a CPU that stops scheduling, a CPU with interrupts off, or a thread asleep too long each gets a detector with a timeout.
- **Shipped devices can't be debugged live,** so design observability in: keep the last kernel log in RAM across a reboot, let a hardware watchdog reboot a hung device with a reason, and keep a small always-on trace ring.

**In Linux:**

- **ftrace** is the built-in tracer, driven through files in `/sys/kernel/tracing`; static hooks are **tracepoints** (`sched_switch`), dynamic ones **kprobes/uprobes**.
- **perf** counts (`perf stat`) and samples (`perf record`) the CPU's hardware counters; **eBPF/bpftrace** run verified programs at any hook.
- **Oops, KASAN, lockdep, soft/hard lockup, hung task, pstore/ramoops** are the names for the crash report, checkers, watchdogs and crash-surviving log.

```mermaid
flowchart LR
  SRC["<b>Hooks: where events come from</b><br/>static tracepoints: sched_switch, kvm_exit<br/>kprobes / fentry: any kernel function<br/>uprobes: any user function<br/>perf events: CPU counters, timers"]
  subgraph SINK["Where they go (in the kernel)"]
    FT["ftrace ring buffer<br/>per CPU"]
    PB["perf ring buffer<br/>per CPU, mmap'd"]
    BPF["eBPF program<br/>filters, aggregates in maps"]
  end
  subgraph TOOLS["User-space tools"]
    T1["tracefs files, trace-cmd,<br/>Perfetto"]
    T2["perf stat / record / trace"]
    T3["bpftrace, bcc tools"]
  end
  SRC -->|"record"| FT
  SRC -->|"sample / record"| PB
  SRC -->|"run program"| BPF
  FT --> T1
  PB --> T2
  BPF --> T3
```
*Figure 5.1: in Linux, every tracer is a hook (left) feeding a buffer or a program (middle) that a tool reads (right). Any hook can feed any of the three; e.g. one tracepoint can be recorded by ftrace and counted by eBPF at the same time.*

## 5.1 A debugging method

Interviewers want a method first, then tools. The method is OS-independent; use the same five steps every time.

1. **Quantify the symptom.** "Stutters" becomes "p99 frame time 48 ms, every ~30 s". Pick the metric you'll use to prove the fix.
2. **Capture it.** Reproduce locally, or rely on an always-on, low-overhead trace in the field (5.9).
3. **Classify the time.** For the slow thread, was it running on a CPU, runnable but waiting for one, or asleep waiting for something? Each has different tools (5.7).
4. **One hypothesis, cheapest disproving tool.** Counters before traces, traces before kprobes, kprobes before a rebuilt kernel.
5. **Fix and guard.** Add a metric, test or alert so the regression can't return silently.

**As a VMM engineer:** you've likely chased a slow VM with the `kvm:kvm_exit` tracepoint or `perf kvm stat` (counts VM exits by reason). That's this method: count first, then trace the one exit reason that dominates.

## 5.2 How kernel tracing works

### The concept

**Instrumentation** means making the OS report what it does. Every OS faces the same trade-off: more detail costs more overhead, and measuring can change the timing you're chasing (the **probe effect**). Three modes, from cheapest to richest:

| Mode | What you get | Overhead | Answers |
| --- | --- | --- | --- |
| Counting | A total per event type | Near zero | "What kind of slow?" |
| Sampling | Where the CPU was, every N events or ms | Low, tunable by rate | "Where is CPU time going?" |
| Tracing | Every event with a timestamp | Proportional to event rate | "What happened, in what order?" |

Hooks come in two kinds. A **static** hook is placed in the source by the OS developers at a meaningful point ("a thread was switched out") and costs almost nothing when disabled. A **dynamic** probe patches a breakpoint into running code wherever you ask. Windows has ETW (Event Tracing for Windows); Solaris, FreeBSD and macOS have DTrace; Android's Perfetto records Linux's static hooks.

### In Linux

A **trace event** is a record (timestamp, CPU, task, a few fields) written when execution passes a hook. The tools differ only in which hooks they use and what they do with the record.

**Static tracepoints.** A kernel developer places a named hook in the source with the `TRACE_EVENT()` macro (declares a tracepoint, its fields and its print format). When the tracepoint is off, the hook compiles to a single no-op instruction that the kernel patches into a jump when you enable it, so leaving hundreds of them in the code costs almost nothing. Tracepoints are grouped by subsystem (`sched:`, `irq:`, `block:`, `kvm:`, `vmscan:`) and listed in `/sys/kernel/tracing/events/`. Their names and fields are fairly stable, so tools and scripts keep working across kernel versions.

**Dynamic probes.** When there's no tracepoint where you need one:

1. A **kprobe** copies the instruction at the target address and replaces it with a breakpoint (on x86 `int3`; on arm64 `BRK`).
2. When the CPU hits it, the trap handler runs your handler with the saved registers (function arguments are in registers), then executes the copied instruction and continues.
3. A **kretprobe** also swaps the function's return address for a trampoline, so you get a second callback with the return value.
4. A **uprobe** does the same in a user binary: the kernel puts a breakpoint into that process's copy of the code page.

Each hit costs a CPU exception, far more than a tracepoint, and the probed function may be renamed or inlined in the next kernel, so kprobe scripts are build-specific. **fentry/fexit** probes are the faster modern alternative for eBPF: every kernel function starts with a few patchable no-op bytes (that's also how ftrace's function tracer works), and the kernel patches in a direct call instead of a breakpoint.

**Interview angle:** "Tracepoint or kprobe?" Tracepoint when one exists: cheaper, stable, has meaningful fields. kprobe when you need an arbitrary function or a local detail, accepting that it breaks across versions.

## 5.3 ftrace: the built-in tracer

### The concept

A tracer needs somewhere to put events that is fast to write from any context, including interrupt handlers. The standard answer is a **per-CPU ring buffer**: each CPU appends only to its own buffer, so writers never contend for a lock, and a reader merges the buffers by timestamp later. When a buffer is full the writer either drops new events or overwrites the oldest; overwriting gives a **flight recorder** that always holds the most recent window.

### In Linux

**ftrace** is the tracer that ships in every kernel. You control it by writing to files in **tracefs**, mounted at `/sys/kernel/tracing` ([docs](https://docs.kernel.org/trace/ftrace.html)). It has two parts: *tracers* (one active at a time, e.g. `function_graph`, `irqsoff`) and *events* (any number of tracepoints switched on individually).

**The ring buffer.** Each per-CPU buffer is a ring of pages (`buffer_size_kb` sets its size per CPU). By default it **overwrites the oldest events when full**: leave it running and stop it right after the bad thing happens.

![Figure 5.2: ftrace per-CPU ring buffers](../figures/fig-5-2-ftrace-ring-buffer.svg)
*Figure 5.2: one ring per CPU, written only by that CPU. When the writer catches up with the oldest page, it overwrites it (flight-recorder mode). `trace` reads a non-destructive snapshot; `trace_pipe` consumes.*

Copy-paste recipes (as root):

```sh
cd /sys/kernel/tracing

# 1. Call graph with durations of everything under one function
echo handle_mm_fault > set_graph_function
echo function_graph > current_tracer
echo 1 > tracing_on; sleep 1; echo 0 > tracing_on
head -50 trace
echo nop > current_tracer; echo > set_graph_function

# 2. Scheduler tracepoints: cheap enough to leave on
echo 1 > events/sched/sched_switch/enable
echo 1 > events/sched/sched_wakeup/enable
cat trace_pipe                      # live stream; consumes what it reads
echo 0 > events/enable              # all events off

# 3. Longest interrupts-off section, with the backtrace that caused it
echo 0 > tracing_max_latency
echo irqsoff > current_tracer
sleep 10                            # run the workload meanwhile
cat trace
echo nop > current_tracer
```

`handle_mm_fault()` (the architecture-independent page-fault handler every CPU's fault code calls) is a good first target: it's what runs when a vCPU thread touches guest RAM that isn't mapped yet.

- **Reading latency output:** the flag column shows `d` (interrupts disabled), `N` (reschedule needed), `h`/`s` (in hard/soft interrupt), then the preempt-disable depth.
- **App events on the same timeline:** user space can write a string to `/sys/kernel/tracing/trace_marker`. Android's systrace/Perfetto annotations are built on this.
- **`trace_printk()`** (a `printk` that writes into the ftrace buffer instead of the console) is the fastest debug print when `printk` is too slow and changes the timing you're chasing.
- **trace-cmd** is the command-line front end: `trace-cmd record -e sched_switch -e sched_wakeup sleep 5`, then `trace-cmd report`. **Perfetto** (Android, Chrome) records the same ftrace events and shows them as a timeline in the browser.

## 5.4 perf: counting and sampling

### The concept

Every modern CPU has a **performance monitoring unit (PMU)**: a handful of hardware counters that count events such as cycles, instructions retired and cache misses. The OS virtualizes them per thread (saving and restoring the counts on each context switch) and uses them two ways:

- **Counting:** start a counter, read the total later. Almost zero overhead.
- **Sampling:** set the counter to overflow every N events; each overflow raises an interrupt and the OS records the instruction pointer and call stack. Enough samples form a statistical profile.

### In Linux

**perf** is built on one system call, `perf_event_open()` (opens a counter for a hardware or software event and returns a file descriptor).

- **Counting mode.** The kernel programs a counter, lets it run, and `perf stat` reads the total. Almost zero overhead. Answers "*what kind* of slow?": low instructions per cycle points at memory stalls; high `page-faults` points at memory setup.
- **Sampling mode.** The counter is set to overflow every N events (or at a target rate like 99 Hz). Each overflow raises an interrupt; the kernel records the instruction pointer and call stack into a per-CPU ring buffer that `perf record` reads through `mmap` and writes to `perf.data`. Answers "*where* is the CPU time?".

```sh
# What kind of slow? Counters only.
perf stat -e cycles,instructions,cache-misses,page-faults,context-switches -- ./app

# Where is CPU time? Sample every CPU at 99 Hz with call stacks for 10 s.
perf record -F 99 -a -g -- sleep 10
perf report

# Per-task scheduling delay (time runnable but not running)
perf sched record -- sleep 5
perf sched latency

# strace-like syscall view, far cheaper than strace
perf trace -p "$PID"

# VM exits by reason (the VMM engineer's favourite)
perf kvm stat record -p "$QEMU_PID"     # Ctrl-C to stop
perf kvm stat report
```

Why 99 Hz and not 100: it avoids sampling in lockstep with timer-driven work, which would bias the profile. Stacks need either frame pointers or DWARF unwinding (`perf record --call-graph dwarf`); without them you see one frame per sample.

## 5.5 eBPF and bpftrace

### The concept

Copying every event to user space is expensive when you only want a histogram. The alternative is to run a **small program inside the kernel** at the hook that filters and aggregates in place, so only a summary crosses the boundary. Running user-supplied code in the kernel is acceptable only if the kernel can prove it safe first: it must terminate, touch only memory it's allowed to, and call only approved helpers. DTrace (Solaris, later macOS and FreeBSD) pioneered this with a restricted language; Linux generalized it with eBPF.

### In Linux

**eBPF** lets you load a small program into the running kernel and attach it to a hook: a tracepoint, kprobe, fentry, uprobe, perf event, network hook or security hook. Instead of copying every event to user space, the program filters and aggregates in place, so only a summary (a histogram, a count per stack) crosses the boundary.

```mermaid
sequenceDiagram
  participant U as User tool (bpftrace)
  participant K as Kernel: bpf() syscall
  participant V as Verifier
  participant J as JIT
  participant H as Hook (e.g. kprobe:vfs_read)
  participant M as BPF map
  U->>K: load bytecode + create maps
  K->>V: check every path
  V-->>K: proven safe, or rejected with a reason
  K->>J: compile to native code
  U->>K: attach program to hook
  H->>M: on each event: update count / histogram
  U->>M: read summary periodically
```
*Figure 5.3: eBPF's safety comes from the verifier step. A program that might loop forever or read out of bounds never loads.*

- **`bpf()`** (the one system call that loads programs, creates maps and attaches them) is the whole user/kernel interface.
- **The verifier** walks every path through the program and rejects it unless it can prove: bounded execution, no out-of-bounds memory access, no uninitialised reads, and only allowed helper calls. Loading usually needs `CAP_BPF`/root on production systems.
- **Maps** are kernel-side key/value stores (hash, array, per-CPU, ring buffer) shared between the program and user space.
- **BTF and CO-RE** ("compile once, run everywhere"): the kernel describes its own struct layouts, so one compiled tool works across kernel versions without kernel headers.

**bpftrace** is the awk-like language for eBPF one-liners ([reference](https://github.com/bpftrace/bpftrace/blob/master/man/adoc/bpftrace.adoc)). `@name[key]` is a map; `count()` and `hist()` aggregate; `/filter/` guards a probe.

```sh
# Syscalls per process
bpftrace -e 'tracepoint:raw_syscalls:sys_enter { @[comm] = count(); }'

# Latency histogram of vfs_read() (the generic file-read entry point), in ns
bpftrace -e 'kprobe:vfs_read { @start[tid] = nsecs; }
  kretprobe:vfs_read /@start[tid]/ {
    @ns = hist(nsecs - @start[tid]); delete(@start[tid]); }'

# Who takes major page faults (faults that had to read from storage)
bpftrace -e 'software:major-faults:1 { @[comm] = count(); }'

# Who ends up doing memory reclaim themselves (a classic stutter cause)
bpftrace -e 'tracepoint:vmscan:mm_vmscan_direct_reclaim_begin { @[comm] = count(); }'

# On-CPU stacks of one process at 99 Hz (feed to a flame graph)
bpftrace -e 'profile:hz:99 /pid == 1234/ { @[kstack, ustack] = count(); }'
```

The **bcc** collection packages common tools (on Debian/Ubuntu they carry a `-bpfcc` suffix): `runqlat` (run-queue latency histogram), `offcputime` (stacks where threads blocked, and for how long), `biolatency` (block I/O latency), `execsnoop` and `opensnoop` (every exec and open).

**Other tracers the posting names.** Know one line each:

| Tool | Mechanism | Best for |
| --- | --- | --- |
| ftrace / trace-cmd / Perfetto | Built-in tracepoints and function hooks into per-CPU rings | Timelines of scheduling, IRQs, latency; always available |
| perf | PMU counters and sampling | CPU profiles, hardware counters, flame graphs |
| bpftrace / bcc | eBPF programs aggregating in the kernel | Ad-hoc questions in production: histograms, counts by stack |
| LTTng | Its own low-overhead per-CPU rings for kernel *and* user-space events | Long captures correlating app and kernel events, analysed later in Trace Compass |
| SystemTap | Scripts compiled into a kernel module | Legacy; heavy (loads a module). eBPF does the same job more safely |

## 5.6 Reading an oops

### The concept

When a user process faults, the kernel kills it and can write a core dump. When the **kernel itself** faults, there is nothing underneath to clean up, so it prints a report and either kills the current task and limps on, or halts and reboots (a **panic**; Windows' bug check, the "blue screen", is the same idea). Every kernel crash report answers the same four questions:

1. **What** went wrong (bad address, invalid instruction, failed assertion).
2. **Where** (the instruction address, as function + offset).
3. **How we got here** (the call stack), and in what context (which task, which CPU, in an interrupt or not).
4. **Is it the first?** Later crashes are often fallout from the first.

### In Linux

An **oops** is the kernel's report that it hit a fault or bug it can't handle in kernel code. The faulting task is killed; the kernel may keep running in a damaged state, which is why devices set `panic_on_oops=1` (turn any oops into a panic and reboot, so a corrupted kernel doesn't limp on). Here is a realistic arm64 oops from a driver's `ioctl` handler, annotated.

```text
Unable to handle kernel NULL pointer dereference at virtual address 0000000000000010  ①
Mem abort info:
  ESR = 0x0000000096000004                                  ②
  EC = 0x25: DABT (current EL), IL = 32 bits
  SET = 0, FnV = 0
  EA = 0, S1PTW = 0
  FSC = 0x04: level 0 translation fault
Data abort info:
  ISV = 0, ISS = 0x00000004, ISS2 = 0x00000000
  CM = 0, WnR = 0, TnD = 0, TagAccess = 0                   ③
user pgtable: 4k pages, 48-bit VAs, pgdp=0000000082b51000
[0000000000000010] pgd=0000000000000000, p4d=0000000000000000
Internal error: Oops: 0000000096000004 [#1] PREEMPT SMP      ④
Modules linked in: demo_sensor(O) ...
CPU: 2 PID: 612 Comm: sensord Tainted: G           O       6.6.30 #1   ⑤
Hardware name: Example Board (DT)
pstate: 60400005 (nZCv daif +PAN -UAO -TCO -DIT -SSBS BTYPE=--)
pc : sensor_ioctl+0x24/0x80 [demo_sensor]                   ⑥
lr : __arm64_sys_ioctl+0xb0/0x100                           ⑦
sp : ffff80008263bd70
x29: ffff80008263bd70 x28: ffff000003c1e280 x27: 0000000000000000
...
x1 : 0000000040047301 x0 : 0000000000000000                 ⑧
Call trace:                                                 ⑨
 sensor_ioctl+0x24/0x80 [demo_sensor]
 __arm64_sys_ioctl+0xb0/0x100
 invoke_syscall+0x50/0x120
 el0_svc_common.constprop.0+0x48/0xf0
 do_el0_svc+0x24/0x38
 el0_svc+0x34/0xd8
 el0t_64_sync_handler+0x100/0x130
 el0t_64_sync+0x190/0x198
Code: f9400c13 b4000153 f9400a60 aa1303e1 (b9401000)        ⑩
---[ end trace 0000000000000000 ]---
```

1. **What happened.** A read of address `0x10`. A tiny address almost always means a NULL struct pointer plus a field offset: look for a field 16 bytes into the struct.
2. **Why the CPU faulted.** `ESR` is arm64's exception syndrome register. `DABT (current EL)` = data abort taken in the kernel itself; `level 0 translation fault` = no page-table entry at the very first level, i.e. nothing mapped there at all (the pgd line below confirms it is zero).
3. **`WnR = 0`:** it was a read, not a write.
4. **`[#1]`:** the first oops since boot. Later ones are often fallout; always debug the first. `PREEMPT SMP` are build options.
5. **Context and taint.** Process `sensord`, PID 612, on CPU 2. Taint `O` = an out-of-tree module is loaded. Watch for `W` (an earlier `WARN_ON()` fired, so look further up the log) and `P` (proprietary module).
6. **Where.** `pc` (program counter) is 0x24 bytes into `sensor_ioctl`, which is 0x80 bytes long, in module `demo_sensor`.
7. **Who called it.** `lr` (link register, the return address) is the syscall dispatcher.
8. **The NULL.** `x0` holds the first argument/temporary; it is zero, matching the faulting address.
9. **How we got here.** Read bottom-up: user space at EL0 (`el0t_64_sync`) made a system call, which dispatched `ioctl` to the driver. So this is process context; the driver may sleep here.
10. **The instructions.** The bytes around `pc`; the one in parentheses faulted. `b9401000` is `ldr w0, [x0, #16]`: load 4 bytes from 16 past `x0`. `scripts/decodecode` turns this line into assembly.

**Turn it into a source line** (needs the module or `vmlinux` built with debug info):

```sh
./scripts/faddr2line drivers/misc/demo_sensor.ko sensor_ioctl+0x24/0x80
# or decode the whole log at once
./scripts/decode_stacktrace.sh vmlinux . drivers/misc < oops.txt
```

On x86 the same report starts `BUG: kernel NULL pointer dereference, address: 0000000000000010` and the location is on the `RIP:` line; the reading is identical. For a full memory snapshot, **kdump** boots a second, reserved kernel on panic to save memory as `/proc/vmcore`, which you inspect with `crash` or **drgn** (a Python-scriptable debugger for live kernels and dumps). kdump reserves a chunk of RAM, so it's common in development and rare on memory-tight devices. For user-space crashes and build-ID symbolication on a server, see Chapter 18.

## 5.7 Where's my latency: on-CPU vs off-CPU

### The concept

Any slow request's wall-clock time splits into kinds, and each needs a different tool. The most common interview mistake is to use only a CPU profiler.

![Figure 5.4: running, runnable, blocked](../figures/fig-5-4-thread-time.svg)
*Figure 5.4: the same 40 ms request split by thread state. A CPU profile only sees the green part.*

1. **Running (on-CPU):** the code itself is slow.
2. **Runnable, waiting for a CPU:** the thread was woken but other work held the CPU. Fixes are about priority, CPU placement and who else is running.
3. **Blocked (off-CPU):** asleep waiting for a lock, I/O, a page read from storage, or memory reclaim. Record **off-CPU stacks** (where it went to sleep, and for how long); the stack names the cause.
4. **Interrupts or preemption off:** if even a high-priority thread waits, something held the CPU with preemption disabled.

**Flame graphs.** A **flame graph** draws thousands of sampled stacks as one picture ([Brendan Gregg](https://www.brendangregg.com/flamegraphs.html)). Each box is a function; it sits on top of its caller; its width is the fraction of samples containing it. The same picture works for off-CPU stacks weighted by time blocked.

![Figure 5.5: how to read a flame graph](../figures/fig-5-5-flame-graph.svg)
*Figure 5.5: read widths, not order. The x-axis is sorted alphabetically, not by time. A wide box with nothing on top (a "plateau") is where the CPU actually spends time.*

### In Linux

| Kind of time | Tools |
| --- | --- |
| Running | `perf record -g` + flame graph; `perf stat` to tell compute from memory stalls |
| Runnable | `runqlat`, `perf sched latency`, or the gap between `sched_wakeup` and the next `sched_switch` to that thread |
| Blocked | `offcputime` (off-CPU stacks), off-CPU flame graph |
| IRQs/preemption off | ftrace `irqsoff` / `preemptoff` tracers (5.3) |

```sh
# CPU flame graph (FlameGraph scripts from github.com/brendangregg/FlameGraph)
perf record -F 99 -a -g -- sleep 30
perf script > out.perf
./stackcollapse-perf.pl out.perf > out.folded
./flamegraph.pl out.folded > cpu.svg

# Off-CPU flame graph: where threads block, weighted by time blocked
offcputime -df -p "$PID" 30 > out.offcpu
./flamegraph.pl --color=io --countname=us < out.offcpu > offcpu.svg
```

**Interview angle:** "A thread is slow but `perf` shows it idle." It's blocked, not computing; switch to scheduler events and off-CPU stacks.

## 5.8 Sanitizers and hang detectors

### The concept

**Dynamic checkers** instrument a program so bugs fail loudly at the bad access instead of corrupting memory silently. You know the user-space versions: AddressSanitizer, ThreadSanitizer, LeakSanitizer. The techniques carry over to a kernel:

- **Shadow memory:** a side table records which bytes are valid; a check before every load and store catches use-after-free and out-of-bounds.
- **Lock-order graph:** record every order in which locks are ever taken; a cycle predicts a deadlock even if the timing never produced one.
- **Race detection:** watch memory locations and report two CPUs touching one concurrently without synchronization.
- **Leak scanning:** like a garbage collector, find allocations nothing points to.
- **Hardware memory tagging:** the CPU stores a small tag per memory granule and in each pointer, and faults on a mismatch. Cheap enough for production.

**Hang detectors** are watchdog timers that something healthy keeps resetting: if a CPU stops scheduling, stops taking timer interrupts, or a thread stays asleep too long, the timer fires and the OS dumps stacks (or reboots).

### In Linux

These are kernel build options that make bugs fail loudly and early. Run them in CI and under the fuzzer **syzkaller** (feeds random system-call sequences to a sanitizer-enabled kernel); any new `ioctl` you add should get a syzkaller description.

| Tool | Finds | Cost | Where |
| --- | --- | --- | --- |
| KASAN generic (`CONFIG_KASAN`) | Use-after-free, out-of-bounds | 1/8 of memory as shadow; large slowdown | CI, fuzzing |
| KASAN hardware tags (Arm MTE) | Same, probabilistically | Low | Production |
| KFENCE | Heap errors, by sampling allocations into guarded pages | Near zero | Production |
| KCSAN (`CONFIG_KCSAN`) | Data races | Significant | CI |
| lockdep (`CONFIG_PROVE_LOCKING`) | Lock-order and IRQ-safety bugs | Moderate | CI, development |
| kmemleak (`CONFIG_DEBUG_KMEMLEAK`) | Unreferenced allocations | Moderate | Development |

- **KASAN** is ASan for the kernel: shadow memory plus a compiler-inserted check before every load/store ([docs](https://docs.kernel.org/dev-tools/kasan.html)). A report gives three stacks: the bad access, where the object was allocated, and where it was freed. That last stack is what makes use-after-free bugs fixable.

  ```text
  BUG: KASAN: slab-use-after-free in sensor_read+0x58/0xb0 [demo_sensor]
  Read of size 8 at addr ffff0000c51a3e10 by task sensord/612
  ...
  Allocated by task 588:  ... sensor_open+0x34/0x90
  Freed by task 590:      ... kfree+0x...  sensor_release+0x28/0x50
  The buggy address is located 16 bytes inside of
   freed 64-byte region [ffff0000c51a3e00, ffff0000c51a3e40)
  ```

- **Arm MTE** (memory tagging) stores a 4-bit tag per 16 bytes of memory and a matching tag in the pointer's top bits; a mismatch faults. On a device, that turns silent heap corruption into a crash report from the field.
- **KCSAN** watches random memory accesses for a short window and reports if another CPU touches the same location concurrently without a lock or marking. `READ_ONCE()` (a load the compiler must perform exactly once, and that tells KCSAN the race is intended) marks deliberate lockless reads.
- **lockdep** records the order in which every class of lock is ever taken. If it once saw A then B, and now sees B then A, it reports a *possible* deadlock immediately, even though the timing never deadlocked:

  ```text
  WARNING: possible circular locking dependency detected
  sensord/612 is trying to acquire lock: (&dev->cfg_lock) at: sensor_ioctl+0x40/0x120
  but task is already holding lock:      (&dev->buf_lock) at: sensor_ioctl+0x2c/0x120
  which lock already depends on the new lock.
  ```

- **kmemleak** periodically scans memory for pointers to each allocation, like a garbage collector; objects nothing points to are reported: `echo scan > /sys/kernel/debug/kmemleak; cat /sys/kernel/debug/kmemleak`.

**Hang detectors** ([docs](https://docs.kernel.org/admin-guide/lockup-watchdogs.html)). Each catches a different "stuck":

| Detector | Fires when | Typical message | Usual cause |
| --- | --- | --- | --- |
| Soft lockup | A CPU runs kernel code ~20 s (2 × `watchdog_thresh`) without scheduling | `watchdog: BUG: soft lockup - CPU#2 stuck for 22s!` | Kernel loop with no `cond_resched()` |
| Hard lockup | A CPU takes no timer interrupts ~10 s | `Watchdog detected hard LOCKUP on cpu 3` | Spinning with interrupts off |
| Hung task | A task in uninterruptible sleep (`D` state) 120 s | `INFO: task sensord:612 blocked for more than 120 seconds.` | Deadlock, lost wakeup, stuck I/O |
| RCU stall | A CPU blocks an RCU grace period ~21 s | `rcu: INFO: rcu_preempt detected stalls on CPUs/tasks` | Long non-preemptible section (Chapter 2) |

When a device is hung but responsive to a key or serial console, **SysRq** dumps state: `echo t > /proc/sysrq-trigger` (all tasks' stacks), `w` (only blocked tasks), `l` (backtrace on every CPU). For a hang that kills everything, the **hardware watchdog** resets the device, and the bootloader records the reset reason.

## 5.9 Debugging a shipped device

### The concept

You can't attach a debugger to a customer's device, so observability is designed in from the start. A device OS needs:

- **Evidence that survives the crash:** the last kernel log kept somewhere a reboot doesn't wipe (reserved RAM or flash).
- **A crash policy:** reboot fast after a kernel crash rather than limp on corrupted, and let a **hardware watchdog** reset a fully hung device and record why.
- **A flight recorder:** a small always-on trace ring of scheduler and power events, dumped when jank or a watchdog fires.
- **Off-device symbolication:** ship stripped binaries; reports carry build IDs and raw addresses that a server matches to stored symbols (Chapter 18). iOS and Android crash reporting both work this way.
- **Telemetry with privacy:** aggregate on the device and upload counters and histograms, not raw events or user content (section 12.4).
- **Regression gates:** run the same workload on real hardware for every build, compare distributions (not means) of boot time, memory, latency and power, and block the release on a significant change.

### In Linux

- **pstore/ramoops.** A region of RAM is reserved (in the device tree) and never cleared on a warm reboot. On a panic or oops, the kernel writes the tail of its log there; after reboot, the records appear as files in `/sys/fs/pstore/` (`dmesg-ramoops-0`, `console-ramoops-0`, and `pmsg-ramoops-0` for user-space messages). Enable ECC on the region because a watchdog reset can corrupt part of it ([docs](https://docs.kernel.org/admin-guide/ramoops.html)).

  ```dts
  reserved-memory {
      ramoops@8f000000 {
          compatible = "ramoops";
          reg = <0x0 0x8f000000 0x0 0x100000>;   /* 1 MB */
          record-size = <0x20000>;              /* per oops/panic record */
          console-size = <0x20000>;
          pmsg-size = <0x20000>;
          ecc-size = <16>;
      };
  };
  ```

- **Panic policy.** `panic_on_oops=1` and `kernel.panic=5` (reboot 5 s after a panic): a crashed kernel reboots quickly, and pstore holds the evidence.
- **Flight recorder:** an ftrace instance or a Perfetto ring buffer of `sched` and power events, always on.
- **Turn on debug prints in the field without a rebuild:** **dynamic debug** enables `pr_debug()` (a debug print compiled in but off by default) per file or module: `echo 'module demo_sensor +p' > /sys/kernel/debug/dynamic_debug/control`.

## 5.10 Worked scenario: "the UI stutters every 30 seconds"

1. **Quantify.** Log frame times; p99 jumps every ~30 s. Check whether the spikes line up with `/proc/pressure/memory`, `io` or `cpu` (PSI: the share of time tasks stalled on that resource; Chapter 1).
2. **Running, runnable or blocked?** Turn on `sched_switch` and `sched_wakeup`. Suppose the UI thread is asleep during the bad frames: blocked, not starved.
3. **Where did it block?** Off-CPU stacks show it inside `__alloc_pages_slowpath` (the slow path of the page allocator, taken when free memory is low): the UI thread is doing direct reclaim itself.
4. **Hypothesis.** A periodic job allocates a burst every 30 s, free memory falls below the min watermark faster than the background reclaimer (kswapd) can refill it, and whichever thread allocates next must reclaim memory itself before it gets a page.
5. **Confirm.** Compare `/proc/vmstat` deltas for `allocstall_*`, `pgscan_direct` and `pgmajfault` across a stutter, and run the `mm_vmscan_direct_reclaim_begin` one-liner from 5.5 to see who reclaims.
6. **Fix.** Put the job in a cgroup with `memory.high` so it's throttled, not the UI. Raise `vm.watermark_scale_factor` so kswapd starts earlier. Keep the UI's working set protected with `memory.low`.
7. **Guard.** Export "direct-reclaim time in the UI process" as a metric and alert on it per build.

## Self-test

1. Counting, sampling, tracing: what does each answer and what does it cost?
   <details><summary>Answer</summary>Counting totals events at near-zero cost ("what kind of slow?"). Sampling records where the CPU was every N events, low and tunable cost ("where is CPU time?"). Tracing records every event with a timestamp, cost proportional to event rate ("what happened, in what order?").</details>
2. Why do tracers use per-CPU ring buffers?
   <details><summary>Answer</summary>Each CPU writes only its own buffer, so writers never contend for a lock and can log from any context, including interrupts. A ring with overwrite keeps the latest window, like a flight recorder.</details>
3. What must a shipped device preserve so you can debug a crash you never saw?
   <details><summary>Answer</summary>The last kernel log in memory that survives reboot, the reset reason from the watchdog, a recent trace window, and build IDs plus raw addresses for off-device symbolication.</details>
4. A thread is slow but `perf record` shows it mostly idle. What's going on and what do you use instead?
   <details><summary>Answer</summary>It's blocked or waiting, not computing; sampling only sees on-CPU time. Use scheduler events (`sched_switch`/`sched_wakeup`), `runqlat` for CPU wait, and `offcputime` for where it slept.</details>
5. Tracepoint vs kprobe: two differences?
   <details><summary>Answer</summary>A tracepoint is compiled in, near-free when off, and stable across versions. A kprobe is a run-time breakpoint on almost any instruction: flexible, costs a trap per hit, and breaks when functions change or are inlined.</details>
6. What makes eBPF safe enough to run on a production device?
   <details><summary>Answer</summary>The verifier proves before loading that the program terminates, stays in bounds, reads nothing uninitialised and calls only allowed helpers; then it's JIT-compiled.</details>
7. Why does the ftrace buffer overwrite old data by default, and why is that useful?
   <details><summary>Answer</summary>It's a per-CPU ring; overwrite mode keeps the most recent window forever, so you can leave it running and stop it right after the problem, like a flight recorder.</details>
8. An oops says "NULL pointer dereference at virtual address 0000000000000018". What do you look for?
   <details><summary>Answer</summary>A NULL struct pointer whose field at offset 0x18 (24 bytes) was accessed, at the function in `pc`. Use `faddr2line` for the line.</details>
9. You see `[#3]` and Taint `W`. Where do you start?
   <details><summary>Answer</summary>Scroll up to oops `[#1]`, and to the earlier `WARN` that set `W`; later oopses are usually consequences.</details>
10. How do you find a 5 ms interrupts-off section?
    <details><summary>Answer</summary>The `irqsoff` ftrace tracer records the longest one with its backtrace (`tracing_max_latency`).</details>
11. Which memory-error detectors can ship on a device, and which are test-only?
    <details><summary>Answer</summary>Ship: KFENCE, hardware-tag KASAN (Arm MTE). Test only: generic KASAN, KCSAN, lockdep, kmemleak.</details>
12. lockdep reports a deadlock that never actually happened. Is it a false positive?
    <details><summary>Answer</summary>Usually not: it saw two code paths take the same lock classes in opposite orders. Given the right timing they deadlock; fix the ordering.</details>
13. Soft lockup vs hung task?
    <details><summary>Answer</summary>Soft lockup: a CPU stuck running kernel code without scheduling (~20 s). Hung task: a task stuck *sleeping* uninterruptibly (120 s), with the CPU free.</details>
14. The device rebooted in the field. Where is the kernel log?
    <details><summary>Answer</summary>In pstore/ramoops: reserved RAM that survives a warm reboot, read from `/sys/fs/pstore/` on the next boot.</details>
15. How do you read a flame graph?
    <details><summary>Answer</summary>Width is the share of samples; y is stack depth (callee on top of caller); x order is alphabetical, not time. Look for wide boxes with nothing above them.</details>
