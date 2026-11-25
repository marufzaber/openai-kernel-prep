# Chapter 17: Filesystems, storage and crash consistency

> **Why it matters:** the Kernel role lists storage among its subsystems; the OS Engineer role names filesystems, secure storage and OTA partitioning. On a device, storage is where a power cut becomes lost user data or a bricked unit, so "what survives a power cut here?" follows almost any design answer.

## At a glance

**The concepts (any OS)**

- **A buffered write is a memory copy** into the OS's in-RAM file cache. Storage sees nothing until a background flush runs (tens of seconds later) or you ask for one.
- **Durability is a separate, explicit step:** a flush call pushes data and metadata to storage and empties the drive's volatile cache. Skipping the OS cache is **not** durable.
- **Atomic replace = write temp file, flush it, rename over the old one, flush the directory.** Skip the first flush and a crash can leave a renamed but empty file.
- **A failed flush is not retryable:** the OS may already have dropped the dirty data. Recover from your own log.
- **Crash consistency:** one logical change touches several blocks, and a crash can land between them. Three cures: **journal** the change first, then write in place; **log-structure** everything (append, never overwrite); or **copy-on-write** a tree and switch its root atomically. These protect the filesystem's metadata, not your file's contents.
- **Flash writes pages but erases whole blocks**, so the drive writes out of place and garbage-collects. The extra copying is **write amplification**: roughly 1 / (1 − fraction of the victim block still valid). **Wear** is a budget: bytes per day × WA vs the part's rated total bytes written.
- **Integrity ≠ confidentiality.** A signed hash tree detects tampering; encryption hides data. A device uses both: a verified read-only system and encrypted user data.
- **Prove "can't brick" with a power-cut rig** (thousands of random cuts per build) plus replay tests of every prefix of your on-disk writes.

**In Linux**

- The flush calls are `fsync` (data + all metadata + device cache flush) and `fdatasync` (data + only the metadata needed to read it back). `O_DIRECT` skips the page cache but isn't durable.
- ext4 journals metadata with jbd2 in `data=ordered` mode by default; f2fs is log-structured for flash; btrfs is copy-on-write. Journal commits use `REQ_PREFLUSH`/`REQ_FUA` to force data past the device cache.
- dm-verity / fs-verity give integrity; dm-crypt / fscrypt give confidentiality.

## 17.1 The path of a write

### The concept

A filesystem turns names into files and files into blocks on a device. Every OS uses the same few objects:

- **File metadata record:** size, owner, permissions, and which blocks hold the data. One per file (an *inode* in Unix, an MFT record in NTFS).
- **Directory entry:** one name pointing at a file record. Two hard links are two entries, one record.
- **Open-file object:** what a descriptor or handle points to: the file plus offset and open flags. One per open.
- **File cache:** the in-memory copy of file data, in pages indexed by (file, offset).

A write returns as soon as the data is in the cache (**write-back caching**). Later a background flusher pushes dirty pages down through the filesystem (which chooses blocks and records metadata changes), a block layer that queues requests, a driver, and the device. The device's controller has a translation layer and a **volatile write cache** of its own.

```mermaid
flowchart TD
    A["App: write(fd, buf, n)"] --> B["Generic file layer:<br/>find the open file, call<br/>this filesystem's write method"]
    B --> C["File cache: copy into pages, mark them dirty"]
    C --> R(["write returns: nothing is on storage yet"])
    C -.->|"later: age, too much dirty data, or a flush call"| D["Background flusher threads"]
    D --> E["Filesystem: choose blocks, journal metadata"]
    E --> F["Block layer: build requests, queue and order them"]
    F --> G["Storage driver: UFS / eMMC / NVMe"]
    G --> H["Device: volatile write cache → translation layer → NAND flash"]
```

*Figure 17.1: the call returns at the file cache. Everything below the dotted arrow happens later, on another thread.*

Reads take the same path in reverse. A cache hit never reaches the device, and **readahead** prefetches the next pages of a sequential read.

### In Linux

