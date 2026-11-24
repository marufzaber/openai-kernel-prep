# Chapter 5: Debugging, tracing and observability

Both postings ask for debugging across the kernel/userspace boundary with tracing and profiling. The interview form is usually a scenario, such as "the device stutters every few minutes; what do you do?" Lead with a method, then name tools.

## 5.1 Method before tools

1. State the symptom as a number: p99 latency, dropped frames, milliamps.
2. Capture it. Reproduce locally, or use an always-on, low-overhead trace buffer in the field.
3. Narrow by resource: CPU (running or waiting?), memory (PSI, faults), I/O, locks, time with IRQs off.
4. Form one hypothesis and pick the cheapest tool that could disprove it.
5. Fix it, then add a metric or test so it can't come back silently.

## 5.2 Which tool answers which question

| Question | Tool |
| --- | --- |
| What is the CPU executing? | `perf top`; `perf record -g` and a flame graph |
| Why isn't this thread running? | `perf sched`, scheduler tracepoints, off-CPU stacks (`offcputime` from bcc) |
| How long does this function take, and who calls it? | ftrace `function_graph`, kprobes, bpftrace |
| What's the latency distribution? | bpftrace histograms |
| Who kept IRQs or preemption off too long? | ftrace `irqsoff`, `preemptoff`, `preemptirqsoff` tracers |
| Memory corruption, use-after-free | KASAN; KFENCE or MTE in production |
| Data race | KCSAN |
| Possible deadlock | lockdep |
| Kernel memory leak | kmemleak, `slabtop`, `page_owner` |
| Why did it crash? | Oops text, `decode_stacktrace.sh`, kdump with `crash` or drgn; pstore on a device |
| Why is it hung? | Soft and hard lockup detectors, RCU stall warnings, `hung_task`, SysRq `t` and `w` |
| What is user space asking the kernel for? | `strace`, `perf trace`, uprobes |

## 5.3 ftrace

