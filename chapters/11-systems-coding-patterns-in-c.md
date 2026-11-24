# Chapter 11: Systems coding patterns in C

A kernel team's coding round rewards C fluency: clear ownership, correct locking, and tests. These six programs are the patterns most likely to appear in some form. Each one is a complete file that compiles with `-Wall -Wextra` and passes its own tests under AddressSanitizer or ThreadSanitizer.

How to run the round:

1. Restate the problem and ask about sizes, threads and failure behaviour before writing code.
2. Say the invariants out loud: who owns each allocation, what each lock protects, which thread writes each field.
3. Get a simple correct version working first. Interviewers add requirements after that.
4. Handle allocation failure and bad arguments. Kernel reviewers look for this first.
5. Write three or four tests before you say you're done, including the empty and full cases.
6. Close with complexity and what you'd change for production.

## 11.1 Lock-free single-producer, single-consumer ring

The idea: each index has exactly one writer. The producer writes a slot and then publishes `head` with a release store. The consumer reads `head` with an acquire load, so it never sees an index before the slot it covers (section 2.5).

File: [`code/c/spsc_ring.c`](../code/c/spsc_ring.c)

```c
/* Lock-free single-producer / single-consumer ring buffer (C11 atomics). */
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define RING_SIZE 1024u                 /* must be a power of two */
#define RING_MASK (RING_SIZE - 1)

struct spsc_ring {
	_Alignas(64) atomic_uint head;  /* next slot to write; producer only */
	_Alignas(64) atomic_uint tail;  /* next slot to read; consumer only */
	_Alignas(64) uint64_t buf[RING_SIZE];
};

static bool ring_push(struct spsc_ring *r, uint64_t v)
{
	unsigned head = atomic_load_explicit(&r->head, memory_order_relaxed);
	unsigned tail = atomic_load_explicit(&r->tail, memory_order_acquire);

	if (head - tail == RING_SIZE)
		return false;                           /* full */
	r->buf[head & RING_MASK] = v;
	/* release: the slot write above is visible before the new head is */
	atomic_store_explicit(&r->head, head + 1, memory_order_release);
	return true;
}

static bool ring_pop(struct spsc_ring *r, uint64_t *v)
{
	unsigned tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
	unsigned head = atomic_load_explicit(&r->head, memory_order_acquire);

	if (head == tail)
		return false;                           /* empty */
	*v = r->buf[tail & RING_MASK];
	atomic_store_explicit(&r->tail, tail + 1, memory_order_release);
	return true;
}

/* ---- test ---- */
#define N 2000000ull
static struct spsc_ring ring;

static void *producer(void *arg)
{
	(void)arg;
	for (uint64_t i = 0; i < N; )
		if (ring_push(&ring, i))
			i++;
	return NULL;
}

int main(void)
{
	pthread_t t;
	uint64_t v, expect = 0;

	pthread_create(&t, NULL, producer, NULL);
	while (expect < N) {
		if (!ring_pop(&ring, &v))
			continue;
		if (v != expect) {
			printf("FAIL: got %llu want %llu\n",
			       (unsigned long long)v, (unsigned long long)expect);
			return 1;
		}
		expect++;
	}
	pthread_join(t, NULL);
	printf("spsc ok: %llu items in order\n", (unsigned long long)N);
	return 0;
}
```

Points to make:

- Indices run freely and wrap as unsigned integers. `head - tail` is the fill level, so full and empty are distinct without wasting a slot.
- `head` and `tail` sit on separate cache lines. Otherwise each side's writes would invalidate the other's cache line (false sharing).
- Each side loads its own index relaxed, because nobody else writes it.

Likely follow-ups: make it blocking (add a condition variable or futex, used only when empty or full); allow several producers (a lock on the producer side, or per-slot sequence numbers); batch several items per publish.

## 11.2 O(1) LRU cache with an intrusive list

A hash table finds the entry. A doubly linked list orders entries by recency. The list node lives inside the entry ("intrusive"), so moving an entry is pointer surgery with no allocation and no second lookup. This is the kernel's `list_head` idiom.

File: [`code/c/lru_cache.c`](../code/c/lru_cache.c)

