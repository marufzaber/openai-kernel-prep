# Chapter 12: Device OS design walkthroughs

> **Why it matters:** this team's system-design round will most likely be about a device, where the limits are RAM, battery and flash wear, and a shipped unit can't be recalled. All numbers below are example budgets to reason with, not facts about any product.

## At a glance

**What the round looks like.** You get a one-line prompt ("design updates for the device", "the model must fit next to the apps") and about 45 minutes. The interviewer is checking whether you can turn a vague goal into numbers, split the work sensibly between the operating system's core and the programs on top, and say what breaks and how you'd know.

**The answer frame.** Use the same six steps for every prompt:

1. **Requirements and budgets.** Turn adjectives into numbers. "Fast" becomes "first response in under 500 ms". "Battery-friendly" becomes "at most 5 mW (thousandths of a watt) while listening". Also say what must never happen: the device becomes unbootable ("bricked"), private audio leaks, or the screen stutters (**jank**, a frame shown late).
2. **Architecture.** Draw the boxes and decide what goes in the **kernel** (the privileged core of the OS that controls hardware and enforces rules for every program) and what goes in **user space** (ordinary programs, including system services). The default on every OS is "**mechanism in the kernel, policy in user space**": the kernel provides the tools and enforcement; a user-space service decides how to use them, and can crash and restart without taking the device down.
3. **Main path with numbers.** Walk one request from start to finish, with a time or size at each step.
4. **Key decisions and trade-offs.** At each fork, name the alternative and why you didn't pick it.
5. **Failure modes.** Power cut, crash, attacker, overload.
6. **Measure and roll out.** Which numbers you'd collect from devices in the field, and how you'd ship a change gradually (a **staged rollout**: 1% of devices, then 10%, then everyone) with a **kill switch** (a remote setting that turns the change off).

```mermaid
flowchart LR
  R["1. Requirements<br/>and budgets<br/>(RAM, mW, ms,<br/>flash, privacy)"] --> A["2. Architecture<br/>kernel / user split,<br/>draw the boxes"]
  A --> P["3. Main path<br/>with numbers"]
  P --> D["4. Key decisions<br/>and trade-offs"]
  D --> F["5. Failure modes<br/>(power, crash,<br/>attacker, overload)"]
  F --> M["6. Measure<br/>and roll out"]
```
*Figure 12.1: spend the first 5 minutes on step 1. Interviewers judge whether your numbers drive your design.*

Answer OS-neutral first, with the design any phone OS would need. Then say how you'd build it on Linux. The five walkthroughs, in plain words:

- **12.1 Updates that can't brick.** The device downloads a new OS and installs it itself (an **over-the-air** or **OTA** update). Keep two copies of the OS, called **slots**, and write the new version into the one that isn't running. Boot it on probation with a limited number of tries, and keep it only if health checks pass. Only then raise the minimum version the device will accept, so an attacker can't reinstall an older, vulnerable one.
- **12.2 Memory pressure with an on-device model.** A 3 GB AI model has to share RAM with apps. Load the model's **weights** (the billions of learned numbers that make up the model, stored in a file) by mapping the file into memory, so pages are read from flash only when touched and the OS can drop them from RAM and re-read them later, and protect them only while the assistant is in use. Compress the memory of idle apps inside RAM. A user-space service kills background apps as soon as it measures programs waiting for memory, before the screen stutters.
- **12.3 Always-listening wake word.** The main CPU is far too power-hungry to listen all day. A tiny always-on processor listens instead and wakes the main CPU only when it hears something like the wake word; a bigger model on the main CPU then confirms. The OS must not go back to sleep before that wake-up has been handled.
- **12.4 Crash and telemetry pipeline.** Keep the kernel's last log in a piece of RAM that survives a reboot, and use a hardware timer that resets a hung device. For app crashes, save a small summary rather than all of memory, and turn raw addresses into function names on the server. Upload only consented, aggregated data, and use crash rates to stop a bad update rollout.
- **12.5 App/agent sandbox and permission broker.** Code you didn't write starts with no rights at all. A small trusted service, the **broker**, asks the kernel who is calling, checks the user's consent, and hands back access to exactly one resource. For things the user may want to take back later (microphone, camera), it hands out a stream it controls rather than the device itself.

**As a VMM engineer:** the shapes are familiar. A device model validating untrusted guest requests is 12.5's broker. File-backed guest RAM that the host can drop and fault back in is 12.2's model weights. A halted vCPU that must not lose an interrupt is 12.3's suspend race.

### Key terms

- **Budget** — a number you commit to for a resource (milliwatts, megabytes, milliseconds, bytes written per day) that the design must stay within.
- **Kernel / user space** — the kernel is the privileged core of the OS; user space is every other program. A crash in user space kills one program; a crash in the kernel takes down the device.
- **Mechanism vs policy** — mechanism is "how" (the kernel can compress memory, kill a process, block suspend); policy is "when and to whom" (which app to kill first). Keeping policy in user space makes it easy to change and safe to crash.
- **Jank** — a visibly stuttering screen because a frame missed its deadline (about 16 ms at 60 frames per second).
- **OTA update** — an OS update the device downloads and installs by itself.
- **Bootloader** — the small program that runs at power-on, checks the OS's signature, and starts the kernel.
- **Slot** — one complete copy of the OS on flash. With two slots (A and B), one runs while the other is updated.
- **Rollback index (anti-rollback)** — a minimum version number stored in tamper-resistant storage. The bootloader refuses any OS older than it, even if correctly signed.
- **Staged rollout / kill switch** — shipping to a small share of devices first and widening only if metrics stay healthy; a remote flag that turns a change off.
- **Page** — the unit in which the OS manages RAM, usually 4 KB.
- **File-backed page** — a page holding a copy of part of a file on flash. If unchanged ("clean"), the OS can drop it and re-read the file later.
- **Anonymous page** — a page of heap or stack memory with no file behind it. Its only copy is in RAM.
- **Reclaim** — the OS freeing pages that are in use, because free memory has run low.
- **Swap** — space where the OS writes anonymous pages so it can reuse their RAM. On phones this is usually a compressed area in RAM itself.
- **OOM killer** — the kernel's last resort when no memory can be freed: it kills a process ("out of memory").
- **Memory pressure** — how much time programs spend stalled waiting for memory to be freed. The early-warning signal for everything in 12.2.
- **Thrashing** — the OS repeatedly dropping pages that are needed again moments later, so the device spends its time re-reading them.
- **AP (application processor)** — the main CPU cores that run the OS and apps.
- **DSP** — a small, low-power processor specialized for signal processing such as audio, which can stay on while the AP sleeps.
- **Suspend** — the whole-device sleep state: apps frozen, AP cores off or idle, RAM kept powered, waiting for a wake-up interrupt.
- **Interrupt** — a hardware signal that makes a CPU stop what it's doing and run a handler in the kernel.
- **Suspend race** — the window in which a device could go back to sleep after an interrupt but before anyone has handled the event.
- **Kernel panic** — the kernel stopping the whole system because it detected an error it can't recover from.
- **Watchdog** — a hardware timer that resets the chip unless software restarts it regularly; it catches hangs.
- **Minidump** — a small crash report: registers, stacks and loaded-module list, not the whole memory.
- **Symbolication** — turning raw code addresses into function names and line numbers, using debug information kept on the server.
- **Build ID** — a unique hash embedded in every compiled binary, used to find exactly the right debug information.
- **Sandbox** — an environment where a program runs with only the rights it was explicitly given.
- **Broker** — a small trusted service that decides access requests and hands out access.
- **Handle (capability)** — a token, such as a file descriptor, that both names one resource and grants access to it.
- **Confused deputy** — a privileged service tricked into using its own authority on behalf of a caller who lacks it.
- **MAC (mandatory access control)** — a system-wide security policy enforced by the kernel, which even a program's owner can't override. SELinux is Linux's main one.
- **Prompt injection** — text an AI agent reads (in a web page or email) that tries to give the agent new instructions.

