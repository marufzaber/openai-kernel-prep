# Chapter 12: Device OS design walkthroughs

For this team, system design is most likely about a device, where the limits are RAM, power, flash wear, and the fact that a shipped unit can't be recalled. Four walkthroughs follow, each in the order you'd present it. The numbers are example budgets to reason with, not facts about any product.

Use the same frame every time: requirements and budget, kernel/user split, main path with rough numbers, failure modes, then observability and rollout.

## 12.1 Updates that can't brick the device

**Requirements.** The update is atomic. Losing power at any instant leaves a bootable device. Images are verified. A build that fails to boot rolls back by itself. The user keeps using the device during install.

![Figure 12.1: A/B update flow · commit or fall back](../figures/fig-12-1-ab-update.png)

Figure 12.1. Slot A is untouched until slot B has booted and passed its health check, so every failure path ends on a working system.

**Design.**

- **Two slots.** The running system is never modified. The update is written to the inactive slot in the background.
- **Bootloader state per slot:** a priority, a tries-remaining counter and a "successful" flag. The bootloader decrements the counter each attempt and falls back when it reaches zero.
- **Commit is a separate step.** After booting the new slot, user space runs health checks (critical services up, no crash loop for a few minutes) and only then marks it successful.
- **Verification:** the payload signature is checked before writing, and dm-verity checks every block at run time (section 8.5).
- **Rollback counter:** raise the minimum allowed version only after the new slot is committed. Raise it earlier and you've destroyed your own fallback.
- **Space:** two full copies double the system partitions. Android's Virtual A/B instead writes the update as compressed copy-on-write snapshots and merges them after a successful boot ([AOSP](https://source.android.com/docs/core/ota/virtual_ab)).
- **Rollout:** ship to 1%, then 10%, then everyone, with automatic halt when boot-failure or crash telemetry rises.

| Failure | What happens |
| --- | --- |
| Power cut while writing | The inactive slot is incomplete and was never marked bootable |
| Image doesn't boot | Tries run out; the bootloader boots the old slot |
| Boots but is broken | Health check never commits; next reboot falls back |
| Old image replayed by an attacker | Signature is valid but the version is below the rollback counter |
| Flash corruption later | dm-verity detects it; error correction may repair it |

**Follow-ups to expect:** how user data survives a rollback (data-format changes must stay readable by the old version until commit); how to update the bootloader itself; how to make the download resumable.

## 12.2 Memory pressure with an on-device model

**Example budget:** 8 GB of RAM and a model with 3 GB of weights.

| Consumer | Example size | Kind of memory |
| --- | --- | --- |
| Kernel and system services | 1.5 GB | Mixed |
| Model weights | 3 GB | File-backed, read-only |
| Model working state | 1 GB | Anonymous |
| Foreground app | 1 GB | Mostly anonymous |
| Cached apps and page cache | 1.5 GB | Reclaimable |

**Design.**

- **Map the weights read-only from a verified file.** They're clean page cache, so the kernel can drop them without swap and re-read them later.
- **Decide when they may be dropped.** While the assistant is active, protect them with `memory.min` on its cgroup or with `mlock()`. When it's idle, release the protection and let reclaim take them.
- **zram for anonymous memory**, with a high `swappiness`, because compressing is cheaper than re-reading flash.
- **One cgroup per app**, with `memory.high` on background groups so they're throttled before they hurt the foreground.
- **A user-space killer on PSI** that removes cached apps in priority order before the UI stalls (section 1.4).
- **Accelerator memory** is often not charged to any cgroup. Track it separately or the budget is fiction.

**Failure mode to name: thrashing.** If the weights are evicted and refaulted repeatedly, every response is slow and the flash wears. Detect it from the refault rate and act decisively: kill cached apps, or unload the model on purpose.

**Metrics:** PSI `some` and `full`, direct-reclaim counts, time to first token after idle, kills per day.

## 12.3 Always-listening wake word on a power budget

**Budget by arithmetic.** Suppose a 5 Wh battery and a 5-day standby target. That allows 5 Wh / 120 h, about 42 mW, for everything. The listening path gets a small slice of that, so the main processor can't be the one listening.

**Design.**

1. The microphone feeds a **low-power audio processor** running small firmware. It runs a tiny first-stage detector continuously.
2. The main processor stays in suspend-to-idle.
3. On a detection, the audio processor raises a **wakeup interrupt** and hands over a buffer holding the last second or two of audio.
4. The main processor resumes, runs a larger second-stage model on that buffer to confirm, and then starts the assistant.

**Kernel pieces.**

- The interrupt is armed with `enable_irq_wake()`. The driver holds a wakeup source until user space has read the event, so the system can't fall back asleep in between (section 7.4).
- The kernel's `remoteproc` framework loads and restarts the audio processor's firmware, and `rpmsg` carries messages to it. Audio moves through a shared-memory ring.
- Stage one is tuned to miss nothing; stage two rejects false triggers. Two stages let the cheap one be sloppy.

| Step | Example budget |
| --- | --- |
| Resume from suspend-to-idle | 50 ms |
| Audio path and second-stage model ready | 100 ms |
| Second-stage confirmation | 100 ms |
| First audible or visible response | Under 500 ms total |

**Privacy.** Audio stays inside the audio processor until a trigger. A hardware mute switch and a hard-wired indicator light can't be overridden by software. SELinux limits which process may open the microphone.

**Failure modes:** a wake lost to the suspend race; firmware crash (watchdog plus `remoteproc` restart); false-wake storms that drain the battery (rate-limit them and count wakes in telemetry).

## 12.4 Crash and telemetry pipeline

**Requirements.** Learn about every kernel panic, watchdog reset and user-space crash in the field, without uploading user content and without the pipeline depending on the thing that crashed.

**On the device.**

- **Kernel panics:** the log goes to pstore/ramoops in reserved RAM and is collected after the reboot (section 5.8).
- **Hard hangs:** a hardware watchdog resets the device, and the bootloader records the reset reason.
- **User-space crashes:** a crash handler writes a small report with registers and stack traces, not a full memory dump.
- **Spool:** reports go to a size-capped directory that survives reboot, and upload when the device is on Wi-Fi and charging, if the user has consented.
- **Symbols stay off the device.** Reports carry build IDs and raw addresses; the server symbolizes them.

**On the server.** Group reports by stack signature and build. Compare crash rates between builds and rollout stages. A rising rate halts the staged rollout from 12.1.

**Privacy.** No memory contents by default, scrubbed log lines, aggregated counters in place of raw events, and a retention limit.

**Failure mode to name: the boot crash loop.** If the device crashes before the uploader starts, nothing gets reported. So the bootloader counts failed boots and triggers the fallback, and a minimal early-boot collector saves the previous boot's pstore records first.
