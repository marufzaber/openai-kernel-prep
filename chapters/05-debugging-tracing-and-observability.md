# Chapter 5: Debugging, tracing and observability

> **Why it matters:** both postings ask you to debug problems that cross the line between applications and the kernel. The OS posting names specific Linux tracing, profiling and crash-analysis tools, and every one of them is explained in this chapter. Expect it as a scenario ("the device stutters every 30 seconds; what do you do?") in the systems round, and as "read this crash log" in a deep-dive.

## At a glance

**The story of this chapter, in plain words.**

When a device is slow or crashes, you need to see what the operating system was doing at that moment. You can't stop a phone in a debugger every time the UI stutters, so the OS has to *report on itself* while it runs. Making software report what it does is called **instrumentation**.

There are three ways to observe a running system, from cheapest to richest. **Counting** keeps a running total of how often something happened ("12,000 page faults"). **Sampling** interrupts the CPU at regular moments, say 99 times a second, and writes down which code it was running; thousands of samples show where the CPU spends its time. **Tracing** writes a timestamped record *every* time an event happens, giving a timeline of what happened in what order. More detail costs more overhead.

To record an event, the OS needs a **hook**: a spot in its code where, if you ask, it stops briefly to report. A **static hook** is written into the OS source by its developers at a meaningful point ("a thread was switched off the CPU"). It costs almost nothing while switched off, because in that state it is a single do-nothing instruction. A **dynamic probe** is planted at run time on nearly any instruction you pick, by temporarily replacing that instruction with a "stop here" instruction. It's flexible, but slower, because every hit stops the CPU and enters the OS. It also breaks when the code changes, because it was planted at an address in one particular build.

Recorded events go into a **ring buffer**: a fixed-size circular array where the newest record overwrites the oldest. Giving each CPU its own buffer means CPUs never wait on each other to write, and overwriting means the buffer always holds "the last few seconds", like an aircraft's flight recorder.

Sometimes copying every event out is too expensive. Then you run a **small program inside the kernel** at the hook, which counts or builds a histogram on the spot and hands only the summary to your tool. The kernel first runs a **checker** over the program to prove it can't crash or hang the kernel.

A big trap: a CPU profile (a summary of samples) only sees code that is *running*, because a sample records what the CPU is executing, and a waiting thread isn't on any CPU. If a thread is slow because it's *waiting* (for a lock, the disk, or memory to be freed up), the profile shows nothing. You then need **off-CPU analysis**: recording where threads went to sleep and for how long.

When the kernel itself crashes, it prints a **crash report** that tells you what went wrong, at which instruction, and the chain of function calls that led there. Before bugs reach users, **sanitizers** (debug builds that check every memory access or lock) catch them, and **watchdogs** (timers that fire if a CPU or thread stops making progress) turn silent hangs into reports. On a shipped device you can't attach a debugger, so you design in a log that survives a reboot and a small always-on trace.

In Linux, the built-in tracer is called **ftrace**, the counting and sampling tool is **perf**, the "small program inside the kernel" is **eBPF**, and the kernel's crash report is an **oops**. Each is explained in its own section.

```mermaid
flowchart LR
  E["Something happens in the OS<br/>a thread switches, a read starts"] --> H["Hook at that spot<br/>static: built in<br/>dynamic: planted at run time"]
  H --> C["Count it<br/>a running total"]
  H --> S["Sample<br/>where was the CPU?"]
  H --> T["Trace it<br/>timestamped record"]
  H --> P["Small checked program<br/>summarises in the kernel"]
  C --> TOOL["Tool in user space<br/>shows totals, profiles,<br/>timelines, histograms"]
  S --> TOOL
  T --> R["Per-CPU ring buffer"] --> TOOL
  P --> TOOL
```
*Figure 5.1: every observability tool is a hook plus a way of handling the event: count it, sample from it, record it into a ring buffer, or summarise it with a small program inside the kernel.*

### Key terms

- **Instrumentation** — code whose job is to report what the software is doing. It exists because you can't fix what you can't see.
- **Overhead / probe effect** — the time instrumentation itself costs. Too much overhead changes the timing of the very bug you're chasing.
- **Counting** — keeping a total per event type. Nearly free; tells you *what kind* of slow.
- **Sampling** — interrupting at regular intervals and recording where the CPU was. Cheap; tells you *where CPU time goes*.
- **Tracing** — recording every occurrence of an event with a timestamp. Costly at high event rates; tells you *what happened in what order*.
- **Hook** — a spot in the code where an event can be reported.
- **Static hook (tracepoint in Linux)** — a hook written into the source by developers. Nearly free when off, and stable across versions.
- **Dynamic probe (kprobe in Linux)** — a hook planted at run time by swapping an instruction for a breakpoint. Works almost anywhere, but slower and tied to one build.
- **Breakpoint instruction** — a special CPU instruction that, when executed, stops the program and hands control to the kernel.
- **Ring buffer** — a fixed-size circular buffer. When full, new records overwrite the oldest.
- **Per-CPU** — one copy per CPU, so each CPU touches only its own and never waits for a lock.
- **Flight recorder** — a ring buffer left running all the time. You read it right after something goes wrong to see the last few seconds.
- **Profile** — a summary of many samples showing which functions used the CPU most.
- **Call stack** — the chain of function calls active at a moment ("main called render, which called draw").
- **On-CPU / off-CPU** — whether a thread is running on a CPU right now or sleeping while it waits for something.
- **Runnable** — a thread that is ready to run but waiting for a free CPU.
- **Blocked** — a thread asleep until something it needs (a lock, data from disk) becomes available.
- **Off-CPU analysis** — recording where threads went to sleep and for how long. A CPU profile can't see this time.
- **In-kernel program (eBPF in Linux)** — a small program loaded into the kernel that runs at a hook and summarises events there.
- **Verifier** — the checker that proves an in-kernel program can't loop forever or touch memory it shouldn't, before the kernel accepts it.
- **Kernel crash report (oops in Linux)** — what the kernel prints when its own code hits a bad memory access or a bug check.
- **Panic** — the kernel giving up completely: it stops, and usually reboots.
- **Sanitizer** — a debug build that adds a check before memory accesses or lock operations, so bugs fail loudly where they happen.
- **Watchdog** — a timer that healthy code keeps resetting. If it ever runs out, something is stuck, and the watchdog reports it or reboots the device.
- **Symbolication** — turning raw addresses in a crash report into function names and source lines, using the debug symbols kept from the build.
- **ftrace, perf, eBPF, oops** — the Linux names for the built-in tracer, the counting and sampling tool, the in-kernel program mechanism, and the kernel crash report.

## 5.1 A debugging method

Interviewers want a method first, then tools. The method below works on any OS. Use the same five steps every time.

1. **Quantify the symptom.** Turn "it stutters" into a number: "the 99th-percentile frame time is 48 ms, and it spikes every ~30 s". (The 99th percentile, or p99, is the value that 99% of frames beat; it captures the bad frames an average hides.) This number is how you'll prove the fix works.
2. **Capture it.** Reproduce it on your desk, or, for a bug only users hit, rely on an always-on, low-overhead trace (section 5.9).
3. **Classify where the time went.** For the slow thread, find out whether it was:
   - **running** on a CPU (its own code is slow),
   - **runnable**: ready, but waiting for a CPU because other work had it, or
   - **blocked**: asleep until something it needs arrives, such as a lock, disk data or free memory.
   Each case needs different tools (section 5.7).
4. **One hypothesis, cheapest tool that could disprove it.** Use counts before timelines, the OS's built-in hooks before custom probes, and custom probes before rebuilding the kernel with extra checks.
5. **Fix and guard.** Add a metric, test or alert so the problem can't come back silently.

**As a VMM engineer:** you may already have used `perf kvm stat`, a Linux command that counts VM exits (each time the guest stops and control returns to the host) and groups them by reason. That's this method: count first, find the one exit reason that dominates, then trace only that.

## 5.2 How kernel tracing works

### The concept

**What it is.** Kernel tracing is the kernel writing down events about itself (a thread switched, a disk request finished, a function was called) while it runs normally.

**Why it exists.** Most performance bugs on a device are about *interactions*: the UI thread waited because a background job held the disk, or a CPU went to sleep just before work arrived. You can only see those by looking at what the OS did, with timestamps, across all CPUs.