## 12.1 Updates that can't brick the device

**Prompt:** "Design OTA updates for the device."

### The concept

**What it is.** An **atomic update** is one where, after any crash or power cut at any instant, the device runs exactly the old OS or exactly the new one, never a mix.

**Why it exists.** Writing a 2 GB system image takes minutes. If the device overwrote its only copy of the OS and lost power halfway, it would hold half an old OS and half a new one and fail to boot. A phone you can't boot is a brick, and a shipped device can't be sent back by the million.

**The idea.** Build the new version beside the old one, then flip one small pointer that says which version to boot. It's the same trick as replacing a file atomically (section 17.2). iOS, Android and ChromeOS all do a version of this.

**How it works, following one example.** The device runs version 1 from slot A. Version 2 arrives.

1. The update agent writes version 2 into slot B, the copy that isn't running. Slot A is never touched, so a power cut now just means "start the download again".
2. It sets slot B's metadata to "try booting this, at most 3 times" and reboots. Three is a common choice because one failed boot can be bad luck (a power cut during the first boot), while a build that fails three times in a row is broken, and the user shouldn't wait through more attempts than that.
3. The bootloader sees slot B is the preferred slot with tries left. It decrements the counter to 2, checks B's signature and starts it.
4. If B crashes before it's healthy, the next boot decrements again. When the tries reach 0, the bootloader goes back to A.
5. If B boots and passes its health checks, the OS marks B "successful". Only now is the update final, and A becomes the spare for next time.

**What it costs.** Two copies of every updatable partition (or a cleverer scheme, below), and one reboot. You'd notice a problem as a rising automatic-rollback rate in fleet metrics.

### The walkthrough

**1. Requirements and budgets.** Old or new, never a mix, even with power cut at any instant. Only signed images install, and old signed images can't be replayed (no downgrade to a version with known holes). A broken build rolls back by itself. The user keeps working during install; the only interruption is one reboot. Example budget: a 2 GB system image, a 300 MB compressed **delta** (an update containing only the differences from the installed version).

**2. Architecture.** Keep two slots, A and B, of every updatable part: the bootloader stages after the chip's fixed boot ROM, the kernel, and the system image. An update agent in user space downloads and writes the **inactive** slot. The bootloader picks which slot to boot from a small metadata block.

![Figure 12.2: A/B update flow](../figures/fig-12-1-ab-update.png)
*Figure 12.2: slot A is untouched until slot B has booted and passed its health check, so every failure path ends on a working system.*

Each slot's metadata holds a priority, a tries-remaining counter and a "successful" flag. The bootloader boots the highest-priority bootable slot and decrements its counter on every attempt. The **rollback index** is a version number kept in tamper-resistant storage; the bootloader refuses to boot anything older, even with a valid signature.

```mermaid
stateDiagram-v2
  direction LR
  [*] --> Writing: update starts
  Writing --> Unbootable: power cut or bad payload
  Writing --> Trying: verified, tries = 3
  Trying --> Unbootable: tries reach 0
  Trying --> Successful: health check passes
  Successful --> [*]: raise rollback index
  Trying: Trying (each boot attempt does tries - 1)
  Unbootable: Unbootable (bootloader boots A)
```
*Figure 12.3: slot B's life. Only "Successful" is final; every other state falls back to A.*

**3. Main path.**