```c
/* O(1) LRU cache: intrusive doubly linked list + chained hash table. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct list_head { struct list_head *prev, *next; };

#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))

static void list_init(struct list_head *h) { h->prev = h->next = h; }

static void list_del(struct list_head *n)
{
	n->prev->next = n->next;
	n->next->prev = n->prev;
}

static void list_add(struct list_head *n, struct list_head *head)
{
	n->next = head->next;
	n->prev = head;
	head->next->prev = n;
	head->next = n;
}

struct entry {
	uint64_t key, val;
	struct entry *hnext;            /* hash chain */
	struct list_head lru;           /* most recent at the list head */
};

struct lru {
	size_t cap, len, nbuckets;
	struct entry **buckets;
	struct list_head head;
};

static size_t bucket_of(const struct lru *c, uint64_t key)
{
	return (key * 0x9E3779B97F4A7C15ull) >> 32 & (c->nbuckets - 1);
}

static struct lru *lru_create(size_t cap)
{
	struct lru *c = calloc(1, sizeof(*c));

	if (!c)
		return NULL;
	c->cap = cap;
	c->nbuckets = 16;
	while (c->nbuckets < cap * 2)
		c->nbuckets <<= 1;
	c->buckets = calloc(c->nbuckets, sizeof(*c->buckets));
	if (!c->buckets) {
		free(c);
		return NULL;
	}
	list_init(&c->head);
	return c;
}

static struct entry *lookup(struct lru *c, uint64_t key)
{
	struct entry *e = c->buckets[bucket_of(c, key)];

	while (e && e->key != key)
		e = e->hnext;
	return e;
}

static void unhash(struct lru *c, struct entry *victim)
{
	struct entry **pp = &c->buckets[bucket_of(c, victim->key)];

	while (*pp != victim)
		pp = &(*pp)->hnext;
	*pp = victim->hnext;
}

static int lru_get(struct lru *c, uint64_t key, uint64_t *val)
{
	struct entry *e = lookup(c, key);

	if (!e)
		return -1;
	list_del(&e->lru);              /* touch: move to the front */
	list_add(&e->lru, &c->head);
	*val = e->val;
	return 0;
}

static int lru_put(struct lru *c, uint64_t key, uint64_t val)
{
	struct entry *e = lookup(c, key);
	size_t b;

	if (e) {                        /* update in place and touch */
		e->val = val;
		list_del(&e->lru);
		list_add(&e->lru, &c->head);
		return 0;
	}
	if (c->len == c->cap) {         /* evict the tail: least recent */
		e = container_of(c->head.prev, struct entry, lru);
		list_del(&e->lru);
		unhash(c, e);
		c->len--;
	} else {
		e = malloc(sizeof(*e));
		if (!e)
			return -1;
	}
	e->key = key;
	e->val = val;
	b = bucket_of(c, key);
	e->hnext = c->buckets[b];
	c->buckets[b] = e;
	list_add(&e->lru, &c->head);
	c->len++;
	return 0;
}

int main(void)
{
	struct lru *c = lru_create(2);
	uint64_t v;

	lru_put(c, 1, 10);
	lru_put(c, 2, 20);
	assert(lru_get(c, 1, &v) == 0 && v == 10);   /* 1 is now most recent */
	lru_put(c, 3, 30);                           /* evicts 2 */
	assert(lru_get(c, 2, &v) == -1);
	assert(lru_get(c, 3, &v) == 0 && v == 30);
	lru_put(c, 1, 11);                           /* update */
	lru_put(c, 4, 40);                           /* evicts 3 */
	assert(lru_get(c, 3, &v) == -1);
	assert(lru_get(c, 1, &v) == 0 && v == 11);
	assert(c->len == 2);
	for (uint64_t i = 0; i < 100000; i++)        /* churn */
		lru_put(c, i, i);
	assert(lru_get(c, 99999, &v) == 0 && v == 99999);
	assert(lru_get(c, 99998, &v) == 0 && lru_get(c, 99997, &v) == -1);
	puts("lru ok");
	return 0;
}
```

Points to make:

- Eviction reuses the victim's memory for the new entry, so a full cache never allocates.
- `container_of` turns a pointer to the embedded list node back into the entry.
- A destroy function is left out for space. Say so, and say it would walk the list and free each entry.