**The trade-off.** Every recorded event costs time. A busy phone switches threads tens of thousands of times a second. Recording all of that is fine. Recording every function call in the kernel is not: it can slow the system several times over and hide the timing bug you came for. This distortion is called the **probe effect**.

The three modes compare like this:

| Mode | What you get | Overhead | Answers |
| --- | --- | --- | --- |
| Counting | A total per event type | Near zero | "What kind of slow?" |
| Sampling | Where the CPU was, every N events or ms | Low; set by the sample rate | "Where is CPU time going?" |
| Tracing | Every event with a timestamp | Grows with the event rate | "What happened, in what order?" |

**Static hooks.**

- **What:** a named reporting point that the OS developers wrote into the source, such as "thread switched out" in the scheduler.
- **Why:** they're at places worth watching, and they record meaningful fields (which thread, which CPU, why). Their names rarely change between releases, because many tools depend on them and developers avoid breaking those tools, so your scripts keep working.
- **Cost:** when nobody listens, the hook is a single "do nothing" instruction in the code. When you enable it, the OS rewrites that instruction into a jump to the recording code. So a disabled hook doesn't even test an "is tracing on?" flag; the CPU executes one no-op and moves on, which takes well under a nanosecond.

**Dynamic probes.**

- **What:** a reporting point you plant at run time on (almost) any instruction, when no static hook exists where you need one.
- **How:** the OS saves the original instruction and overwrites it with a **breakpoint instruction**. When a CPU executes it, the CPU traps into the OS, which runs your handler and then executes the saved original instruction, so the program behaves as before.
- **Cost:** every hit is a trap into the OS, far more expensive than a disabled static hook (one no-op instruction). Also, the function you probe may be renamed, or merged into its caller by the compiler (**inlined**), in the next build, so the probe breaks.

Other OSes have the same two kinds: Windows has ETW (Event Tracing for Windows); Solaris, FreeBSD and macOS have DTrace. Android's tracing tool, Perfetto, records Linux's static hooks.

### In Linux

A **trace event** is one record written when execution passes a hook. It holds a timestamp, the CPU number, the current thread, and a few event-specific fields. The tools differ only in which hooks they use and what they do with the records.

**Static tracepoints.** A **tracepoint** is Linux's static hook. A kernel developer declares one with the `TRACE_EVENT()` macro, which defines the event's name, the fields it records, and how to print them. Examples you'll use:

- `sched_switch` fires when the scheduler takes one thread off a CPU and puts another on.
- `sched_wakeup` fires when a sleeping thread is made runnable.
- `kvm_exit` fires every time a vCPU leaves the guest and returns to KVM in the host kernel.

When a tracepoint is off, it compiles to a single no-op instruction that the kernel patches into a jump when you enable it. Because a disabled tracepoint is one no-op and no memory read or branch, the kernel can contain thousands of them at no measurable cost. They're grouped by subsystem (`sched:`, `irq:`, `block:`, `kvm:`, `vmscan:` for memory reclaim) and listed under `/sys/kernel/tracing/events/`.

**Dynamic probes.** A **kprobe** is Linux's dynamic probe for kernel code ([docs](https://docs.kernel.org/trace/kprobes.html)). Following one example, probing `vfs_read()` (the kernel function behind every `read()` on a file):

1. You ask for a kprobe on `vfs_read`. The kernel copies the first instruction of `vfs_read` aside and overwrites it with a breakpoint (`int3` on x86, `BRK` on arm64).
2. Some program calls `read()`. When the CPU reaches the breakpoint, it traps into the kprobe code, which saves all registers. On arm64 and x86-64, the calling convention passes the first function arguments in registers, and at the first instruction nothing has overwritten them yet, so your handler can see `vfs_read`'s arguments.
3. Your handler runs (record a timestamp, count, print).
4. The kernel executes the saved copy of the original instruction, then continues with the rest of `vfs_read` as if nothing happened. It runs the *copy* rather than briefly putting the original back, because putting it back would let another CPU run through `vfs_read` unprobed during that moment.

```mermaid
sequenceDiagram
  participant P as Program calling read()
  participant F as vfs_read() code
  participant K as kprobe machinery
  participant H as Your handler
  Note over F: first instruction replaced<br/>by a breakpoint
  P->>F: call vfs_read
  F->>K: breakpoint traps
  K->>H: run with saved registers
  H-->>K: done
  K->>F: run the saved original instruction,<br/>then continue normally
  F-->>P: return as usual
```
*Figure 5.2: a kprobe is a breakpoint plus a saved copy of the instruction it replaced. The probed code behaves exactly as before; it just pays for one trap per hit.*

Related probe types:

- A **kretprobe** fires when the function *returns*. At entry it swaps the function's return address for the address of a small "trampoline" stub. When the function returns, it lands in the trampoline, which calls your handler with the return value and then jumps to the real return address.
- A **uprobe** is the same idea for a user-space program: the kernel puts a breakpoint into that process's copy of the code page, so you can probe a function in `libc` or your own binary without recompiling it.
- **fentry/fexit** probes are the faster modern alternative. With tracing support built in, the compiler leaves a few spare no-op bytes at the start of every kernel function. Attaching a probe patches a direct call into those bytes, so no breakpoint trap is needed. ftrace's function tracer (section 5.3) uses the same bytes.

Each kprobe hit costs a CPU exception: the CPU saves state, switches to the exception handler and later returns, which is far more work than a tracepoint's jump. x86 can often avoid this by turning a kprobe into a jump instead. kprobe scripts are also build-specific, because function names and inlining change between kernels.

**Interview angle:** "Tracepoint or kprobe?" Use a tracepoint when one exists: it's cheaper, stable across versions, and has meaningful fields. Use a kprobe when you need an arbitrary function or a detail no tracepoint exposes, and accept that it may break on the next kernel.

## 5.3 ftrace: the built-in tracer

### The concept: per-CPU ring buffers

**What it is.** A ring buffer is a fixed-size array used as a circle: the writer appends at the head, and when it reaches the end it wraps to the start.

**Why it exists.** A tracer must write events from anywhere, including interrupt handlers, which can't wait for a lock. It must also never run out of memory mid-capture.

**How it works, following one example.** CPU 2 switches threads 5,000 times a second, and you've turned on the "thread switched" event.

1. Each switch, CPU 2 writes a ~60-byte record into *its own* buffer. No other CPU writes there, so no lock is needed. The only other writer that can appear is an interrupt on CPU 2 itself, and that is handled by reserving space with a single atomic update of the write position, so the interrupted write and the interrupt's write get separate slots.
2. The buffer is, say, 1.4 MB. 1,400,000 bytes / 60 bytes ≈ 23,000 records, and at 5,000 switches a second that's about 4.5 seconds of history.
3. When the buffer is full, the writer either drops new events or **overwrites the oldest**. Overwriting turns the buffer into a **flight recorder**: leave it running, and right after the bad thing happens, stop it and read the last 4 seconds.
4. A reader merges all the CPUs' buffers by timestamp to print one timeline.

**What it costs.** Memory (one buffer per CPU) and a little time per event. If events arrive faster than you read them in "drop" mode, you lose events; the tools report how many were lost.

### In Linux