1. Download in the background, resumably (so a dropped connection doesn't restart a 300 MB download), at low I/O and CPU priority so the user's apps stay smooth, and only on a charger or with enough battery, because minutes of flash writing and verification drain it.
2. Check the payload's signature before writing anything; write slot B; read back and verify what was written.
3. Mark B active with tries = 3; reboot when the user is idle (overnight, on the charger).
4. The bootloader checks B's signature. Then, as the OS runs, it checks each block of the system image against a signed list of hashes as the block is read (section 8.6), so tampering after boot is caught too.
5. After boot, health checks: critical services up, no crash loop for a few minutes, network and UI alive. Only then mark B successful, and raise the stored rollback index to B's version.

**4. Key decisions and trade-offs.**

| Scheme | Extra storage | Brick risk | Device unusable for |
| --- | --- | --- | --- |
| A/B slots | A second full copy of the system | Very low | One reboot |
| Virtual A/B (Android) | A compressed copy-on-write snapshot, merged after a good boot | Very low | One reboot, plus a background merge |
| Single slot + recovery partition | A small recovery image | Higher: a failed install needs recovery to finish | Minutes |

- **A/B vs Virtual A/B.** Two full copies double the system's storage. **Virtual A/B** keeps one physical copy and writes the update as a **copy-on-write snapshot**: a separate store of only the blocks that changed, which the system reads in place of the originals. After a good boot the changes are merged into the real copy. Less space, but the merge overwrites the only real copy in place, so it's half old and half new until it finishes. The merge must therefore record its progress durably and resume after a power cut ([AOSP](https://source.android.com/docs/core/ota/virtual_ab)).
- **Full vs delta payloads.** Deltas are smaller, but a delta is a list of edits ("copy these blocks from the old image, replace these bytes"), so it only makes sense against the exact bytes of the build it was made from. A device with a different or damaged build can't apply it, so keep full images as the fallback.
- **When to raise the rollback index.** Only after commit. Raise it earlier and slot A becomes "too old" to boot: you've destroyed your own safety net.
- **User data across a rollback.** The old version must still read the user's data, so don't convert data formats until commit.
- **The bootloader itself.** Give it A/B slots too where the boot ROM can choose between them. The first stage is often loaded from one fixed place that the ROM can't switch, so a bad update to it can brick the device; keep it tiny and rarely changed, because less code and fewer updates mean fewer chances to break it.

**5. Failure modes.** Power cut while writing, an image that won't boot, and one that boots but fails health checks all end on A (Figure 12.3). An attacker replaying an old signed image fails the rollback-index check: the signature is valid, the version too low. A bad build reaching the fleet is stopped by the staged rollout halting on telemetry (12.4).

**6. Measure and roll out.** Install success rate, boot success after update, automatic rollback rate, crash rate per build, share of the fleet on the latest version. Roll out 1% → 10% → 100%, halting automatically when boot failures or crash rates rise.

### In Linux

- **`update_engine`** is Android's A/B update agent: a user-space daemon that downloads the payload, writes it to the inactive slot and marks the slot bootable. A writer like this should run in its own **cgroup** (control group: a kernel feature that groups processes and applies resource limits and priorities to the group) with low I/O and CPU weight, so the install can't make the UI stutter.
- **The `misc` partition.** A **partition** is a fixed region of the flash with one purpose. AOSP's reference boot-control code keeps slot metadata in the small `misc` partition, and the bootloader resets the try counter to "usually 3" when a slot is made active ([AOSP bootloader](https://source.android.com/docs/core/architecture/bootloader/updating)).
- **dm-verity** is the kernel feature that checks each block of the read-only system image against a tree of hashes as it's read, and returns an I/O error if a block was modified (section 8.6). The root of that tree is stored in the signed **`vbmeta`** partition, which the bootloader verifies.
- **Virtual A/B's snapshots** first used **`dm-snapshot`**, a kernel feature that presents "original device plus a store of changed blocks" as one block device. Since Android 13 a user-space daemon, **`snapuserd`**, serves the snapshot instead, through **`dm-user`**: a way for a user-space program to implement a block device, much as FUSE lets one implement a filesystem.

## 12.2 Memory pressure with an on-device model

**Prompt:** "The device runs a 3 GB on-device model next to normal apps on 8 GB of RAM. Design memory management so the UI never stutters."

### The concept

The OS manages RAM in **pages** of 4 KB. When free pages run out, it must take some back from whoever holds them. How expensive that is depends on what's in the page.

**Two kinds of page.**

- A **file-backed page** holds a copy of part of a file. The OS keeps recently read file data in RAM in the **page cache** (the OS's in-memory cache of file contents), so a second read doesn't touch flash. If the page hasn't been modified (it's **clean**), the OS can drop it instantly: the file on flash still has the data.
- An **anonymous page** is heap or stack memory, such as everything an app `malloc`s. It has no file behind it, so its only copy is in RAM. A modified ("dirty") file page is in a similar spot until it's written back. Freeing such a page means saving it somewhere first, or killing the program that owns it.

#### Reclaim

**What it is.** **Reclaim** is the OS freeing pages that are in use, so it can hand them to whoever needs memory now.

**Why it exists.** An OS deliberately keeps RAM full of cached file data, because unused RAM is wasted. So "out of free pages" happens constantly in normal operation, and the OS needs a way to take some back.

**When it happens.** Two ways:

- **Background reclaim.** When free memory drops below a threshold, a kernel thread wakes up and frees pages ahead of demand. Nobody waits for it.
- **Direct reclaim.** If memory is being consumed faster than background reclaim frees it and free memory gets critically low, the program that's trying to allocate has to do reclaim work itself before its allocation succeeds. That program stalls. If it's the UI thread, a frame is late.

**How it works, following one example.** An app allocates 200 MB while free memory is already low.

1. Free memory crosses the "wake background reclaim" threshold. The background reclaimer starts scanning.
2. It looks at pages not used recently. Clean file pages (an old video's cached data) are dropped at once.
3. Anonymous pages of idle apps are compressed and moved into **swap** (below), freeing the rest of their RAM.
4. If the app's allocations outrun this, free memory hits the critical threshold and the app's own thread enters direct reclaim. It stalls for milliseconds.
5. If reclaim finds nothing left to free, the kernel's **OOM ("out of memory") killer** picks a process and kills it.

**What it costs.** Background reclaim costs CPU time. Direct reclaim costs latency in whoever is allocating. Dropping a file page that's needed again means re-reading it from flash later.

#### Swap, and why phones compress instead

**What it is.** **Swap** is a place to put anonymous pages so their RAM can be reused. On a PC that's a disk partition. When the program touches a swapped page again, the OS reads it back.

**Why phones avoid swap on flash.** Flash is slow compared with RAM, and every write wears it out (section 17.4). Instead, phones use a **compressed area in RAM** as swap: an idle app's pages are compressed roughly 2:1 (app memory is full of zeroed and repetitive data, so it compresses well) and kept in RAM, freeing about half their space at the cost of some CPU time to compress and decompress.

**What they do instead of heavy swapping.** They **kill background apps** in priority order before the foreground suffers. The app is restarted from saved state when the user returns to it. iOS's killer is called *jetsam*; Android's is *lmkd*.

#### Memory pressure

**What it is.** **Memory pressure** is the share of time programs spend stalled waiting for memory: in direct reclaim, or waiting for a page to be read back.

**Why it exists as a signal.** "Free memory" is misleading, because a healthy OS keeps it low on purpose. What the user feels is time lost waiting. Pressure measures exactly that, and it rises *before* jank becomes visible, so a killer that watches it can act early.

#### Thrashing

**What it is.** **Thrashing** is reclaim throwing away pages that are needed again almost immediately, so the system spends its time re-reading what it just dropped. The tell-tale is a high **refault rate**: pages read back from flash soon after being dropped.

### The walkthrough

**1. Requirements and budgets.** The foreground UI never waits in direct reclaim (section 5.10). Time to the first word of the model's answer after idle stays under ~1 s. The foreground app is never killed for memory; background apps may be, in priority order. No constant re-reading of the weights (it wastes power and wears flash). An example split of 8 GB:

| Consumer | Example size | Kind of memory |
| --- | --- | --- |
| Kernel and system services | 1.5 GB | Mixed |
| Model weights | 3 GB | File-backed, read-only |
| Model working state (KV cache, activations) | 1 GB | Anonymous |
| Foreground app | 1 GB | Mostly anonymous |
| Cached apps and page cache | 1.5 GB | Reclaimable |

(The **KV cache** is the model's per-conversation scratch memory of earlier tokens; **activations** are intermediate results. Both are ordinary heap memory.)

**2. Architecture.** Kernel mechanisms: the page cache, background reclaim, compressed swap in RAM, per-group memory guarantees and limits, and a pressure signal. User-space policy: a memory-manager daemon that watches the pressure signal and kills or trims apps by priority, plus a model runtime that can unload the model when asked.

Before the figure, two more terms. A **memory group** is a set of processes whose memory the kernel accounts together and can protect or limit as a unit. A group's **soft limit** is a level above which the kernel reclaims from that group more aggressively and slows it down, without killing it.

```mermaid
flowchart LR
  N["1. Background reclaim<br/>drops clean<br/>cached file pages"] --> Z["2. Idle apps'<br/>anonymous pages<br/>compressed in RAM"]
  Z --> H["3. Background<br/>groups hit their<br/>soft limit"]
  H --> T["4. Pressure over<br/>threshold: kill<br/>cached apps"]
  T --> U["5. Assistant idle:<br/>drop weight<br/>protection / unload"]
  U --> O["6. Last resort:<br/>kernel OOM killer"]
```
*Figure 12.4: the pressure ladder. Each rung costs the user less than the next; the design goal is that the last rung never fires.*

**3. Main path, following one session.** The device has been idle; the user says the wake word.

1. **Map the weights.** The runtime maps the weights file read-only into its address space rather than reading it into a heap buffer. Each page of weights is now a clean file-backed page: shared with any other process mapping it, never swapped, and droppable under pressure.
2. **Protect while active.** The runtime's memory group gets a guarantee covering weights plus working state (3 + 1 GB), so reclaim skips it while the assistant is answering.
3. **First touch.** If the weights were dropped while idle, touching them faults them back in from flash: 3 GB at an example 1–2 GB/s is 1.5–3 s. To hide that, start prefetching as soon as the wake word's first stage fires (12.3), in parallel with confirming it.
4. **Background apps** get their anonymous memory compressed in RAM, which is cheaper than reading flash and causes no wear.
5. **The killer** watches the pressure signal. When stalls cross its threshold, it kills cached background apps, lowest priority first, before the UI starts stalling.
6. **Idle again.** After a minute without use, the runtime's guarantee is dropped. The weights become the first thing reclaim takes if anyone needs memory.

**4. Key decisions and trade-offs.**

- **Map the weights vs read them into the heap.** Mapped pages are droppable and shared; heap pages need compression or a kill to free. The cost is page faults on first touch (the CPU traps to the OS, which reads the data in), so prefetch.
- **A revocable group guarantee vs pinning pages.** **Pinning** (locking pages in RAM so they're never reclaimed) is absolute: if the runtime forgets to unpin, or stays pinned while idle, 3 GB is unavailable to everyone and nothing outside the process can take it back. A guarantee is set from outside by the memory daemon, so the daemon can lower it when the assistant goes idle, and the kernel accounts it per group, so you can see who holds it.
- **User-space killer vs kernel OOM killer.** The kernel's killer acts only after reclaim has failed. Reclaim keeps "succeeding" as long as it can drop file pages, even ones that are read back a moment later, so the device can thrash for seconds before the kernel gives up. The kernel's killer also knows nothing about which app the user is looking at. A pressure-driven daemon acts on early stalls and knows app priorities.
- **Accelerator memory.** Buffers used by the NPU or GPU (the neural and graphics accelerators) are often not charged to any group. Track them separately or the budget is fiction.
- **VMM bridge.** This is guest-memory overcommit on one machine; unloading the model is inflating a balloon.

**5. Failure modes.**

- **Thrashing.** The weights are dropped and re-read over and over, so responses are slow and flash wears. Detect it from the refault rate; then kill cached apps or unload the model on purpose rather than letting it continue.
- **Killer too late.** Thresholds too lax, so the UI janks before kills start. Tune on real traces from devices.
- **Protection too big.** A guarantee larger than the device can afford starves everything else into the OOM killer. Cap it and release it when idle. A **leak in the runtime** is contained by a hard limit on its group.

**6. Measure.** Memory pressure, direct-reclaim stalls, refault rate, kills per day by reason and priority, time to first token warm and cold, and UI frame time at the 99th percentile while the model runs.

### In Linux

- **Mapping the weights.** `mmap()` of the file creates the mapping. Two processes mapping the same file share the same page-cache pages, because the kernel keeps one cached copy per file page; `madvise(addr, len, MADV_WILLNEED)` asks the kernel to start reading the range in now, which is how you prefetch.
- **Background reclaim** is done by **kswapd**, a kernel thread (one per memory node, a bank of RAM; a phone usually has one) that wakes when free memory falls below a threshold called the low watermark and frees pages until it's back above the high watermark. When free memory falls further, to the min watermark, allocating tasks do **direct reclaim** themselves.
- **Memory groups** are **cgroups** (control groups: a kernel feature that groups processes and applies resource controls to the group), version 2. Three files set the three knobs ([cgroup v2](https://docs.kernel.org/admin-guide/cgroup-v2.html); section 1.9):
  - **`memory.min`** is a hard guarantee: memory the group uses up to this amount is never reclaimed. Use it for "protect the weights while active".
  - **`memory.high`** is the soft limit: above it, the group's processes are slowed and reclaimed from heavily, but not killed, so a group that briefly overshoots gets slower instead of losing its state.
  - **`memory.max`** is the hard limit: the group can't grow past it, and if reclaim can't bring it back under, the OOM killer runs inside that group only. Use it to contain a leaking runtime.
- **Pinning** is `mlock()`, which locks a range of a process's pages in RAM so reclaim never touches them. The alternative rejected above.
- **Compressed swap in RAM** is **zram**: a block device that lives in RAM and compresses every page written to it. Configured as the swap device, it gives the roughly 2:1 compressed store described above.
- **The pressure signal** is **PSI** (pressure stall information). `/proc/pressure/memory` shows two lines: `some`, the share of time at least one task was stalled on memory, and `full`, the share of time all non-idle tasks were stalled at once. A program can write a trigger such as `some 150000 1000000` to that file and `poll()` the file descriptor; it's woken when tasks stalled for 150 ms in total within any 1 s window ([PSI](https://docs.kernel.org/accounting/psi.html)).
- **The user-space killer** is Android's **lmkd** (low memory killer daemon), which watches PSI and kills apps by a priority score that the system sets from what the user is doing.
- **Refault rate** is `workingset_refault_file` in `/proc/vmstat` (or in a cgroup's `memory.stat`): the count of file pages read back soon after being evicted.
- **Direct-reclaim stalls** are counted by the `allocstall_*` lines in `/proc/vmstat`.
- **Accelerator buffers** are usually **dma-buf**s: a kernel framework that represents a buffer shared between devices (and processes) as a file descriptor (section 18.5). Large ones that must be physically contiguous may come from **CMA** (the contiguous memory allocator): a region reserved at boot that the kernel lends out to movable pages, and empties by moving those pages elsewhere when a driver needs the region.

## 12.3 Always-listening wake word on a power budget

**Prompt:** "The device listens for a wake word all day on battery. Design it."

### The concept

**Heterogeneous hardware.** A phone-class chip isn't one CPU. Next to the main **application processor (AP)**, which runs the OS and apps, sit small always-on processors: an audio **DSP** (digital signal processor, built for filtering and analysing audio cheaply) and often a sensor hub. They draw a few milliwatts. The AP, when awake, draws hundreds.

**Suspend.** **Suspend** is the device-wide sleep state: user-space programs are frozen, devices are put into low power, the AP's cores are stopped, and RAM stays powered so everything can continue where it left off. Getting out of it (**resume**) takes tens of milliseconds and starts with an **interrupt** (a hardware signal that makes the CPU run a kernel handler) from a device allowed to wake the system.

**The design pattern.** Keep the AP suspended. Let a small processor do the always-on work. Wake the AP only when there's real work, and don't lose the event that woke it.

#### The suspend race

**What it is.** A window in which the system could decide it's idle and suspend again after the wake-up interrupt arrived, but before the program that should handle it has run.

**Why it happens.** The decision "nothing is happening, suspend" is made by one part of the OS, while the event travels through another: interrupt handler, driver, then a user-space service that has to be scheduled. If nobody tells the suspend logic "an event is in flight", it sees no activity and suspends.

**How it goes wrong, step by step.**

1. The DSP raises the wake-up interrupt. The AP resumes.
2. The driver's interrupt handler notes "event available" and returns.
3. Before the wake-word service has been scheduled to read the event, the OS's idle logic sees no busy programs and suspends again.
4. The event sits unread until the next unrelated wake-up, perhaps minutes later. The user said the wake word and nothing happened.

**The fix.** The driver takes a "don't suspend" hold in step 2 and releases it only after user space has read the event. Every mobile OS has this mechanism.

### The walkthrough

**1. Requirements and budgets.** Do the arithmetic out loud. A 5 Wh battery and a 5-day standby target allow 5 Wh / 120 h ≈ **42 mW for everything** (5 days × 24 h = 120 h, and 5 Wh = 5,000 mWh, so 5,000 / 120 ≈ 42 mW). An awake AP draws hundreds of milliwatts, several times the whole budget, so it can't be the one listening. The radio, RAM refresh and everything else also need a share, so give listening ≤ 5 mW, about an eighth. Also: wake-to-response under 500 ms, few false wakes, and audio never leaves the DSP until the wake word is heard.

**2. Architecture.** A low-power audio DSP runs a tiny first-stage detector all the time. The AP stays suspended (Chapter 7) until the DSP raises a wake-up interrupt. The OS needs a driver that loads and restarts the DSP's firmware, a message channel to it, and a shared-memory **ring buffer** (a fixed-size buffer written in a circle, so it always holds the most recent audio) for the last couple of seconds of sound.

```mermaid
sequenceDiagram
  participant Mic
  participant DSP as Audio DSP (always on)
  participant K as AP kernel (suspended)
  participant S as Wake service (user space)
  Mic->>DSP: continuous audio
  DSP->>DSP: stage 1 detector: maybe the wake word
  DSP->>K: wake-up interrupt + ring holds last ~2 s of audio
  K->>K: resume (~50 ms), driver blocks re-suspend
  K->>S: event readable on the device file
  S->>S: stage 2 model on the buffered audio (~100 ms)
  alt confirmed
    S->>S: start assistant, stream live audio
  else false trigger
    S->>K: release, system suspends again
  end
```
*Figure 12.5: the cheap detector may be sloppy because the AP double-checks. The buffered audio means nothing said before the wake is lost.*

**3. Main path and latency budget (example).**

| Step | Example budget |
| --- | --- |
| Stage 1 detection on the DSP | Fires within ~200 ms of the word ending |
| AP resume from suspend | ~50 ms |
| Audio path and stage 2 model ready | ~100 ms |
| Stage 2 confirmation | ~100 ms |
| First audible or visible response | < 500 ms total |

**4. Key decisions.**

- **Two stages.** Stage 1 is cheap and tuned to miss nothing (high **recall**: it catches nearly every real wake word, accepting false alarms). That bias is right because a miss can never be recovered (the user just sees the device ignore them), while a false alarm costs only one brief AP wake-up. Stage 2 rejects the false alarms (high **precision**). One big model on the DSP would blow the power budget; one on the AP would keep the AP awake.
- **Closing the suspend race.** The driver holds "don't suspend" from the interrupt until user space has consumed the event (above).
- **Shallow vs deep suspend.** Deeper states power off more of the chip, so they save more, but everything that was powered off must be powered up and restored on resume, so they take longer to wake. Pick the deepest state whose resume time fits the 500 ms budget.
- **Pre-warm.** Start paging in the assistant's weights (12.2) as soon as stage 1 fires, in parallel with stage 2.

**5. Failure modes.**

- **Lost wake** from the suspend race.
- **DSP firmware crash.** A watchdog on the DSP detects it; the OS reloads the firmware and the service re-arms the detector.
- **False-wake storm** (a TV talking in the background). Rate-limit wakes and back off stage 1's sensitivity.
- **Privacy.** Audio stays in the DSP until a confirmed trigger. A hardware mute switch and a hard-wired indicator light can't be overridden by software. Access control lets only the wake service open the audio device.

**6. Measure.** False accepts per hour, missed wakes (from opt-in testing), wake-to-response at the median and 95th percentile, standby power in mW, AP wake-ups per day and their causes.

### In Linux

- **remoteproc** is the kernel framework that manages a co-processor's life: it loads the DSP's firmware into memory, starts it, and restarts it after a crash. **rpmsg** is the message channel that runs on top, over shared memory, carrying control messages between AP drivers and the co-processor firmware.
- **Suspend states** (Chapter 7). The lightest is **suspend-to-idle**, where user space is frozen and the CPUs simply sit in their deepest idle state; deeper states power more of the chip down and resume more slowly.
- **Wakeup sources** close the suspend race. A wakeup source is a kernel object that, while "active", tells the suspend logic not to suspend.
  - **`enable_irq_wake()`** marks an interrupt as allowed to wake the system from suspend. The DSP driver calls it for the DSP's interrupt.
  - **`pm_stay_awake()`** activates the device's wakeup source. The driver calls it in the interrupt path, so suspend is blocked from that moment.
  - **`pm_relax()`** deactivates it. The driver calls it once user space has read the event.
- Android exposes the same idea to apps as **wakelocks**: an app holds one while it has work that must finish before the device sleeps.
- **SELinux** (Linux's main MAC system) limits which processes may open the audio device file.

## 12.4 Crash and telemetry pipeline

**Prompt:** "Design crash reporting and telemetry for the device fleet."

### The concept

**What it is.** A pipeline that captures every serious failure on every device, gets a compact record of it to a server, and turns those records into decisions: which bug to fix first, and whether to stop an update.

**Why it exists.** You can't reproduce most field failures in the lab, and a device team can't fix what it can't see. Crash rates are also the safety signal for staged rollouts (12.1).

**Three kinds of failure need three capture paths.**

- **The kernel crashes** (a **kernel panic**: the kernel detects an error it can't recover from and stops everything). Nothing in user space survives, so the record must be written somewhere that outlives the reboot.
- **The system hangs.** Nothing runs at all, so software can't report it. A hardware **watchdog** solves this: a timer that resets the chip unless software restarts ("pets") it regularly, so a hang becomes a reset with a recorded reason.
- **An app crashes.** The OS captures the dying process's state from outside it.

**How reports become useful.** A crash report contains raw code addresses. **Symbolication** turns them into function names and line numbers using debug information. Debug information is large, so it stays on a server, and each binary's **build ID** (a unique hash the compiler embeds) picks exactly the right file. Apple's crash reporter, Windows Error Reporting and Android's crash reports all follow this shape.

### The walkthrough

**1. Requirements.** Learn about every panic, watchdog reset and app crash in the field, even when the OS itself crashed. Never upload user content; cost little battery, data and flash; respect the user's consent setting.

**2. Architecture.** A **minidump** is a small crash record: registers, the stack of each thread, the list of loaded libraries with their build IDs, and a little memory near the fault. A **spool** is an on-flash queue of reports waiting to upload.

```mermaid
flowchart LR
  KP["Kernel panic:<br/>log kept in reserved RAM"] --> COL["Collector<br/>(starts early in boot)"]
  WD["Hang: watchdog reset,<br/>reason recorded"] --> COL
  UC["App crash: minidump<br/>with build IDs"] --> COL
  COL --> SP["Spool: size-capped,<br/>survives reboot"]
  SP -->|"consented, scrubbed,<br/>Wi-Fi + charging"| SRV["Server: symbolicate<br/>by build ID, group by<br/>stack signature"]
  SRV --> R["Crash rates per build<br/>and rollout stage"]
  R -->|"rate up"| OTA["Halt OTA<br/>rollout (12.1)"]
```
*Figure 12.6: three crash sources feed one collector. The server, not the device, turns addresses into function names, and crash rates feed back into update rollout.*

**3. Main path, following one kernel crash.**

1. A driver bug makes the kernel panic. The panic handler writes the last part of the kernel log into a region of RAM reserved at boot, which the OS never uses for anything else.
2. The device reboots (a warm reboot keeps RAM contents, so the region survives).
3. Early in the next boot, the collector finds the saved log, wraps it in a report with the build ID and a boot counter, and writes it to the spool.
4. Later, on Wi-Fi and charging, with consent, the uploader sends the batch, scrubbed of file paths and memory contents.
5. The server symbolicates the stack, groups it with identical crashes by **stack signature** (the top few function names), and updates the crash rate for that build.

A hang takes the watchdog path instead: the watchdog resets the chip, the bootloader records "watchdog reset" as the reason, and the collector reports that. An app crash produces a minidump (section 18.3).

**4. Key decisions and trade-offs.**

- **Minidump vs full core dump.** A **core dump** is a copy of the process's entire memory. Most of a process's memory is its heap, which is also where user content (messages, photos, audio) lives. A minidump leaves the heap out, so it's kilobytes and carries little user data; a full core is hundreds of MB that includes that content. Allow full dumps only on internal test devices.
- **Symbolicate on the server.** Debug symbols are large and the device shouldn't ship them. Build IDs make the match exact.
- **Crash handler out of process** (the Crashpad model). The crash may have corrupted the process's own memory, including its allocator and the reporting code itself, so a crashed process can't be trusted to write its own report. A separate, healthy process reads its memory and writes the report instead.
- **Privacy.** Collect signatures and counters, not content. Aggregate on the device. Upload a count only if enough devices share it (**k-anonymity**: never report a group smaller than *k*), or add calibrated noise so no single device can be singled out (**differential privacy**). Sample frequent identical crashes; keep every new signature.

**5. Failure modes.**

- **Boot crash loop.** If the device crashes before the uploader starts, nothing gets reported. The bootloader counts failed boots and falls back to the other slot (12.1), and the collector starts early and saves the previous boot's kernel records first.
- **Report storm.** One bug crashing every second fills the spool and wears flash. Deduplicate and rate-limit per signature.
- **Spool full or corrupt.** Cap its size, drop the oldest, write each report atomically (temp file, flush, rename; section 17.2).
- **Wrong clock.** After a reset the wall clock may be wrong until the device syncs with the network, so stamp reports with a random per-boot ID and time since boot too; those are correct from the first instruction (section 18.4).

**6. Measure.** Crash-free devices and sessions per build, kernel panics and watchdog resets per 1,000 device-days, time from release to detecting a regression, share of fully symbolicated stacks, upload success rate.

### In Linux

- **Turning bugs into panics.** An **oops** is the kernel's report of a bug it detected (for example a bad pointer dereference in a driver); the kernel kills the offending task and tries to continue. Setting **`panic_on_oops=1`** turns every oops into a panic, which is safer on a device: a kernel that has hit a bug may be corrupted.
- **Surviving the reboot.** **pstore** is the kernel's "persistent storage for crash logs" framework, and **ramoops** is its backend that writes into a reserved RAM region. After reboot the saved logs appear as files under `/sys/fs/pstore/` (section 5.9).
- **App crashes on a Linux distribution.** The kernel writes core dumps where the **`core_pattern`** sysctl (a tunable in `/proc/sys/kernel/`) says. If it starts with `|`, the kernel instead runs the named program and pipes the dump into it, for example `systemd-coredump`, which stores and compresses it ([kernel sysctl](https://docs.kernel.org/admin-guide/sysctl/kernel.html)).
- **Android does it in-process instead.** When a dynamically linked program starts, the linker registers signal handlers for crash signals. On a crash they spawn `crash_dump`, which writes a short summary to logcat (Android's system log) and a fuller report, a **tombstone**, to `/data/tombstones/` ([AOSP](https://source.android.com/docs/core/tests/debug)).
- **Symbols.** The server finds debug information by the ELF build ID, as `debuginfod` (a server that hands out debug files indexed by build ID) does.

## 12.5 App/agent sandbox and permission broker

**Prompt:** "Third-party apps and an on-device agent run code we didn't write. They sometimes need the mic, camera, files or network. Design the sandbox and the permission system."

### The concept

**What it is.** A **sandbox** is an environment where a program starts with no rights of its own, only those explicitly granted (section 8.8). A **broker** is a small trusted service that owns every sensitive decision. When sandboxed code wants something, it asks the broker. The broker learns from the kernel who is asking, checks policy and the user's consent, and hands back a **handle** (a token, such as a file descriptor, that both names exactly one resource and grants access to it).

**Why it exists.** Checking permissions inside the untrusted app is pointless: the app controls its own code. Checking them in the kernel for every kind of resource ("may this app record audio *while the user is in this task*?") would push product policy into the kernel. A user-space broker keeps the policy changeable and the kernel simple. Android's permission system, iOS's privacy prompts and browser permission prompts all work this way underneath.

**The trap it must avoid.** A **confused deputy** is a privileged service tricked into using its own authority for a caller who lacks it. Example: an app asks the broker to "open `photos/../../other_app/secrets`". If the broker opens that path with its own rights, it has just read another app's data for the attacker.

**How it works, following one request.** The on-device agent wants the microphone.

1. The agent, in its sandbox, sends "microphone, please" to the broker over an IPC channel.
2. The broker asks the kernel who is on the other end of the channel. The kernel answers with facts it recorded itself when the connection was made, so the caller can't forge them: a stable reference to the calling process, its user ID, and its MAC label (its security type under the kernel's **mandatory access control** policy, which even a process's owner can't change). Anything the message *claims* about its sender is ignored.
3. The broker checks its policy store: is there a live grant for this agent and this task? No.
4. It asks the system's consent UI to prompt: "Allow *Notes agent* to use the microphone *while this task runs*?" The user taps Allow.
5. The broker asks the audio service to open a stream for this caller. The audio service returns a handle to a stream that *it* feeds with audio.
6. The broker passes that handle to the agent and turns on the privacy indicator. The agent reads audio from the handle.
7. When the task ends or the user revokes, the audio service stops feeding and closes its end. The agent sees end-of-stream; the indicator goes off.

**What it costs.** One IPC round trip per grant (a fraction of a millisecond once a grant exists), a prompt the first time, and a broker that becomes the most valuable target on the device.

### The walkthrough

**1. Requirements and budgets.**

- Nothing sensitive by default; each access is granted explicitly, scoped, logged and revocable. Grants that need no prompt take under ~50 ms.
- Prompt only when it matters (too many prompts and people click "allow" blindly), and make prompts impossible to fake.
- A compromised app can't reach other apps' data, directly or through the broker. The broker must not become a confused deputy.
- Agents add a twist: content they read can hijack what they're trying to do (**prompt injection**, instructions hidden in a web page or email the agent reads), so grants should be tied to the task the user actually asked for.

**2. Architecture.**

- **Sandbox** per app or per agent task (section 8.8): its own user identity and MAC label, a private view of the filesystem, an allow-list of system calls, resource quotas. For the riskiest code, a lightweight VM.
- **Broker:** a small, trusted user-space service, ideally in a memory-safe language such as Rust (Chapter 10), because it parses messages from untrusted code. It runs in its own security domain and not as root, so an attacker who compromises it gets only the broker's rights, not the whole device.
- **Resource services** (audio, camera, files, network) actually touch the hardware or data; the broker tells them to open a stream for a caller.
- **Consent UI:** drawn by the **system compositor** (the service that combines every app's window into the final screen image) on a layer apps can't draw over, and accepting only real touches, not synthesized input. Otherwise an app could draw a fake "Allow" button over the real prompt, or inject a tap on it.
- **Policy store and audit log:** grants with scope and expiry; an append-only log the user can view.

```mermaid
sequenceDiagram
  participant A as Agent (sandboxed)
  participant B as Broker
  participant K as Kernel
  participant UI as Consent UI (system)
  participant AU as Audio service
  A->>B: request "microphone" over IPC
  B->>K: who is my peer?
  K-->>B: process handle, user ID, MAC label
  B->>B: policy: is there a live grant for this task?
  B->>UI: no grant: ask the user
  UI-->>B: "Allow while this task runs"
  B->>AU: open a stream for this caller
  AU-->>B: handle of a stream that AU feeds
  B-->>A: pass the handle, indicator on
  Note over A,AU: revoke or task ends: AU stops feeding and closes, agent sees end-of-stream, indicator off
```
*Figure 12.7: identity comes from the kernel, permission is a handle, and revocation works because the broker handed out a stream it controls, not the device itself.*

**3. Main path.** Follow Figure 12.7. The points to say out loud: the caller's identity is a stable reference to the process (not a process number, which can be reused after the process exits) plus its MAC label, never a name in the message; the prompt is specific and scoped; the indicator stays on while the stream is open; and every grant is logged.

**4. Key decisions and trade-offs.**

- **Capabilities (handles) vs name checks.** A handle grants exactly one object. Checking a path and then letting the caller open it invites a **time-of-check to time-of-use (TOCTOU) race**: between the check and the open, the caller swaps the path (for example, replaces a directory with a link to somewhere else).
- **Revocation.** Many OSes, Linux included, can't take back a handle once it's been passed, because permission is checked when the resource is opened; later reads and writes on an open handle aren't re-checked. For revocable resources (mic, camera, location), hand out a **stream a service controls** (a socket, pipe or shared ring it feeds), not the device; revoking means closing its end. For files, pass a handle to just that file, read-only if possible.
- **Grant scope.** One-time, while-in-use, or per-task for agents, expiring when the task ends. Per-task scope limits what a prompt-injected agent can do with a grant it already holds.
- **Process sandbox vs VM.** A process sandbox for first-party and vetted apps (fast, small); a VM for code fetched at run time. A sandboxed process still talks to the device's own kernel, so one kernel bug lets it out; code in a VM talks to a separate guest kernel, and escaping needs a second bug in the much smaller hypervisor (section 8.8).
- **Small broker.** Keep policy logic small and audited, and parse complex data (images, documents) in a separate, less trusted process, because parsers are where memory-safety bugs cluster and a bug there shouldn't hand over the broker's authority.

**5. Failure modes.**

| Failure | Defence |
| --- | --- |
| Confused deputy, spoofed identity, process-number reuse | Kernel-supplied identity and stable process handles; pass handles, not paths |
| Fake or overlaid consent prompt | Prompt drawn by the compositor on a protected layer; ignore synthetic input |
| Prompt-injected agent requests access | Task-scoped grants, prompts naming the task, rate limits |
| Broker overloaded or hung | Per-caller rate limits, bounded queues, timeouts; a supervisor restarts it |
| Broker crash | Fail closed: no new grants; existing streams keep their own lifetime |

**6. Measure.** Grant latency at the 95th percentile; prompts per user per day (too many means fatigue); denial and revocation rates; sandbox denials per app build (a spike means a bug or an attack); fuzzing coverage of the broker's message parser.

### In Linux

- **The IPC channel** is a **Unix domain socket** (a socket between processes on the same machine, addressed by a path or name rather than a network address), or **Binder** on Android (the kernel IPC driver every Android app uses, which tells the receiver the caller's user ID and PID with every call).
- **Who is calling.** On a Unix socket, the broker reads socket options that the kernel fills in at connect time:
  - **`SO_PEERCRED`** returns the peer's PID, user ID and group ID.
  - **`SO_PEERPIDFD`** (Linux 6.5 and later) returns a **pidfd**: a file descriptor that refers to one exact process. A plain PID can be reused by a new process after the old one exits; a pidfd can't be fooled that way.
  - **`SO_PEERSEC`** returns the peer's SELinux label (its MAC security type).
- **Handles are file descriptors**, passed with **`SCM_RIGHTS`**: a control message sent with `sendmsg()` on a Unix socket that makes the kernel install copies of the sender's open file descriptors into the receiving process. The receiver gets the open file itself, never a path. There's no general `revoke()` that takes an fd back, which is why revocable resources are streams.
- **Safe path handling.** When the broker must open a caller-named file, `openat2()` with `RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS` refuses any path that escapes the starting directory (such as `../..`) or passes through a symbolic link. That closes the confused-deputy example above.

The identity check, in C. Notice that the answer comes from the kernel via `getsockopt()`, not from anything the peer sent:

```c
#define _GNU_SOURCE
#include <sys/socket.h>

/* Returns 0 and fills *out with the connected peer's PID/UID/GID. */
int peer_identity(int sock, struct ucred *out)
{
	socklen_t len = sizeof(*out);

	return getsockopt(sock, SOL_SOCKET, SO_PEERCRED, out, &len);
}
```

**How to say it as a VMM engineer:** "It's the same shape as a VMM: untrusted guest code, a narrow interface, and a privileged side that validates every request and hands out the minimum. The broker is my virtio device model; the fd it returns is the queue it controls."

## Self-test

1. What are the six steps of the answer frame?
   <details><summary>Answer</summary>Requirements and budgets; architecture (kernel/user split); main path with numbers; key decisions and trade-offs; failure modes; measure and roll out.</details>
2. What does "mechanism in the kernel, policy in user space" mean, with an example from this chapter?
   <details><summary>Answer</summary>The kernel provides tools and enforcement; a user-space service decides how to use them. The kernel measures memory pressure and can kill processes; a daemon (lmkd) decides which app to kill and when, and can be changed or restarted safely.</details>
3. What makes an OS update atomic, in one sentence?
   <details><summary>Answer</summary>Build the new version beside the old one and switch to it by flipping one small piece of metadata, so every crash point leaves one complete version bootable.</details>
4. In an A/B update, why raise the rollback index only after commit?
   <details><summary>Answer</summary>Raising it earlier makes the old slot "too old" to boot, destroying the fallback if the new slot fails.</details>
5. Power is cut halfway through writing slot B. What happens on the next boot?
   <details><summary>Answer</summary>Nothing bad: B was never marked bootable, so the bootloader boots A as before, and the agent restarts the update.</details>
6. Why are clean file-backed pages cheaper to free than anonymous pages?
   <details><summary>Answer</summary>A clean file page is a copy of data on storage, so it can be dropped and re-read later. An anonymous page exists only in RAM; freeing it means compressing/swapping it or killing its owner.</details>
7. What is direct reclaim, and why does the design try to keep the UI out of it?
   <details><summary>Answer</summary>When free memory is critically low, the task that is allocating must free memory itself before its allocation succeeds. It stalls for that time; if it's the UI thread, frames are late.</details>
8. Why do phones kill background apps instead of swapping to flash?
   <details><summary>Answer</summary>Flash swap is slow and wears the part. Killing low-priority apps early (Android lmkd, iOS jetsam) keeps the foreground responsive; apps restart from saved state.</details>
9. Why is memory pressure a better trigger than free memory?
   <details><summary>Answer</summary>A healthy OS keeps free memory low on purpose (it's used as cache). Pressure measures time tasks actually spent stalled, which is what the user feels, and it rises before jank is visible.</details>
10. How do you detect thrashing on the device, and what do you do?
    <details><summary>Answer</summary>A high refault rate (on Linux, <code>workingset_refault_file</code>) and rising memory pressure (PSI). Act decisively: kill cached apps, or unload the model deliberately.</details>
11. Why can't the main CPU listen for the wake word? Show the arithmetic.
    <details><summary>Answer</summary>5 Wh over 120 h of standby is ~42 mW for everything; an awake AP draws hundreds of mW. A DSP at a few mW must listen.</details>
12. What is the suspend race in wake-word handling and how is it closed?
    <details><summary>Answer</summary>The system could re-suspend between the wake interrupt and user space reading the event, leaving it unread. The driver blocks suspend from the interrupt until the event is consumed; on Linux it activates a wakeup source with <code>pm_stay_awake()</code> and releases it with <code>pm_relax()</code>.</details>
13. Why minidumps and server-side symbolication?
    <details><summary>Answer</summary>Minidumps are small and carry little user data; no debug symbols ship on the device; build IDs let the server match exact symbols.</details>
14. The device crashes during early boot every time. How does your pipeline learn about it?
    <details><summary>Answer</summary>The bootloader counts failed boots and falls back to the other slot; the collector starts early and uploads the kernel logs saved in reserved RAM (pstore) from the failed boots.</details>
15. Why does the permission broker hand out a stream instead of the mic device's handle?
    <details><summary>Answer</summary>A passed handle can't be revoked on Linux. A stream the audio service feeds can be cut off at any time, which makes revocation and the privacy indicator reliable.</details>
16. How does the broker know who is calling, safely?
    <details><summary>Answer</summary>From the kernel: <code>SO_PEERPIDFD</code>/<code>SO_PEERCRED</code> and <code>SO_PEERSEC</code> on a Unix socket, or Binder's caller identity; never from the message.</details>
17. What is a confused deputy, and how does the broker avoid being one?
    <details><summary>Answer</summary>A privileged service tricked into using its own authority for a caller. Resolve caller-supplied paths with restrictions (<code>openat2()</code> with <code>RESOLVE_BENEATH</code>), check the caller's rights, and pass handles rather than acting on names.</details>
