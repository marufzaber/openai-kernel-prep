# Chapter 17: Filesystems, storage and crash consistency

> **Why it matters:** The Kernel role lists storage among the subsystems it hires for; the OS Engineer role names filesystems, secure storage, update hooks and OTA partitioning. On a device, storage is where a power cut turns into lost user data or a bricked unit, so "what survives a power cut here?" follows almost any design answer.

## At a glance

- **A buffered `write()` is a memory copy.** It copies into the page cache, marks pages dirty and returns. Storage sees nothing until writeback runs (about 30 s later by default) or someone calls `fsync`.
- **Durability is a separate, explicit step:** `fsync` (data + metadata + device cache flush) or `fdatasync` (data + only the metadata needed to read it back). `O_DIRECT` skips the page cache but is **not** durable.
- **Atomic replace = write tmp, `fsync(tmp)`, `rename`, `fsync(dir)`.** The step people skip is the first `fsync`; skipping it can leave a renamed but empty file after a crash.
- **A failed `fsync` is not retryable.** The kernel may already have marked the pages clean, so a second `fsync` can "succeed" with the data gone. Treat the data as lost and recover from your own log.
- **Journaling keeps the filesystem's metadata consistent, not your file's contents.** ext4's default `data=ordered` writes data blocks before committing the metadata that points to them; apps still need their own protocol (atomic replace, write-ahead log).
- **Three ways to stay consistent:** journal then write in place (ext4), append and checkpoint (f2fs, log-structured), copy-on-write tree with an atomic root switch (btrfs).
- **Flash writes pages but erases whole blocks**, so the device's FTL writes out of place and garbage-collects. The extra copying is **write amplification**: roughly 1 / (1 − fraction of the victim block still valid).
- **Wear is a budget:** bytes per day × write amplification vs. the part's rated total bytes written. Logs go to a RAM ring and flush in batches; swap stays in RAM (zram).
- **"The device acknowledged it" ≠ "it's on flash"** until a cache flush. The kernel sends `REQ_PREFLUSH`/`REQ_FUA` for journal commits and `fsync`; cheap parts that lie about flushes corrupt data, so test the exact part with power cuts.
- **Integrity ≠ confidentiality.** dm-verity / fs-verity detect tampering with read-only data; dm-crypt / fscrypt hide data. A device uses both: verified read-only `system`, encrypted writable `userdata`.
- **Prove "can't brick" with a power-cut rig** (thousands of random cuts per build) plus prefix-replay tests of every on-disk format.

## 17.1 The path of a `write()`

Four VFS objects first, because every filesystem answer uses them:

- **inode:** the file itself: size, owner, permissions, and where its data lives. One per file.
- **dentry:** one name in a directory, pointing at an inode. A file with two hard links has two dentries and one inode.
- **open file (`struct file`** — what an open file descriptor points to: the inode plus the current offset and open flags**):** one per `open()` call.
- **page cache:** the kernel's in-memory copy of file data, in 4 KB pages indexed by (inode, offset). Reads and buffered writes go through it.