Likely follow-ups: thread safety (one mutex first, then shard by hash); expiry (store a deadline, check it on `get`, and evict lazily); LFU (keep a list per frequency count and track the minimum frequency).

## 11.3 Buddy page allocator

Memory is managed in blocks of 2^order pages. A block of order *k* at page frame *p* has exactly one buddy, at `p ^ (1 << k)`. Allocation splits larger blocks; free merges with the buddy whenever the buddy is free and the same size.

File: [`code/c/buddy_alloc.c`](../code/c/buddy_alloc.c)

```c
/* Buddy page allocator over 2^MAX_ORDER pages, with coalescing on free. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define MAX_ORDER 10
#define NPAGES (1u << MAX_ORDER)

struct page {
	struct page *prev, *next;       /* free-list links */
	int order;                      /* valid only while free */
	bool free;
};

static struct page pages[NPAGES];
static struct page free_list[MAX_ORDER + 1];    /* list heads */

static void fl_add(struct page *p, int order)
{
	struct page *h = &free_list[order];

	p->order = order;
	p->free = true;
	p->next = h->next;
	p->prev = h;
	h->next->prev = p;
	h->next = p;
}

static void fl_del(struct page *p)
{
	p->prev->next = p->next;
	p->next->prev = p->prev;
	p->free = false;
}

static void buddy_init(void)
{
	for (int o = 0; o <= MAX_ORDER; o++)
		free_list[o].prev = free_list[o].next = &free_list[o];
	fl_add(&pages[0], MAX_ORDER);
}

/* Returns the first page frame number of a 2^order block, or -1. */
static long buddy_alloc(int order)
{
	int o = order;
	struct page *p;

	while (o <= MAX_ORDER && free_list[o].next == &free_list[o])
		o++;                    /* smallest order with a free block */
	if (o > MAX_ORDER)
		return -1;
	p = free_list[o].next;
	fl_del(p);
	while (o > order) {             /* split: give back the upper half */
		o--;
		fl_add(p + (1u << o), o);
	}
	return p - pages;
}

static void buddy_free(long pfn, int order)
{
	while (order < MAX_ORDER) {
		long buddy = pfn ^ (1L << order);

		if (!pages[buddy].free || pages[buddy].order != order)
			break;          /* buddy busy or split: stop merging */
		fl_del(&pages[buddy]);
		pfn &= ~(1L << order);  /* merged block starts at the lower one */
		order++;
	}
	fl_add(&pages[pfn], order);
}

int main(void)
{
	long pfn[NPAGES];

	buddy_init();
	long a = buddy_alloc(0), b = buddy_alloc(0), c = buddy_alloc(3);
	assert(a == 0 && b == 1 && c == 8);
	buddy_free(a, 0);
	buddy_free(c, 3);
	buddy_free(b, 0);
	assert(free_list[MAX_ORDER].next == &pages[0]);  /* fully merged */

	for (unsigned i = 0; i < NPAGES; i++)
		assert((pfn[i] = buddy_alloc(0)) >= 0);
	assert(buddy_alloc(0) == -1);                    /* exhausted */
	srand(1);
	for (unsigned i = NPAGES - 1; i > 0; i--) {      /* shuffle */
		unsigned j = rand() % (i + 1);
		long t = pfn[i]; pfn[i] = pfn[j]; pfn[j] = t;
	}
	for (unsigned i = 0; i < NPAGES; i++)
		buddy_free(pfn[i], 0);
	assert(free_list[MAX_ORDER].next == &pages[0] && pages[0].free);
	assert(buddy_alloc(MAX_ORDER) == 0);
	puts("buddy ok");
	return 0;
}
```

Points to make:

- Allocation and free are O(MAX\_ORDER).
- The `order` check on the buddy matters. A buddy that's free but was split into smaller blocks must not be merged.
- The caller passes the order to `buddy_free()`. The kernel does the same for `free_pages()`.

Likely follow-ups: report fragmentation (free blocks per order, as `/proc/buddyinfo` does); add a per-CPU cache of order-0 pages; make it thread-safe.

## 11.4 Token-bucket rate limiter

