# Chapter 17: Filesystems, storage and crash consistency

> **Why it matters:** the Kernel role lists storage among its subsystems; the OS Engineer role names filesystems, secure storage and OTA partitioning. On a device, storage is where a power cut becomes lost user data or a bricked unit, so "what survives a power cut here?" follows almost any design answer.

## At a glance

**A write isn't a write.** When a program writes to a file, the OS copies the bytes into a cache in RAM and returns at once, because RAM is thousands of times faster than storage. The bytes reach storage later, typically within about 30 seconds, when a background thread writes them out. If power fails before that, they're gone, even though the write "succeeded".

**Durability is a separate step.** To be sure data survives a power cut, a program must ask for a **flush**: "push this file's data, and the information needed to find it, all the way to storage, and tell me when it's there". Even the storage chip has its own small RAM cache, so the flush must empty that too.

**Replacing a file safely takes four steps.** Write the new version to a temporary file, flush it, rename it over the old name, then flush the directory. A rename swaps the name in one indivisible step, so after a crash the name points at either the complete old file or the complete new one. Skipping the first flush is the classic bug: the rename can reach storage before the data, leaving an empty file.

**A failed flush can't simply be retried.** After a write to storage fails, the OS may throw away the unwritten data and report the error only once, so a second flush can report success while the data is lost. The program must rebuild the data from its own records.

**Filesystems must survive a crash in the middle of an update.** One change, such as appending to a file, updates several separate blocks on storage. A crash between them would leave the filesystem's own records disagreeing. There are three standard cures: write the change to a log first (**journaling**), never overwrite anything and append everything (**log-structured**), or build new copies and switch one pointer (**copy-on-write**). These keep the filesystem's own bookkeeping consistent; they don't make an application's multi-step update atomic.

**Flash memory changes the rules.** Flash can be written a small page at a time but can only be erased in large blocks, and a page must be erased before it's rewritten. So the storage chip writes every update to a fresh page and later cleans up, copying the still-useful pages out of old blocks. That copying multiplies the amount written (**write amplification**), which costs speed and wears the chip out, because each block survives only a limited number of erases.

**Integrity and confidentiality are different jobs.** A signed tree of hashes lets the device detect that data was changed; encryption stops an attacker reading it. A phone uses both: a read-only, verified OS and encrypted user data.

**Prove it with power cuts.** "Can't lose data" is shown by a test rig that cuts power at random thousands of times per build and checks everything after each reboot.

**In Linux** the flush calls are `fsync()` and `fdatasync()`. The three cures each have a Linux filesystem: ext4, the standard general-purpose filesystem, journals; f2fs, designed for flash, is log-structured; btrfs is copy-on-write. Integrity comes from dm-verity (a hash tree over a whole read-only partition) and fs-verity (the same for single files); encryption from dm-crypt (a whole partition) and fscrypt (per directory). Each is explained in full where it first appears below.

### Key terms

