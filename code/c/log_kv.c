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