A bucket holds up to `burst` tokens and refills at `rate` tokens per second. A request spends tokens or is refused. Integer math avoids drift, and passing the time in makes it testable.

File: [`code/c/token_bucket.c`](../code/c/token_bucket.c)

```c
/* Token-bucket rate limiter with integer math and an injectable clock. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define NSEC_PER_SEC 1000000000ull

struct tbucket {
	uint64_t rate;          /* tokens added per second */
	uint64_t burst;         /* bucket capacity */
	uint64_t tokens;
	uint64_t last_ns;       /* time the token count was last brought up to date */
	uint64_t full_ns;       /* time to refill from empty */
};

static void tb_init(struct tbucket *b, uint64_t rate, uint64_t burst,
		    uint64_t now_ns)
{
	b->rate = rate;
	b->burst = burst;
	b->tokens = burst;
	b->last_ns = now_ns;
	b->full_ns = burst * NSEC_PER_SEC / rate + 1;
}

static bool tb_allow(struct tbucket *b, uint64_t now_ns, uint64_t cost)
{
	uint64_t elapsed = now_ns - b->last_ns;

	if (elapsed >= b->full_ns) {            /* long idle: no overflow below */
		b->tokens = b->burst;
		b->last_ns = now_ns;
	} else {
		uint64_t add = elapsed * b->rate / NSEC_PER_SEC;

		if (add) {
			b->tokens += add;
			if (b->tokens > b->burst)
				b->tokens = b->burst;
			/* advance only by the time that bought whole tokens */
			b->last_ns += add * NSEC_PER_SEC / b->rate;
		}
	}
	if (b->tokens < cost)
		return false;
	b->tokens -= cost;
	return true;
}

int main(void)
{
	struct tbucket b;
	uint64_t now = 5 * NSEC_PER_SEC;
	int ok = 0;

	tb_init(&b, 10, 5, now);                /* 10 tokens/s, burst of 5 */
	for (int i = 0; i < 8; i++)
		ok += tb_allow(&b, now, 1);
	assert(ok == 5);                        /* burst spent, rest denied */
	now += NSEC_PER_SEC / 10 - 1;
	assert(!tb_allow(&b, now, 1));          /* 1 ns short of one token */
	now += 1;
	assert(tb_allow(&b, now, 1));
	ok = 0;                                 /* 1 s in 1 ms steps: ~10 allowed */
	for (int i = 0; i < 1000; i++) {
		now += NSEC_PER_SEC / 1000;
		ok += tb_allow(&b, now, 1);
	}
	assert(ok == 10);
	now += 3600 * NSEC_PER_SEC;             /* long idle caps at burst */
	ok = 0;
	for (int i = 0; i < 8; i++)
		ok += tb_allow(&b, now, 1);
	assert(ok == 5);
	puts("token bucket ok");
	return 0;
}
```

Points to make:

- `last_ns` advances only by the time that produced whole tokens, so fractions of a token are never lost.
- The idle check keeps `elapsed * rate` from overflowing 64 bits.
- Use a monotonic clock. Wall-clock time can jump backwards.

Likely follow-ups: one bucket per client in a hash map with idle eviction; thread safety; a sliding-window limiter and how its accuracy and memory compare.

## 11.5 Bounded blocking queue

Reported for OpenAI embedded roles. It's the classic two-condition-variable monitor, plus a `close()` so consumers can shut down cleanly.

File: [`code/c/blocking_queue.c`](../code/c/blocking_queue.c)