The **VFS** (virtual file system) is the generic layer that owns these objects and calls into each filesystem through method tables ([VFS overview](https://docs.kernel.org/filesystems/vfs.html)).

```mermaid
flowchart TD
    A["write(fd, buf, n)"] --> B["VFS: fd → struct file → the filesystem write method"]
    B --> C["Page cache: copy into pages, mark them dirty"]
    C --> R(["write() returns: nothing is on storage yet"])
    C -.->|"later: age, dirty limit, or fsync"| D["Writeback: per-device flusher threads"]
    D --> E["Filesystem (ext4, f2fs): allocate blocks, journal metadata"]
    E --> F["Block layer: struct bio → blk-mq queues → I/O scheduler"]
    F --> G["Driver: UFS / eMMC / NVMe"]
    G --> H["Device: volatile write cache → FTL → NAND flash"]
```

*Figure 17.1: the call returns at the page cache. Everything below the dotted arrow happens later, on another thread.*

Step by step:

1. **VFS.** The system call looks up the `struct file` from the descriptor table (Chapter 16.2) and calls the filesystem's `->write_iter()` (the per-filesystem write method).
2. **Page cache.** Data is copied from user memory into cached pages, which are marked **dirty** (newer than storage). The call returns now.
3. **Writeback.** Flusher threads write dirty pages when they're older than `dirty_expire_centisecs` (default 3000, i.e. 30 s), when dirty memory passes `dirty_background_ratio`, or when someone calls `fsync`. A process that dirties memory faster than storage drains it is put to sleep in `balance_dirty_pages()` (the throttle every buffered writer passes through) once it crosses `dirty_ratio` ([vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html)).
4. **Filesystem.** It maps file offsets to disk blocks, often choosing the blocks only now (**delayed allocation**: better placement, less fragmentation), and journals the metadata changes (17.3).
5. **Block layer.** Pages become **`struct bio`** (one I/O request: a target sector plus a list of memory pages), which merge into requests and pass through **blk-mq** (per-CPU software queues feeding the device's hardware queues) ([blk-mq](https://docs.kernel.org/block/blk-mq.html)). An I/O scheduler may reorder them: `none` (usual for fast flash), `mq-deadline` (bounds latency), `bfq` (fairness for interactive desktops) or `kyber`.
6. **Driver and device.** UFS, eMMC or NVMe. Inside the device, a flash translation layer maps logical blocks to flash pages (17.4), and a **volatile write cache** may hold the data before it reaches flash.

Reads take the same path in reverse. A page-cache hit never reaches the block layer, and **readahead** prefetches the next pages of a sequential read.

**From the VMM side.** Your VMM's virtio-blk backend writing a disk-image file with `pwrite()` walks exactly this path. A guest's flush request becomes an `fdatasync()` on the host image, and the VMM's cache mode decides how: QEMU's `cache=none` opens the image with `O_DIRECT` (skip the host page cache) but still honours guest flushes; `cache=unsafe` ignores them, which is why it loses data on a host crash.

**Interview angle.** "Which I/O scheduler for a phone's UFS?" Usually `none` or `mq-deadline`: flash has no seek cost to optimise, so the goal is low overhead and bounded latency. Measure before reaching for `bfq`.

## 17.2 Durability: what `fsync` does and doesn't promise

**Durable** means "survives a power cut": the data is on the flash itself, not in the page cache and not in the device's volatile cache.

| Call | File data durable? | Metadata durable? | Device cache flushed? |
| --- | --- | --- | --- |
| `fsync(fd)` | Yes | All of it (size, mtime, …) | Yes |
| `fdatasync(fd)` | Yes | Only what's needed to read the data back (size yes, mtime no). Cheaper | Yes |
| `O_DSYNC` / `O_SYNC` | Each `write` acts as if followed by `fdatasync` / `fsync` | as left | Yes |
| `O_DIRECT` | **No promise**: skips the page cache only | No | No |
| `sync_file_range()` | **No promise**: only starts or waits for writeback of a range | No | No |

### The atomic-replace recipe

For any small file that must be either entirely old or entirely new after a crash: config files, update state, boot flags.

1. Write the new contents to `name.tmp` in the **same directory** (`rename` is atomic only within one filesystem).
2. `fsync(tmp_fd)`, so the new data is on storage.
3. `rename("name.tmp", "name")`, which atomically swaps the directory entry.
4. `fsync` the directory, so the rename itself is durable.

```mermaid
sequenceDiagram
    participant App
    participant K as Kernel (page cache + fs)
    participant S as Storage
    App->>K: open name.tmp, write(new contents)
    Note over App,S: crash → "name" is old ✔ (tmp partial: delete it at boot)
    App->>K: fsync(tmp_fd)
    K->>S: data + inode, cache flush
    Note over App,S: crash → "name" is old ✔
    App->>K: rename("name.tmp", "name")
    Note over App,S: crash → "name" is old or new, both complete ✔
    App->>K: fsync(dir_fd)
    K->>S: directory block, cache flush
    Note over App,S: new version durable ✔
```

*Figure 17.2: at every crash point the file is complete, old or new. Drop step 2 and the third crash point can show a new, empty file.*

Why skipping step 2 breaks it: the rename is journaled at the next commit, but with delayed allocation the data may not have blocks yet. A crash between the two leaves `name` pointing at a zero-length file. This bit many applications on ext4 in 2009; ext4 now forces out data on rename-over-existing (nice to know: the `auto_da_alloc` mount option), but other filesystems don't promise it, so don't rely on it.

The recipe in C (compile-checked); notice the two `fsync` calls and that the directory is opened just to be synced:

```c
static int write_all(int fd, const char *p, size_t len)
{
	while (len) {
		ssize_t n = write(fd, p, len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return -1;
		p += n, len -= n;
	}
	return 0;
}

/* Replace dir/name with buf so a crash leaves either the old or the new file. */
int atomic_replace(const char *dir, const char *name, const char *buf, size_t len)
{
	char tmp[PATH_MAX], dst[PATH_MAX];
	int fd, dfd, ret;

	snprintf(tmp, sizeof(tmp), "%s/%s.tmp", dir, name);	/* same directory */
	snprintf(dst, sizeof(dst), "%s/%s", dir, name);

	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return -1;
	if (write_all(fd, buf, len) || fsync(fd)) {		/* steps 1-2 */
		close(fd);
		unlink(tmp);
		return -1;
	}
	if (close(fd) || rename(tmp, dst)) {			/* step 3 */
		unlink(tmp);
		return -1;
	}
	dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		return -1;
	ret = fsync(dfd);					/* step 4 */
	close(dfd);
	return ret;
}
```

Chapter 16.3 uses the same recipe for log compaction.

### `fsync` errors are not retryable

When writeback fails, the kernel may mark the pages clean anyway, so a second `fsync` can "succeed" without the data ever reaching storage. PostgreSQL found this the hard way ([LWN](https://lwn.net/Articles/752063/)). (Nice to know: since Linux 4.13 every open file sees each writeback error once, tracked with `errseq_t`, a per-file error cursor.) The correct reaction to a failed `fsync`: treat the data as lost, surface the error, and rebuild from a source you trust (your own log), not call `fsync` again.

## 17.3 Journaling and crash consistency

**The problem.** One logical change touches several blocks. Appending to a file updates a data block, the block-allocation bitmap and the inode. A crash between those writes leaves them disagreeing, for example an inode pointing at a block the bitmap says is free.

**Journaling (ext4 with jbd2).** Write the intended metadata changes to a separate log (the **journal**), write a commit record, and only then write them to their real locations. After a crash, mount **replays** committed transactions and discards uncommitted ones. ext4's journal is run by **jbd2** (the kernel's generic journaling layer, also usable by other filesystems).

ext4 has three data modes ([ext4 docs](https://docs.kernel.org/filesystems/ext4/index.html)):

- **`data=ordered`** (default): data blocks are written to their final location **before** the metadata that points to them commits. A crash never exposes another file's stale blocks.
- **`data=journal`:** data goes through the journal too. Safest; every byte is written twice.
- **`data=writeback`:** no ordering of data. Fastest; after a crash a file can contain stale blocks.

```mermaid
sequenceDiagram
    participant App
    participant PC as Page cache
    participant J as jbd2 journal (on disk)
    participant D as Final locations (on disk)
    App->>PC: write(): dirty data pages, inode and bitmap changes join the open transaction
    App->>PC: fsync()
    PC->>D: 1. data blocks to final location, wait (ordered mode)
    PC->>J: 2. descriptor + new metadata blocks
    PC->>J: 3. commit block (REQ_PREFLUSH + REQ_FUA)
    J-->>App: fsync() returns
    J->>D: 4. checkpoint: metadata written in place, journal space freed
    Note over J,D: crash before 3: replay discards the transaction (old metadata)
    Note over J,D: crash after 3: replay copies the metadata into place
```

*Figure 17.3: the commit block is the atomic point. Ordered mode puts the data write (step 1) before it.*

`REQ_PREFLUSH` (flush the device's volatile cache before this write) and `REQ_FUA` ("force unit access": this write must reach stable media before completing) make the commit block durable and correctly ordered.

**Log-structured (f2fs).** Never overwrite in place: append new blocks and make them live with a periodic **checkpoint**. This fits flash, which can't overwrite in place anyway (17.4). f2fs also offers atomic-write ioctls that Android's SQLite uses, so a database transaction can skip its own rollback journal ([f2fs](https://docs.kernel.org/filesystems/f2fs.html)).

**Copy-on-write trees (btrfs).** Write new copies of every changed block up to a new root, then switch the root pointer atomically. Snapshots come almost free.

**What no filesystem protects: your file's contents.** Applications need their own protocol: atomic replace for small files, and a write-ahead log or a checksummed append-only log for anything else (Chapter 16.3).

**How to test it.** Cut power for real in a rig (17.7), or record the block-level writes and replay every prefix of them, as `dm-log-writes` and the `xfstests` power-fail tests do. It's the every-byte-length test from Chapter 16.3, applied to a whole filesystem.

## 17.4 Flash storage and its consequences

**Pages and erase blocks.** NAND flash is written in **pages** (roughly 4–16 KB) but can be erased only in whole **erase blocks** of hundreds of pages, and a page must be erased before it's written again. So the device's **FTL** (flash translation layer: firmware that maps logical block addresses to physical pages) writes every update to a fresh page and marks the old copy stale. To get free blocks back it **garbage-collects**: copies the still-valid pages out of a victim block, then erases it.

![Figure 17.4: flash pages, erase blocks, garbage collection and write amplification](../figures/fig-17-1-flash-erase-blocks.svg)

*Figure 17.4: two host page writes cost eight flash page writes once GC reclaims block A. The fuller the victim block, the worse it gets.*

**Write amplification (WA)** = bytes written to flash ÷ bytes the host wrote. If GC's victim block is a fraction *u* valid, WA ≈ 1 / (1 − *u*): 75% valid gives 4, 90% valid gives 10. WA costs both speed and lifetime. It drops when the device has more free space to choose victims from, when writes are sequential (f2fs), and when the host says which blocks are free.

- **Wear.** Each block survives a limited number of erase cycles, fewer for denser cells. Do the arithmetic out loud, e.g. 2 GB/day of logs × WA 3 = 6 GB/day ≈ 11 TB over five years; compare that with the part's rated total bytes written.
- **TRIM / discard.** Telling the device which blocks are free lowers WA. Run it periodically (`fstrim`), because online discard on every delete can add latency.
- **eMMC vs. UFS.** Both are managed flash with an FTL. UFS is serial, full duplex and has deep command queues, so it handles parallel I/O far better; current phones use UFS ([UFS in Linux](https://docs.kernel.org/scsi/ufs.html)).
- **Power loss.** A write survives only once the device has flushed its volatile cache. The kernel sends `REQ_PREFLUSH` and `REQ_FUA` for journal commits and `fsync`. Cheap devices that lie about flushes are a known cause of corruption, so a product team power-cut-tests the exact part.

**Interview angle.** "How does the OS reduce write amplification?" Sequential, log-structured writes (f2fs); periodic TRIM; batching small writes; keeping free space; no swap or chatty logs on flash.

## 17.5 Encryption and integrity on a device

**Integrity** means you can detect that data was changed. **Confidentiality** means an attacker can't read it. They are different properties from different layers.

| Layer | Protects | Mechanism |
| --- | --- | --- |
| **dm-verity** | Integrity of a read-only partition (`system`) | A hash tree over every block; its root hash is signed and checked by the boot chain, and every read is verified ([dm-verity](https://docs.kernel.org/admin-guide/device-mapper/verity.html)) |
| **fs-verity** | Integrity of individual read-only files (e.g. app packages) | A per-file Merkle tree, so a file can be signed and verified lazily as it's read ([fs-verity](https://docs.kernel.org/filesystems/fsverity.html)) |
| **dm-crypt** | Confidentiality of a whole block device, one key | Full-disk encryption ([dm-crypt](https://docs.kernel.org/admin-guide/device-mapper/dm-crypt.html)) |
| **fscrypt** | Confidentiality per directory, inside ext4/f2fs | File-based encryption: each user or profile has its own key, and some directories are readable before the user unlocks the device ([fscrypt](https://docs.kernel.org/filesystems/fscrypt.html)) |

Android-style devices combine them: a read-only `system` partition (often **EROFS**, a compact read-only filesystem) under dm-verity, and a writable `userdata` partition with fscrypt plus metadata encryption. With an **inline encryption engine** in the storage controller, encryption costs almost no CPU. With **hardware-wrapped keys**, the raw key never appears in kernel memory (Chapter 18.6).

**Interview angle.** dm-crypt hides data but doesn't stop an attacker from swapping in older ciphertext; dm-verity detects modification but hides nothing. Say which property each layer gives.

## 17.6 Designing a device's storage (an interview outline)

![Figure 17.5: a device's partition layout](../figures/fig-17-2-partition-layout.svg)

*Figure 17.5: everything needed to boot comes in A/B pairs and is read-only and verified; only `userdata` and `misc` are written in normal operation. Not to scale.*

1. **Partitions.** Bootloaders, kernel and verification metadata in A/B pairs; `system` and `vendor` A/B, read-only and verified; `userdata` writable and encrypted; a small `misc` partition for boot-control state; and a reserved RAM region (not flash) for pstore. On flash, prefer **Virtual A/B** (copy-on-write snapshots during an update) over doubling every partition ([Virtual A/B](https://source.android.com/docs/core/ota/virtual_ab)). Chapter 12.1 has the update flow.
2. **Filesystems.** EROFS for read-only images (small, fast to read); f2fs for user data on flash.
3. **Writes that must survive.** Boot-control flags and update state use atomic replace, or a double-buffered record with a sequence number and CRC: write the older slot, and on boot pick the valid slot with the higher sequence number.
4. **Wear budget.** Logs go to a RAM ring (Chapter 16.4) and flush in batches. Keep swap compressed in RAM (zram, Chapter 1), not on flash.
5. **Full disk.** Reserve blocks for the system so a full user partition can't block boot or an update. Decide what fails first.
6. **Failure tests.** Power cuts during each update phase and during heavy writes, a filesystem check after each, plus `fsync`-error injection.

## 17.7 Testing storage in the real world

**Hardware-in-the-loop** means testing on real devices driven by automation. For storage:

1. A relay or programmable supply cuts power at a random moment.
2. A serial console captures every boot.
3. An automated check verifies the filesystem and the application data after each cycle.
4. Repeat thousands of times per build, across update phases and heavy-write workloads.

It's the device version of a live-migration soak test: run the risky operation thousands of times with failure injected at random points, and check the invariant after every run. Pair it with a model-based test of your own on-disk formats that replays every prefix of the writes (Chapter 16.3). The OS posting asks for "test strategy across unit, integration, and hardware-in-the-loop environments"; this is the clearest example to give.

## 17.8 io_uring in one paragraph

**io_uring** gives user space two rings shared with the kernel: a submission queue and a completion queue. A process can submit many I/Os with one system call, or with none when a kernel thread polls the ring. It's the fastest general async I/O interface on Linux, and a large attack surface: in 2023 Google reported that 60% of the kernel exploits submitted to its bug bounty involved io_uring, disabled it in ChromeOS and on its production servers, and blocked it for Android apps with seccomp ([Google Security Blog](https://security.googleblog.com/2023/06/learnings-from-kctf-vrps-42-linux.html)). Docker's and containerd's default seccomp profiles block it too, and Linux 6.6 added the `kernel.io_uring_disabled` sysctl ([io_uring(7)](https://man7.org/linux/man-pages/man7/io_uring.7.html)). Know why it's fast, and why a security-sensitive device might not expose it to apps.

## Self-test

1. `write()` returned success and the device lost power a second later. Is the data there?
   <details><summary>Answer</summary>Probably not: it was only in the page cache. Only a successful <code>fsync</code> (or <code>O_DSYNC</code>) promises durability.</details>
2. Give the four steps to replace a file atomically, and the one people skip.
   <details><summary>Answer</summary>Write the temp file in the same directory, <code>fsync</code> it, <code>rename</code>, <code>fsync</code> the directory. People skip the first <code>fsync</code>, which can leave a renamed but empty file after a crash.</details>
3. `fsync` returned `EIO`. What do you do?
   <details><summary>Answer</summary>Assume the data is lost. Don't retry <code>fsync</code> and trust it (the pages may already be marked clean); surface the error and rewrite from a source you trust.</details>
4. What does ext4's `data=ordered` guarantee, and what doesn't it?
   <details><summary>Answer</summary>Data blocks reach disk before the metadata that references them commits, so a crash never exposes stale blocks. It does not make an application's multi-write update atomic.</details>
5. Walk through what `fsync` does on ext4.
   <details><summary>Answer</summary>Write the file's dirty data to its final blocks and wait; jbd2 writes the metadata to the journal and then the commit block with a cache flush + FUA; return. The in-place metadata write (checkpoint) happens later.</details>
6. Why is f2fs a good fit for flash?
   <details><summary>Answer</summary>It writes out of place and sequentially, as flash wants, which lowers write amplification and FTL garbage-collection work.</details>
7. A victim erase block is 80% valid. What's the write amplification, roughly?
   <details><summary>Answer</summary>1 / (1 − 0.8) = 5: GC copies 4 valid pages for every page freed, plus the host's own write.</details>
8. dm-verity vs. dm-crypt?
   <details><summary>Answer</summary>Integrity of a read-only image vs. confidentiality of a writable device. Different threats; a device uses both.</details>
9. Why might a device log to RAM first?
   <details><summary>Answer</summary>Flash wear and write latency. A RAM ring plus batched flushes, with pstore keeping the last log across a crash.</details>
10. How would you prove an update can't brick the device after a power cut?
    <details><summary>Answer</summary>A power-cut rig that cuts power at random points in every update phase across thousands of cycles, plus prefix-replay tests of every on-disk state format.</details>
11. Why does `O_DIRECT` not mean "durable"?
    <details><summary>Answer</summary>It skips the page cache, but the device's volatile cache can still hold the data and the metadata may not be committed. You still need <code>fsync</code> or <code>O_DSYNC</code>.</details>
