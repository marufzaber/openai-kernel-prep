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