```c
/* Bounded blocking queue: many producers, many consumers, with close(). */
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

struct bqueue {
	pthread_mutex_t lock;           /* protects every field below */
	pthread_cond_t not_empty, not_full;
	size_t cap, len, head;          /* head = index of the oldest item */
	bool closed;
	void **items;
};

static int bq_init(struct bqueue *q, size_t cap)
{
	q->items = calloc(cap, sizeof(*q->items));
	if (!q->items)
		return -1;
	q->cap = cap;
	q->len = q->head = 0;
	q->closed = false;
	pthread_mutex_init(&q->lock, NULL);
	pthread_cond_init(&q->not_empty, NULL);
	pthread_cond_init(&q->not_full, NULL);
	return 0;
}

/* Blocks while full. Returns false if the queue has been closed. */
static bool bq_push(struct bqueue *q, void *item)
{
	pthread_mutex_lock(&q->lock);
	while (q->len == q->cap && !q->closed)          /* while, never if */
		pthread_cond_wait(&q->not_full, &q->lock);
	if (q->closed) {
		pthread_mutex_unlock(&q->lock);
		return false;
	}
	q->items[(q->head + q->len) % q->cap] = item;
	q->len++;
	pthread_cond_signal(&q->not_empty);
	pthread_mutex_unlock(&q->lock);
	return true;
}

/* Blocks while empty. Returns false once the queue is closed and drained. */
static bool bq_pop(struct bqueue *q, void **item)
{
	pthread_mutex_lock(&q->lock);
	while (q->len == 0 && !q->closed)
		pthread_cond_wait(&q->not_empty, &q->lock);
	if (q->len == 0) {                              /* closed and empty */
		pthread_mutex_unlock(&q->lock);
		return false;
	}
	*item = q->items[q->head];
	q->head = (q->head + 1) % q->cap;
	q->len--;
	pthread_cond_signal(&q->not_full);
	pthread_mutex_unlock(&q->lock);
	return true;
}

static void bq_close(struct bqueue *q)
{
	pthread_mutex_lock(&q->lock);
	q->closed = true;
	pthread_cond_broadcast(&q->not_empty);          /* wake every waiter */
	pthread_cond_broadcast(&q->not_full);
	pthread_mutex_unlock(&q->lock);
}

/* ---- test: 4 producers, 4 consumers, capacity 8 ---- */
#define NPROD 4
#define NCONS 4
#define PER   20000L

static struct bqueue q;

static void *producer(void *arg)
{
	(void)arg;
	for (long i = 1; i <= PER; i++)
		bq_push(&q, (void *)i);
	return NULL;
}

static void *consumer(void *arg)
{
	long sum = 0;
	void *v;

	(void)arg;
	while (bq_pop(&q, &v))
		sum += (long)v;
	return (void *)sum;
}

int main(void)
{
	pthread_t p[NPROD], c[NCONS];
	long total = 0;

	assert(bq_init(&q, 8) == 0);
	for (int i = 0; i < NCONS; i++)
		pthread_create(&c[i], NULL, consumer, NULL);
	for (int i = 0; i < NPROD; i++)
		pthread_create(&p[i], NULL, producer, NULL);
	for (int i = 0; i < NPROD; i++)
		pthread_join(p[i], NULL);
	bq_close(&q);                           /* consumers drain, then exit */
	for (int i = 0; i < NCONS; i++) {
		void *sum;

		pthread_join(c[i], &sum);
		total += (long)sum;
	}
	assert(total == NPROD * PER * (PER + 1) / 2);
	assert(!bq_push(&q, NULL));             /* closed: push refused */
	puts("bounded queue ok");
	return 0;
}
```

Points to make:

- **`while`, not `if`, around the wait.** A wakeup can be spurious, and another thread can take the item between the signal and this thread reacquiring the lock.
- **Two condition variables** so producers and consumers don't wake each other needlessly.
- **`signal` for normal operation, `broadcast` for close.** One new item can satisfy one consumer; a close must reach everyone.
- Close lets consumers drain what's left, which is the behaviour a pipeline shutdown wants.

