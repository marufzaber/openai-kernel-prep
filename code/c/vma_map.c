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