The generic layer is the **VFS** (virtual file system: owns inodes, dentries, `struct file` and the page cache, and calls each filesystem through method tables) ([VFS overview](https://docs.kernel.org/filesystems/vfs.html)). Step by step:

1. **VFS.** The system call finds the `struct file` (what an open fd points to) in the descriptor table (section 16.2) and calls the filesystem's `->write_iter()` (the per-filesystem write method).
2. **Page cache.** Data is copied into cached pages, marked **dirty**. The call returns now.
3. **Writeback.** Flusher threads write dirty pages older than `dirty_expire_centisecs` (default 3000, i.e. 30 s), when dirty memory passes `dirty_background_ratio`, or on `fsync`. A process dirtying memory faster than storage drains it sleeps in `balance_dirty_pages()` (the throttle every buffered writer passes through) once it crosses `dirty_ratio` ([vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html)).
4. **Filesystem.** It maps file offsets to disk blocks, often choosing them only now (**delayed allocation**: better placement, less fragmentation), and journals the metadata (17.3).
5. **Block layer.** Pages become a **`struct bio`** (one I/O request: a target sector plus a list of memory pages), merged into requests and passed through **blk-mq** (per-CPU software queues feeding the device's hardware queues) ([blk-mq](https://docs.kernel.org/block/blk-mq.html)). The I/O scheduler is `none` (usual for fast flash), `mq-deadline` (bounds latency), `bfq` (desktop fairness) or `kyber`.
6. **Driver and device:** UFS, eMMC or NVMe, then the device's FTL (17.4) and volatile cache.

**From the VMM side.** A virtio-blk backend writing a disk-image file with `pwrite()` walks exactly this path, and a guest's flush request becomes a flush (`fdatasync()`) of the host image. QEMU's cache modes are this chapter in miniature ([QEMU `-drive` docs](https://www.qemu.org/docs/master/system/invocation.html)): `cache=none` bypasses the host page cache (`O_DIRECT`) but still honours guest flushes; `cache=unsafe` ignores flushes, so a host crash can lose data the guest thought was durable.

**Interview angle.** "Which I/O scheduler for a phone's UFS?" Usually `none` or `mq-deadline`: flash has no seek cost to optimise, so aim for low overhead and bounded latency.

## 17.2 Durability: what a flush does and doesn't promise

### The concept

**Durable** means "survives a power cut": the data is on the flash itself, not in the OS file cache or the device's volatile cache. POSIX's `fsync()` must push the data, the metadata needed to find it, and the device cache. OSes differ on the last part: on macOS `fsync` doesn't flush the drive's cache; `fcntl(F_FULLFSYNC)` does ([Apple fsync(2)](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fsync.2.html)).

**The atomic-replace recipe.** For any small file that must be entirely old or entirely new after a crash (config, update state, boot flags). It relies on one POSIX guarantee: `rename()` within a filesystem atomically swaps a directory entry.

1. Write the new contents to `name.tmp` in the **same directory** (`rename` is atomic only within one filesystem).
2. `fsync(tmp_fd)`, so the new data is on storage.
3. `rename("name.tmp", "name")`, which atomically swaps the directory entry.
4. `fsync` the directory, so the rename itself is durable.

```mermaid
sequenceDiagram
    participant App
    participant K as OS (file cache + fs)
    participant S as Storage
    App->>K: open name.tmp, write(new contents)
    Note over App,S: crash → "name" is old ✔ (tmp partial: delete it at boot)
    App->>K: fsync(tmp_fd)
    K->>S: data + metadata, cache flush
    Note over App,S: crash → "name" is old ✔
    App->>K: rename("name.tmp", "name")
    Note over App,S: crash → "name" is old or new, both complete ✔
    App->>K: fsync(dir_fd)
    K->>S: directory block, cache flush
    Note over App,S: new version durable ✔
```

*Figure 17.2: at every crash point the file is complete, old or new. Drop step 2 and the third crash point can show a new, empty file.*

Why skipping step 2 breaks it: the rename's metadata can reach storage before the file's data, which may not even have blocks yet. A crash between the two leaves `name` pointing at a zero-length file.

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

Section 16.3 uses the same recipe for log compaction.

**A failed flush is not retryable.** When writeback fails, the OS may mark the pages clean anyway, so a second flush can "succeed" without the data ever reaching storage. Treat the data as lost, surface the error, and rebuild from a source you trust (your own log).

### In Linux

| Call | File data durable? | Metadata durable? | Device cache flushed? |
| --- | --- | --- | --- |
| `fsync(fd)` | Yes | All of it (size, mtime, …) | Yes |
| `fdatasync(fd)` | Yes | Only what's needed to read the data back (size yes, mtime no). Cheaper | Yes |
| `O_DSYNC` / `O_SYNC` | Yes: each `write` acts as if followed by `fdatasync` / `fsync` | As for that call | Yes |
| `O_DIRECT` | **No promise**: skips the page cache only | No | No |
| `sync_file_range()` | **No promise**: only starts or waits for writeback of a range | No | No |

- **The empty-file bug** bit many applications on ext4 in 2009, because of delayed allocation. ext4 now forces out data on rename-over-existing (the `auto_da_alloc` mount option), but other filesystems don't promise it.
- **`fsync` errors:** PostgreSQL found the non-retryable behaviour the hard way ([LWN](https://lwn.net/Articles/752063/)).

## 17.3 Journaling and crash consistency

### The concept

One logical change touches several blocks: appending to a file updates a data block, the free-space map and the file's metadata record. A crash between those writes leaves them disagreeing (a file pointing at a block the map says is free). Three standard cures:

- **Journaling (write-ahead logging).** Write the changes to a separate log (the **journal**), then a **commit record**, and only then to their real locations (**checkpointing**). After a crash, **replay** committed transactions and discard the rest. The commit record is the atomic point. Most journal only metadata, to avoid writing data twice. NTFS and ext4 work this way.
- **Log-structured.** Never overwrite in place: append every change to a log, made live by a periodic **checkpoint**. It fits flash (17.4), at the cost of cleaning old log segments.
- **Copy-on-write tree.** Write new copies of every changed block up to a new root, then switch the root pointer atomically; snapshots come almost free. APFS, ZFS and btrfs work this way.

**No filesystem protects your file's contents.** Applications need their own protocol: atomic replace for small files, and a write-ahead or checksummed append-only log for the rest (section 16.3). That's why SQLite carries its own journal.

**The device must cooperate.** The commit works only if what it depends on is truly on flash first, and the commit record itself is on flash before success is reported. So the OS sends the device two kinds of request: "flush your volatile cache now" and "this one write must reach stable media before you say it's done".

### In Linux

ext4's journal is run by **jbd2** (the kernel's generic journaling layer). ext4 has three data modes ([ext4 docs](https://docs.kernel.org/filesystems/ext4/index.html)):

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

- The two device requests are `REQ_PREFLUSH` (flush the device's volatile cache before this write) and `REQ_FUA` ("force unit access": this write must reach stable media before completing).
- **f2fs** is Linux's log-structured filesystem for flash. Its atomic-write ioctls let Android's SQLite skip its own rollback journal ([f2fs](https://docs.kernel.org/filesystems/f2fs.html)). **btrfs** is the copy-on-write option.

## 17.4 Flash storage and its consequences

### The concept

This is hardware, so it's the same under every OS. NAND flash is written in **pages** (roughly 4–16 KB) but can be erased only in whole **erase blocks** of hundreds of pages, and a page must be erased before it's written again. So the device's **FTL** (flash translation layer: firmware that maps logical block addresses to physical pages) writes every update to a fresh page and marks the old copy stale. To get free blocks back it **garbage-collects**: copies the still-valid pages out of a victim block, then erases it.

![Figure 17.4: flash pages, erase blocks, garbage collection and write amplification](../figures/fig-17-1-flash-erase-blocks.svg)

*Figure 17.4: two host page writes cost eight flash page writes once GC reclaims block A. The fuller the victim block, the worse it gets.*

**Write amplification (WA)** = bytes written to flash ÷ bytes the host wrote. If GC's victim block is a fraction *u* valid, it copies *u* pages to free (1 − *u*), so WA ≈ 1 / (1 − *u*): 75% valid gives 4, 90% gives 10. WA costs speed and lifetime. It drops with more free space to choose victims from, sequential writes, and the host saying which blocks are free.

- **Wear.** Each block survives a limited number of erase cycles, fewer for denser cells. Do the arithmetic out loud (example: 2 GB/day of logs × WA 3 = 6 GB/day ≈ 11 TB over five years) and compare it with the part's rated total bytes written.
- **Telling the device what's free** (TRIM / discard) lowers WA. Batch it periodically; discarding on every delete can add latency.
- **eMMC vs UFS.** Both are managed flash with an FTL. UFS is serial, full duplex and has deep command queues, so it handles parallel I/O far better; current phones use UFS.
- **Power loss.** Devices that lie about flushes are a known cause of corruption, so a product team power-cut-tests the exact part.

### In Linux

Periodic discard is `fstrim` (run from a timer); the `discard` mount option discards online. f2fs writes sequentially to suit the FTL. UFS has its own driver stack under the SCSI layer ([UFS in Linux](https://docs.kernel.org/scsi/ufs.html)).

**Interview angle.** "How does the OS reduce write amplification?" Sequential, log-structured writes (f2fs); periodic TRIM; batching small writes; keeping free space; no swap or chatty logs on flash.

## 17.5 Encryption and integrity on a device

### The concept

**Integrity** means you can detect that data was changed; **confidentiality** means an attacker can't read it. Different layers give them.

- **Integrity of read-only data** uses a hash tree (section 8.6): sign the root, verify each block or file lazily as it's read.
- **Confidentiality** uses encryption of a **whole partition** with one key, or **per file** with keys tied to a user's credential, so some files stay locked until the user unlocks the device (iOS's Data Protection classes are the per-file model).
- **Hardware help:** an **inline encryption engine** in the storage controller encrypts on the way to flash at almost no CPU cost; **hardware-wrapped keys** never appear raw in OS memory.

### In Linux

| Layer | Protects | Mechanism |
| --- | --- | --- |
| **dm-verity** | Integrity of a read-only partition (`system`) | A hash tree over every block; the boot chain checks its signed root hash, and every read is verified ([dm-verity](https://docs.kernel.org/admin-guide/device-mapper/verity.html)) |
| **fs-verity** | Integrity of individual read-only files (e.g. app packages) | A per-file Merkle tree, verified lazily as the file is read ([fs-verity](https://docs.kernel.org/filesystems/fsverity.html)) |
| **dm-crypt** | Confidentiality of a whole block device, one key | Full-disk encryption ([dm-crypt](https://docs.kernel.org/admin-guide/device-mapper/dm-crypt.html)) |
| **fscrypt** | Confidentiality per directory, inside ext4/f2fs | File-based encryption: a key per user or profile; some directories are readable before unlock ([fscrypt](https://docs.kernel.org/filesystems/fscrypt.html)) |

Android-style devices combine them: a read-only `system` partition (often **EROFS**, a compact read-only filesystem) under dm-verity, and a writable `userdata` partition with fscrypt plus metadata encryption, using the inline crypto engine and hardware-wrapped keys where available (section 18.6).

**Interview angle.** Encryption hides data but doesn't stop an attacker swapping in older ciphertext; a verified hash tree detects modification but hides nothing. Say which property each layer gives.

## 17.6 Designing a device's storage (an interview outline)

### The concept

Separate what must never change from what must change. Everything needed to boot is read-only, verified and duplicated for updates; only user data and a little boot-control state are written in normal use.

![Figure 17.5: a device's partition layout](../figures/fig-17-2-partition-layout.svg)

*Figure 17.5: everything needed to boot comes in A/B pairs and is read-only and verified; only `userdata` and `misc` are written in normal operation. Not to scale.*

1. **Partitions** as in Figure 17.5; section 12.1 has the update flow.
2. **Filesystems.** A compact read-only filesystem for system images; a flash-friendly log-structured one for user data.
3. **Writes that must survive.** Boot-control flags and update state use atomic replace, or a double-buffered record with a sequence number and CRC: write the older copy; on boot pick the valid one with the higher sequence number.
4. **Wear budget.** Logs go to a RAM ring (section 16.4) and flush in batches; swap stays compressed in RAM.
5. **Full disk.** Reserve space so a full user partition can't block boot or an update.
6. **Failure tests.** Power cuts during each update phase and heavy writes, a filesystem check after each, plus flush-error injection (17.7).

### In Linux

EROFS for read-only images; f2fs for `userdata`; `misc` for boot-control state; `vbmeta` for the signed verification metadata (hash-tree root hashes); pstore/ramoops for the RAM log; zram for swap (Chapter 1). Android's **Virtual A/B** keeps one physical copy of system/vendor and writes the update as a copy-on-write snapshot ([Virtual A/B](https://source.android.com/docs/core/ota/virtual_ab)). The ext4/f2fs root-reserved blocks provide the system reserve.

## 17.7 Testing storage in the real world

### The concept

**Hardware-in-the-loop** means automated testing on real devices. For storage, a soak test with fault injection:

1. A relay or programmable supply cuts power at a random moment.
2. A serial console captures every boot.
3. An automated check verifies the filesystem and the application data after each cycle.
4. Repeat thousands of times per build, across update phases and heavy-write workloads.

Pair it with a test of your own on-disk formats that replays every prefix of the writes (section 16.3). The OS posting asks for "test strategy across unit, integration, and hardware-in-the-loop environments"; this is the clearest example to give.

### In Linux

`dm-log-writes` records block writes so you can replay every prefix; `xfstests` crash-consistency tests use it. `fsck.ext4 -n` / `fsck.f2fs` check after each cycle; the `fail_make_request` fault-injection knob makes writes fail on demand.

## 17.8 Async I/O rings (io_uring)

### The concept

A system call per I/O is expensive at high rates. The fix is a pair of **rings in shared memory** between app and kernel: requests go into a submission ring and results come back on a completion ring, many I/Os per system call, or none when a kernel thread polls the ring. You know this shape from virtio queues. Windows 11 added a similar I/O ring API ([CreateIoRing](https://learn.microsoft.com/en-us/windows/win32/api/ioringapi/nf-ioringapi-createioring)).

### In Linux

**io_uring** is that interface: the fastest general async I/O on Linux, and a large attack surface. In 2023 Google reported that 60% of the kernel exploits submitted to its kCTF bug bounty used io_uring; it disabled io_uring in ChromeOS and on its production servers, and blocks it for Android apps with seccomp ([Google Security Blog](https://security.googleblog.com/2023/06/learnings-from-kctf-vrps-42-linux.html)). Linux 6.6 added the `kernel.io_uring_disabled` sysctl ([kernel sysctls](https://docs.kernel.org/admin-guide/sysctl/kernel.html)). Know why it's fast, and why a security-sensitive device might not expose it to apps.

## Self-test

1. `write()` returned success and the device lost power a second later. Is the data there?
   <details><summary>Answer</summary>Probably not: it was only in the OS file cache. Only a successful flush (<code>fsync</code>, or <code>O_DSYNC</code>) promises durability.</details>
2. Give the four steps to replace a file atomically, and the one people skip.
   <details><summary>Answer</summary>Write the temp file in the same directory, <code>fsync</code> it, <code>rename</code>, <code>fsync</code> the directory. People skip the first <code>fsync</code>, which can leave a renamed but empty file after a crash.</details>
3. `fsync` returned `EIO`. What do you do?
   <details><summary>Answer</summary>Assume the data is lost. Don't retry <code>fsync</code> and trust it (the pages may already be marked clean); surface the error and rewrite from a source you trust.</details>
4. Name the three ways a filesystem stays consistent across a crash, with one example each.
   <details><summary>Answer</summary>Journaling then writing in place (ext4, NTFS); log-structured append plus checkpoints (f2fs); copy-on-write tree with an atomic root switch (btrfs, APFS, ZFS).</details>
5. In a journal, what is the atomic point, and what must the device guarantee for it to work?
   <details><summary>Answer</summary>The commit record. Everything it depends on must be on stable media before it, and it must itself be on stable media before success is reported: a cache flush plus a force-unit-access write.</details>
6. What does ext4's `data=ordered` guarantee, and what doesn't it?
   <details><summary>Answer</summary>Data blocks reach disk before the metadata that references them commits, so a crash never exposes stale blocks. It does not make an application's multi-write update atomic.</details>
7. Walk through what `fsync` does on ext4.
   <details><summary>Answer</summary>Write the file's dirty data to its final blocks and wait; jbd2 writes the metadata to the journal and then the commit block with a cache flush + FUA; return. The in-place metadata write (checkpoint) happens later.</details>
8. Why is a log-structured filesystem a good fit for flash?
   <details><summary>Answer</summary>It writes out of place and sequentially, as flash wants, which lowers write amplification and the drive's garbage-collection work.</details>
9. A victim erase block is 80% valid. What's the write amplification, roughly?
   <details><summary>Answer</summary>1 / (1 − 0.8) = 5: GC copies 4 valid pages for every page freed, plus the host's own write.</details>
10. Integrity vs confidentiality, and the Linux layer for each?
    <details><summary>Answer</summary>Integrity detects modification (dm-verity, fs-verity); confidentiality hides contents (dm-crypt, fscrypt). Different threats; a device uses both.</details>
11. How would you prove an update can't brick the device after a power cut?
    <details><summary>Answer</summary>A power-cut rig that cuts power at random points in every update phase across thousands of cycles, plus prefix-replay tests of every on-disk state format.</details>
12. Why does `O_DIRECT` not mean "durable"?
    <details><summary>Answer</summary>It skips the page cache, but the device's volatile cache can still hold the data and the metadata may not be committed. You still need <code>fsync</code> or <code>O_DSYNC</code>.</details>