Likely follow-ups: a timed pop (`pthread_cond_timedwait` against `CLOCK_MONOTONIC`); the kernel equivalent (`wait_event_interruptible()` and `wake_up()`); what changes for an interrupt-context producer (it can't block, so it drops or overwrites).

## 11.6 malloc and free

Also reported for embedded roles: "implement malloc and free, and explain how you handle fragmentation". This version keeps a header before each block, splits on allocation, and merges free neighbours.

File: [`code/c/heap_alloc.c`](../code/c/heap_alloc.c)

```c
/* First-fit allocator over a fixed arena: block headers, split, coalesce. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_SIZE 4096
#define ALIGN      16

struct hdr {
	uint32_t size;          /* payload bytes, a multiple of ALIGN */
	uint32_t used;
	uint64_t pad;           /* header is 16 bytes, so payloads stay aligned */
};

static unsigned char *arena;

static struct hdr *first_block(void) { return (struct hdr *)arena; }

static struct hdr *next_block(struct hdr *h)
{
	unsigned char *p = (unsigned char *)(h + 1) + h->size;

	return p < arena + ARENA_SIZE ? (struct hdr *)p : NULL;
}

static int heap_init(void)
{
	struct hdr *h;

	arena = malloc(ARENA_SIZE);             /* stand-in for memory from the OS */
	if (!arena)
		return -1;
	h = first_block();
	h->size = ARENA_SIZE - sizeof(*h);
	h->used = 0;
	return 0;
}

static void *heap_alloc(size_t n)
{
	if (n == 0 || n > ARENA_SIZE)
		return NULL;
	n = (n + ALIGN - 1) & ~(size_t)(ALIGN - 1);     /* round up */

	for (struct hdr *h = first_block(); h; h = next_block(h)) {
		if (h->used || h->size < n)
			continue;
		if (h->size >= n + sizeof(*h) + ALIGN) {
			/* Split: the remainder becomes a new free block. */
			struct hdr *rest = (struct hdr *)((unsigned char *)(h + 1) + n);

			rest->size = h->size - n - sizeof(*h);
			rest->used = 0;
			h->size = n;
		}
		h->used = 1;
		return h + 1;
	}
	return NULL;                                    /* out of memory */
}

static void heap_free(void *p)
{
	struct hdr *h;

	if (!p)
		return;
	h = (struct hdr *)p - 1;
	assert(h->used);                                /* catches a double free */
	h->used = 0;

	/* Merge every run of adjacent free blocks. */
	for (h = first_block(); h; h = next_block(h)) {
		struct hdr *n;

		while (!h->used && (n = next_block(h)) && !n->used)
			h->size += sizeof(*n) + n->size;
	}
}

int main(void)
{
	assert(heap_init() == 0);

	char *a = heap_alloc(100), *b = heap_alloc(200), *c = heap_alloc(300);
	assert(a && b && c);
	assert((uintptr_t)a % ALIGN == 0 && (uintptr_t)b % ALIGN == 0);
	memset(a, 1, 100); memset(b, 2, 200); memset(c, 3, 300);
	assert(a[99] == 1 && b[0] == 2 && b[199] == 2 && c[0] == 3);

	heap_free(b);                           /* hole between a and c */
	char *d = heap_alloc(150);              /* first fit reuses the hole */
	assert(d == b);
	assert(heap_alloc(ARENA_SIZE) == NULL); /* too big */

	heap_free(a); heap_free(d); heap_free(c);
	/* Everything merged back: one block spanning the arena. */
	assert(first_block()->size == ARENA_SIZE - sizeof(struct hdr));
	assert(heap_alloc(ARENA_SIZE - sizeof(struct hdr)) != NULL);
	puts("heap ok");
	return 0;
}
```

Points to make:

- **Internal fragmentation** is space wasted inside a block (rounding, headers). **External fragmentation** is free space split into pieces too small to use. Splitting and merging fight the second kind.
- This `free` scans the whole arena to merge. A real allocator adds a footer (a "boundary tag") to each block so it can find the previous block and merge in O(1).
- First fit is simple and fast. Best fit wastes less but searches more. Segregated free lists, one per size class, make both allocation and free close to O(1).

Likely follow-ups: thread safety and per-thread caches; how the kernel's slab allocator differs (fixed-size objects per cache, so no external fragmentation within a cache); detecting overflows with red zones.

## 11.7 Summary

| Structure | Operation cost | The idea to remember |
| --- | --- | --- |
| SPSC ring | O(1), no locks | One writer per index; release then acquire |
| LRU cache | O(1) average | Hash for lookup, intrusive list for order |
| Buddy allocator | O(log n) | Buddy is `pfn ^ (1 << order)`; merge only equal-size free buddies |
| Token bucket | O(1) | Refill lazily from elapsed time; keep the remainder |
| Blocking queue | O(1) plus waiting | Re-check the condition in a `while` loop under the lock |
| First-fit heap | O(blocks) | Split on allocate, merge on free |