ftrace is built into the kernel and controlled through files in `/sys/kernel/tracing` ([docs](https://docs.kernel.org/trace/ftrace.html)).

```sh
cd /sys/kernel/tracing

# Call graph, with durations, of everything under one function
echo function_graph > current_tracer
echo handle_mm_fault > set_graph_function
echo 1 > tracing_on; sleep 1; echo 0 > tracing_on
head -50 trace
echo nop > current_tracer

# Static tracepoints: cheap enough to leave on
echo 1 > events/sched/sched_switch/enable
echo 1 > events/sched/sched_wakeup/enable
cat trace_pipe                  # live, consuming read

# Longest stretch with interrupts disabled, with a backtrace
echo irqsoff > current_tracer
echo 0 > tracing_max_latency
# ... run the workload ...
cat trace
```

- `trace` is a snapshot you can re-read. `trace_pipe` blocks and consumes.
- In latency output, the flag column reads: `d` IRQs off, `N` reschedule needed, `h` or `s` inside a hard or soft IRQ, then the preempt-disable depth.
- User space can write to `trace_marker`, so app events land in the same timeline as kernel events. Android's tracing stack is built on this.
- `trace-cmd` is the usual front end: `trace-cmd record -e sched_switch -e sched_wakeup sleep 5`, then `trace-cmd report`.

## 5.4 perf

```sh
# Counters: is it instructions, cache misses, or faults?
perf stat -e cycles,instructions,cache-misses,page-faults,context-switches -- ./app

# Sample all CPUs at 99 Hz with call stacks, then browse
perf record -F 99 -a -g -- sleep 10
perf report

# Scheduler latency per task
perf sched record -- sleep 5
perf sched latency

# Like strace, with much lower overhead
perf trace -p "$PID"
```

Sampling shows **on-CPU** time. If a thread is slow because it's blocked, a CPU profile shows nothing; you need off-CPU analysis from scheduler events. Say this distinction explicitly in an interview.

## 5.5 eBPF and bpftrace

eBPF runs small verified programs inside the kernel, attached to kprobes, tracepoints, uprobes, perf events, security hooks and (since 6.12) the scheduler. The verifier rejects any program it can't prove terminates and stays within its memory, which is what makes it acceptable on production systems.

```sh
# Syscalls by process
bpftrace -e 'tracepoint:raw_syscalls:sys_enter { @[comm] = count(); }'

# Histogram of vfs_read() latency in nanoseconds
bpftrace -e 'kprobe:vfs_read { @start[tid] = nsecs; }
  kretprobe:vfs_read /@start[tid]/ {
    @ns = hist(nsecs - @start[tid]); delete(@start[tid]); }'

# Which processes take major faults
bpftrace -e 'software:major-faults:1 { @[comm] = count(); }'

# Who enters direct reclaim
bpftrace -e 'tracepoint:vmscan:mm_vmscan_direct_reclaim_begin { @[comm] = count(); }'
```

The bcc collection packages the common ones: `runqlat` (run-queue latency), `offcputime`, `biolatency`, `execsnoop`, `opensnoop`.

## 5.6 Sanitizers and debug options

| Option | Finds | Cost | Where to run it |
| --- | --- | --- | --- |
| KASAN generic | Out-of-bounds, use-after-free | Shadow memory is 1/8 of kernel memory; large slowdown | CI, fuzzing |
| KASAN software tags | Same, arm64 only | Shadow is 1/16 of kernel memory | Dogfood builds |
| KASAN hardware tags | Same, using Arm MTE | Low | Production, as a detector or mitigation |
| KFENCE | Heap errors, by sampling allocations into guarded pages | Near zero | Production |
| KCSAN | Data races | Significant | CI |
| lockdep | Lock-order and IRQ-safety bugs | Moderate | CI, development |
| UBSAN | Undefined behaviour | Low to moderate | CI |
| kmemleak | Unreferenced allocations | Moderate | Development |

KASAN figures are from the [KASAN docs](https://docs.kernel.org/dev-tools/kasan.html). MTE matters on a device: the CPU stores a 4-bit tag per 16 bytes of memory and checks it against a tag in the pointer, so heap bugs fault in the field instead of silently corrupting data.

Pair these with **syzkaller**, the kernel fuzzer that feeds system calls to a sanitizer-enabled kernel. Any new ioctl surface should get a syzkaller description.

## 5.7 Reading an oops

A constructed arm64 example:

```text
Unable to handle kernel NULL pointer dereference at virtual address 0000000000000010
Mem abort info:
  ESR = 0x0000000096000004
  EC = 0x25: DABT (current EL), IL = 32 bits
Internal error: Oops: 0000000096000004 [#1] PREEMPT SMP
CPU: 2 PID: 431 Comm: irq/57-sensor Tainted: G           O
pc : demo_thread+0x24/0x80 [demo_plat]
lr : irq_thread_fn+0x30/0xa0
Call trace:
 demo_thread+0x24/0x80 [demo_plat]
 irq_thread_fn+0x30/0xa0
 irq_thread+0x170/0x290
 kthread+0x120/0x130
 ret_from_fork+0x10/0x20
```

How to read it:

- **Address `0x10`:** a NULL struct pointer plus a field offset of 16 bytes. Look for a field at offset `0x10`.
- **`pc : demo_thread+0x24/0x80 [demo_plat]`:** 0x24 bytes into an 0x80-byte function, in module `demo_plat`.
- **`[#1]`:** the first oops since boot. Later ones may be fallout; debug the first.
- **Tainted `O`:** an out-of-tree module is loaded.
- **Call trace:** read bottom-up. This ran in an IRQ thread, so it's process context.
- **Line number:** `scripts/faddr2line demo_plat.ko demo_thread+0x24/0x80`, or pipe the whole oops through `scripts/decode_stacktrace.sh`.

## 5.8 A shipped device

You can't attach a debugger to a customer's device, so observability is designed in:

- **pstore/ramoops** writes the kernel log into reserved RAM that survives a warm reboot. After the reboot the records appear as files such as `dmesg-ramoops-0`. Software ECC helps when a watchdog reset corrupts part of the region ([docs](https://docs.kernel.org/admin-guide/ramoops.html)).
- **Watchdogs:** a hardware watchdog that user space must pet, plus a stored reboot reason, turns a hang into a diagnosable reboot.
- **Flight recorder:** a small always-on trace ring, dumped when something goes wrong.
- **Telemetry with privacy:** aggregate on the device and upload histograms and counters, not raw events or user content.
- **Regression gates:** track boot time, memory and power per build, and compare distributions before a release ships.

## 5.9 Worked scenario: "the UI stutters every 30 seconds"

1. **Quantify.** Log frame times. Check whether stutters line up with spikes in `/proc/pressure/memory`, `io` or `cpu`.
2. **Running or blocked?** With `sched_switch` and `sched_wakeup` events, see whether the UI thread was runnable but waiting for a CPU, or asleep.
3. **If blocked, where?** Collect off-CPU stacks. Suppose they show the thread inside `__alloc_pages_slowpath`, in direct reclaim.
4. **Hypothesis.** A periodic job allocates a burst every 30 s, free memory drops below the min watermark, and the UI thread pays for reclaim.
5. **Confirm.** Compare `/proc/vmstat` deltas for `allocstall_*`, `pgscan_direct` and `pgmajfault` across a stutter. Count `mm_vmscan_direct_reclaim_begin` by process.
6. **Fix.** Put the job in a cgroup with `memory.high`. Raise `watermark_scale_factor` so kswapd starts sooner. Keep the UI's critical pages resident.
7. **Guard.** Export "direct reclaim in the UI process" as a metric and alert on it.

## Self-test

1. **A thread is slow but `perf record` shows it idle. Why?** It's blocked. Sampling only sees on-CPU time; use scheduler events and off-CPU stacks.
2. **How do you find a 5 ms interrupts-off section?** The `irqsoff` tracer records the longest one with a backtrace.
3. **Which memory-error detectors can ship?** KFENCE and hardware-tag KASAN (MTE). Generic KASAN is for test builds.
4. **The device rebooted in the field. Where's the log?** pstore/ramoops, read after the next boot.
5. **What does `d` mean in an ftrace latency line?** Interrupts were disabled.
6. **Why is eBPF considered safe in production?** The verifier proves bounded execution and memory safety before the program loads.
7. **First oops or last?** First. `[#1]` is the cause; later ones are often consequences.