- **Page cache (file cache)** — the copy of file contents the OS keeps in RAM so reads and writes don't wait for storage. Linux calls it the page cache because it's managed in 4 KB pages.
- **Dirty page** — a cached page that was modified in RAM and not yet written to storage.
- **Write-back caching** — returning from a write as soon as the data is in the cache, and writing it to storage later.
- **Flush** — a request to push cached data (and the device's own cache) to stable storage and wait until it's there.
- **Durable** — will survive a power cut: stored on the flash itself, not only in some RAM cache.
- **Volatile write cache** — a small RAM buffer inside the storage device itself; its contents are lost on power loss.
- **Metadata** — the filesystem's bookkeeping: file sizes, permissions, which blocks belong to which file, which blocks are free, directory contents.
- **Inode** — the record that holds one file's metadata. Unix filesystems have one per file.
- **Directory entry** — one name in a directory, pointing at an inode.
- **Atomic** — happens entirely or not at all, with no visible in-between state, even across a crash.
- **Crash consistency** — the property that after a crash at any instant, the filesystem's metadata still agrees with itself.
- **Journal (write-ahead log)** — a separate area where the filesystem first writes what it's about to change, so a crash in the middle can be finished or discarded.
- **Commit record** — the final entry that marks a journal transaction as complete. Its presence is the all-or-nothing switch.
- **Log-structured filesystem** — one that never overwrites data in place: every change is appended to the end of a log.
- **Copy-on-write (CoW)** — never modifying a block in place; writing a modified copy elsewhere and switching pointers to it.
- **NAND flash** — the storage chip technology in phones and SSDs. Written in pages, erased in much larger blocks.
- **Erase block** — the smallest unit of flash that can be erased, typically hundreds of pages.
- **FTL (flash translation layer)** — firmware inside the storage device that maps the addresses the OS uses to physical flash pages, so data can move without the OS knowing.
- **Garbage collection (GC)** — the FTL copying still-valid pages out of a block so it can erase the block and reuse it.
- **Write amplification (WA)** — bytes actually written to flash divided by bytes the OS asked to write. 1 is ideal.
- **Wear / TBW** — each erase damages flash a little; TBW ("total bytes written") is the manufacturer's rated lifetime write volume.
- **TRIM (discard)** — the OS telling the device "these blocks no longer hold anything useful", so GC can skip them.
- **Integrity** — being able to detect that data was modified.
- **Confidentiality** — preventing anyone without the key from reading data.
- **Hash tree (Merkle tree)** — a tree where each node holds hashes of its children, so one trusted hash at the top vouches for every block below.
- **Power-cut rig** — test hardware that cuts a device's power at random moments, over and over, to find crash-consistency bugs.
- **I/O ring** — a pair of queues in memory shared between a program and the kernel, used to submit many I/O requests without one system call each.

## 17.1 The path of a write

### The concept

A **filesystem** turns names into files and files into blocks on a storage device. Every OS uses the same few objects:

- **File metadata record:** size, owner, permissions, timestamps, and which blocks hold the data. One per file (an **inode** in Unix, an MFT record in Windows' NTFS).
- **Directory entry:** one name pointing at a file record. That's why one file can have two names (two **hard links**): two entries, one record.
- **Open-file object:** what a file descriptor or handle points to: the file plus the current offset and the flags it was opened with. One per `open()` call, because two opens of the same file can be at different offsets.
- **File cache:** the in-memory copy of file data, in pages indexed by (file, offset within file).

#### Write-back caching

**What it is.** A write returns as soon as the data is copied into the file cache. Storage is updated later.

**Why it exists.** A RAM copy takes well under a microsecond per 4 KB page; a write to flash takes tens of microseconds to milliseconds. If every `write()` waited for storage, programs that write small pieces (logs, databases) would spend most of their time waiting. Delaying also lets the OS combine many small writes into a few large ones, and skip writing data that is overwritten or deleted soon after.

**When the data actually goes out.** A background flusher writes a dirty page when it has been dirty "too long" (about 30 seconds by default on Linux), when too much of RAM is dirty, or when a program asks with a flush call.

**How it works, following one example.** A logging service calls `write(fd, buf, 4096)` to append one 4 KB record to `/data/log.txt`.

1. The generic file layer looks up the open-file object for `fd`, finds the file, and calls that filesystem's write method.
2. The filesystem finds (or creates) the cache page for that file offset, copies the 4 KB into it, marks it **dirty**, and updates the file size in the in-memory inode.
3. `write()` returns 4096. Nothing has touched storage. Total time: microseconds.
4. Some seconds later, a background flusher thread picks up the dirty page.
5. The filesystem decides which disk block the data goes in (it may only choose now) and records the metadata change (new size, new block).
6. The block layer turns this into an I/O request, queues it, and hands it to the storage driver.
7. The device receives the data into its own **volatile write cache** and reports "done". Its firmware writes it to flash shortly after.

Only after step 7's flash write is the data safe from a power cut, and nothing in steps 1–7 told the logging service when that happened.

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

Reads take the same path in reverse. A cache hit never reaches the device. **Readahead** prefetches the next pages when the OS sees a file being read sequentially, because a program reading bytes 0–64 KB in order will very likely want 64–128 KB next, and one large read is cheaper than many small ones.

**What it costs and how you'd notice.** The cost is the window of possible data loss, and a burst of I/O when a lot of dirty data is flushed at once. If programs dirty data faster than storage can absorb it, the OS eventually makes the writers wait (below), and `write()` suddenly takes milliseconds instead of microseconds.

### In Linux

The generic layer is the **VFS** (virtual file system). It's the part of the kernel that every file system call passes through: it owns the in-memory inodes, the directory-entry cache, the open-file objects and the page cache, and calls each specific filesystem (ext4, f2fs, ...) through a table of function pointers that the filesystem registers ([VFS overview](https://docs.kernel.org/filesystems/vfs.html)). Following the same `write()`:

1. **VFS.** The system call looks up `fd` in the process's descriptor table (section 16.2) to find the **`struct file`**, the kernel's open-file object. It calls the filesystem's **`->write_iter()`** method, the function each filesystem provides for writing.
2. **Page cache.** The data is copied into page-cache pages, which are marked dirty. The call returns now.
3. **Writeback.** Kernel **flusher threads** wake every 5 seconds (`dirty_writeback_centisecs`, default 500 hundredths of a second) and write out pages that have been dirty for longer than `dirty_expire_centisecs` (default 3000, i.e. 30 s). They also start early when dirty memory passes `dirty_background_ratio` (default 10% of available memory). A program that keeps dirtying memory past `dirty_ratio` (default 20%) is put to sleep inside **`balance_dirty_pages()`**, the throttle every buffered writer passes through, until writeback catches up ([vm sysctls](https://docs.kernel.org/admin-guide/sysctl/vm.html)). That throttle exists because otherwise one fast writer could fill RAM with dirty pages that can't be freed until storage absorbs them, starving every other program.
4. **Filesystem.** It maps file offsets to disk blocks. ext4 and others often choose blocks only at this point (**delayed allocation**): by then the OS knows how big the file grew, so it can give it one contiguous run of blocks instead of many scattered ones. It then journals the metadata (17.3).
5. **Block layer.** Pages become a **`struct bio`**, the kernel's description of one I/O: a starting sector on the device plus a list of memory pages. Adjacent bios are merged into larger requests and passed through **blk-mq**, the multi-queue block layer, which has a software queue per CPU feeding the device's hardware queues, so many CPUs can submit I/O without fighting over one lock ([blk-mq](https://docs.kernel.org/block/blk-mq.html)).
6. **I/O scheduler.** An optional stage in blk-mq that reorders queued requests. The choices: `none` (no reordering), `mq-deadline` (gives each request a deadline and serves expired ones first, which bounds latency), `bfq` (divides bandwidth fairly between processes, for desktops) and `kyber` (throttles queues to meet read and write latency targets).
7. **Driver and device:** a UFS, eMMC or NVMe driver sends the request; the device's FTL (17.4) and volatile cache take it from there.

You can watch the dirty backlog with `grep -E 'Dirty|Writeback' /proc/meminfo`: `Dirty` is data waiting to be written, `Writeback` is data being written right now.

**From the VMM side.** A virtio-blk backend writing a disk-image file with `pwrite()` walks exactly this path, and a guest's flush request becomes a flush (`fdatasync()`) of the host image. QEMU's cache modes are this chapter in miniature ([QEMU `-drive` docs](https://www.qemu.org/docs/master/system/invocation.html)): `cache=none` bypasses the host page cache (`O_DIRECT`, 17.2) but still honours guest flushes; `cache=unsafe` ignores flushes, so a host crash can lose data the guest thought was durable.

**Interview angle.** "Which I/O scheduler for a phone's UFS?" Usually `none` or `mq-deadline`. Classic schedulers reorder requests to reduce disk-head movement, but flash has no head and no seek cost, so that work buys nothing; what's left worth having is low CPU overhead (`none`) and bounded latency so a big background write can't starve a foreground read (`mq-deadline`).

## 17.2 Durability: what a flush does and doesn't promise

### The concept

**What it is.** **Durable** means "survives a power cut": the data is on the flash itself, not in the OS file cache and not in the device's volatile cache. A **flush call** (POSIX `fsync()`) is how a program asks for durability.

**Why it's needed.** Section 17.1 showed two RAM caches between `write()` and flash, the OS's and the device's. Both exist for speed and both lose their contents on power loss. A program that must not lose data (a database commit, an update's "slot B is ready" flag) needs a way to say "now, and tell me when it's done".

**How it works, step by step.** `fsync(fd)` must:

1. Write every dirty cached page of the file to the device and wait for each write to complete.
2. Write the metadata needed to find that data (the file's size, the block mapping), which on a journaling filesystem means committing the journal (17.3).
3. Tell the device to flush its volatile cache to flash, and wait. Without this step, "the device said done" only means "the device's RAM has it".

**What it costs.** Milliseconds rather than microseconds, because it waits for real flash writes, and it stalls the calling thread for that long. That's why databases batch many changes into one flush. OSes also differ on step 3: on macOS, `fsync` doesn't flush the drive's cache; `fcntl(F_FULLFSYNC)` does ([Apple fsync(2)](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fsync.2.html)).

#### The atomic-replace recipe

**What it is.** A sequence of calls that replaces a small file so that after a crash at any instant, the file is either entirely old or entirely new. Use it for configuration, update state, boot flags.

**Why it works.** It relies on one POSIX guarantee: `rename()` within one filesystem atomically switches a directory entry from one file to another. There's never a moment when the name points at nothing or at a half-written file. The rest of the recipe makes sure that what the name switches *to* is complete and that the switch itself is durable.

**How it works, following one example.** A device stores its settings in `/data/conf/settings` and wants to replace them.

1. Write the new contents to `settings.tmp` in the **same directory**. Same directory, because `rename()` is only atomic within one filesystem: across filesystems the data would have to be copied, and `rename()` refuses with `EXDEV`.
2. `fsync(tmp_fd)`, so the new data and its metadata are on flash *before* anything points at them.
3. `rename("settings.tmp", "settings")`, which atomically swaps the directory entry. Readers now see the new file.
4. `fsync` the directory. A directory is itself a file whose contents are its entries, and the rename changed those contents. Step 2 flushed the temp file, not the directory, so without this step a crash could forget the rename and bring back the old settings.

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

**Why skipping step 2 breaks it.** Without it, the rename (metadata) and the file's data are written back independently, and nothing orders them. A filesystem using delayed allocation (17.1) hasn't even chosen blocks for the new data yet. If the metadata reaches flash first and the power fails, `settings` names a file whose size was never updated or whose blocks were never written: an empty file, and the old settings are gone too.

The recipe in C (compile-checked). Notice the two `fsync` calls, and that the directory is opened just to be synced:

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

`write_all()` loops because `write()` may write fewer bytes than asked, or be interrupted by a signal (`EINTR`) before writing anything. Section 16.3 uses the same recipe for log compaction.

#### A failed flush is not retryable

**What happens.** Writing back a dirty page can fail, for example when the flash reports an error. The OS can't keep that page dirty forever: memory would fill with pages that may never be writable, and the device may be gone entirely. So it records an error on the file, reports it to the next flush, and may mark the page clean (or drop it) anyway.

**Why that matters.** A program that sees `fsync()` fail and simply calls `fsync()` again can get success, because the page is no longer dirty and the error was already reported, even though the data never reached flash. Treat a failed flush as "the data is lost": surface the error and rebuild from a source you trust, such as your own log.

### In Linux

Four more ways to touch durability, explained before the table that compares them:

- **`fdatasync(fd)`** is `fsync` minus metadata that isn't needed to read the data back. A new file size is needed (otherwise the new bytes are invisible); a new modification time isn't. It skips one metadata write, so it's cheaper for files that are rewritten in place.
- **`O_SYNC` and `O_DSYNC`** are flags to `open()` that make every `write()` behave as if followed by `fsync` or `fdatasync` respectively.
- **`O_DIRECT`** is an `open()` flag that makes reads and writes skip the page cache and go straight between the program's buffer and the device (buffers and offsets must then be aligned to the device's block size). Databases use it to avoid caching data twice. It says nothing about the device's cache or the metadata, so it is **not** durable on its own.
- **`sync_file_range()`** starts, or waits for, writeback of part of a file. It doesn't commit metadata or flush the device cache, so it's a performance tool, not a durability one.

| Call | File data durable? | Metadata durable? | Device cache flushed? |
| --- | --- | --- | --- |
| `fsync(fd)` | Yes | All of it (size, mtime, …) | Yes |
| `fdatasync(fd)` | Yes | Only what's needed to read the data back | Yes |
| `O_DSYNC` / `O_SYNC` | Yes, on every `write` | As for `fdatasync` / `fsync` | Yes |
| `O_DIRECT` | **No promise**: skips the page cache only | No | No |
| `sync_file_range()` | **No promise**: only starts or waits for writeback | No | No |

- **The empty-file bug** bit many applications on ext4 in 2009, because of delayed allocation, exactly as described above. ext4 now forces out a file's data when it is renamed over an existing file (the `auto_da_alloc` mount option, on by default), but other filesystems don't promise that, so portable code still needs step 2.
- **`fsync` errors.** PostgreSQL found the non-retryable behaviour the hard way: it retried a failed `fsync`, got success, and lost data ([LWN](https://lwn.net/Articles/752063/)).

## 17.3 Journaling and crash consistency

### The concept

**The problem, with one example.** Appending 4 KB to a file changes three separate blocks on storage:

1. a **data block** that receives the new 4 KB,
2. the **free-space map** (a bitmap with one bit per block), to mark that block as used,
3. the file's **inode**, to add the block to the file and increase the size.

Storage writes one block at a time, and a crash can land between any two. Each partial outcome is a different kind of damage:

- Inode written, free-space map not: the block is in the file but still marked free, so a later file can be given the same block, and two files overwrite each other.
- Free-space map written, inode not: the block is marked used but no file owns it, a permanent leak.
- Inode written, data not: the file now includes a block holding whatever was there before, possibly another user's deleted data.

**Crash consistency** is the property that none of this is visible after a crash. Old systems repaired it after the fact by scanning the whole disk at boot (`fsck`), which takes minutes on a large disk and can only guess at the right answer. Three standard cures avoid the damage instead.

#### Cure 1: journaling (write-ahead logging)

**What it is.** Before changing anything in place, write a description of the whole change to a separate area, the **journal**, and mark it complete with a **commit record**. Only then write the blocks to their real locations.

**Why it works.** The commit record is written only after everything before it is on storage, so if the commit record is present, the full description of the change is too. After a crash, the filesystem reads the journal: a transaction with a commit record is **replayed** (its blocks copied to their real locations again, which is harmless if they'd already been written), and one without is discarded, as if it never started. Either way the three blocks end up all old or all new. Many journals also checksum each transaction so a half-written commit record is detected rather than trusted.

**How it works, following the append.**

1. Write the new inode and the new free-space map block into the journal, followed by a header saying where they belong.
2. Wait until they're on storage (flush).
3. Write the commit record, and make sure it's on storage.
4. Later, write the inode and bitmap to their real locations (**checkpointing**), then free that journal space for reuse.

**What it costs.** Every journaled block is written twice, once to the journal and once in place. That's why most filesystems journal only metadata (small) and not file data (large). NTFS and ext4 work this way.

#### Cure 2: log-structured

**What it is.** Never overwrite anything in place. Every change, data and metadata alike, is appended to the end of one big log, and a periodic **checkpoint** records where the latest version of everything is.

**Why it works.** Old data is never overwritten, so a crash can only lose the tail of the log written after the last checkpoint; everything before it is intact. Recovery reads from the checkpoint forward.

**What it costs.** Old versions pile up in the log, so a **cleaner** must copy the still-live data out of old log segments to make space. It fits flash well (17.4), because flash also hates overwriting in place.

#### Cure 3: copy-on-write tree

**What it is.** All metadata lives in a tree whose root is found from one fixed location. To change a block, write a modified copy somewhere new, never touching the original.

**Why it goes all the way to the root.** A parent block stores its children's addresses. The changed child now lives at a new address, so the parent must change too, and since nothing is modified in place the parent gets a new copy as well, and so on up to the root. Then one small write switches the root pointer to the new root. Before the switch, the old tree is completely intact; after it, the new tree is. A crash at any moment leaves one or the other.

```mermaid
flowchart TB
    subgraph OLD["Old tree (untouched)"]
        R0["Root v1"] --> I0["Inner node"]
        R0 --> I1["Inner node"]
        I0 --> L0["Leaf A"]
        I0 --> L1["Leaf B"]
        I1 --> L2["Leaf C"]
    end
    subgraph NEW["New copies written elsewhere"]
        R1["Root v2"] --> I0n["Inner node (copy)"]
        I0n --> L1n["Leaf B' (changed)"]
    end
    I0n --> L0
    R1 --> I1
    PTR(["Root pointer: one small atomic write<br/>switches from v1 to v2"]) -.-> R1
    classDef chg fill:#e8f5e9,stroke:#2e7d32
    class R1,I0n,L1n chg
```

*Figure 17.3: changing leaf B means copying B, its parent and the root (green); unchanged subtrees are shared. Keep root v1 and you have a free snapshot.*

**What it costs.** One changed leaf costs a new copy of every block up to the root, and data scatters across the disk over time. In return, **snapshots** come almost free: keeping the old root pointer keeps the whole old tree. APFS, ZFS and btrfs work this way.

#### What none of them protect

**Your file's contents.** These cures keep the *filesystem's* bookkeeping consistent. If an application writes two related records in two `write()` calls, a crash can still keep one and lose the other. Applications need their own protocol: atomic replace for small files, and a write-ahead or checksummed append-only log for the rest (section 16.3). That's why SQLite carries its own journal.

#### The device must cooperate

The commit record only means something if everything it depends on really is on flash first, and the device's volatile cache can reorder and delay writes. So the OS needs two kinds of request from the device: "flush your volatile cache now" (so the transaction's blocks are on flash before the commit record is written) and "this one write must be on stable media before you report it done" (so the commit record itself is durable when the flush call returns).

### In Linux

ext4's journal is run by **jbd2**, the kernel's generic journaling layer: it groups metadata changes into transactions, writes them to the journal and commits them. By default a transaction commits at least every 5 seconds (the `commit=` mount option), which bounds how much metadata a crash can lose even if nobody calls `fsync`. ext4 has three data modes that differ in how file *data* relates to the journaled metadata ([ext4 docs](https://docs.kernel.org/filesystems/ext4/index.html)):

- **`data=ordered`** (default): data blocks are written to their final location **before** the metadata that points at them commits. That's exactly the fix for the third kind of damage above: a crash can never leave an inode pointing at a block whose new data wasn't written, so stale blocks are never exposed.
- **`data=journal`:** data goes through the journal too. Safest, since data and metadata commit together, but every byte of data is written twice.
- **`data=writeback`:** no ordering of data. Fastest, but after a crash a file can contain stale blocks.

Here is an `fsync()` in ordered mode. The device requests named in step 3 are explained right after the figure.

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
    PC->>J: 3. commit block (cache flush first, then force-unit-access write)
    J-->>App: fsync() returns
    J->>D: 4. checkpoint: metadata written in place, journal space freed
    Note over J,D: crash before 3: replay discards the transaction (old metadata)
    Note over J,D: crash after 3: replay copies the metadata into place
```

*Figure 17.4: the commit block is the atomic point. Ordered mode puts the data write (step 1) before it.*

- The two device requests are flags on a `bio`. **`REQ_PREFLUSH`** means "flush the device's volatile cache before this write", which puts steps 1 and 2 on flash. **`REQ_FUA`** ("force unit access") means "this write must reach stable media before you report completion", which makes the commit block itself durable.
- **f2fs** (Flash-Friendly File System) is Linux's log-structured filesystem for flash and the usual choice for Android's user data. It offers atomic-write ioctls that let Android's SQLite commit a set of page writes all-or-nothing without its own rollback journal ([f2fs](https://docs.kernel.org/filesystems/f2fs.html)). **btrfs** is the copy-on-write option.

## 17.4 Flash storage and its consequences

### The concept

This is hardware, so it's the same under every OS.

**What NAND flash is.** Storage made of cells that hold charge. Cells are grouped into **pages** (roughly 4–16 KB), the unit of reading and writing, and pages into **erase blocks** of hundreds of pages, the unit of erasing.

**Why it can't overwrite.** Writing ("programming") a page can only change bits one way. Only an erase sets them back, and the chip is built to erase a whole block of cells at once, which is what makes NAND dense and cheap. So rewriting one 4 KB page in place would mean erasing its whole block, which would mean first copying out hundreds of other pages.

**What the device does instead.** The **FTL** (flash translation layer), firmware in the storage controller, keeps a map from the block addresses the OS uses ("logical" addresses) to physical pages. On every write:

1. It writes the new data to a fresh, already-erased page.
2. It updates the map so the logical address points at the new page.
3. It marks the old physical page **stale**.

The OS never notices: logical address 1000 still reads the latest data.

**Garbage collection.** Fresh pages run out, so the FTL reclaims space: it picks a **victim** block, copies its still-valid pages to a fresh block, then erases the victim. Those copies are writes the OS never asked for.

![Figure 17.5: flash pages, erase blocks, garbage collection and write amplification](../figures/fig-17-1-flash-erase-blocks.svg)

*Figure 17.5: two host page writes cost eight flash page writes once GC reclaims block A. The fuller the victim block, the worse it gets.*

#### Write amplification

**What it is.** **Write amplification (WA)** = bytes written to flash ÷ bytes the OS wrote.

**Where the formula comes from.** Say a victim block has *N* pages, of which a fraction *u* is still valid.

1. GC copies the *u·N* valid pages elsewhere, then erases the block. That frees (1 − *u*)·*N* pages for new data.
2. Those free pages absorb (1 − *u*)·*N* host writes.
3. Total flash writes for that cycle: the host's (1 − *u*)·*N* plus GC's *u·N*, which is *N*.
4. So WA = *N* / ((1 − *u*)·*N*) = **1 / (1 − *u*)**.

75% valid gives 1 / 0.25 = 4; 90% valid gives 10. WA rises steeply as the drive fills, because a fuller drive has fewer nearly-empty blocks to choose as victims.

**What it costs.** Speed, because GC copies compete with real writes, and lifetime (below). It drops with more free space (better victims), sequential writes (whole blocks go stale together, so victims are nearly empty), and the OS saying which blocks are free (TRIM, below).

#### Wear

**What it is.** Each erase slightly damages the cells, so each block survives a limited number of erase cycles, fewer for denser cells that store more bits each. The FTL spreads erases evenly across blocks (**wear levelling**), so the device's life is roughly a total volume of writes, rated as **TBW** (total bytes written).

**How you use it in an interview.** Do the arithmetic out loud. Example: a service writes 2 GB/day of logs with WA 3, so flash sees 2 × 3 = 6 GB/day. Over five years that's 6 GB × 365 × 5 ≈ 11,000 GB ≈ 11 TB. Compare that with the part's rated TBW; if it's a large share, batch the logs in RAM or cut them.

#### TRIM

**What it is.** A command by which the OS tells the device "these logical blocks no longer hold anything useful" (because a file was deleted).

**Why it exists.** Without it, the FTL can't know a deleted file's pages are garbage. It treats them as valid and copies them during every GC, which raises *u* and so WA. **The cost:** TRIM commands take device time, and issuing one on every delete can add latency to foreground I/O, so batch them, for example once a day while charging.

#### eMMC vs UFS

Both are **managed flash**: NAND plus a controller running an FTL, in one package. **eMMC** uses a parallel bus that carries data in one direction at a time. **UFS** uses a serial link that can send and receive at once (full duplex) and accepts many outstanding commands, so the controller can keep several flash chips busy in parallel. That's why UFS handles the mixed, parallel I/O of a modern phone far better, and why current phones use UFS.

**Power loss.** A device that reports a flush complete before the data is really on flash is a known cause of corruption: every guarantee above rests on that report. A product team power-cut-tests the exact storage part it ships (17.7).

### In Linux

- **`fstrim`** is a command that issues TRIM for all free space in a mounted filesystem at once; systems run it periodically from a timer. The **`discard`** mount option instead sends TRIM as files are deleted, with the latency cost above.
- **f2fs** writes in large sequential chunks precisely so that whole flash blocks go stale together, which keeps the FTL's victims nearly empty and WA low.
- **UFS** devices are driven by a UFS host-controller driver that plugs in under the kernel's SCSI layer, because UFS reuses the SCSI command set ([UFS in Linux](https://docs.kernel.org/scsi/ufs.html)).

**Interview angle.** "How does the OS reduce write amplification?" Sequential, log-structured writes (f2fs); periodic TRIM; batching small writes in RAM; keeping free space on the partition; and no swap or chatty logs on flash.

## 17.5 Encryption and integrity on a device

### The concept

**Two different properties.** **Integrity** means you can detect that data was changed. **Confidentiality** means someone without the key can't read it. They defend against different attackers, so a device needs both and gets them from different layers.

#### Integrity with a hash tree

**What it is.** A **hash tree** (Merkle tree) splits the data into blocks, hashes each block, then hashes groups of those hashes, and so on up to one **root hash**. The root is signed, or stored somewhere the attacker can't modify, such as a boot partition the bootloader verifies (section 8.6).

**Why a tree and not one hash of everything.** Checking a single hash of a 2 GB system partition would mean reading all 2 GB at boot, seconds of delay, and the check would mean nothing for a block modified after boot. A tree lets the OS check just the block being read, against hashes on its path to the root, every time it's read.

**How a read is checked, following one example.** A 2 GB partition has 524,288 blocks of 4 KB (2 GB ÷ 4 KB = 2³¹ ÷ 2¹² = 2¹⁹). A SHA-256 hash is 32 bytes, so one 4 KB hash block holds 4096 ÷ 32 = 128 hashes. The leaves' hashes fill 524,288 ÷ 128 = 4,096 hash blocks; those hash into 4,096 ÷ 128 = 32 blocks; those into 1. Three levels, about 16 MB of hashes in total, under 1% of the data.

1. A program reads block 5,000. The OS reads it from flash and hashes it.
2. It compares the result with entry 5,000 in the level-1 hash block that covers it (block 5,000 ÷ 128 = 39). That hash block was itself checked against level 2, which was checked against the root, when they were first read; checked hash blocks stay cached.
3. If every comparison up to the trusted root matches, the block is genuine. If any differs, the read fails instead of returning tampered data.

```mermaid
flowchart TB
    ROOT["Root hash<br/>(signed, checked at boot)"] --> H2a["Level-2 hash block"]
    ROOT --> H2b["... 31 more"]
    H2a --> H1a["Level-1 hash block 39<br/>(128 hashes)"]
    H2a --> H1b["... 127 more"]
    H1a --> B1["Data block 5,000"]
    H1a --> B2["... 127 more data blocks"]
    classDef path fill:#e8f5e9,stroke:#2e7d32
    class ROOT,H2a,H1a,B1 path
```

*Figure 17.6: reading block 5,000 is checked only along its green path; one trusted root vouches for all 524,288 blocks.*

**The limit.** This only works for data that never changes, because changing a block would change every hash up to the signed root, and the device can't re-sign it. So it protects the read-only OS, not user data.

#### Confidentiality with encryption

Two granularities:

- **Whole partition, one key.** Every block is encrypted on the way to flash. Simple, but once the key is loaded at boot, everything is readable to anything running on the device.
- **Per file, keys tied to the user's credential.** Each file's key is derived from keys that are only unlocked when the user enters their PIN or password. While the phone is locked (or after a reboot before first unlock), files in those classes stay unreadable even to the OS, so a stolen, locked phone yields nothing. iOS's Data Protection classes are this per-file model.

**Hardware help.**

- An **inline encryption engine** in the storage controller encrypts and decrypts data on its way to and from flash. Encrypting every I/O on the CPU would cost CPU time and battery; the engine does it in line at full speed.
- **Hardware-wrapped keys** are keys the OS only ever sees in encrypted ("wrapped") form; only the hardware can unwrap them. A kernel memory-disclosure bug therefore can't leak the raw key.

### In Linux

All four Linux layers below are explained first, then compared. Two of them are **device-mapper** targets: device-mapper is a kernel framework that creates a virtual block device on top of a real one and transforms every I/O that passes through it.

- **dm-verity** is the device-mapper target that implements the hash tree for a whole read-only partition such as `system`. The bootloader checks the signed root hash, and by default a block that fails verification makes the read return an I/O error ([dm-verity](https://docs.kernel.org/admin-guide/device-mapper/verity.html)).
- **fs-verity** does the same per file, inside a filesystem: once a file (for example an app package) is sealed read-only, reads of it are verified lazily against its own Merkle tree ([fs-verity](https://docs.kernel.org/filesystems/fsverity.html)).
- **dm-crypt** is the device-mapper target for whole-device encryption with one key ([dm-crypt](https://docs.kernel.org/admin-guide/device-mapper/dm-crypt.html)).
- **fscrypt** is file-based encryption built into ext4 and f2fs: each directory tree can have its own key, so some directories are readable before the user unlocks and others only after ([fscrypt](https://docs.kernel.org/filesystems/fscrypt.html)).

| Layer | Protects | Granularity | Data must be read-only? |
| --- | --- | --- | --- |
| dm-verity | Integrity | Whole partition | Yes |
| fs-verity | Integrity | One file | Yes, once sealed |
| dm-crypt | Confidentiality | Whole partition | No |
| fscrypt | Confidentiality | Per directory | No |

Android-style devices combine them: a read-only `system` partition, often formatted as **EROFS** (Enhanced Read-Only File System, a compact compressed filesystem designed to be read-only), under dm-verity; and a writable `userdata` partition with fscrypt plus **metadata encryption** (a dm-crypt-style layer underneath that also hides what fscrypt leaves visible: file sizes, timestamps, permissions and the directory layout), using the inline encryption engine and hardware-wrapped keys where available (section 18.6).

**Interview angle.** Encryption hides data but doesn't stop an attacker who saved an older copy of the encrypted blocks from writing them back: they still decrypt to valid (old) data, and nothing marks them as stale. A verified hash tree detects modification but hides nothing. Say which property each layer gives.

## 17.6 Designing a device's storage (an interview outline)

### The concept

**The principle.** Separate what must never change from what must change. Everything needed to boot is read-only, verified and duplicated for updates; only user data and a little boot-control state are written in normal use.

**Why.** Data that's never written can't be half-written by a power cut, can be checked with a hash tree (17.5), and can be kept in two copies for safe updates (section 12.1). That leaves a small, well-understood set of writable data where all the crash-consistency care goes.

**The partitions,** each a fixed region of the flash with one job, as shown in Figure 17.7:

- **bootloader:** the first program the chip runs; it checks and starts the kernel.
- **boot:** the kernel plus an **initramfs**, a small temporary root filesystem packed with the kernel that holds just enough to find and mount the real system.
- **vbmeta:** signed metadata containing the hash-tree root hashes for the other partitions, so the bootloader can verify all of them by checking one signature.
- **system / vendor:** the OS itself, and the hardware-specific parts supplied by the chip and device maker. Read-only, compact (EROFS) and verified (dm-verity).
- **misc:** a tiny partition of boot-control state (which slot to boot, tries left; section 12.1).
- **userdata:** everything the user and apps write. Read-write, f2fs, encrypted with fscrypt.
- In RAM rather than flash, a reserved area (**pstore/ramoops**, section 12.4) keeps the last kernel log across a reboot.

![Figure 17.7: a device's partition layout](../figures/fig-17-2-partition-layout.svg)

*Figure 17.7: everything needed to boot comes in A/B pairs and is read-only and verified; only `userdata` and `misc` are written in normal operation. Not to scale.*

**The outline to give:**

1. **Partitions** as in Figure 17.7; section 12.1 has the update flow.
2. **Filesystems.** A compact read-only filesystem for system images, because it's smaller and can be verified; a flash-friendly log-structured one for user data, because it keeps write amplification low (17.4).
3. **Writes that must survive.** Boot-control flags and update state use atomic replace (17.2), or a double-buffered record: two copies, each with a sequence number and a checksum. Always overwrite the older copy; on boot pick the copy with a valid checksum and the higher sequence number. A crash mid-write corrupts only the copy being written, whose checksum then fails, so the other, still-valid copy is used.
4. **Wear budget.** Logs go to a RAM ring (section 16.4) and are flushed in batches, so many small writes become a few large ones; swap stays compressed in RAM (section 12.2), because swapping to flash writes constantly.
5. **Full disk.** Reserve space so a full user partition can't block boot or an update, because system services must still be able to write their state when apps have filled everything else.
6. **Failure tests.** Power cuts during each update phase and under heavy writes, a filesystem check after each, plus flush-error injection (17.7).

### In Linux

EROFS for read-only images; f2fs for `userdata`; `misc` for boot-control state; `vbmeta` for the signed verification metadata; pstore/ramoops for the RAM log; zram (a compressed block device in RAM) for swap (Chapter 1). Android's **Virtual A/B** keeps one physical copy of system and vendor and writes the update as a copy-on-write snapshot, merged after a good boot ([Virtual A/B](https://source.android.com/docs/core/ota/virtual_ab)). The system reserve comes from the filesystem's root-reserved blocks: space that only privileged processes may use, so apps filling the disk leave room for system services.

## 17.7 Testing storage in the real world

### The concept

**What it is.** **Hardware-in-the-loop** testing means automated tests that run on real devices rather than emulators. For storage, the key one is a soak test with power-cut fault injection.

**Why random power cuts.** Whether a crash loses data depends on exactly which writes had reached flash at the instant power died, which in turn depends on caches, timing and the specific storage part's firmware. No emulator models that firmware, and a handful of hand-picked cut points miss most of the space. Thousands of random cuts on the real part do cover it.

**How it works, step by step.**

1. A relay or programmable power supply cuts power at a random moment during a workload (an update install, a burst of database writes).
2. A serial console captures every boot, so a device that fails to boot still leaves a log.
3. After each reboot, an automated check verifies the filesystem and the application's own data (for example, that the settings file is entirely old or entirely new).
4. Repeat thousands of times per build, across update phases and heavy-write workloads, and track the failure rate per build.

**Prefix replay.** Pair the rig with a deterministic test of your own on-disk formats: record every write and flush your code issues, then for each prefix (the first *k* writes), build the storage state a crash at that point could leave and check that recovery handles it (section 16.3). The rig finds problems in the real hardware; prefix replay finds them in your logic, reproducibly. The OS posting asks for "test strategy across unit, integration, and hardware-in-the-loop environments"; this is the clearest example to give.

### In Linux

- **`dm-log-writes`** is a device-mapper target that records every block write and flush passing through it to a separate log device, so a test can replay any prefix of them; the **xfstests** filesystem test suite uses it for its crash-consistency tests.
- **`fsck.ext4 -n`** and **`fsck.f2fs`** check a filesystem's consistency after each cycle (`-n` means check without repairing, so the test sees the damage).
- **`fail_make_request`** is a fault-injection knob that makes block I/O to a chosen device fail on demand, to test the flush-error paths of 17.2.

## 17.8 Async I/O rings (io_uring)

### The concept

**What it is.** An interface where a program and the kernel share two queues in memory: the program puts I/O requests into a **submission queue**, and the kernel puts results into a **completion queue**.

**Why it exists.** Each system call crosses from user mode into the kernel and back, saving and restoring state and running the protections against speculative-execution attacks. That's small per call but adds up at a million I/Os per second, which fast flash can deliver. Shared queues let one system call submit many requests, or none if a kernel thread watches the queue.

**How it works, following one batch.** A storage service wants to read 32 blocks.

1. It writes 32 request entries ("read fd 5, offset X, into buffer Y") into the submission queue and advances the queue's tail index. This is plain memory writing, no system call.
2. It makes one system call: "I've submitted 32". (In polling mode a kernel thread is already watching the tail, so even this call is skipped.)
3. The kernel starts all 32 reads.
4. As each finishes, the kernel writes a completion entry (request tag, result) into the completion queue and advances that queue's tail.
5. The program reads completions from the head of the completion queue, again just memory reads, and advances the head.

You know this shape from virtio: an available ring the driver fills and a used ring the device fills, with indices instead of a call per buffer.

```mermaid
flowchart LR
    APP["Program"] -->|"1. write request entries,<br/>advance tail"| SQ["Submission queue<br/>(shared memory)"]
    APP -->|"2. one system call<br/>(or none when polled)"| K["Kernel"]
    SQ --> K
    K -->|"3. start the I/Os"| DEV["Storage"]
    DEV --> K
    K -->|"4. write completion<br/>entries, advance tail"| CQ["Completion queue<br/>(shared memory)"]
    CQ -->|"5. read results,<br/>advance head"| APP
```

*Figure 17.8: requests and results cross through shared memory; system calls drop from one per I/O to one per batch, or zero.*

**What it costs.** Complexity and attack surface. The kernel now performs many kinds of operation asynchronously on the program's behalf, with intricate rules about when buffers and files may be released, and that machinery has had many bugs. Also, security filters that inspect system calls see only "submit", not the operations inside the queue. Windows 11 added a similar I/O ring API ([CreateIoRing](https://learn.microsoft.com/en-us/windows/win32/api/ioringapi/nf-ioringapi-createioring)).

### In Linux

**io_uring** is that interface: the fastest general asynchronous I/O on Linux, covering files, sockets and more. Because of the attack-surface cost above, in 2023 Google reported that 60% of the kernel exploits submitted to its kCTF bug bounty used io_uring; it disabled io_uring in ChromeOS and on its production servers, and blocks it for Android apps with seccomp, Linux's system-call filter ([Google Security Blog](https://security.googleblog.com/2023/06/learnings-from-kctf-vrps-42-linux.html)). Linux 6.6 added the `kernel.io_uring_disabled` sysctl to turn it off system-wide ([kernel sysctls](https://docs.kernel.org/admin-guide/sysctl/kernel.html)). Know why it's fast, and why a security-sensitive device might not expose it to apps.

## Self-test

1. `write()` returned success and the device lost power a second later. Is the data there?
   <details><summary>Answer</summary>Probably not: it was only in the OS file cache, which is written out after about 30 s or under memory pressure. Only a successful flush (<code>fsync</code>, or <code>O_DSYNC</code>) promises durability.</details>
2. Why does the OS cache writes at all, if it risks losing them?
   <details><summary>Answer</summary>RAM is orders of magnitude faster than flash; caching lets small writes return in microseconds, merges them into large writes, and skips writing data that is overwritten or deleted soon after.</details>
3. Give the four steps to replace a file atomically, and say why each is needed.
   <details><summary>Answer</summary>Write the temp file in the same directory (rename is only atomic within one filesystem); <code>fsync</code> it (so the data is on flash before anything points at it); <code>rename</code> (the atomic switch); <code>fsync</code> the directory (the rename changed the directory, which is separate from the file).</details>
4. `fsync` returned `EIO`. What do you do?
   <details><summary>Answer</summary>Assume the data is lost. Don't retry <code>fsync</code> and trust it (the pages may already be marked clean and the error already reported); surface the error and rewrite from a source you trust.</details>
5. Appending to a file touches which three blocks, and what goes wrong if only the inode reaches storage?
   <details><summary>Answer</summary>The data block, the free-space bitmap and the inode. If only the inode is written, the file points at a block still marked free (which can be handed to another file) whose contents were never written (stale data).</details>
6. Name the three ways a filesystem stays consistent across a crash, with one example each.
   <details><summary>Answer</summary>Journaling then writing in place (ext4, NTFS); log-structured append plus checkpoints (f2fs); copy-on-write tree with an atomic root switch (btrfs, APFS, ZFS).</details>
7. In a journal, what is the atomic point, and what must the device guarantee for it to work?
   <details><summary>Answer</summary>The commit record. Everything it depends on must be on stable media before it (cache flush), and it must itself be on stable media before success is reported (force-unit-access write).</details>
8. Why does a copy-on-write change copy every block up to the root?
   <details><summary>Answer</summary>Each parent stores its children's addresses; the changed child has a new address, so the parent changes, and since nothing is overwritten in place, the parent is copied too, up to the root, which is switched with one atomic write.</details>
9. What does ext4's `data=ordered` guarantee, and what doesn't it?
   <details><summary>Answer</summary>Data blocks reach disk before the metadata that references them commits, so a crash never exposes stale blocks. It does not make an application's multi-write update atomic.</details>
10. Why can't flash overwrite a page in place, and what does the FTL do instead?
    <details><summary>Answer</summary>Programming only changes bits one way; resetting needs an erase, which works only on a whole block of hundreds of pages. The FTL writes the new data to a fresh page, remaps the logical address, marks the old page stale, and garbage-collects blocks later.</details>
11. A victim erase block is 80% valid. What's the write amplification, and where does the formula come from?
    <details><summary>Answer</summary>1 / (1 − 0.8) = 5. GC copies the valid fraction u of a block to free (1 − u) of it; the block's N page writes in total serve (1 − u)·N host writes, so WA = 1 / (1 − u).</details>
12. Why is a log-structured filesystem a good fit for flash?
    <details><summary>Answer</summary>It writes out of place and sequentially, as flash wants, so whole blocks go stale together, GC's victims are nearly empty, and write amplification stays low.</details>
13. Why does verifying a 2 GB partition with a hash tree not slow down boot?
    <details><summary>Answer</summary>Only the root hash is checked at boot. Each block is verified when it's read, against the hashes on its path to the root (three levels for 2 GB of 4 KB blocks), so the cost is spread over reads and paid only for data actually used.</details>
14. Integrity vs confidentiality, and the Linux layer for each?
    <details><summary>Answer</summary>Integrity detects modification (dm-verity, fs-verity); confidentiality hides contents (dm-crypt, fscrypt). Different threats; a device uses both.</details>
15. How would you prove an update can't brick the device after a power cut?
    <details><summary>Answer</summary>A power-cut rig that cuts power at random points in every update phase across thousands of cycles, plus prefix-replay tests of every on-disk state format.</details>
16. Why does `O_DIRECT` not mean "durable"?
    <details><summary>Answer</summary>It skips the page cache, but the device's volatile cache can still hold the data and the metadata may not be committed. You still need <code>fsync</code> or <code>O_DSYNC</code>.</details>
17. Why is io_uring fast, and why might a device block it for apps?
    <details><summary>Answer</summary>Requests and completions go through shared-memory queues, so one system call (or none) covers many I/Os. It exposes a large, bug-prone kernel surface, and system-call filters can't see the operations inside the queue.</details>