**ftrace** is the tracer built into every Linux kernel ([docs](https://docs.kernel.org/trace/ftrace.html)). You control it without any special tool, by writing to files in **tracefs**. tracefs is a pseudo-filesystem mounted at `/sys/kernel/tracing`: its files store nothing on disk, and reading or writing one calls into the kernel to change a setting or return trace data.

ftrace has two parts:

- **Tracers:** built-in recording modes, and only one is active at a time. `function_graph` records every kernel function entry and exit with durations, as an indented call tree. `irqsoff` measures the longest stretch during which a CPU had interrupts disabled (explained below).
- **Events:** the tracepoints from section 5.2. Any number can be switched on, each with its own `enable` file.

**The ring buffer.** Each CPU has a ring of memory pages, and `buffer_size_kb` sets the size per CPU. By default ftrace **overwrites the oldest events when full**.

![Figure 5.3: ftrace per-CPU ring buffers](../figures/fig-5-2-ftrace-ring-buffer.svg)
*Figure 5.3: one ring per CPU, written only by that CPU. When the writer catches up with the oldest page, it overwrites it (flight-recorder mode). Reading the `trace` file shows a snapshot you can re-read; reading `trace_pipe` consumes events as it shows them.*

Two terms you need for the recipes:

- **Interrupts disabled.** Kernel code can tell its CPU to hold off hardware interrupts for a while, to update data an interrupt handler also uses. While they're off, nothing else can run on that CPU, not even a high-priority thread whose data just arrived. A 5 ms interrupts-off stretch is a 5 ms stall for everything on that CPU.
- **Page fault.** The CPU stops a program because the address it used has no valid mapping yet, and the kernel sets the mapping up (Chapter 1). `handle_mm_fault()` is the kernel function that handles every page fault on every architecture, so it's a good first target. It runs when a vCPU thread touches guest RAM that isn't mapped yet.

Copy-paste recipes (as root):

```sh
cd /sys/kernel/tracing

# 1. Call tree with durations of everything under one function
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

# 3. Longest interrupts-off section, with the call stack that caused it
echo 0 > tracing_max_latency
echo irqsoff > current_tracer
sleep 10                            # run the workload meanwhile
cat trace
echo nop > current_tracer
```

What each recipe gives you:

1. A call tree of the page-fault handler and everything it calls, with the time spent in each. This shows why one fault was slow.
2. A stream of "thread X left CPU 2, thread Y came on" and "thread Z was woken" records. This is the raw material for answering "was it running, runnable or blocked?".
3. The single longest interrupts-off stretch, with its call stack. `tracing_max_latency` holds its length in microseconds.

Reading the output and other features:

- **Latency flags.** Each line of the trace has a small flags column:
  - `d` means interrupts were disabled.
  - `N` means a reschedule was pending: a higher-priority thread was waiting to run.
  - `h` means the CPU was inside a hardware interrupt handler, and `s` inside a **softirq**. A softirq is interrupt work the kernel deferred to run slightly later, with interrupts back on.
  - A digit gives the **preempt-disable depth**. Preemption means the kernel may switch threads in the middle of kernel code. Code that must not be switched away from turns preemption off, and the digit counts how many nested times that has happened.
- **App events on the same timeline.** A program can write a string to `/sys/kernel/tracing/trace_marker`, and it appears in the trace between the kernel events. Android's systrace/Perfetto app annotations are built on this.
- **`trace_printk()`** is a debug print for kernel code that writes into the ftrace buffer. The normal kernel print, `printk()`, writes to the kernel log and console. A serial console at 115,200 baud moves about 11.5 KB/s (each byte takes 10 bits on the wire: 8 data bits plus start and stop bits), so one 100-byte line takes almost 9 ms to print, enough to change the timing you're chasing. `trace_printk()` only copies bytes into memory, so it costs about as much as one trace event.
- **trace-cmd** is a command-line front end that sets up the same files for you: `trace-cmd record -e sched_switch -e sched_wakeup sleep 5`, then `trace-cmd report`. **Perfetto** (used by Android and Chrome) records the same ftrace events and shows them as a zoomable timeline in the browser.

## 5.4 perf: counting and sampling

### The concept

**What it is.** Every modern CPU has a **performance monitoring unit (PMU)**: a few hardware counters, each of which can be set to count one kind of event. Typical events are clock cycles, instructions completed, and **cache misses** (the CPU needed data that wasn't in its fast on-chip cache, so it had to wait roughly 100 ns for main memory).

**Why it exists.** Software timers can tell you a function took 2 ms, but not *why*. Hardware counters can. A modern core can complete several instructions per clock cycle when its data is in cache. So a function completing 3 instructions per cycle is busy computing, while one completing 0.3 per cycle spends most cycles stalled, usually waiting for memory.

**How the OS uses it.** The hardware has only a handful of counters, so the OS shares them. It saves and restores each thread's counts at every **context switch** (the moment one thread leaves a CPU and another starts), so each thread sees only its own events. Then it uses them in two ways:

- **Counting:** start a counter, read the total later. Almost zero overhead.
- **Sampling:** load the counter so that it overflows after N events. Each overflow raises an interrupt, and the OS records which instruction was running and the call stack. Thousands of such samples form a statistical profile.

**Following one sampling example.** You ask for 99 samples per second on every CPU for 10 s.

1. The OS programs a timer (or a cycle counter) on each CPU to interrupt about every 10 ms.
2. On each interrupt, it records the **instruction pointer** (the address of the instruction the CPU was running) and walks the call stack: the instruction pointer says "in `memcpy`", and the stack says "called from `draw`, called from `render_frame`".
3. It appends that record to a per-CPU ring buffer, and the tool copies records out to a file.
4. After 10 s you have about 990 samples per CPU. If 320 of them contain `memcpy`, `memcpy` used about a third of that CPU's time.

```mermaid
sequenceDiagram
  participant C as CPU running your app
  participant P as Hardware counter
  participant K as Kernel
  participant B as Per-CPU ring buffer
  participant T as perf tool
  K->>P: program to overflow after N events
  C->>P: events counted
  P->>K: overflow interrupt
  K->>K: record instruction pointer<br/>and call stack
  K->>B: append sample
  K->>P: re-arm counter
  T->>B: copy samples out to perf.data
```
*Figure 5.4: sampling is "interrupt every N events, write down where we were". The cost depends on the sample rate you choose, not on how busy the program is.*

**What it costs.** Each sample is one interrupt plus a stack walk, a few microseconds. At 99 samples a second, 99 × ~3 µs ≈ 0.3 ms of every 1,000 ms, about 0.03% overhead. A profile is statistical: an event that takes 1 ms once a minute is caught by a 10 ms-period sampler only about once in ten occurrences, so rare but slow events may not show up.

### In Linux

**perf** is the standard Linux tool for counters and profiles. It's built on one system call, `perf_event_open()`, which opens a counter for a hardware event (cycles, cache misses) or a software event (page faults, context switches, a timer) and returns a file descriptor you read from or map into memory.

- **`perf stat`** counts. Low instructions per cycle points at memory stalls; a high `page-faults` count points at memory being set up.
- **`perf record`** samples. Each counter overflow (or a 99 Hz timer) records the instruction pointer and call stack into a per-CPU ring buffer. perf maps that buffer into its own memory with `mmap` and writes it to `perf.data`. **`perf report`** then shows which functions had the most samples.
- **`perf sched`** records scheduler events and reports, per thread, how long it sat runnable before it got a CPU.
- **`perf trace`** shows each system call a process makes, like `strace` (the classic tool that prints every system call). strace uses the debugger interface, `ptrace`, which stops the traced process at the entry and the exit of every system call and wakes strace to read it. That is two extra trips through the scheduler per call, so a call-heavy program can slow down many times over. perf trace instead records the system-call tracepoints into a ring buffer, and the process never stops.
- **`perf kvm stat`** counts VM exits by reason for a VMM process.

```sh
# What kind of slow? Counters only.
perf stat -e cycles,instructions,cache-misses,page-faults,context-switches -- ./app

# Where is CPU time? Sample every CPU at 99 Hz with call stacks for 10 s.
perf record -F 99 -a -g -- sleep 10
perf report

# Per-thread scheduling delay (time runnable but not running)
perf sched record -- sleep 5
perf sched latency

# strace-like system-call view, far cheaper than strace
perf trace -p "$PID"

# VM exits by reason (the VMM engineer's favourite)
perf kvm stat record -p "$QEMU_PID"     # Ctrl-C to stop
perf kvm stat report
```

**Why 99 Hz and not 100?** Much periodic work in the system runs exactly 100 times per second or at multiples of it. Sampling at exactly 100 Hz could land on the same moment of that work every time and bias the profile; 99 Hz drifts relative to it.

**Getting full call stacks.** To walk a stack, perf must find each caller's return address. That's easy if the code keeps **frame pointers** (a register pointing at each function's saved caller information, so the stack forms a linked list). Many distributions compile without them to save one register. Then use `perf record --call-graph dwarf`, which copies a chunk of the stack and unwinds it later using the compiler's debug information. Without either, you see only the one function that was running in each sample.

## 5.5 eBPF and bpftrace

### The concept

**What it is.** A way to run a small, user-supplied program *inside the kernel*, at a hook, without writing a kernel module (a piece of kernel code loaded at run time, which has full kernel power and can crash the machine).

**Why it exists.** Say you want a histogram of how long file reads take. With tracing, the kernel would copy every read's start and end event to user space, maybe 100,000 a second, and a tool would compute the histogram there. With an in-kernel program, the kernel computes the histogram itself, and your tool reads 20 bucket counts once a second. The overhead drops by orders of magnitude.

**The safety problem.** Running user-supplied code in the kernel is only acceptable if the kernel can prove, before running it, that the program will finish quickly, will only touch memory it's allowed to, and will only call approved kernel functions. DTrace (Solaris, later macOS and FreeBSD) pioneered this with a restricted language; Linux generalised it with eBPF.

**How it works, following the read-latency example.**

1. Your tool compiles a small program into **bytecode**: compact instructions for a simple virtual CPU, not for the real one.
2. It asks the kernel to load the bytecode. The kernel's **verifier** walks every possible path through it and rejects it unless every loop is bounded, every memory access is in bounds, and every value is initialised before use. Each rule blocks a way to hurt the kernel: an endless loop would freeze a CPU inside the kernel (the program often runs where it can't be preempted), an out-of-bounds access could crash the kernel or leak another process's data, and an uninitialised value could leak whatever was left on the stack.
3. The kernel **JIT-compiles** it: translates the bytecode into real machine code for this CPU. Interpreting bytecode costs several real instructions per bytecode instruction (fetch, decode, dispatch); compiled code skips that, so it runs at near-native speed.
4. The tool attaches the program to two hooks: "`vfs_read` starts" and "`vfs_read` returns". On each start, the program stores a timestamp keyed by thread ID. On each return, it computes the elapsed time and increments a histogram bucket.
5. The timestamps and the histogram live in **maps**: key/value tables kept in the kernel that both the program and your tool can read.
6. Your tool reads the histogram map once a second and prints it.

```mermaid
sequenceDiagram
  participant U as Your tool
  participant K as Kernel loader
  participant V as Verifier
  participant J as JIT compiler
  participant H as Hook: vfs_read start/return
  participant M as Map: histogram
  U->>K: load bytecode, create maps
  K->>V: check every path
  V-->>K: proven safe, or rejected with a reason
  K->>J: compile to native code
  U->>K: attach program to hooks
  H->>M: on each read: update a bucket
  U->>M: read the summary once a second
```
*Figure 5.5: eBPF's safety comes from the verifier step. A program that might loop forever or read out of bounds never loads; one that loads only ever touches its maps and approved helpers.*

**What it costs.** Each hit runs a few dozen to a few hundred machine instructions, far less than copying an event to user space. The limits are what the verifier accepts: no unbounded loops, a bounded program size, and only approved helper functions.

### In Linux

**eBPF** ("extended Berkeley Packet Filter"; the name is historical) is the Linux mechanism. Programs can attach to a tracepoint, a kprobe, an fentry hook, a uprobe, a perf sampling event, a network packet hook or a security check hook.

Android loads eBPF programs at boot and relies on them in production ([AOSP](https://source.android.com/docs/core/architecture/kernel/bpf)). The network daemon `netd` uses them to filter sockets and collect per-app network statistics. `time_in_state` tracks how long each CPU spends at each frequency, for power estimates. `gpu_mem` tracks GPU memory per process.

The Linux names:

- **`bpf()`** is the one system call that loads programs, creates maps and attaches programs to hooks. It's the whole user/kernel interface. Loading tracing programs usually needs root, or the `CAP_BPF` and `CAP_PERFMON` capabilities (individual root privileges a process can be granted on their own).
- **The verifier** is the kernel component that proves a program safe before it loads. When it rejects a program, it prints the path and instruction it couldn't prove safe.
- **Maps** come in several types: hash tables, arrays, per-CPU variants (so CPUs don't contend), and a ring buffer for streaming events out.
- **BTF and CO-RE.** BTF (BPF Type Format) is a compact description of the kernel's own data structures that the kernel carries inside itself. CO-RE ("compile once, run everywhere") uses BTF to fix up struct field offsets when a program loads. So one compiled tool works across kernel versions, even if a struct's layout changed, without needing kernel headers on the device.

**bpftrace** is a small scripting language for eBPF, in the spirit of `awk`: you write `probe /filter/ { action }`, and it compiles that to eBPF for you ([reference](https://github.com/bpftrace/bpftrace/blob/master/man/adoc/bpftrace.adoc)). In the one-liners below:

- `@name[key]` is a map.
- `count()` and `hist()` aggregate into it.
- `comm` is the current process name, `tid` the thread ID and `nsecs` a nanosecond timestamp.
- `kstack` and `ustack` are the kernel and user call stacks.

```sh
# System calls per process name
bpftrace -e 'tracepoint:raw_syscalls:sys_enter { @[comm] = count(); }'

# Latency histogram of vfs_read() (the kernel's file-read entry point), in ns
bpftrace -e 'kprobe:vfs_read { @start[tid] = nsecs; }
  kretprobe:vfs_read /@start[tid]/ {
    @ns = hist(nsecs - @start[tid]); delete(@start[tid]); }'

# Who takes major page faults (faults that had to wait for storage)
bpftrace -e 'software:major-faults:1 { @[comm] = count(); }'

# Who ends up freeing memory themselves before they can allocate (a classic stutter cause, section 5.10)
bpftrace -e 'tracepoint:vmscan:mm_vmscan_direct_reclaim_begin { @[comm] = count(); }'

# On-CPU stacks of one process at 99 Hz (feed to a flame graph, section 5.7)
bpftrace -e 'profile:hz:99 /pid == 1234/ { @[kstack, ustack] = count(); }'
```

The second one-liner is the read-latency example from the concept section: the `kprobe` stores a start time per thread, the `kretprobe` computes the duration and adds it to a histogram, and the `/@start[tid]/` filter skips returns whose start we didn't see.

**bcc** is a collection of ready-made eBPF tools. On Debian/Ubuntu their names carry a `-bpfcc` suffix. The ones worth knowing:

- `runqlat` draws a histogram of how long threads wait runnable before they get a CPU.
- `offcputime` records the call stacks where threads went to sleep, and for how long.
- `biolatency` draws a histogram of block-device (storage) request latency.
- `execsnoop` and `opensnoop` print every program started and every file opened, system-wide.

**Other tracers the posting names.** Know one line each:

| Tool | Mechanism | Best for |
| --- | --- | --- |
| ftrace / trace-cmd / Perfetto | Built-in tracepoints and function hooks into per-CPU rings | Timelines of scheduling, interrupts, latency; always available |
| perf | Hardware counters and sampling | CPU profiles, hardware counters, flame graphs |
| bpftrace / bcc | eBPF programs aggregating in the kernel | Ad-hoc questions in production: histograms, counts by stack |
| LTTng | Its own low-overhead per-CPU rings for kernel *and* app events | Long captures correlating app and kernel events, analysed later in Trace Compass |
| SystemTap | Scripts compiled into a kernel module | Legacy; heavy because it loads a module. eBPF does the same job more safely |

Putting the Linux pieces together:

```mermaid
flowchart LR
  SRC["<b>Hooks: where events come from</b><br/>tracepoints: sched_switch, kvm_exit<br/>kprobes / fentry: any kernel function<br/>uprobes: any user function<br/>perf events: CPU counters, timers"]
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
*Figure 5.6: in Linux, every tracer is a hook (left) feeding a buffer or a program (middle) that a tool reads (right). Any hook can feed any of the three: one tracepoint can be recorded by ftrace and counted by eBPF at the same time.*

## 5.6 Reading an oops

### The concept

**What it is.** A kernel crash report is the text the kernel prints when its *own* code does something illegal: reads an address that isn't mapped, executes an invalid instruction, or fails one of its internal consistency checks.

**Why it exists.** When an application crashes, the kernel is still healthy: it kills the process and can save a **core dump** (a file holding the process's memory, for a debugger). When the kernel itself crashes, there's nothing underneath to clean up. The report is the evidence, printed while the kernel can still print.

**What happens next.** The kernel either kills the thread that was running and limps on, or stops entirely and reboots: a **panic**. Windows' bug check, the "blue screen", is the same idea.

**What every report answers.**

1. **What** went wrong: a bad address, an invalid instruction, a failed check.
2. **Where**: the instruction's address, shown as function name + offset.
3. **How we got here**: the call stack, plus the context (which process, which CPU, whether it was handling an interrupt).
4. **Is it the first?** A damaged kernel often crashes again. Later reports are usually fallout, so you always debug the first one.

### In Linux

An **oops** is Linux's kernel crash report. After an oops, the thread that hit it is killed, but the kernel may keep running with damaged data structures. That's why devices usually boot with `panic_on_oops=1`, which turns any oops into a panic and a reboot.

To read the arm64 example below, you need three pieces of background:

- **Exception levels.** arm64 runs code at privilege levels. EL0 runs applications, EL1 runs the kernel, EL2 runs the hypervisor (KVM lives here), and EL3 runs the secure firmware.
- **Abort.** An abort is arm64's name for a failed memory access. The CPU records why it failed in the **ESR** (Exception Syndrome Register), which the oops decodes for you.
- **Registers.** `pc` is the program counter (the instruction that faulted). `lr` is the link register: the return address, which points into the caller. `x0`–`x30` are the general registers, and `x0` holds a function's first argument.

This is an oops from a driver's `ioctl` handler, in the format a 6.6 kernel prints (newer kernels add a `UID:` field to the `CPU:` line), annotated:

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
  GCS = 0, Overlay = 0, DirtyBit = 0, Xs = 0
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

1. **What happened.** The kernel read address `0x10`. The kernel deliberately leaves the lowest addresses unmapped, so that following a NULL pointer faults instead of silently reading garbage. C compiles `p->field` to "load from address `p` + the field's offset", so if `p` is NULL the address is just the offset. A tiny address like `0x10` therefore almost always means a NULL struct pointer and a field 16 bytes in.
2. **Why the CPU faulted.** `DABT (current EL)` means a data abort (a failed load or store) taken while already in the kernel. `level 0 translation fault` means the very first level of the page table had no entry, so nothing at all is mapped near that address. The `pgd=0` line below confirms it; the pgd is the top-level page table.
3. **`WnR = 0`** ("write not read") says it was a read, not a write.
4. **`[#1]`** means this is the first oops since boot. Later ones are often fallout, so always debug the first. `PREEMPT SMP` are build options: a preemptible kernel with multi-CPU support.
5. **Context and taint.** It happened in process `sensord`, PID 612, on CPU 2. A **taint flag** records something that makes the kernel's state less trustworthy for debugging. `O` means an out-of-tree module (one not shipped with the kernel source) is loaded. Watch for `W`: an earlier `WARN_ON()` fired, meaning some kernel check printed a warning and carried on. Look further up the log for it. `P` means a proprietary module is loaded.
6. **Where.** `pc` is 0x24 bytes into `sensor_ioctl`, a function 0x80 bytes long, in the module `demo_sensor`.
7. **Who called it.** `lr` points into the system-call dispatcher. `pstate` is the CPU's status flags, which you can ignore on a first read.
8. **The NULL.** `x0` is zero, which matches the faulting address being 0 + 0x10.
9. **How we got here.** The trace lists the innermost function first, so read it bottom-up to follow time forwards. The application at EL0 (`el0t_64_sync`) made a system call (`el0_svc`), which dispatched `ioctl` to the driver. So the driver was running in **process context**: on behalf of a process that made a system call, not inside an interrupt handler. Code in process context is allowed to sleep, because there's a thread (`sensord`'s) whose state the scheduler can save and resume later. An interrupt handler borrows whatever thread was running, so it has nothing of its own to put to sleep.
10. **The instructions.** `Code:` shows the machine instructions around `pc`; the one in parentheses faulted. `b9401000` is `ldr w0, [x0, #16]`: load 4 bytes from 16 bytes past `x0`. The kernel script `scripts/decodecode` turns this line into assembly for you.

**Turn the address into a source line.** You need the module, or `vmlinux` (the uncompressed kernel binary with its symbol table), built with debug information:

```sh
./scripts/faddr2line drivers/misc/demo_sensor.ko sensor_ioctl+0x24/0x80
# or decode the whole log at once
./scripts/decode_stacktrace.sh vmlinux . drivers/misc < oops.txt
```

`faddr2line` prints the file and line for one function+offset. `decode_stacktrace.sh` rewrites a whole oops with file:line next to each frame.

On x86 the same report starts `BUG: kernel NULL pointer dereference, address: 0000000000000010`, and the location is on the `RIP:` line; the reading is identical.

**When the log isn't enough.** **kdump** keeps a second, small kernel loaded in reserved memory. On a panic, the crashed kernel jumps straight into it, and that kernel saves the crashed kernel's whole memory as the file `/proc/vmcore`. You then inspect the dump offline with `crash` or **drgn**, a debugger you script in Python that works on both live kernels and dumps. kdump permanently reserves RAM for the second kernel, so it's common in development and rare on memory-tight devices. For application crashes and server-side symbolication, see Chapter 18.

## 5.7 Where's my latency: on-CPU vs off-CPU

### The concept

**What it is.** Splitting a slow operation's wall-clock time by what the thread was doing during it. Every moment, a thread is in one of three states:

- **Running:** on a CPU, executing its code.
- **Runnable:** ready to run and waiting in the scheduler's **run queue** (the list of threads waiting for a CPU) because the CPU is busy.
- **Blocked:** asleep, and the scheduler won't run it until the thing it waits for arrives.

**Why it matters.** Each state has a different cause and a different fix, and the most common interview mistake is to reach only for a CPU profiler. A profiler samples running code. A thread that is blocked or runnable isn't running, so it never shows up.

**A concrete example.** A tap on the screen takes 40 ms to respond. Splitting the UI thread's time:

1. 12 ms **running**: the code itself (layout, drawing). A CPU profile shows this part, and the fix is faster code.
2. 8 ms **runnable**: the thread was woken but a background job held the CPU. The fix is about priority, which CPU it runs on, and what else is running.
3. 16 ms **blocked**: asleep waiting for something. Common causes on a device:
   - a lock another thread held,
   - storage I/O, including a **major page fault**: the page the thread touched had to be read from storage first,
   - **memory reclaim**: free memory ran low, and the kernel made this thread free some memory (by evicting cached file data, for example) before giving it any.
   To find which, record **off-CPU stacks**: the call stack at the moment the thread went to sleep, and how long it slept. The stack names the cause.
4. A fourth case is rarer. If even a high-priority runnable thread waits a long time, some kernel code held that CPU with interrupts or preemption disabled (section 5.3).

![Figure 5.7: running, runnable, blocked](../figures/fig-5-4-thread-time.svg)
*Figure 5.7: the same 40 ms request split by thread state. A CPU profile only sees the green part. The tool names in each box are explained in sections 5.3 to 5.5.*

**Flame graphs.** A **flame graph** draws thousands of sampled call stacks as one picture ([Brendan Gregg](https://www.brendangregg.com/flamegraphs.html)).

- Each box is a function, and it sits on top of the function that called it.
- A box's width is the fraction of samples whose stack contained that function.
- Left-to-right order is alphabetical, not time. The tool sorts stacks so that identical callers sit next to each other and merge into one wide box; ordering by time would chop each function into thousands of slivers.
- A wide box with nothing on top, a "plateau", is code that was itself on the CPU, because nothing above it means the sampled stacks ended there: no callee was running. That's where to optimise.

The same picture works for off-CPU stacks, with widths weighted by time spent blocked instead of by sample count.

![Figure 5.8: how to read a flame graph](../figures/fig-5-5-flame-graph.svg)
*Figure 5.8: read widths, not order. A wide box with nothing on top (a "plateau") is where the CPU actually spends time.*

### In Linux

| Kind of time | Tools |
| --- | --- |
| Running | `perf record -g` + flame graph; `perf stat` to tell computing from waiting on memory |
| Runnable | `runqlat`, `perf sched latency`, or the gap between `sched_wakeup` and the next `sched_switch` onto that thread |
| Blocked | `offcputime` (off-CPU stacks), off-CPU flame graph |
| Interrupts/preemption off | ftrace `irqsoff` / `preemptoff` tracers (5.3) |

```sh
# CPU flame graph (FlameGraph scripts from github.com/brendangregg/FlameGraph)
perf record -F 99 -a -g -- sleep 30
perf script > out.perf                       # samples as text
./stackcollapse-perf.pl out.perf > out.folded   # one line per unique stack + count
./flamegraph.pl out.folded > cpu.svg

# Off-CPU flame graph: where threads block, weighted by time blocked
offcputime -df -p "$PID" 30 > out.offcpu
./flamegraph.pl --color=io --countname=us < out.offcpu > offcpu.svg
```

**Interview angle:** "A thread is slow but `perf` shows it idle." It's blocked, not computing. Switch to scheduler events (`sched_switch`, `sched_wakeup`) and off-CPU stacks.

## 5.8 Sanitizers and hang detectors

### The concept: sanitizers

**What it is.** A **sanitizer** (or dynamic checker) is a special build of a program that adds a check before risky operations, so a bug fails loudly at the bad access instead of silently corrupting memory. You likely know the user-space ones: AddressSanitizer (ASan), ThreadSanitizer (TSan) and LeakSanitizer.

**Why it exists.** Memory bugs in C usually don't crash where they happen. A driver writes past the end of a buffer, the corruption sits there, and an unrelated subsystem crashes an hour later. A sanitizer catches the write itself.

The bug classes, each with a one-line example:

- **Out-of-bounds:** reading `buf[64]` from a 64-byte buffer.
- **Use-after-free:** reading through a pointer after the memory was freed, and maybe reused for something else.
- **Data race:** two CPUs access the same variable at the same time, at least one writes, and no lock orders them.
- **Deadlock:** two threads each hold a lock the other needs, so both wait forever.
- **Leak:** memory that was allocated and is no longer referenced, so it can never be freed.

The techniques, which carry over from user space to a kernel:

- **Shadow memory** (for out-of-bounds and use-after-free). The checker keeps a side table with one byte describing each 8 bytes of memory: valid, partly valid, or forbidden (freed, or a guard zone around a buffer). 8 bytes works as the unit because allocations start on 8-byte boundaries, so any 8-byte chunk is either fully valid, fully forbidden, or valid for its first k bytes, and one byte can say which. The compiler inserts a check before every load and store. Example: a driver frees a 64-byte object and later reads 8 bytes at offset 16. The shadow byte for that address says "freed", so the check reports a use-after-free on that exact instruction.
- **Lock-order graph** (for deadlocks). Every time code takes lock B while holding lock A, the checker records the edge "A before B". If it ever sees "B before A" too, that's a cycle. Two threads running those paths at the same time could deadlock, so it reports the problem even though the timing never actually produced the hang (Figure 5.9).
- **Race detection.** Watch a memory location for a short window; if another CPU accesses it without synchronisation during that window, report a race.
- **Leak scanning.** Like a garbage collector: scan memory for anything that looks like a pointer to each allocation, and report allocations nothing points to.
- **Hardware memory tagging.** The CPU stores a small tag for each 16 bytes of memory and puts a matching tag in the unused top bits of each pointer. (A 64-bit pointer has spare top bits because a phone uses at most 48 or so bits of address.) Every access compares the two and faults on a mismatch. Because the hardware does the check alongside the access, it's cheap enough to leave on in shipped devices.

```mermaid
flowchart LR
  subgraph T1["Path 1: open()"]
    A1["take lock A"] --> B1["then take lock B"]
  end
  subgraph T2["Path 2: interrupt thread"]
    B2["take lock B"] --> A2["then take lock A"]
  end
  B1 -.-> G["Recorded order:<br/>A before B<br/>B before A<br/>= a cycle"]
  A2 -.-> G
  G --> R["Report: possible deadlock<br/>with both call stacks"]
```
*Figure 5.9: a lock-order checker only needs to see each path once, at any time. A cycle in the "taken before" graph is a deadlock waiting for the wrong timing.*

**What it costs.** Shadow memory uses extra RAM (one shadow byte per 8 bytes is 1/8 of memory, 1 GB on an 8 GB device) and slows everything because every load and store runs extra check instructions, so it's for testing. Tagging and sampling-based checkers are cheap enough for production.

### The concept: hang detectors

**What it is.** A hang detector is a **watchdog**: a timer that healthy code keeps resetting ("petting"). If the timer ever expires, something stopped making progress, and the detector prints call stacks or reboots the device.

**Why it exists.** A hang produces no crash and no log. Without a watchdog, a stuck device just sits there, and you learn nothing.

**Three different kinds of "stuck":**

1. A CPU runs kernel code in a loop and never lets the scheduler run anything else.
2. A CPU sits with interrupts disabled, so even timer interrupts can't get in.
3. A thread sleeps waiting for something that never comes, for example a lock nobody releases.

Each needs a different watchdog, because the thing that would pet the timer is different in each case.

### In Linux: sanitizers

These are kernel build options. Run them in CI (the automated test system) and under **syzkaller**, Google's kernel **fuzzer**. A fuzzer generates huge numbers of random but well-formed system-call sequences and runs them against a sanitizer-enabled kernel until something trips a check. Any new `ioctl` you add should get a syzkaller description, so the fuzzer knows its argument layout.

| Tool | Finds | Cost | Where |
| --- | --- | --- | --- |
| KASAN generic (`CONFIG_KASAN`) | Use-after-free, out-of-bounds | 1/8 of memory as shadow; large slowdown | CI, fuzzing |
| KASAN hardware tags (Arm MTE) | Same, probabilistically | Low | Production |
| KFENCE | Heap errors, by sampling allocations into guarded pages | Near zero | Production |
| KCSAN (`CONFIG_KCSAN`) | Data races | Significant | CI |
| lockdep (`CONFIG_PROVE_LOCKING`) | Lock-order and interrupt-safety bugs | Moderate | CI, development |
| kmemleak (`CONFIG_DEBUG_KMEMLEAK`) | Unreferenced allocations | Moderate | Development |

- **KASAN** (Kernel Address Sanitizer) is ASan for the kernel: shadow memory plus a compiler-inserted check before every load and store ([docs](https://docs.kernel.org/dev-tools/kasan.html)). A report gives three stacks: the bad access, where the object was allocated, and where it was freed. That last stack is what makes use-after-free bugs fixable. "slab" in the report means the kernel's allocator for small objects (the kernel's `malloc`, called `kmalloc`).

  ```text
  BUG: KASAN: slab-use-after-free in sensor_read+0x58/0xb0 [demo_sensor]
  Read of size 8 at addr ffff0000c51a3e10 by task sensord/612
  ...
  Allocated by task 588:  ... sensor_open+0x34/0x90
  Freed by task 590:      ... kfree+0x...  sensor_release+0x28/0x50
  The buggy address is located 16 bytes inside of
   freed 64-byte region [ffff0000c51a3e00, ffff0000c51a3e40)
  ```

  Reading it: task 612 read 8 bytes from an object that task 590 freed in `sensor_release`. So one process closed the device while another was still reading through it, and the fix is reference counting on that object.

- **KFENCE** (Kernel Electric Fence) catches the same bugs at almost no cost by sampling. Every so often (every 100 ms by default), it places one allocation on its own page surrounded by unmapped guard pages, so an overflow or a later access after free faults immediately. It catches only a sample of bugs, but across millions of devices that's plenty.
- **Arm MTE** (Memory Tagging Extension) is the hardware tagging from the concept section: a 4-bit tag per 16 bytes of memory and a matching tag in the pointer's top bits. 4 bits give only 16 tag values, so a stale or stray pointer has a 1-in-16 chance of carrying the right tag by luck. Each bad access is caught with probability about 15/16 ≈ 94%, which is why the table says "probabilistically". On a device, it turns silent heap corruption into a crash report from the field. Chapter 8 covers MTE as a security feature.
- **KCSAN** (Kernel Concurrency Sanitizer) finds data races by watching memory locations, and **lockdep** is the lock-order checker from Figure 5.9. Both are covered in section 2.11. A lockdep report starts `WARNING: possible circular locking dependency detected` and shows both locks and where each was taken.
- **kmemleak** scans memory for pointers to each allocation, like a garbage collector, and reports objects nothing points to: `echo scan > /sys/kernel/debug/kmemleak; cat /sys/kernel/debug/kmemleak`. `/sys/kernel/debug` is **debugfs**, a pseudo-filesystem for kernel debugging knobs; it's usually not mounted on production devices.

### In Linux: hang detectors

The lockup detectors are built around a **high-resolution timer** (hrtimer), a precise per-CPU timer interrupt ([docs](https://docs.kernel.org/admin-guide/lockup-watchdogs.html)). `watchdog_thresh` (default 10 s) sets the thresholds. The hard-lockup check also uses a **non-maskable interrupt (NMI)**: an interrupt that kernel code can't disable, here generated by a performance counter.

```mermaid
sequenceDiagram
  participant W as Watchdog thread<br/>(highest priority, per CPU)
  participant T as hrtimer interrupt<br/>every 4 s
  participant N as NMI from a perf counter<br/>every 10 s
  T->>W: wake up and update<br/>your timestamp
  W->>W: timestamp = now
  T->>T: timestamp older than 20 s?<br/>yes: soft lockup
  T->>T: count my own interrupts
  N->>N: has the hrtimer count moved<br/>since last time? no: hard lockup
```
*Figure 5.10: two layers of petting. The timer interrupt checks that the scheduler still runs threads (soft lockup); a non-maskable interrupt checks that the timer interrupt itself still fires (hard lockup).*

How each detector works, step by step:

1. **Soft lockup.** Every 4 s (2 × `watchdog_thresh` / 5, so it gets five chances inside each 20 s window), the per-CPU hrtimer interrupt wakes a top-priority watchdog thread on that CPU, and the thread writes "now" into a per-CPU timestamp. The timer interrupt also checks that timestamp. If it is older than 2 × `watchdog_thresh` = 20 s, the watchdog thread hasn't been allowed to run for 20 s. A top-priority thread would run at the very next scheduling point, so the CPU must be stuck in kernel code that never reaches one. The usual cause is a long kernel loop that never calls `cond_resched()`, the call that says "let the scheduler run something else here if needed".
2. **Hard lockup.** If interrupts are off, the hrtimer itself can't fire. So a **non-maskable interrupt (NMI)**, an interrupt that can't be disabled, generated by a performance counter, arrives every `watchdog_thresh` seconds and checks whether that CPU's hrtimer interrupt count has moved. If it hasn't, the CPU is spinning with interrupts off. On systems without NMI-capable counters, each CPU instead watches a "buddy" CPU's timer count.
3. **Hung task.** A kernel thread, `khungtaskd`, periodically scans for threads in **uninterruptible sleep** (shown as state `D` in `ps`): a sleep that signals, even `kill -9`, can't end, used while waiting for I/O or certain locks. If a thread has stayed in `D` without being scheduled for 120 s (the default), it prints that thread's stack. The limit is long because a legitimate wait on slow storage can take many seconds, and a short limit would produce false alarms.
4. **RCU stall.** **RCU** (read-copy-update, Chapter 2) lets readers access shared data without locks. A writer that removes data must wait for a **grace period**, until every CPU has passed a point where it can't still be reading the old copy, before it frees the old copy. If one CPU sits in a non-preemptible section for ~21 s (the default limit), it never passes such a point, so the grace period can't end and memory can't be freed. The detector reports which CPU or task is blocking it.

| Detector | Fires when | Typical message | Usual cause |
| --- | --- | --- | --- |
| Soft lockup | A CPU runs kernel code ~20 s without scheduling | `watchdog: BUG: soft lockup - CPU#2 stuck for 22s!` | Kernel loop with no `cond_resched()` |
| Hard lockup | A CPU takes no timer interrupts ~10 s | `Watchdog detected hard LOCKUP on cpu 3` | Spinning with interrupts off |
| Hung task | A thread in `D` state 120 s | `INFO: task sensord:612 blocked for more than 120 seconds.` | Deadlock, lost wakeup, stuck I/O |
| RCU stall | A CPU blocks an RCU grace period ~21 s | `rcu: INFO: rcu_preempt detected stalls on CPUs/tasks` | Long non-preemptible section (Chapter 2) |

**When a device is hung but still responds to a key combination or serial console,** the **magic SysRq** feature dumps state on demand. Writing a letter to `/proc/sysrq-trigger` does the same as the key:

- `echo t > /proc/sysrq-trigger` prints every task's stack.
- `w` prints only blocked tasks.
- `l` prints a backtrace on every CPU.

For a hang that kills everything, a **hardware watchdog** (a timer in the chip itself that software must pet every few seconds) resets the device, and the bootloader records the reset reason.

## 5.9 Debugging a shipped device

### The concept

**What it is.** Designing a product so that a crash or hang on a customer's device leaves enough evidence to fix it, without anyone attaching a debugger.

**Why it exists.** You'll never see most field bugs on your desk. By the time a bug report arrives, the device has rebooted, and anything held only in RAM is gone, unless you planned for it.

A device OS needs:

- **Evidence that survives the crash:** the last kernel log kept somewhere a reboot doesn't wipe, such as reserved RAM or flash.
- **A crash policy:** after a kernel crash, reboot fast rather than limp on with corrupted state. Let a **hardware watchdog** reset a fully hung device and record why.
- **A flight recorder:** a small always-on trace ring of scheduler and power events, saved when the UI stutters or a watchdog fires.
- **Off-device symbolication:** ship binaries without debug symbols (smaller, and they reveal less). Crash reports carry each binary's **build ID** (a unique hash stamped into it at build time) plus raw addresses, and a server matches them to stored symbols (Chapter 18). iOS and Android crash reporting both work this way.
- **Telemetry with privacy:** aggregate on the device and upload counters and histograms, not raw events or user content (section 12.4).
- **Regression gates:** for every build, run the same workload on real hardware and compare distributions (not just averages) of boot time, memory, latency and power. Block the release on a significant change.

### In Linux

**pstore/ramoops** keeps the last kernel log across a reboot ([docs](https://docs.kernel.org/admin-guide/ramoops.html)). **pstore** ("persistent store") is the kernel's generic layer for saving crash data somewhere that survives a reboot. **ramoops** is its back end that uses a reserved piece of RAM. It works because a *warm* reboot (a reset without cutting power) doesn't clear RAM.

Following one crash through:

1. At boot, the device tree (the hardware description passed to the kernel; section 7.6) reserves a region of RAM with a `ramoops` node under `reserved-memory`. Its `record-size`, `console-size`, `pmsg-size` and `ecc-size` properties split the region up.
2. A driver bug causes an oops, and `panic_on_oops=1` turns it into a panic.
3. The panic code copies the tail of the kernel log into the reserved region.
4. `kernel.panic=5` makes the kernel reboot 5 s after the panic. Alternatively, if the kernel was too broken even for that, the hardware watchdog resets the chip.
5. On the next boot, the kernel finds valid records in the region and exposes them as files in `/sys/fs/pstore/`: `dmesg-ramoops-0` is the crash log, `console-ramoops-0` the previous boot's console output, and `pmsg-ramoops-0` messages written by user space.
6. A crash-reporting service uploads those files and deletes them.

```mermaid
sequenceDiagram
  participant K as Kernel (boot 1)
  participant R as Reserved RAM
  participant W as Hardware watchdog / reboot
  participant K2 as Kernel (boot 2)
  participant S as Crash reporter
  K->>K: oops, then panic
  K->>R: copy tail of kernel log
  K->>W: reboot after 5 s<br/>(or watchdog resets a hung chip)
  W->>K2: warm reset, RAM keeps its contents
  K2->>R: find valid records
  K2->>S: files in /sys/fs/pstore/
  S->>S: upload, then delete
```
*Figure 5.11: pstore relies on RAM surviving a warm reset. Turn on error correction (the `ecc-size` property) for the region: the ramoops docs note that after a watchdog reset the RAM "may be somewhat corrupt, but usually it is restorable", and error-correcting codes let the kernel repair small damage instead of discarding the record.*

Other Linux pieces:

- **Panic policy.** `panic_on_oops=1` and `kernel.panic=5` (reboot 5 s after a panic; the number is a product choice). A crashed kernel can't be trusted to keep running, so the device reboots quickly, and pstore holds the evidence.
- **Flight recorder:** an extra ftrace buffer (an **instance**: a separate tracefs directory with its own ring buffer and settings) or a Perfetto ring buffer of `sched` and power events, always on.
- **Turn on debug prints in the field without a rebuild.** `pr_debug()` is a kernel print that's compiled in but off by default. **Dynamic debug** lets you switch these on per file or per module at run time: `echo 'module demo_sensor +p' > /sys/kernel/debug/dynamic_debug/control`.

## 5.10 Worked scenario: "the UI stutters every 30 seconds"

Background you need first (each is covered in depth in Chapter 1):

- **Free memory and reclaim.** The kernel keeps a pool of free pages. When the pool runs low, it **reclaims** memory: it drops cached file data it can reread later, or compresses or swaps out idle app memory.
- **Watermarks and kswapd.** The kernel tracks free memory against three thresholds called **watermarks**: *high*, *low* and *min*. **kswapd** is a kernel thread (one per memory node, a bank of RAM; a phone usually has one) that wakes when free memory falls below *low* and reclaims in the background until it is back above *high*. Starting at *low* rather than at *min* leaves a cushion: programs keep allocating from the gap between *low* and *min* while kswapd works, so they usually don't wait.
- **Direct reclaim.** If an allocation finds free memory below *min*, the allocating thread can't simply take a page: the pages below *min* are a reserve for the kernel's own emergency allocations, and kswapd is already behind. So the thread must reclaim memory itself, right then, before it gets its page. Reclaim can mean scanning thousands of pages or waiting for storage, so it can take milliseconds; if that thread is the UI thread, a frame is late.
- **PSI** (pressure stall information) reports, in `/proc/pressure/memory`, `io` and `cpu`, the share of recent time that tasks were stalled waiting on that resource.
- **cgroups** (control groups) put processes in groups with resource limits. For memory, `memory.high` is a soft cap (a group above it is slowed down and made to reclaim its own memory), and `memory.low` protects a group's memory from reclaim.

The steps:

1. **Quantify.** Log frame times: p99 jumps every ~30 s. Check whether the spikes line up with jumps in `/proc/pressure/memory`, `io` or `cpu`. Suppose memory pressure spikes at the same moments.
2. **Running, runnable or blocked?** Turn on `sched_switch` and `sched_wakeup`. Suppose the UI thread is asleep during the bad frames: blocked, not starved of CPU.
3. **Where did it block?** Off-CPU stacks show it inside `__alloc_pages_slowpath()`, the page allocator's slow path, taken when the quick "grab a free page" attempt fails because free memory is low. Below it in the stack is reclaim code. So the UI thread is doing direct reclaim.
4. **Hypothesis.** A periodic job allocates a burst every 30 s. Free memory falls below *min* faster than kswapd can refill it, and whichever thread allocates next must reclaim memory itself before it gets a page.
5. **Confirm.** Compare `/proc/vmstat` counters before and after a stutter:
   - `allocstall_*` counts direct-reclaim entries,
   - `pgscan_direct` counts pages scanned by direct reclaim,
   - `pgmajfault` counts major faults.
   Then run the `mm_vmscan_direct_reclaim_begin` one-liner from 5.5 to see which processes reclaim.
6. **Fix.**
   - Put the periodic job in a cgroup with `memory.high`, so the job is throttled instead of the UI.
   - Raise `vm.watermark_scale_factor`, which widens the gaps between the watermarks, so kswapd wakes earlier and has more room to work before *min* is hit.
   - Protect the UI's working set with `memory.low`.
7. **Guard.** Export "direct-reclaim time in the UI process" as a metric, and alert on it for every build.

## Self-test

1. Counting, sampling, tracing: what does each answer and what does it cost?
   <details><summary>Answer</summary>Counting keeps a total per event at near-zero cost and answers "what kind of slow?". Sampling records where the CPU was every N events, at a low cost set by the rate, and answers "where is CPU time going?". Tracing records every event with a timestamp, at a cost proportional to the event rate, and answers "what happened, in what order?".</details>
2. What is the probe effect, and why does it matter for timing bugs?
   <details><summary>Answer</summary>The overhead of instrumentation changes the system's timing. Heavy tracing can make a race or stutter disappear, so start with the cheapest tool and only add detail where needed.</details>
3. Why do tracers use per-CPU ring buffers?
   <details><summary>Answer</summary>Each CPU writes only its own buffer, so writers never contend for a lock and can log from any context, including interrupt handlers. A fixed-size ring that overwrites the oldest data never runs out of memory and always holds the latest window, like a flight recorder.</details>
4. Static hook vs dynamic probe (tracepoint vs kprobe): two differences?
   <details><summary>Answer</summary>A static hook is compiled in at a chosen point, costs nearly nothing when off, and is stable across versions. A dynamic probe replaces any instruction with a breakpoint at run time: flexible, but it costs a trap per hit and breaks when functions are renamed or inlined.</details>
5. A thread is slow but a CPU profile shows it mostly idle. What's going on, and what do you use instead?
   <details><summary>Answer</summary>It's blocked or runnable, not computing; sampling only sees on-CPU time. Use scheduler events (`sched_switch`/`sched_wakeup`), `runqlat` for time waiting for a CPU, and `offcputime` for where and how long it slept.</details>
6. What makes running an eBPF program in the kernel safe?
   <details><summary>Answer</summary>Before loading, the verifier proves on every path that the program terminates, stays in bounds, reads nothing uninitialised and calls only allowed helpers. Then it is JIT-compiled. It can only read and write its maps and the data the hook gives it.</details>
7. Why use an in-kernel program instead of tracing every event to user space?
   <details><summary>Answer</summary>The program aggregates where the event happens (a count, a histogram), so only a small summary crosses to user space instead of every event. That cuts overhead by orders of magnitude.</details>
8. An oops says "NULL pointer dereference at virtual address 0000000000000018". What do you look for?
   <details><summary>Answer</summary>A NULL struct pointer whose field at offset 0x18 (24 bytes) was accessed, in the function named on the `pc` line. Use `faddr2line` to get the source line.</details>
9. You see `[#3]` and taint `W`. Where do you start?
   <details><summary>Answer</summary>Scroll up to oops `[#1]`, and to the earlier `WARN` that set `W`. Later oopses are usually consequences of the first problem.</details>
10. How do you find a 5 ms interrupts-off section, and why does it matter?
    <details><summary>Answer</summary>The `irqsoff` ftrace tracer records the longest one with its call stack (`tracing_max_latency`). While interrupts are off, nothing else can run on that CPU, so it's a 5 ms stall for everyone there.</details>
11. Which memory-error detectors can ship on a device, and which are test-only? Why?
    <details><summary>Answer</summary>Ship: KFENCE (samples a few allocations) and hardware-tag KASAN (Arm MTE, checked by the CPU). Test only: generic KASAN (shadow memory and a software check on every access), KCSAN, lockdep, kmemleak, because of their memory and CPU cost.</details>
12. lockdep reports a deadlock that never actually happened. Is it a false positive?
    <details><summary>Answer</summary>Usually not. It saw two code paths take the same locks in opposite orders. Given the wrong timing they deadlock, so fix the ordering.</details>
13. Soft lockup vs hung task?
    <details><summary>Answer</summary>Soft lockup: a CPU stuck *running* kernel code without letting the scheduler run (~20 s). Hung task: a thread stuck *sleeping* uninterruptibly (120 s), while its CPU is free to do other work.</details>
14. Why does the hard-lockup detector need a non-maskable interrupt?
    <details><summary>Answer</summary>A CPU spinning with interrupts disabled can't receive ordinary timer interrupts, so only an interrupt that can't be masked can still run a check on it.</details>
15. The device rebooted in the field. Where is the kernel log?
    <details><summary>Answer</summary>In pstore/ramoops: reserved RAM that survives a warm reboot. On the next boot it appears in `/sys/fs/pstore/`.</details>
16. How do you read a flame graph?
    <details><summary>Answer</summary>Width is the share of samples; height is stack depth (each function sits on its caller); left-to-right order is alphabetical, not time. Look for wide boxes with nothing above them.</details>
