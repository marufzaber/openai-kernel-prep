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
