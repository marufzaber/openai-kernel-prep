# Chapter 16: Kernel-flavoured coding problems, built in gates

> **Why it matters:** both Consumer Devices postings grade "kernel concurrency, synchronization, memory ownership, and resource lifetimes", plus storage, crash handling and tracing. Nobody has published what this team asks in its coding rounds, so problems 16.1–16.4 are built to test exactly those skills, in OpenAI's gated format. Problem 16.5 is a reported OpenAI question.

## At a glance

**How to play a gated round:** one problem grows through about four gates, and clearing roughly two is reported as the pass bar ([Aced](https://www.aced.io/guides/openai-software-engineer-interview)). Get gate 1 running fast, say each invariant before you write the function, and test as you go. To practise, do gates 1 and 2 of a problem in 45 minutes without looking, then gates 3 and 4 the next day.

**The problems, the OS idea behind each (in brackets), and the one thing to remember:**

- **16.1 Address-space map** (how an OS records which addresses a process may touch): a sorted array of disjoint ranges. Every operation is "split at start, split at end, act on the whole ranges in between, merge equal neighbours". Decide what a hole in the middle of `mprotect` does, and say it.
- **16.2 File-descriptor table** (handles to shared kernel objects, freed by reference count): each fd slot owns one reference to its file. A lookup takes its *own* reference while holding the table lock, so a racing `close` can't free the file under it. Never free while holding the lock.
- **16.3 Crash-safe append-only log** (crash consistency: surviving power loss mid-write): each record carries a length and a CRC. Recovery replays from the start, stops at the first bad record and truncates there, so the state is always a prefix. Compaction: write temp → `fsync` → `rename` → `fsync` the directory.
- **16.4 Overwriting log ring** (a system log whose writers never block): 64-bit sequence numbers and byte positions that only grow; the index is `lpos % size`. Writers evict the oldest records and never block; a reader behind the tail is told exactly how many records it lost.
- **16.5 Dependency version check** (binary search over versions, like bisecting a regression): compare versions numerically, part by part. Part 1 is one binary search. Part 2: support is monotonic only *within* a major version, so call once per group and binary-search inside the first supported one.

**How the samples are checked.** Each program tests itself against a brute-force model or an exhaustive crash simulation, under AddressSanitizer and UndefinedBehaviorSanitizer; 16.2 and 16.4 also run under ThreadSanitizer. Each has a scale test with a time limit, so a wrong complexity fails `make test`.

## 16.1 Address-space map

**Prompt and gates.** Keep a process's mappings as page-aligned ranges, each with a protection value.

- **Gate 1:** `map_fixed(start, len, prot)`, which replaces whatever is there, and `find(addr)`.
- **Gate 2:** `unmap(start, len)`, which may split a range in two.
- **Gate 3:** `protect(start, len, prot)`. Merge neighbours that end up with equal protection.
- **Gate 4:** `map(len, prot)`, which picks the lowest free gap (first fit).

**The OS idea.** A process's **virtual address space** is a set of ranges it is allowed to touch, each with permissions (read, write, execute) and a backing (a file, or zero-filled anonymous memory). The OS keeps these ranges in a per-process map. Mapping adds a range, unmapping removes one, and changing permissions on part of a range splits it. Every page fault starts with a lookup in this map: is the address inside a range, and does that range allow this access? (Windows keeps the same records and calls them VADs, virtual address descriptors.) You've seen this from the VMM side: guest RAM is one big `mmap`, and `mprotect` on part of it (say, a guard page) splits it exactly as in gate 3.

**Key idea.** Keep the ranges sorted, non-overlapping and in **canonical form**: two touching ranges never have the same protection, because they would have been merged. Then every range operation is three steps:

1. Split the range that contains `start` (if `start` falls strictly inside it).
2. Split the range that contains `end`.
3. Act on the whole ranges in between, then merge with equal neighbours.

`find(addr)` is a binary search for the first range that ends after `addr`.

![Figure 16.1: splitting and merging ranges](../figures/fig-16-1-vma-split-merge.svg)

*Figure 16.1: changing one page in the middle splits a range into three; changing it back merges them, so the map never accumulates fragments.*

**The detail interviewers probe: what if `protect` hits a hole?** This version checks the whole range first and returns `-ENOMEM` with nothing changed. Real Linux walks the VMAs in order, so the ranges before the hole are already changed when it returns `-ENOMEM`. Neither is wrong, but say which one you built and why. `munmap` of a range that isn't mapped is not an error, in either.

**In Linux.** Each range is a `struct vm_area_struct` (a **VMA**: one contiguous range of a process's addresses with the same permissions and backing); `mmap`, `munmap` and `mprotect` add, remove and split VMAs. The **maple tree** (the B-tree variant that has held a process's VMAs since Linux 6.1; it tracks the largest free gap in each subtree, so gap search is O(log n)). `mmap_lock` (the per-process reader-writer lock that protects the VMA set). `vm.max_map_count` (the per-process VMA limit, 65,530 by default).

**Complexity.** `find` is O(log n). Updates are O(log n) to locate plus O(n) for the `memmove`. First-fit `map` is O(n). An array is fine for an interview; it stops being fine at tens of thousands of mappings (a JIT, a large Java heap), which is why the kernel uses a tree.

File: [`code/c/vma_map.c`](../code/c/vma_map.c)

```c
// Address-space map: mmap / munmap / mprotect over sorted, non-overlapping ranges.
// Invariant: v[] is sorted by start, ranges never overlap, and two adjacent ranges
// with the same protection are always merged (canonical form).
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PAGE 4096ULL
#define MM_FAILED ((uint64_t)-1)                       // like MAP_FAILED: 0 is a valid address

struct vma { uint64_t start, end; int prot; };          // [start, end)
struct mm  { struct vma *v; size_t n, cap; uint64_t lo, hi; };

static int aligned(uint64_t x) { return (x & (PAGE - 1)) == 0; }

// Index of the first vma whose end is > addr (binary search, O(log n)).
static size_t first_after(const struct mm *mm, uint64_t addr) {
    size_t a = 0, b = mm->n;
    while (a < b) {
        size_t m = a + (b - a) / 2;
        if (mm->v[m].end <= addr) a = m + 1; else b = m;
    }
    return a;
}

static int insert_at(struct mm *mm, size_t i, struct vma x) {
    if (mm->n == mm->cap) {
        size_t cap = mm->cap ? mm->cap * 2 : 16;
        struct vma *nv = realloc(mm->v, cap * sizeof *nv);
        if (!nv) return -ENOMEM;
        mm->v = nv; mm->cap = cap;
    }
    memmove(&mm->v[i + 1], &mm->v[i], (mm->n - i) * sizeof *mm->v);
    mm->v[i] = x; mm->n++;
    return 0;
}

static void erase(struct mm *mm, size_t i, size_t j) {   // remove v[i..j)
    if (i == j) return;                         // also avoids memmove(NULL, ...) when empty
    memmove(&mm->v[i], &mm->v[j], (mm->n - j) * sizeof *mm->v);
    mm->n -= j - i;
}

// If addr falls strictly inside a vma, split it there.
static int split_at(struct mm *mm, uint64_t addr) {
    size_t i = first_after(mm, addr);
    if (i == mm->n || mm->v[i].start >= addr) return 0;
    struct vma right = mm->v[i];
    right.start = addr;
    mm->v[i].end = addr;
    return insert_at(mm, i + 1, right);
}

// Merge neighbours with equal prot in v[a..b] (a window, so each call is local).
static void merge_window(struct mm *mm, size_t a, size_t b) {
    if (b >= mm->n) b = mm->n ? mm->n - 1 : 0;
    for (size_t i = a; i < b && i + 1 < mm->n;) {
        struct vma *x = &mm->v[i], *y = &mm->v[i + 1];
        if (x->end == y->start && x->prot == y->prot) {
            x->end = y->end;
            erase(mm, i + 1, i + 2);
            b--;
        } else {
            i++;
        }
    }
}

// Range of vmas fully inside [s, e) after splitting at both ends: v[*i..*j).
static int carve(struct mm *mm, uint64_t s, uint64_t e, size_t *i, size_t *j) {
    int r = split_at(mm, s);
    if (r == 0) r = split_at(mm, e);
    if (r) return r;
    *i = first_after(mm, s);
    *j = first_after(mm, e);
    if (*j < mm->n && mm->v[*j].start < e) (*j)++;
    return 0;
}

int mm_unmap(struct mm *mm, uint64_t s, uint64_t len) {
    if (!len || !aligned(s) || !aligned(len) || s + len < s) return -EINVAL;
    size_t i, j;
    int r = carve(mm, s, s + len, &i, &j);
    if (r) return r;
    erase(mm, i, j);
    return 0;                                   // unmapping a hole is not an error
}

int mm_map_fixed(struct mm *mm, uint64_t s, uint64_t len, int prot) {
    if (!len || !aligned(s) || !aligned(len) || s < mm->lo || s + len > mm->hi || s + len < s)
        return -EINVAL;
    int r = mm_unmap(mm, s, len);               // MAP_FIXED replaces what was there
    if (r) return r;
    size_t i = first_after(mm, s);
    r = insert_at(mm, i, (struct vma){ s, s + len, prot });
    if (r) return r;
    merge_window(mm, i ? i - 1 : 0, i + 1);
    return 0;
}

// First-fit: lowest gap of at least len bytes in [lo, hi). Returns MM_FAILED if none.
uint64_t mm_map(struct mm *mm, uint64_t len, int prot) {
    if (!len || !aligned(len)) return MM_FAILED;
    uint64_t at = mm->lo;
    for (size_t i = 0; i < mm->n; i++) {
        if (mm->v[i].start >= at && mm->v[i].start - at >= len) break;
        if (mm->v[i].end > at) at = mm->v[i].end;
    }
    if (at > mm->hi || mm->hi - at < len) return MM_FAILED;
    return mm_map_fixed(mm, at, len, prot) == 0 ? at : MM_FAILED;
}

// Like Linux mprotect: -ENOMEM if any page in the range is unmapped; no change then.
int mm_protect(struct mm *mm, uint64_t s, uint64_t len, int prot) {
    if (!len || !aligned(s) || !aligned(len) || s + len < s) return -EINVAL;
    uint64_t e = s + len, at = s;
    for (size_t k = first_after(mm, s); at < e; k++) {          // check before changing
        if (k == mm->n || mm->v[k].start > at) return -ENOMEM;
        at = mm->v[k].end;
    }
    size_t i, j;
    int r = carve(mm, s, e, &i, &j);
    if (r) return r;
    for (size_t k = i; k < j; k++) mm->v[k].prot = prot;
    merge_window(mm, i ? i - 1 : 0, j);
    return 0;
}

const struct vma *mm_find(const struct mm *mm, uint64_t addr) {
    size_t i = first_after(mm, addr);
    return (i < mm->n && mm->v[i].start <= addr) ? &mm->v[i] : NULL;
}

// ---- tests: compare against a per-page model ----
#define NPAGES 256
static int model[NPAGES];                       // -1 = unmapped, else prot

static void check(const struct mm *mm) {
    for (size_t i = 0; i < mm->n; i++) {        // canonical: sorted, disjoint, merged
        assert(mm->v[i].start < mm->v[i].end);
        if (i) {
            assert(mm->v[i - 1].end <= mm->v[i].start);
            assert(!(mm->v[i - 1].end == mm->v[i].start && mm->v[i - 1].prot == mm->v[i].prot));
        }
    }
    for (int p = 0; p < NPAGES; p++) {
        const struct vma *v = mm_find(mm, p * PAGE + 123);
        assert(model[p] == (v ? v->prot : -1));
    }
}

int main(void) {
    struct mm mm = { .lo = 0, .hi = NPAGES * PAGE };
    for (int p = 0; p < NPAGES; p++) model[p] = -1;

    // Hand-written cases.
    assert(mm_map_fixed(&mm, 0, 4 * PAGE, 1) == 0);
    assert(mm_protect(&mm, PAGE, PAGE, 3) == 0 && mm.n == 3);       // split in three
    assert(mm_protect(&mm, PAGE, PAGE, 1) == 0 && mm.n == 1);       // merges back
    assert(mm_protect(&mm, 3 * PAGE, 2 * PAGE, 3) == -ENOMEM);      // hole: no change
    assert(mm.n == 1 && mm.v[0].prot == 1);
    assert(mm_unmap(&mm, PAGE, 2 * PAGE) == 0 && mm.n == 2);        // punch a hole
    assert(mm_map(&mm, PAGE, 5) == PAGE);                           // first fit reuses it
    assert(mm_map(&mm, 3 * PAGE, 5) == 4 * PAGE);
    assert(mm_map_fixed(&mm, 1, PAGE, 1) == -EINVAL);
    assert(mm_unmap(&mm, 0, NPAGES * PAGE) == 0 && mm.n == 0);

    // Randomized against the page model.
    srand(1);
    for (int it = 0; it < 200000; it++) {
        int a = rand() % NPAGES, n = 1 + rand() % 16, prot = rand() % 3;
        if (a + n > NPAGES) n = NPAGES - a;
        int op = rand() % 4;
        if (op == 0) {
            assert(mm_map_fixed(&mm, a * PAGE, n * PAGE, prot) == 0);
            for (int p = a; p < a + n; p++) model[p] = prot;
        } else if (op == 1) {
            assert(mm_unmap(&mm, a * PAGE, n * PAGE) == 0);
            for (int p = a; p < a + n; p++) model[p] = -1;
        } else if (op == 2) {
            int full = 1;
            for (int p = a; p < a + n; p++) full &= model[p] != -1;
            assert(mm_protect(&mm, a * PAGE, n * PAGE, prot) == (full ? 0 : -ENOMEM));
            if (full) for (int p = a; p < a + n; p++) model[p] = prot;
        } else {
            int want = -1;                       // lowest run of n free pages
            for (int s = 0, run = 0; s < NPAGES; s++) {
                run = model[s] == -1 ? run + 1 : 0;
                if (run == n) { want = s - n + 1; break; }
            }
            uint64_t got = mm_map(&mm, n * PAGE, prot);
            if (want < 0) assert(got == MM_FAILED);
            else {
                assert(got == (uint64_t)want * PAGE);
                for (int p = want; p < want + n; p++) model[p] = prot;
            }
        }
        check(&mm);
    }

    // Scale: 100k separate vmas; lookups stay O(log n).
    struct mm big = { .lo = 0, .hi = 1ULL << 40 };
    for (uint64_t i = 0; i < 100000; i++)
        assert(mm_map_fixed(&big, i * 2 * PAGE, PAGE, (int)(i & 1)) == 0);
    assert(big.n == 100000);
    clock_t t0 = clock();
    for (uint64_t i = 0; i < 1000000; i++) {
        uint64_t p = (i * 7919) % 200000;
        const struct vma *v = mm_find(&big, p * PAGE);
        assert((p % 2 == 0) == (v != NULL));
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    assert(secs < 2.0);                          // 1M lookups over 100k vmas
    free(big.v);
    free(mm.v);
    printf("vma_map: ok (1M lookups in %.3fs)\n", secs);
    return 0;
}
```

**Follow-ups.**

- *Make it thread-safe.* One reader-writer lock for the whole map (the classic `mmap_lock` model). Then explain why page faults on different VMAs contend on it, and what **per-VMA locks** (Linux 6.4) buy: a page fault takes only its own VMA's lock.
- *Guard gaps.* Keep a gap below stack ranges in the first-fit search.
- *The limit.* Splitting can fail on `vm.max_map_count`, so in real life even `munmap` can return `-ENOMEM`.
- *Interview line as a VMM engineer:* "KVM memslots are another interval map, from guest-physical to host-virtual addresses, with the same split and lookup problems."

## 16.2 File-descriptor table with refcounted files

**Prompt and gates.** Model a process's descriptor table.

- **Gate 1:** `install(file)` returns the lowest free fd; `close(fd)`.
- **Gate 2:** `dup` and `dup2`. Two fds can share one open file, which is released only when the last one closes.
- **Gate 3:** `fork`: the child shares every open file with the parent.
- **Gate 4:** thread safety, so that one thread can use a file while another closes its fd.

**The OS idea.** A **file descriptor** is just an index into a per-process table. Each slot points to an **open file** object, which holds the file position and flags. Several slots, in one process or in several after `fork`, can point to the same open file, so it carries a **reference count**: the number of pointers to it. It is freed when the count drops to zero. Your VMM sees this every day: closing the VM fd from `KVM_CREATE_VM` doesn't destroy the VM while a vCPU fd is still open, because each vCPU holds its own reference to the VM. (Windows calls the same structure a handle table.)

```mermaid
flowchart LR
    subgraph P["parent fd table"]
        p0["fd 0"]
        p1["fd 1 (dup of 0)"]
        p3["fd 3"]
    end
    subgraph C["child fd table, after fork"]
        c0["fd 0"]
        c1["fd 1"]
        c3["fd 3"]
    end
    T["open file: /dev/tty<br/>refs = 4"]
    L["open file: log.txt<br/>refs = 2"]
    p0 --> T
    p1 --> T
    c0 --> T
    c1 --> T
    p3 --> L
    c3 --> L
```

*Figure 16.2: every slot owns one reference. `close` in either process drops one; the open file is released when the last slot (or the last borrowed reference) lets go.*

**Key idea for gate 4.** A lookup (`fd_get`, like the kernel's `fget`) takes a **new reference while holding the table lock**. Once the caller holds its own reference, a racing `close` only removes the slot's reference, and the file stays alive until the caller drops its own.

```mermaid
sequenceDiagram
    participant T1 as Thread 1 (read)
    participant FT as fd table + lock
    participant F as open file
    participant T2 as Thread 2 (close)
    T1->>FT: fd_get(3): lock, find slot
    T1->>F: refs 1 → 2, unlock
    T2->>FT: close(3): lock, clear slot, unlock
    T2->>F: drop the slot's reference: refs 2 → 1
    T1->>F: read() works: the file is still alive
    T1->>F: fd_put: refs 1 → 0, release
```

*Figure 16.3: the reference taken under the lock is what makes the race safe. Without it, Thread 2's close would free the file while Thread 1 reads it.*

**Two rules that interviewers check.**

1. **Never free under the lock.** `close` clears the slot under the lock and drops the reference after unlocking. In Linux, releasing a file can sleep, so the final release is deferred to `task_work` (a callback the kernel runs when the task returns to user space).
2. **The decrement needs release-acquire ordering.** The thread that sees the count reach zero must see every other thread's writes to the object before it frees it. The increment can be relaxed, because the caller already holds a reference.

**In Linux.** `struct files_struct` (a process's fd table). `struct file` (one open file: position, flags, refcount). `fget()` and `fput()` (take and drop a reference by fd). Nice to know: `fdget()` skips the reference when the table isn't shared with another thread, because nobody else can close the fd.

**Complexity.** `install` is O(max/64): a bitmap of used fds, scanned a 64-bit word at a time with count-trailing-zeros. Everything else is O(1). Linux adds a second bitmap with one bit per full word and a `next_fd` hint, so the common case is nearly O(1).

File: [`code/c/fd_table.c`](../code/c/fd_table.c)

```c
// File-descriptor table with refcounted open files, like the kernel's files_struct.
// Ownership rules:
//   - Each fd slot owns one reference to its struct file.
//   - fd_get() returns the file with an extra reference; the caller must fd_put() it.
//     Taking that reference under the table lock is what makes a racing close() safe.
//   - The file is released exactly once, when its last reference is dropped.
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct file { atomic_int refs; int id; };

static atomic_int released;                     // test hook: count of released files

static struct file *file_new(int id) {
    struct file *f = malloc(sizeof *f);
    if (!f) return NULL;
    atomic_init(&f->refs, 1);
    f->id = id;
    return f;
}
static void file_get(struct file *f) { atomic_fetch_add_explicit(&f->refs, 1, memory_order_relaxed); }
static void file_put(struct file *f) {
    // acq_rel: the releasing thread must see every other thread's writes to *f.
    if (atomic_fetch_sub_explicit(&f->refs, 1, memory_order_acq_rel) == 1) {
        atomic_fetch_add(&released, 1);
        free(f);
    }
}

struct fdtable {
    pthread_mutex_t lock;
    int max;                                    // capacity in fds
    struct file **fd;                           // fd -> file, NULL if free
    uint64_t *open;                             // bitmap of used fds
};

int fdt_init(struct fdtable *t, int max) {
    t->max = max;
    t->fd = calloc(max, sizeof *t->fd);
    t->open = calloc((max + 63) / 64, sizeof *t->open);
    if (!t->fd || !t->open) { free(t->fd); free(t->open); return -ENOMEM; }
    pthread_mutex_init(&t->lock, NULL);
    return 0;
}

// Lowest free fd >= from, or -1. O(max/64) with a word-at-a-time scan.
static int find_free(const struct fdtable *t, int from) {
    for (int w = from / 64; w < (t->max + 63) / 64; w++) {
        uint64_t used = t->open[w];
        if (w == from / 64 && from % 64) used |= (1ULL << (from % 64)) - 1;
        if (~used) {
            int fd = w * 64 + __builtin_ctzll(~used);
            return fd < t->max ? fd : -1;
        }
    }
    return -1;
}

static void install(struct fdtable *t, int fd, struct file *f) {
    t->fd[fd] = f;
    t->open[fd / 64] |= 1ULL << (fd % 64);
}
static struct file *uninstall(struct fdtable *t, int fd) {
    struct file *f = t->fd[fd];
    t->fd[fd] = NULL;
    t->open[fd / 64] &= ~(1ULL << (fd % 64));
    return f;
}

// Takes ownership of the caller's reference to f. Returns the fd or -EMFILE.
int fd_install_new(struct fdtable *t, struct file *f) {
    pthread_mutex_lock(&t->lock);
    int fd = find_free(t, 0);
    if (fd >= 0) install(t, fd, f);
    pthread_mutex_unlock(&t->lock);
    if (fd < 0) { file_put(f); return -EMFILE; }
    return fd;
}

struct file *fd_get(struct fdtable *t, int fd) {          // like fget()
    struct file *f = NULL;
    pthread_mutex_lock(&t->lock);
    if (fd >= 0 && fd < t->max && (f = t->fd[fd])) file_get(f);
    pthread_mutex_unlock(&t->lock);
    return f;
}

int fd_close(struct fdtable *t, int fd) {
    pthread_mutex_lock(&t->lock);
    struct file *f = (fd >= 0 && fd < t->max) ? t->fd[fd] : NULL;
    if (f) uninstall(t, fd);
    pthread_mutex_unlock(&t->lock);
    if (!f) return -EBADF;
    file_put(f);                                // never free while holding the lock
    return 0;
}

int fd_dup(struct fdtable *t, int old) {
    pthread_mutex_lock(&t->lock);
    int fd = -EBADF;
    struct file *f = (old >= 0 && old < t->max) ? t->fd[old] : NULL;
    if (f) {
        fd = find_free(t, 0);
        if (fd >= 0) { file_get(f); install(t, fd, f); } else fd = -EMFILE;
    }
    pthread_mutex_unlock(&t->lock);
    return fd;
}

// dup2: atomically replace newfd. Same fd is a no-op if valid, as in POSIX.
int fd_dup2(struct fdtable *t, int old, int newfd) {
    if (newfd < 0 || newfd >= t->max) return -EBADF;
    struct file *victim = NULL;
    pthread_mutex_lock(&t->lock);
    struct file *f = (old >= 0 && old < t->max) ? t->fd[old] : NULL;
    if (!f) { pthread_mutex_unlock(&t->lock); return -EBADF; }
    if (old != newfd) {
        file_get(f);
        if (t->fd[newfd]) victim = uninstall(t, newfd);
        install(t, newfd, f);
    }
    pthread_mutex_unlock(&t->lock);
    if (victim) file_put(victim);
    return newfd;
}

// fork(): the child shares every open file with the parent (refcount +1 each).
int fd_fork(struct fdtable *parent, struct fdtable *child) {
    int r = fdt_init(child, parent->max);
    if (r) return r;
    pthread_mutex_lock(&parent->lock);
    for (int fd = 0; fd < parent->max; fd++)
        if (parent->fd[fd]) { file_get(parent->fd[fd]); install(child, fd, parent->fd[fd]); }
    pthread_mutex_unlock(&parent->lock);
    return 0;
}

void fdt_destroy(struct fdtable *t) {           // like exit(): close everything
    for (int fd = 0; fd < t->max; fd++)
        if (t->fd[fd]) file_put(uninstall(t, fd));
    free(t->fd);
    free(t->open);
    pthread_mutex_destroy(&t->lock);
}

// ---- tests ----
static struct fdtable shared;
static atomic_int next_id = 1000;

static void *worker(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg;
    for (int i = 0; i < 20000; i++) {
        int fd = rand_r(&seed) % 64;
        switch (rand_r(&seed) % 5) {
        case 0: {
            struct file *f = file_new(atomic_fetch_add(&next_id, 1));
            if (f) fd_install_new(&shared, f);
            break;
        }
        case 1: fd_close(&shared, fd); break;
        case 2: fd_dup(&shared, fd); break;
        case 3: fd_dup2(&shared, fd, rand_r(&seed) % 64); break;
        case 4: {                                // use the file across a racing close
            struct file *f = fd_get(&shared, fd);
            if (f) { assert(atomic_load(&f->refs) >= 1); (void)f->id; file_put(f); }
            break;
        }
        }
    }
    return NULL;
}

int main(void) {
    struct fdtable t;
    assert(fdt_init(&t, 8) == 0);

    // Lowest free fd, close, reuse.
    int a = fd_install_new(&t, file_new(1)), b = fd_install_new(&t, file_new(2));
    assert(a == 0 && b == 1);
    assert(fd_close(&t, 0) == 0 && atomic_load(&released) == 1);
    assert(fd_install_new(&t, file_new(3)) == 0);
    assert(fd_close(&t, 5) == -EBADF);

    // dup shares the file; it is released only after both fds are closed.
    int d = fd_dup(&t, 1);
    assert(d == 2 && t.fd[2] == t.fd[1] && atomic_load(&t.fd[1]->refs) == 2);
    fd_close(&t, 1);
    assert(atomic_load(&released) == 1 && t.fd[2]->id == 2);
    fd_close(&t, 2);
    assert(atomic_load(&released) == 2);

    // dup2 replaces and releases the old target; dup2(x, x) is a no-op.
    fd_install_new(&t, file_new(4));            // fd 1
    assert(fd_dup2(&t, 0, 1) == 1 && atomic_load(&released) == 3 && t.fd[1]->id == 3);
    assert(fd_dup2(&t, 0, 0) == 0 && atomic_load(&t.fd[0]->refs) == 2);
    assert(fd_dup2(&t, 7, 3) == -EBADF);

    // A reference from fd_get keeps the file alive across close.
    struct file *held = fd_get(&t, 0);
    fd_close(&t, 0); fd_close(&t, 1);
    assert(atomic_load(&released) == 3 && held->id == 3);
    file_put(held);
    assert(atomic_load(&released) == 4);

    // Table full -> -EMFILE, and the new file is not leaked.
    for (int i = 0; i < 8; i++) assert(fd_install_new(&t, file_new(10 + i)) == i);
    assert(fd_install_new(&t, file_new(99)) == -EMFILE && atomic_load(&released) == 5);

    // fork shares files; the parent's exit doesn't release what the child holds.
    struct fdtable child;
    assert(fd_fork(&t, &child) == 0);
    fdt_destroy(&t);
    assert(atomic_load(&released) == 5);
    fdt_destroy(&child);
    assert(atomic_load(&released) == 13);

    // Scale: 64k fds; the lowest-free search is a word-at-a-time scan.
    struct fdtable big;
    assert(fdt_init(&big, 65536) == 0);
    for (int i = 0; i < 65536; i++) assert(fd_install_new(&big, file_new(i)) == i);
    clock_t t0 = clock();
    for (int i = 0; i < 20000; i++) {           // close one fd, reopen gets exactly it
        int fd = (i * 40503) % 65536;
        fd_close(&big, fd);
        assert(fd_install_new(&big, file_new(i)) == fd);
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    assert(secs < 2.0);
    fdt_destroy(&big);

    // Concurrent open/close/dup/dup2/get on one table: no use-after-free, no leak.
    int before = atomic_load(&released);
    assert(fdt_init(&shared, 64) == 0);
    pthread_t th[4];
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, worker, (void *)(uintptr_t)(i + 1));
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    fdt_destroy(&shared);
    assert(atomic_load(&released) - before == atomic_load(&next_id) - 1000);
    printf("fd_table: ok (20k close+reopen on 64k fds in %.3fs)\n", secs);
    return 0;
}
```

**Follow-ups.**

- *Lock-free lookups.* The kernel's `fget` takes no lock: it reads the table under RCU (a scheme where readers take no lock and freeing waits until every reader that started earlier has finished) and takes the reference with an increment-if-not-zero, because the file might be mid-release. Explain why a plain increment would be a use-after-free.
- *`O_CLOEXEC` and `close_range`.* A second bitmap marks close-on-exec fds; `exec` closes them all in one pass.

## 16.3 Crash-safe append-only key-value log

**Prompt and gates.** A persistent string-to-string store; keys and values may contain any bytes.

- **Gate 1:** `put`, `get` and `delete`, appended to a log file, with an in-memory index.
- **Gate 2:** reopening the file rebuilds the state.
- **Gate 3:** power can fail mid-write. After restart, the store must equal some prefix of the operations, never a mix.
- **Gate 4:** compaction. The log grows forever under overwrites, so rewrite it with only the live keys, safely.

**The OS idea.** A **torn write** is a write that was only partly on disk when the power failed. Appending to a log means at most the *last* record can be torn. Recovery's job is to find where the valid data ends. A length alone can't prove that: a crash can leave a correct length followed by stale or zeroed blocks. A **CRC** (a checksum over the record) can.

**Key idea.** Each record is `magic | crc32 | key length | value length | key | value`, with a special value length meaning "delete". Recovery replays from offset 0 and **stops at the first record that is short, has a bad magic number or length, or fails its CRC**, then truncates the file there, so the next append doesn't land after garbage. An in-memory index maps each key to its value's offset. This is the design of Bitcask, Riak's storage engine.

![Figure 16.4: record layout and recovery of a torn tail](../figures/fig-16-4-log-record-recovery.svg)

*Figure 16.4: recovery keeps the longest valid prefix and cuts off the torn record, so the store reflects exactly the first three operations.*

**Compaction, in the only safe order.**

1. Write the live records to `db.tmp`.
2. `fsync(db.tmp)`, so the data is on disk before anything points to it.
3. `rename(db.tmp, db)`, which atomically replaces the old log.
4. `fsync` the **directory**, so the rename itself survives a crash.

A crash before step 3 leaves the old log intact; a crash after it leaves the new one. Skipping step 2 is the classic bug: the rename can reach the disk before the data, leaving a valid name for an empty or partial file (Chapter 17 explains why). Saving a VM snapshot or config file safely is the same four-step dance.

**In Linux.** `fsync()` (block until the file's data and metadata are on stable storage) and `rename()` (atomically replace one directory entry with another).

**Complexity.** `get` is O(1) expected plus one `pread`. `put` is O(1) plus one write. Recovery is O(file size); compaction is O(live data). Memory is O(number of keys), which is Bitcask's known limit: every key must fit in RAM.

**How it's tested.** For every byte length of a 40-operation log, the test cuts the file there, reopens it and checks the state equals the longest complete prefix. It also flips single random bits (CRC-32 catches every single-bit error) and compacts 100,000 overwrites from about 3.3 MB to about 33 KB.

File: [`code/c/log_kv.c`](../code/c/log_kv.c)

```c
// Crash-safe key-value store on an append-only log (a tiny Bitcask).
// Record: magic | crc32 | klen | vlen | key | value   (vlen == TOMB marks a delete)
// Recovery replays records from offset 0 and stops at the first torn or corrupt
// record, truncating it away. So after any crash the store equals some prefix of
// the operations, never a mix. Compaction rewrites live keys to a temp file,
// fsyncs it, renames it over the log, then fsyncs the directory.
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAGIC 0x4b564c31u                       // "KVL1"
#define TOMB  0xffffffffu
#define HDR   16
#define MAX_K (1u << 16)
#define MAX_V (1u << 24)

static uint32_t crc_table[256];
static void crc_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
}
static uint32_t crc32(uint32_t c, const void *p, size_t n) {
    const uint8_t *b = p;
    c = ~c;
    while (n--) c = crc_table[(c ^ *b++) & 0xff] ^ (c >> 8);
    return ~c;
}

// ---- in-memory index: key -> (offset of value, length); chained hash table ----
struct ent { struct ent *next; uint64_t voff; uint32_t vlen, klen; char key[]; };
struct kv {
    int fd, dirfd;
    char *path;
    uint64_t end;                               // append offset == valid log length
    uint64_t live;                              // bytes of live records (for compaction)
    struct ent **b;
    size_t nb, n;
    int sync;                                   // fsync after every write
};

static uint64_t hash(const void *k, size_t n) {
    uint64_t h = 1469598103934665603ull;        // FNV-1a
    for (const uint8_t *p = k; n--; p++) h = (h ^ *p) * 1099511628211ull;
    return h;
}
static struct ent **slot(struct kv *s, const void *k, uint32_t klen) {
    struct ent **e = &s->b[hash(k, klen) & (s->nb - 1)];
    while (*e && !((*e)->klen == klen && memcmp((*e)->key, k, klen) == 0)) e = &(*e)->next;
    return e;
}
static int grow(struct kv *s) {
    size_t nb = s->nb * 2;
    struct ent **b = calloc(nb, sizeof *b);
    if (!b) return -ENOMEM;
    for (size_t i = 0; i < s->nb; i++)
        for (struct ent *e = s->b[i], *nx; e; e = nx) {
            nx = e->next;
            struct ent **d = &b[hash(e->key, e->klen) & (nb - 1)];
            e->next = *d; *d = e;
        }
    free(s->b); s->b = b; s->nb = nb;
    return 0;
}
static int index_set(struct kv *s, const void *k, uint32_t klen, uint64_t voff, uint32_t vlen) {
    struct ent **e = slot(s, k, klen);
    if (*e) { s->live -= HDR + klen + (*e)->vlen; (*e)->voff = voff; (*e)->vlen = vlen; }
    else {
        struct ent *x = malloc(sizeof *x + klen);
        if (!x) return -ENOMEM;
        memcpy(x->key, k, klen); x->klen = klen; x->voff = voff; x->vlen = vlen;
        x->next = NULL; *e = x; s->n++;
        if (s->n > s->nb && grow(s)) return -ENOMEM;
    }
    s->live += HDR + klen + vlen;
    return 0;
}
static void index_del(struct kv *s, const void *k, uint32_t klen) {
    struct ent **e = slot(s, k, klen), *x = *e;
    if (!x) return;
    s->live -= HDR + klen + x->vlen;
    *e = x->next; free(x); s->n--;
}
static void index_clear(struct kv *s) {
    for (size_t i = 0; i < s->nb; i++)
        for (struct ent *e = s->b[i], *nx; e; e = nx) { nx = e->next; free(e); }
    memset(s->b, 0, s->nb * sizeof *s->b);
    s->n = 0; s->live = 0;
}

static int write_all(int fd, const void *p, size_t n, uint64_t off) {
    for (const char *c = p; n;) {
        ssize_t w = pwrite(fd, c, n, (off_t)off);
        if (w < 0) { if (errno == EINTR) continue; return -errno; }
        c += w; n -= (size_t)w; off += (uint64_t)w;
    }
    return 0;
}

static size_t encode(uint8_t *buf, const void *k, uint32_t klen, const void *v, uint32_t vlen) {
    uint32_t h[4] = { MAGIC, 0, klen, vlen };
    uint32_t plen = vlen == TOMB ? 0 : vlen;
    memcpy(buf + HDR, k, klen);
    if (plen) memcpy(buf + HDR + klen, v, plen);
    h[1] = crc32(crc32(0, &h[2], 8), buf + HDR, klen + plen);
    memcpy(buf, h, HDR);
    return HDR + klen + plen;
}

static int append(struct kv *s, const void *k, uint32_t klen, const void *v, uint32_t vlen) {
    uint32_t plen = vlen == TOMB ? 0 : vlen;
    if (klen == 0 || klen > MAX_K || plen > MAX_V) return -EINVAL;
    uint8_t *buf = malloc(HDR + klen + plen);
    if (!buf) return -ENOMEM;
    size_t n = encode(buf, k, klen, v, vlen);
    int r = write_all(s->fd, buf, n, s->end);   // one write per record
    free(buf);
    if (r == 0 && s->sync && fsync(s->fd)) r = -errno;
    if (r) {                                    // drop a partial record so the next
        if (ftruncate(s->fd, (off_t)s->end)) {} //   append doesn't land after garbage
        return r;
    }
    s->end += n;
    return 0;
}

// Replay the log; keep the longest valid prefix and truncate the rest.
static int recover(struct kv *s) {
    struct stat st;
    if (fstat(s->fd, &st)) return -errno;
    uint64_t size = (uint64_t)st.st_size, off = 0;
    uint8_t *buf = size ? malloc(size) : NULL;
    if (size && !buf) return -ENOMEM;
    for (uint64_t got = 0; got < size;) {
        ssize_t r = pread(s->fd, buf + got, size - got, (off_t)got);
        if (r <= 0) { free(buf); return r < 0 ? -errno : -EIO; }
        got += (uint64_t)r;
    }
    index_clear(s);
    while (size - off >= HDR) {
        uint32_t h[4];
        memcpy(h, buf + off, HDR);
        uint32_t klen = h[2], vlen = h[3], plen = vlen == TOMB ? 0 : vlen;
        if (h[0] != MAGIC || klen == 0 || klen > MAX_K || plen > MAX_V) break;
        if (size - off - HDR < (uint64_t)klen + plen) break;            // torn tail
        const uint8_t *key = buf + off + HDR;
        if (crc32(crc32(0, &h[2], 8), key, klen + plen) != h[1]) break;  // corrupt
        int r = vlen == TOMB ? (index_del(s, key, klen), 0)
                             : index_set(s, key, klen, off + HDR + klen, vlen);
        if (r) { free(buf); return r; }
        off += HDR + klen + plen;
    }
    free(buf);
    if (off != size && ftruncate(s->fd, (off_t)off)) return -errno;
    s->end = off;
    return 0;
}

int kv_open(struct kv *s, const char *path, int sync) {
    memset(s, 0, sizeof *s);
    crc_init();
    s->sync = sync;
    s->nb = 64;
    s->b = calloc(s->nb, sizeof *s->b);
    s->path = strdup(path);
    char *dir = strdup(path), *slash = dir ? strrchr(dir, '/') : NULL;
    if (slash) *slash = 0;
    s->fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    s->dirfd = dir ? open(slash ? dir : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
    free(dir);
    if (!s->b || !s->path || s->fd < 0 || s->dirfd < 0) return -EIO;
    return recover(s);
}

int kv_put(struct kv *s, const void *k, size_t klen, const void *v, size_t vlen) {
    if (vlen >= TOMB || klen > MAX_K) return -EINVAL;
    uint64_t at = s->end;
    int r = append(s, k, (uint32_t)klen, v, (uint32_t)vlen);
    return r ? r : index_set(s, k, (uint32_t)klen, at + HDR + klen, (uint32_t)vlen);
}

int kv_del(struct kv *s, const void *k, size_t klen) {
    if (klen > MAX_K) return -EINVAL;
    if (!*slot(s, k, (uint32_t)klen)) return -ENOENT;
    int r = append(s, k, (uint32_t)klen, NULL, TOMB);
    if (r == 0) index_del(s, k, (uint32_t)klen);
    return r;
}

// Returns the value length (copying up to cap bytes), or -ENOENT. O(1) + one pread.
ssize_t kv_get(struct kv *s, const void *k, size_t klen, void *out, size_t cap) {
    if (klen > MAX_K) return -EINVAL;
    struct ent *e = *slot(s, k, (uint32_t)klen);
    if (!e) return -ENOENT;
    size_t n = e->vlen < cap ? e->vlen : cap;
    if (n && pread(s->fd, out, n, (off_t)e->voff) != (ssize_t)n) return -EIO;
    return e->vlen;
}

// Rewrite only live records. Crash-safe: the old log stays valid until rename().
int kv_compact(struct kv *s) {
    size_t plen = strlen(s->path);
    char *tmp = malloc(plen + 5);
    if (!tmp) return -ENOMEM;
    memcpy(tmp, s->path, plen); memcpy(tmp + plen, ".tmp", 5);
    int fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644), r = fd < 0 ? -errno : 0;
    uint64_t off = 0;
    for (size_t i = 0; r == 0 && i < s->nb; i++)
        for (struct ent *e = s->b[i]; r == 0 && e; e = e->next) {
            uint8_t *buf = malloc(HDR + e->klen + e->vlen);
            if (!buf) { r = -ENOMEM; break; }
            if (e->vlen && pread(s->fd, buf + HDR + e->klen, e->vlen, (off_t)e->voff) != (ssize_t)e->vlen)
                r = -EIO;
            else {
                memcpy(buf + HDR, e->key, e->klen);
                size_t n = encode(buf, buf + HDR, e->klen, buf + HDR + e->klen, e->vlen);
                r = write_all(fd, buf, n, off);
                e->voff = off + HDR + e->klen;  // only used if the rename succeeds
                off += n;
            }
            free(buf);
        }
    if (r == 0 && fsync(fd)) r = -errno;                    // data durable first
    if (r == 0 && rename(tmp, s->path)) r = -errno;          // atomic switch
    if (r) {                                    // old log untouched; offsets were
        if (fd >= 0) close(fd);                 //   rewritten above, so rebuild them
        unlink(tmp);
        free(tmp);
        recover(s);
        return r;
    }
    free(tmp);
    close(s->fd);
    s->fd = fd;
    s->end = off;
    if (fsync(s->dirfd)) return -errno;         // make the rename itself durable
    return 0;
}

void kv_close(struct kv *s) {
    index_clear(s);
    free(s->b); free(s->path);
    close(s->fd); close(s->dirfd);
}

// ---- tests ----
struct op { int del; char k[8]; char v[24]; };
#define NK 5

static void apply_model(char model[NK][24], int has[NK], const struct op *o) {
    int i = o->k[1] - '0';
    if (o->del) has[i] = 0; else { has[i] = 1; strcpy(model[i], o->v); }
}
static void expect(struct kv *s, char model[NK][24], int has[NK]) {
    for (int i = 0; i < NK; i++) {
        char k[3] = { 'k', (char)('0' + i), 0 }, out[32];
        ssize_t n = kv_get(s, k, 2, out, sizeof out);
        if (!has[i]) assert(n == -ENOENT);
        else { assert(n == (ssize_t)strlen(model[i])); assert(memcmp(out, model[i], (size_t)n) == 0); }
    }
}

static void copy_file(const char *from, const char *to, size_t len, long flip) {
    int a = open(from, O_RDONLY), b = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(a >= 0 && b >= 0);
    char *buf = malloc(len ? len : 1);
    assert(pread(a, buf, len, 0) == (ssize_t)len);
    if (flip >= 0) buf[flip] ^= 0x10;
    assert(write(b, buf, len) == (ssize_t)len);
    free(buf); close(a); close(b);
}

int main(void) {
    char dir[] = "/tmp/log_kv.XXXXXX";
    assert(mkdtemp(dir));
    char path[64], crash[64];
    snprintf(path, sizeof path, "%s/db", dir);
    snprintf(crash, sizeof crash, "%s/crash", dir);

    // A script of operations; remember the log length after each one.
    struct op ops[40];
    srand(7);
    for (int i = 0; i < 40; i++) {
        ops[i].del = rand() % 4 == 0;
        snprintf(ops[i].k, sizeof ops[i].k, "k%d", rand() % NK);
        snprintf(ops[i].v, sizeof ops[i].v, "v%d-%.*s", i, rand() % 12, "abc\n|=\0xyzzyx");
    }
    struct kv s;
    assert(kv_open(&s, path, 0) == 0);
    uint64_t end_after[41]; end_after[0] = 0;
    for (int i = 0; i < 40; i++) {
        int r = ops[i].del ? kv_del(&s, ops[i].k, 2) : kv_put(&s, ops[i].k, 2, ops[i].v, strlen(ops[i].v));
        assert(r == 0 || (ops[i].del && r == -ENOENT));
        end_after[i + 1] = s.end;
    }
    kv_close(&s);

    // Crash at every byte length: state must equal the longest complete prefix.
    for (uint64_t len = 0; len <= end_after[40]; len++) {
        copy_file(path, crash, len, -1);
        assert(kv_open(&s, crash, 0) == 0);
        int done = 0;
        while (done < 40 && end_after[done + 1] <= len) done++;
        char model[NK][24]; int has[NK] = {0};
        for (int i = 0; i < done; i++) apply_model(model, has, &ops[i]);
        expect(&s, model, has);
        assert(s.end == end_after[done]);       // torn tail was truncated away
        kv_close(&s);
    }

    // Flip one bit anywhere: recovery keeps exactly the records before the damage.
    for (int trial = 0; trial < 400; trial++) {
        long at = rand() % (long)end_after[40];
        copy_file(path, crash, end_after[40], at);
        assert(kv_open(&s, crash, 0) == 0);
        int done = 0;
        while (done < 40 && end_after[done + 1] <= (uint64_t)at) done++;
        char model[NK][24]; int has[NK] = {0};
        for (int i = 0; i < done; i++) apply_model(model, has, &ops[i]);
        expect(&s, model, has);
        kv_close(&s);
    }

    // Appends after recovery from a torn tail land after the valid prefix.
    copy_file(path, crash, end_after[20] + 5, -1);
    assert(kv_open(&s, crash, 0) == 0);
    assert(kv_put(&s, "zz", 2, "new", 3) == 0);
    kv_close(&s);
    assert(kv_open(&s, crash, 0) == 0);
    char out[8];
    assert(kv_get(&s, "zz", 2, out, sizeof out) == 3 && memcmp(out, "new", 3) == 0);
    kv_close(&s);

    // Compaction: 100k overwrites of 1k keys shrink to the live size.
    char big[64];
    snprintf(big, sizeof big, "%s/big", dir);
    assert(kv_open(&s, big, 0) == 0);
    clock_t t0 = clock();
    char key[16], val[32];
    for (int i = 0; i < 100000; i++) {
        int n = snprintf(key, sizeof key, "key%d", i % 1000);
        int m = snprintf(val, sizeof val, "value-%d", i);
        assert(kv_put(&s, key, (size_t)n, val, (size_t)m) == 0);
    }
    uint64_t before = s.end;
    assert(kv_compact(&s) == 0);
    assert(s.end == s.live && s.end * 50 < before);
    for (int i = 0; i < 1000; i++) {            // values survive compaction and reopen
        int n = snprintf(key, sizeof key, "key%d", i);
        int m = snprintf(val, sizeof val, "value-%d", 99000 + i);
        char got[32];
        assert(kv_get(&s, key, (size_t)n, got, sizeof got) == m && memcmp(got, val, (size_t)m) == 0);
    }
    kv_close(&s);
    uint64_t after = s.end;
    assert(kv_open(&s, big, 0) == 0 && s.n == 1000 && s.end == after);
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    assert(secs < 5.0);
    kv_close(&s);

    unlink(path); unlink(crash); unlink(big); rmdir(dir);
    printf("log_kv: ok (100k puts + compaction in %.3fs; %llu -> %llu bytes)\n",
           secs, (unsigned long long)before, (unsigned long long)after);
    return 0;
}
```

**Follow-ups.**

- *Durability vs. speed.* `fsync` on every put is safe and slow (milliseconds on flash). Group commit batches many puts per `fsync`. Say what a caller is promised in each mode.
- *Why stop at the first bad record instead of skipping it?* Later records may depend on it, and you can't tell a torn tail from mid-file corruption, so the safe answer is "longest valid prefix". A bad record mid-file means real corruption: report it, don't hide it.
- *Range scans.* A hash index can't do them. That leads to an LSM tree: a sorted in-memory table flushed to sorted files.

## 16.4 Overwriting log ring with sequence numbers

**Prompt and gates.** A fixed-size in-memory log, like the kernel's `dmesg` buffer.

- **Gate 1:** `write(msg)` appends a variable-length record and never blocks or fails for lack of space: it evicts the oldest records.
- **Gate 2:** each reader keeps its own position and reads records in order.
- **Gate 3:** a reader that falls behind must be told exactly how many records it lost.
- **Gate 4:** multiple writers and readers at once.

**The OS idea.** Unlike the SPSC ring in section 11.1, this ring **overwrites**: the writer never waits for a reader. That's what an OS's own log needs: a message logged from an interrupt handler can't wait for a slow reader. Trace buffers and "flight recorders" that keep the last N seconds work the same way. The cost is that a slow reader can be **lapped** and lose records, so it must be told.

**Key idea.**

1. Every record gets a 64-bit **sequence number**. Byte positions are 64-bit **logical** counters (`lpos`) that only grow; the index into the buffer is `lpos % size`.
2. A record never straddles the end of the buffer. If it doesn't fit, it starts at the next multiple of `size` and the tail bytes are wasted, so a reader always copies one contiguous block.
3. A descriptor array maps each live sequence number to its `[begin, end)`. Writing evicts from the tail until the new record fits.
4. A reader whose sequence number is older than `tail_seq` adds the gap to its `lost` count and jumps to the oldest record still there.

![Figure 16.5: the log ring after a wrap and an eviction](../figures/fig-16-5-log-ring.svg)

*Figure 16.5: seq 7 didn't fit before the end, so it starts at the next multiple of 64 and evicts seq 5. A reader still at seq 4 learns that it lost 2 records.*

**In Linux.** This is the kernel log that `dmesg` reads. `printk()` (the kernel's logging call; its ring buffer has been lockless since Linux 5.10, and this problem mirrors it). `/dev/kmsg` (the device a reader uses for the kernel log; a reader that has been lapped gets `EPIPE`).

**Complexity.** Write is O(length) plus O(1) amortized for eviction, because each record is evicted once. Read is O(length).

File: [`code/c/log_ring.c`](../code/c/log_ring.c)

```c
// Overwriting log ring with sequence numbers, modelled on the kernel's printk ring.
// Writers never block: the oldest records are evicted to make room.
// Readers keep their own sequence number; if they fall behind they are told how
// many records they lost, and resume at the oldest record still present.
//
// Positions are 64-bit logical byte counters (lpos) that only grow; the buffer
// index is lpos % size. A record never straddles the end of the buffer: if it
// doesn't fit, it starts at the next multiple of size and the tail is wasted.
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct desc { uint64_t seq, begin, end; uint32_t len; };

struct ring {
    pthread_mutex_t lock;
    uint8_t *buf;
    uint64_t size;                              // bytes of data
    struct desc *d;
    uint64_t nd;                                // max records kept
    uint64_t head_seq, tail_seq;                // records [tail_seq, head_seq) exist
    uint64_t head_lpos, tail_lpos;              // bytes [tail_lpos, head_lpos) in use
};

int ring_init(struct ring *r, uint64_t size, uint64_t nd) {
    memset(r, 0, sizeof *r);
    r->buf = malloc(size);
    r->d = calloc(nd, sizeof *r->d);
    if (!r->buf || !r->d) { free(r->buf); free(r->d); return -ENOMEM; }
    r->size = size; r->nd = nd;
    pthread_mutex_init(&r->lock, NULL);
    return 0;
}
void ring_destroy(struct ring *r) { free(r->buf); free(r->d); pthread_mutex_destroy(&r->lock); }

// Append a record, evicting old ones. Returns its sequence number, or -EMSGSIZE.
int64_t ring_write(struct ring *r, const void *msg, uint32_t len) {
    uint64_t need = (len + 7) & ~7ULL;          // 8-byte aligned payload
    if (need > r->size) return -EMSGSIZE;
    pthread_mutex_lock(&r->lock);
    uint64_t begin = r->head_lpos;
    if (begin % r->size + need > r->size)       // doesn't fit before the end: wrap
        begin = (begin / r->size + 1) * r->size;
    uint64_t end = begin + need;
    while (r->tail_seq < r->head_seq &&          // evict until both bytes and slots fit
           (end - r->tail_lpos > r->size || r->head_seq - r->tail_seq == r->nd)) {
        r->tail_lpos = r->d[r->tail_seq % r->nd].end;
        r->tail_seq++;
    }
    if (r->tail_seq == r->head_seq) r->tail_lpos = begin;   // empty: nothing to keep
    memcpy(r->buf + begin % r->size, msg, len);
    uint64_t seq = r->head_seq++;
    r->d[seq % r->nd] = (struct desc){ seq, begin, end, len };
    r->head_lpos = end;
    pthread_mutex_unlock(&r->lock);
    return (int64_t)seq;
}

// Read the record at *seq. Returns its length (copying up to cap bytes) and
// advances *seq; returns -EAGAIN if there is nothing new. *lost counts records
// that were overwritten before this reader got to them.
int ring_read(struct ring *r, uint64_t *seq, void *out, uint32_t cap, uint64_t *lost) {
    pthread_mutex_lock(&r->lock);
    if (*seq < r->tail_seq) { *lost += r->tail_seq - *seq; *seq = r->tail_seq; }
    if (*seq >= r->head_seq) { pthread_mutex_unlock(&r->lock); return -EAGAIN; }
    const struct desc *d = &r->d[*seq % r->nd];
    assert(d->seq == *seq);
    uint32_t n = d->len < cap ? d->len : cap;
    memcpy(out, r->buf + d->begin % r->size, n);
    int len = (int)d->len;
    (*seq)++;
    pthread_mutex_unlock(&r->lock);
    return len;
}

// ---- tests ----
static void invariants(const struct ring *r) {
    assert(r->head_lpos - r->tail_lpos <= r->size);
    assert(r->head_seq - r->tail_seq <= r->nd);
    for (uint64_t s = r->tail_seq; s < r->head_seq; s++) {
        const struct desc *d = &r->d[s % r->nd];
        assert(d->seq == s && d->begin >= r->tail_lpos && d->end <= r->head_lpos);
        if (d->end > d->begin)                   // never straddles the buffer end
            assert(d->begin / r->size == (d->end - 1) / r->size);
    }
}

#define NW 3
#define PER 50000
static struct ring shared;
static void *writer(void *arg) {
    uint32_t id = (uint32_t)(uintptr_t)arg;
    for (uint32_t i = 0; i < PER; i++) {
        uint32_t m[4] = { id, i, id * 2654435761u ^ i, 0 };
        ring_write(&shared, m, 12 + 4 * (i % 2));     // 12 or 16 bytes
    }
    return NULL;
}
static void *reader(void *arg) {
    (void)arg;
    uint64_t seq = 0, lost = 0, got = 0;
    uint32_t last[NW] = {0}, seen[NW] = {0};
    uint8_t buf[16];
    while (got + lost < (uint64_t)NW * PER) {
        int n = ring_read(&shared, &seq, buf, sizeof buf, &lost);
        if (n == -EAGAIN) continue;
        uint32_t m[4];
        memcpy(m, buf, 12);
        assert(m[0] < NW && m[2] == (m[0] * 2654435761u ^ m[1]));  // not torn
        assert(!seen[m[0]] || m[1] > last[m[0]]);                   // per-writer order
        seen[m[0]] = 1; last[m[0]] = m[1];
        got++;
    }
    assert(got + lost == (uint64_t)NW * PER && seq == (uint64_t)NW * PER);
    return NULL;
}

int main(void) {
    struct ring r;
    uint8_t out[256];
    uint64_t seq = 0, lost = 0;

    // Basic order, then a lapped reader is told exactly how much it lost.
    assert(ring_init(&r, 64, 16) == 0);
    assert(ring_read(&r, &seq, out, sizeof out, &lost) == -EAGAIN);
    for (int i = 0; i < 4; i++) { char m[16]; snprintf(m, sizeof m, "m%d", i); assert(ring_write(&r, m, 3) == i); }
    assert(ring_read(&r, &seq, out, sizeof out, &lost) == 3 && memcmp(out, "m0", 3) == 0);
    for (int i = 4; i < 40; i++) { char m[16]; snprintf(m, sizeof m, "m%d", i); ring_write(&r, m, (uint32_t)strlen(m) + 1); }
    invariants(&r);
    assert(ring_read(&r, &seq, out, sizeof out, &lost) > 0);
    assert(seq - 1 == r.tail_seq && lost == r.tail_seq - 1);  // skipped straight to oldest
    assert(ring_write(&r, out, 65) == -EMSGSIZE);
    assert(ring_write(&r, out, 64) >= 0 && r.tail_seq == r.head_seq - 1);   // fills it
    ring_destroy(&r);

    // Randomized: every record read matches what was written with that seq.
    assert(ring_init(&r, 1024, 32) == 0);
    static uint8_t hist[20000][200];
    static uint32_t hlen[20000];
    srand(3);
    seq = 0; lost = 0;
    uint64_t got = 0;
    for (int i = 0; i < 20000; i++) {
        hlen[i] = (uint32_t)(rand() % 200);
        for (uint32_t k = 0; k < hlen[i]; k++) hist[i][k] = (uint8_t)rand();
        assert(ring_write(&r, hist[i], hlen[i]) == i);
        invariants(&r);
        assert(r.tail_seq < r.head_seq);         // the newest record always survives
        while (rand() % 3 == 0) {
            uint64_t want = seq < r.tail_seq ? r.tail_seq : seq;
            int n = ring_read(&r, &seq, out, sizeof out, &lost);
            if (n == -EAGAIN) break;
            assert(n == (int)hlen[want] && memcmp(out, hist[want], (size_t)n) == 0);
            got++;
        }
    }
    while (ring_read(&r, &seq, out, sizeof out, &lost) != -EAGAIN) got++;
    assert(got + lost == 20000);
    ring_destroy(&r);

    // Throughput: 1M writes, O(1) amortized each.
    assert(ring_init(&r, 1 << 16, 1024) == 0);
    clock_t t0 = clock();
    for (int i = 0; i < 1000000; i++) ring_write(&r, &i, sizeof i);
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    assert(secs < 2.0 && r.head_seq == 1000000);
    ring_destroy(&r);

    // Concurrent writers and readers.
    assert(ring_init(&shared, 4096, 256) == 0);
    pthread_t w[NW], rd[2];
    for (int i = 0; i < 2; i++) pthread_create(&rd[i], NULL, reader, NULL);
    for (int i = 0; i < NW; i++) pthread_create(&w[i], NULL, writer, (void *)(uintptr_t)i);
    for (int i = 0; i < NW; i++) pthread_join(w[i], NULL);
    for (int i = 0; i < 2; i++) pthread_join(rd[i], NULL);
    ring_destroy(&shared);
    printf("log_ring: ok (1M writes in %.3fs)\n", secs);
    return 0;
}
```

**Follow-ups.**

- *Make writers lock-free.* In two sentences: a writer reserves space by moving the head with a compare-and-swap, writes the record, then commits it by changing its descriptor's state; readers ignore descriptors that aren't committed. It matters because `printk` must work from an NMI (an interrupt that can't be masked), where taking a lock the interrupted code holds would deadlock.
- *A slow reader must not block writers.* The design guarantees it: readers never hold anything writers wait on, except the short lock.
- *Survive a reboot.* Put the buffer in a reserved RAM region and add a header a later boot can validate. That's what ramoops/pstore does (Chapter 5).
- *Interview line as a VMM engineer:* "a guest-console log buffer that keeps the last N KB for a crash report is exactly this ring."

## 16.5 Dependency version check

**Prompt, as reported.** You're given version strings such as `103.003.02` and an expensive API `is_supported(version)`. Find the earliest version that supports a feature, with as few calls as possible. Part 1 says that once a version supports the feature, every later one does too. Part 2's tests break that assumption: support can turn off again between versions. That follow-up reportedly takes most of the interview ([1point3acres](https://www.1point3acres.com/interview/post/7100047), [Linkjob](https://www.linkjob.ai/interview-questions/openai-coding-interview/)).

**The OS idea.** An updater or package manager must decide which versions of a component work together, and each probe ("does this version support X?") can be expensive: a build, a boot, a test run. With a predicate that flips once from false to true across ordered versions, binary search finds the flip in O(log n) probes. That's also how `git bisect` finds the commit that introduced a kernel regression.

**Key idea.**

- **Parse properly.** Compare numerically, part by part, so `1.10.0 > 1.9.9` and `003 == 3`. Treat missing parts as zero. Reject malformed input loudly. Sort the input yourself, because nobody said it's sorted.
- **Part 1:** support looks like false … false, true … true across the sorted list, so one binary search for the first `true` takes O(log n) calls.
- **Part 2:** ask which assumption still holds. The usual answer is "monotonic **within** a major version". Then call the API once on each group's newest version, in order. If it's unsupported, the whole group is; skip it. The first group whose newest version is supported contains the answer: binary-search inside it.

![Figure 16.6: one call per major group, then binary search](../figures/fig-16-6-version-search.svg)

*Figure 16.6: two calls rule out majors 101 and 102, one call finds the right group, and three more find the first supported version. Later groups are never called.*

**Complexity.** Part 1: O(log n) calls. Part 2: O(G + log n) calls, where G is the number of groups checked, plus O(n log n) to sort. If support can flip anywhere, no algorithm beats checking every version; say so.

File: [`code/cpp/version_check.cpp`](../code/cpp/version_check.cpp)

```cpp
// Dependency version check: find the earliest version that supports a feature,
// using as few calls to an expensive is_supported(version) API as possible.
// Part 1: support is monotonic (once on, it stays on) -> one binary search.
// Part 2: support can turn off again between major versions, but is monotonic
//         within a major -> binary search inside each major group.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

struct Version {
    std::vector<long> parts;                    // "103.003.02" -> {103, 3, 2}
    std::string text;

    static Version parse(const std::string& s) {
        Version v{{}, s};
        size_t i = 0;
        while (true) {
            size_t j = s.find('.', i);
            std::string p = s.substr(i, j == std::string::npos ? std::string::npos : j - i);
            if (p.empty() || p.find_first_not_of("0123456789") != std::string::npos || p.size() > 18)
                throw std::invalid_argument("bad version: " + s);
            v.parts.push_back(std::stol(p));    // numeric: "10" > "9", "003" == "3"
            if (j == std::string::npos) break;
            i = j + 1;
        }
        return v;
    }
    // Missing trailing parts count as 0, so "1.2" == "1.2.0".
    friend bool operator<(const Version& a, const Version& b) {
        size_t n = std::max(a.parts.size(), b.parts.size());
        for (size_t i = 0; i < n; i++) {
            long x = i < a.parts.size() ? a.parts[i] : 0, y = i < b.parts.size() ? b.parts[i] : 0;
            if (x != y) return x < y;
        }
        return false;
    }
};

using Oracle = std::function<bool(const std::string&)>;

std::vector<Version> sorted_versions(const std::vector<std::string>& in) {
    std::vector<Version> v;
    for (auto& s : in) v.push_back(Version::parse(s));
    std::sort(v.begin(), v.end());              // don't trust input order
    return v;
}

// First index in [lo, hi) where ok() is true, assuming false...false true...true.
static size_t first_true(size_t lo, size_t hi, const std::function<bool(size_t)>& ok) {
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ok(mid)) hi = mid; else lo = mid + 1;
    }
    return lo;
}

// Part 1. O(log n) oracle calls, O(n log n) to sort.
std::optional<std::string> earliest_monotonic(const std::vector<std::string>& in, const Oracle& sup) {
    auto v = sorted_versions(in);
    size_t i = first_true(0, v.size(), [&](size_t k) { return sup(v[k].text); });
    if (i == v.size()) return std::nullopt;
    return v[i].text;
}

// Part 2. For each major group in order: if its newest version is unsupported, the
// whole group is (monotonic inside a group), so skip it with one call; otherwise
// binary search inside it. At most G + log n calls: the loop returns at the first supported group.
std::optional<std::string> earliest_per_major(const std::vector<std::string>& in, const Oracle& sup) {
    auto v = sorted_versions(in);
    for (size_t g = 0; g < v.size();) {
        size_t end = g;
        while (end < v.size() && v[end].parts[0] == v[g].parts[0]) end++;
        if (sup(v[end - 1].text)) {
            size_t i = first_true(g, end - 1, [&](size_t k) { return sup(v[k].text); });
            return v[i].text;
        }
        g = end;
    }
    return std::nullopt;
}

int main() {
    // Parsing and comparison are numeric, not string order.
    assert(Version::parse("1.9.9") < Version::parse("1.10.0"));
    assert(Version::parse("103.003.02") < Version::parse("103.003.03"));
    assert(!(Version::parse("1.2") < Version::parse("1.2.0")) && !(Version::parse("1.2.0") < Version::parse("1.2")));
    bool threw = false;
    try { Version::parse("1..2"); } catch (const std::invalid_argument&) { threw = true; }
    assert(threw);

    // Part 1 on the reported example, given out of order.
    int calls = 0;
    std::vector<std::string> ex = {"203.003.02", "103.003.02", "103.003.03"};
    auto sup1 = [&](const std::string& s) { calls++; return !(Version::parse(s) < Version::parse("103.003.03")); };
    assert(*earliest_monotonic(ex, sup1) == "103.003.03");
    assert(!earliest_monotonic(ex, [](const std::string&) { return false; }));
    assert(!earliest_monotonic({}, sup1));

    // Part 2: the newest 103 version is unsupported, so under "monotonic within a
    // major" no 103 version is; one call skips the group and we search 203.
    std::vector<std::string> ex2 = {"103.003.01", "103.003.02", "103.003.03", "203.000.01", "203.003.02"};
    auto sup2 = [](const std::string& s) { return s == "203.000.01" || s == "203.003.02"; };
    assert(*earliest_per_major(ex2, sup2) == "203.000.01");

    // Randomized check against a linear scan, and a bound on oracle calls.
    std::mt19937 rng(5);
    for (int trial = 0; trial < 2000; trial++) {
        int majors = 1 + (int)(rng() % 6);
        std::vector<std::string> vs;
        std::vector<int> start(majors);         // index inside the group where support begins
        std::vector<int> size(majors);
        for (int m = 0; m < majors; m++) {
            size[m] = 1 + (int)(rng() % 40);
            start[m] = (int)(rng() % (size[m] + 1));       // == size -> none in this group
            for (int k = 0; k < size[m]; k++) vs.push_back(std::to_string(m + 1) + "." + std::to_string(k / 10) + "." + std::to_string(k % 10));
        }
        std::shuffle(vs.begin(), vs.end(), rng);
        auto sup = [&](const std::string& s) {
            calls++;
            Version v = Version::parse(s);
            int m = (int)v.parts[0] - 1, k = (int)(v.parts[1] * 10 + v.parts[2]);
            return k >= start[m];
        };
        std::optional<std::string> want;         // linear reference
        for (auto& v : sorted_versions(vs)) if (sup(v.text)) { want = v.text; break; }
        calls = 0;
        auto got = earliest_per_major(vs, sup);
        assert(got == want);
        int bound = majors + 7;                  // one probe per group + log2(40) < 6 inside one
        assert(calls <= bound);
        if (majors == 1) {                       // monotonic case: Part 1 must agree
            calls = 0;
            assert(earliest_monotonic(vs, sup) == want);
            assert(calls <= 7);
        }
    }

    // Scale: 200k versions, monotonic support -> about 18 calls (log2 200k).
    std::vector<std::string> big;
    for (int i = 0; i < 200000; i++) big.push_back("1." + std::to_string(i / 1000) + "." + std::to_string(i % 1000));
    calls = 0;
    auto r = earliest_monotonic(big, [&](const std::string& s) { calls++; return !(Version::parse(s) < Version::parse("1.177.123")); });
    assert(*r == "1.177.123" && calls <= 18);
    std::printf("version_check: ok (200k versions, %d oracle calls)\n", calls);
}
```

**The other version of this question.** Some reports describe a constraint solver: given packages with version ranges, pick versions that satisfy every constraint, or explain the conflict. Outline it: parse ranges into intervals, then a backtracking search that tries the newest version first and prunes as soon as an interval becomes empty. General dependency resolution is NP-complete, which is why real resolvers (pip, cargo) use heuristics and backtracking with good error messages rather than promising speed.

## Self-test

1. What are the three steps of every range operation in the address-space map?
   <details><summary>Answer</summary>Split at <code>start</code>, split at <code>end</code>, act on the whole ranges in between (then merge equal neighbours).</details>
2. `mprotect` covers a hole in the middle. What does Linux do, and what did this version do?
   <details><summary>Answer</summary>Linux changes the VMAs before the hole and then returns <code>-ENOMEM</code>. This version checks first and changes nothing. Either is defensible; say which you built.</details>
3. Why must `fd_get` take its reference while holding the table lock?
   <details><summary>Answer</summary>Otherwise a racing <code>close</code> could drop the last reference and free the file between the lookup and the increment: a use-after-free.</details>
4. Why does `close` drop the reference after unlocking?
   <details><summary>Answer</summary>Releasing the file can be slow or sleep; never do that under a lock. The kernel even defers the final release to <code>task_work</code>.</details>
5. Why does the log need a CRC and not just a length?
   <details><summary>Answer</summary>A crash can leave a correct length followed by stale or zeroed blocks. Only a checksum proves the bytes are the ones written.</details>
6. In compaction, what goes wrong if you skip `fsync(db.tmp)` before `rename`?
   <details><summary>Answer</summary>The rename can reach the disk before the data, leaving a valid name for an empty or partial file after a crash.</details>
7. Why does the log ring never let a record straddle the end of the buffer?
   <details><summary>Answer</summary>So a reader (and writer) always copies one contiguous block. The price is a few wasted bytes at the end.</details>
8. A reader's next sequence number is 4 and `tail_seq` is 6. What happens?
   <details><summary>Answer</summary>It adds 2 to its lost count and resumes at seq 6, the oldest record still in the buffer. <code>/dev/kmsg</code> reports this case as <code>EPIPE</code>.</details>
9. In the version check, Part 2, why is one call per major group enough to skip it?
   <details><summary>Answer</summary>Support is monotonic within a group, so if the newest version is unsupported, every earlier one in the group is too.</details>
10. Without naming any Linux structure: what does the OS check in a process's address-space map on every page fault?
    <details><summary>Answer</summary>Whether the faulting address lies inside a mapped range, and whether that range's permissions allow the access (read, write or execute). No range, or the wrong permission, means the process gets a segmentation fault.</details>
11. Why does an OS's own log overwrite old records instead of blocking the writer?
    <details><summary>Answer</summary>Writers include interrupt handlers and code holding locks, which can't wait for a slow reader. Losing old records is the lesser harm, as long as a reader is told how many it lost.</details>
