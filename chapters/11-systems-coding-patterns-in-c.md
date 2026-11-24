# Chapter 11: Systems coding patterns in C

> **Why it matters:** a kernel team's coding round rewards C fluency: clear ownership, correct locking, and tests. These five programs are the shapes most likely to appear, either as the whole question or inside a bigger one. The blocking queue and malloc are reported for OpenAI embedded roles.

## At a glance

**The problems, and the one idea to remember for each:**

- **SPSC ring (11.1):** each index has exactly one writer. The producer writes the slot, then publishes `head` with a **release** store. The consumer reads `head` with an **acquire** load, so it never sees an index before the data it covers. Free-running counters make `head - tail` the fill level.
- **LRU cache (11.2):** a hash table finds the entry; a doubly linked list orders entries by recency. The list node lives *inside* the entry, so "touch" and "evict" are pointer surgery: O(1), no allocation.
- **Buddy allocator (11.3):** blocks are 2^order pages. The buddy of block `pfn` at order `k` is `pfn ^ (1 << k)`. Allocation splits bigger blocks; free merges with the buddy while the buddy is free *and the same order*.
- **Bounded blocking queue (11.5):** one mutex, two condition variables (`not_empty`, `not_full`), and a `while` loop around every wait. `close()` broadcasts, and consumers drain what's left before they stop.
- **malloc and free (11.6):** a header before each block holds its size and a used bit. Allocation is first fit plus a split; free merges adjacent free blocks. Know the difference between internal and external fragmentation.

**How to run the round** (OpenAI's coding rounds grow one problem through about four gates; passing roughly two is the bar, see Chapter 13):

1. Restate the problem. Ask about sizes, threads and what happens on failure.
2. Say the invariants out loud: who owns each allocation, what each lock protects, which thread writes each field.
3. Get a simple correct version running first. The next gate builds on it.
4. Handle allocation failure and bad arguments. Kernel reviewers look for these first.
5. Write the empty, full and one-element tests before you say "done".
6. Close with the complexity and what you'd change for production.

## 11.1 Lock-free single-producer, single-consumer ring

**Prompt and gates.** A fixed-size queue between exactly two threads, with no locks. Likely gates: (1) `push` and `pop` that report full or empty; (2) correct across two threads; (3) block instead of spinning when empty or full; (4) several producers.

**Key idea.** A **ring buffer** is an array used as a circle: when an index runs off the end, it wraps to slot 0. The producer owns `head` (the next slot to write) and the consumer owns `tail` (the next slot to read). Because each index has only one writer, no lock is needed. What *is* needed is ordering: the consumer must never see the new `head` before it can see the data in the slot.

- **`head` and `tail` run freely.** They are never reduced modulo the size. The slot is `counter & (SIZE - 1)`, which needs a power-of-two size. `head - tail` is the fill level, even after the counters wrap past `UINT_MAX`, so "full" (`== SIZE`) and "empty" (`== 0`) look different without wasting a slot.
- **They sit on separate cache lines.** Otherwise each side's writes would keep invalidating the other side's cache line (**false sharing**).

![Figure 11.1: SPSC ring with free-running head and tail](../figures/fig-11-1-spsc-ring.svg)

*Figure 11.1: the counters only grow; the slot is the counter masked by size − 1. Each counter has exactly one writer.*

**The ordering, step by step.** A **release store** makes every earlier write visible before the store itself. An **acquire load** makes every later read happen after the load. Paired on the same variable, they give "if you see my flag, you see my data" (section 2.5).

```mermaid
sequenceDiagram
    participant P as Producer
    participant R as Ring memory
    participant C as Consumer
    P->>R: buf[head & mask] = v (plain store)
    P->>R: store-release head = head + 1
    C->>R: load-acquire head (sees the new value)
    C->>R: read buf[tail & mask] (guaranteed to see v)
    C->>R: store-release tail = tail + 1
    P->>R: load-acquire tail (slot is free to reuse)
```

*Figure 11.2: release publishes the slot, acquire consumes it. The same pair on `tail` stops the producer from overwriting a slot the consumer is still reading.*

**Kernel names.** `smp_store_release()` and `smp_load_acquire()` (the kernel's release-store and acquire-load macros; the C11 `memory_order_release`/`acquire` equivalents). `kfifo` (the kernel's generic FIFO; with one reader and one writer it needs no lock, exactly like this ring).

**VMM bridge.** You already use this pattern. A virtio split virtqueue holds two such rings in guest memory: the driver produces into the *available* ring and the device produces into the *used* ring. Each side writes its entries, then a memory barrier, then bumps its `idx`. The KVM dirty ring (Chapter 4) is the same idea. In the interview, say: "it's the vring rule: fill the slot, barrier, then publish the index."

**Complexity.** `push` and `pop` are O(1), with no locks and no allocation. Memory is fixed: `SIZE` slots.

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

**Follow-ups.**

- *Make it blocking.* Add a condition variable or a futex, and use it only when the ring is empty or full, so the fast path stays lock-free.
- *Several producers.* Either a lock on the producer side, or per-slot sequence numbers so producers can claim slots with a compare-and-swap.
- *Batching.* Write several slots, then publish `head` once. One release store covers all of them.
- *Why is the own-index load relaxed?* Nobody else writes it, so there's nothing to synchronize with.

## 11.2 O(1) LRU cache with an intrusive list

**Prompt and gates.** `get(key)` and `put(key, value)` with a fixed capacity; when full, `put` evicts the **least recently used** entry. Likely gates: (1) both operations O(1); (2) thread safety; (3) expiry times; (4) LFU (evict the least *frequently* used).

**Key idea.** Two structures share the same entries:

1. A **hash table** maps key → entry, so lookup is O(1) on average.
2. A **doubly linked list** orders entries from most to least recent. `get` and `put` move the entry to the front. Eviction takes the entry at the back.

The list is **intrusive**: the `prev`/`next` node is a field *inside* the entry, not a separate allocation that points to it. Moving an entry is four pointer writes. To get from the node back to the entry, use `container_of()`, which subtracts the field's offset.

![Figure 11.3: LRU hash table plus intrusive recency list](../figures/fig-11-3-lru-hash-list.svg)

*Figure 11.3: each entry is reachable two ways. The hash chain answers "where is key k?", and the list answers "who is oldest?". The list is circular around a sentinel head, so the oldest is `head.prev`.*

**Kernel names.** `struct list_head` (the kernel's intrusive doubly linked list node; thousands of structs embed one). `container_of()` (the macro that turns a pointer to an embedded field back into a pointer to the containing struct).

**Edge cases that matter.** `lru_create(0)` is refused: with no room, the first `put` would "evict" the sentinel head itself and corrupt memory. A full cache reuses the victim's memory for the new entry, so it never allocates.

**Complexity.** `get` and `put` are O(1) average (O(n) worst case if every key hashes to one bucket). Memory is O(capacity); the bucket count is fixed at about twice the capacity.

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
	struct lru *c;

	if (cap == 0)                   /* eviction needs at least one entry */
		return NULL;
	c = calloc(1, sizeof(*c));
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

	assert(lru_create(0) == NULL);               /* capacity 0 is refused */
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

**Follow-ups.**

- *A destroy function* is left out for space. Say so, and say it walks the list and frees each entry.
- *Thread safety:* one mutex first. Then shard by hash, one lock and one LRU list per shard, so threads on different keys don't contend.
- *Expiry:* store a deadline in each entry, check it in `get`, and evict lazily.
- *LFU:* keep one list per use count plus the current minimum count. Touching an entry moves it to the next count's list; eviction takes from the minimum list. Still O(1).

## 11.3 Buddy page allocator

**Prompt and gates.** Manage a region of pages. Likely gates: (1) allocate and free blocks of 2^order pages; (2) merge freed blocks; (3) report fragmentation; (4) make it thread-safe.

**Key idea.** Memory is handed out in blocks of 1, 2, 4, … 2^MAX_ORDER pages, and every block starts at a multiple of its own size. The **order** of a block is log₂ of its size in pages. Each block has exactly one **buddy**: the other half of the block it was split from. Because blocks are aligned, the buddy's page frame number (**pfn**, the page's index in memory) is one bit flip away: `buddy = pfn ^ (1 << order)`.

1. **Allocate order k:** find the smallest free block of order ≥ k. While it's too big, split it in half, put the upper half on the free list one order down, and keep the lower half.
2. **Free order k:** look at the buddy. If it's free *and has the same order*, take it off its free list, merge (the merged block starts at the lower of the two), and repeat one order up. Stop when the buddy is busy or split.

```mermaid
flowchart TD
    A["order 4: pages 0–15<br/>(split)"] --> B["order 3: pages 0–7<br/>(split)"]
    A --> C["order 3: pages 8–15<br/>free"]
    B --> D["order 2: pages 0–3<br/>(split)"]
    B --> E["order 2: pages 4–7<br/>free"]
    D --> F["order 1: pages 0–1<br/>(split)"]
    D --> G["order 1: pages 2–3<br/>free"]
    F --> H["order 0: page 0<br/>ALLOCATED"]
    F --> I["order 0: page 1<br/>free"]
    classDef free fill:#cfe8cf,stroke:#333
    classDef used fill:#f4c7c3,stroke:#333
    classDef split fill:#eeeeee,stroke:#999
    class C,E,G,I free
    class H used
    class A,B,D,F split
```

*Figure 11.4: allocating one page from a free 16-page block leaves one free block at each smaller order. Freeing page 0 reverses it: page 1 is its order-0 buddy (0 ^ 1), pages 2–3 the order-1 buddy (0 ^ 2), and so on, back to one 16-page block.*

**Why the order check matters.** A buddy can be "free" but split: page 4's first page might head a free order-0 block while you're freeing an order-2 block at page 0. Merging those would create a block that overlaps allocated pages. So merge only when the buddy is free *and* its order equals yours.

**Kernel names.** `alloc_pages()` and `free_pages()` (the kernel's buddy-allocator entry points; both take the order, and the caller must pass the same order to free). `/proc/buddyinfo` (free-block counts per order: the quickest look at fragmentation). Nice to know: the largest block is order 10 by default, 4 MB with 4 KB pages.

**VMM bridge.** When you back guest RAM with 2 MB huge pages, each one is an order-9 block (2^9 × 4 KB) from this allocator. On a long-running host, memory gets fragmented and the order-9 lists run dry, so transparent huge pages quietly fall back to 4 KB pages and the guest pays in TLB misses. That's external fragmentation, seen from the VMM side.

**Complexity.** Allocation and free are O(MAX_ORDER), which is O(log n) in the number of pages. The bookkeeping is one small struct per page.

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

	if (order < 0 || order > MAX_ORDER)
		return -1;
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
	assert(buddy_alloc(-1) == -1 && buddy_alloc(MAX_ORDER + 1) == -1);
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

**Follow-ups.**

- *Fragmentation report:* count the free blocks per order, as `/proc/buddyinfo` does. Lots of order-0 and no order-4 blocks means a 64 KB allocation can fail with plenty of free memory.
- *Per-CPU cache:* keep a short list of free order-0 pages per CPU, so most single-page allocations skip the shared lock. The kernel does this.
- *Thread safety:* one spinlock around the free lists, which is what the kernel's per-zone lock does.
- *Double free:* this version trusts the caller, as `free_pages()` does. A debug build can check that the head page isn't already free.

## 11.5 Bounded blocking queue

**Prompt and gates.** A fixed-capacity queue shared by many producer and consumer threads. Likely gates: (1) `push` blocks while full and `pop` blocks while empty; (2) `close()` for a clean shutdown; (3) a timed `pop`; (4) a producer that isn't allowed to block (an interrupt).

**Key idea.** This is a **monitor**: one mutex protects every field, and threads sleep on **condition variables** until the state they need appears. A condition variable has no memory: `signal` wakes a waiter only if one is already waiting, so the waiter must always re-check the state under the lock.

- **`while`, not `if`, around the wait.** A wakeup can be spurious, and another thread can take the item between the signal and this thread getting the lock back.
- **Two condition variables** (`not_empty` for consumers, `not_full` for producers), so a push never wakes another producer.
- **`signal` for one item, `broadcast` for close.** One new item can satisfy one consumer; a close must reach everyone.
- **Close lets consumers drain.** `pop` returns "closed" only when the queue is closed *and* empty, which is what a pipeline shutdown wants. `push` after close fails.

```mermaid
sequenceDiagram
    participant P as Producer
    participant Q as Queue (mutex + 2 condvars)
    participant C as Consumer
    Note over Q: full: len == cap
    P->>Q: lock, len == cap, so wait(not_full)
    Note over P: sleeps, mutex released
    C->>Q: lock, take oldest, len--
    C->>Q: signal(not_full), unlock
    Q-->>P: wakes holding the mutex
    P->>Q: re-check: len < cap, so add item
    P->>Q: signal(not_empty), unlock
    Note over P,C: close(): set closed, broadcast both condvars
```

*Figure 11.5: a waiting thread gives up the mutex while it sleeps and holds it again when it wakes, so the re-check happens under the lock.*

**Kernel names.** `wait_event_interruptible()` (sleep until a condition is true; re-checks it after every wakeup, like the `while` loop) and `wake_up()` (wake the sleepers on a wait queue), the kernel's equivalents of `pthread_cond_wait` and `signal`.

**VMM bridge.** vCPU threads handing I/O requests to a pool of I/O threads is this queue. vhost does the same inside the kernel: its worker thread sleeps until a guest kick (an eventfd write) queues work for it.

**Complexity.** `push` and `pop` are O(1) plus waiting. Memory is `cap` pointers. Capacity 0 is refused, because every push would block forever.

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
	if (cap == 0)                                   /* push would block forever */
		return -1;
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

	assert(bq_init(&q, 0) == -1);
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

**Follow-ups.**

- *Timed pop:* `pthread_cond_timedwait()` against `CLOCK_MONOTONIC` (set with `pthread_condattr_setclock`), because wall-clock time can jump.
- *Interrupt-context producer:* it can't sleep, so it can't wait for space. It drops the item or overwrites the oldest, and counts what it lost.
- *Lost wakeup:* ask what happens if the producer signals *before* the consumer starts waiting. Nothing is lost, because the consumer checks `len` under the lock before it waits. Without the lock, it would sleep forever.

## 11.6 malloc and free

**Prompt and gates.** "Implement malloc and free, and explain how you handle fragmentation." Likely gates: (1) allocate from a fixed arena; (2) free and reuse; (3) merge free neighbours; (4) make free O(1) or thread-safe.

**Key idea.** Put a small **header** before every block, holding the payload size and a used bit. Blocks lie back to back, so the next block's header is at `header + sizeof(header) + size`: the arena is an implicit linked list.

1. **Allocate:** round the size up to 16 bytes (alignment), walk the blocks, and take the first free one that's big enough (**first fit**). If what's left over can hold a header plus 16 bytes, **split** it off as a new free block.
2. **Free:** mark the block free, then **coalesce**: merge every run of adjacent free blocks into one.

![Figure 11.6: first-fit heap with splitting and coalescing](../figures/fig-11-6-heap-coalesce.svg)

*Figure 11.6: freeing `b` leaves a hole that first fit reuses. Freeing `c` next to free space merges the blocks, and the merged headers become usable space.*

**The two kinds of fragmentation.**

- **Internal fragmentation:** wasted space *inside* blocks: rounding and headers.
- **External fragmentation:** enough free memory in total, but in pieces too small to use. Splitting and merging fight this one.

**Kernel names.** `kmalloc()` (the kernel's general allocator, built on slab caches of fixed-size objects). `kmem_cache_create()` (makes a slab cache for one object type; same-size objects mean no external fragmentation inside a cache).

**Complexity.** `heap_alloc` and `heap_free` are both O(number of blocks): allocation searches, and this `free` rescans the arena to merge. That's fine for an interview; say how to improve it:

- A **footer** copying the size at the end of each block (a "boundary tag") lets `free` find the *previous* block and merge in O(1).
- **Segregated free lists**, one per size class, make allocation close to O(1). Best fit wastes less space than first fit but searches more.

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

**Follow-ups.**

- *Thread safety:* a lock, then per-thread caches of small blocks (what glibc's tcache and jemalloc do).
- *Catching bugs:* the `assert(h->used)` catches a simple double free. **Red zones** (guard bytes around each block, checked on free) catch overflows; AddressSanitizer, and KASAN in the kernel, are built on the same idea.
- *Getting memory from the OS:* grow the arena with `mmap` (or `brk`), and serve very large requests with their own `mmap`.

## Self-test

1. Why can the SPSC ring tell full from empty without wasting a slot?
   <details><summary>Answer</summary>The counters run freely and are only masked when indexing. <code>head - tail</code> is the exact fill level (0 = empty, SIZE = full), and unsigned subtraction stays correct when the counters wrap.</details>
2. What goes wrong on arm64 if the producer stores `head` with a relaxed store?
   <details><summary>Answer</summary>The new <code>head</code> can become visible before the slot data, so the consumer reads a stale slot. Release on the store and acquire on the load fix it.</details>
3. In the LRU cache, why is the list intrusive, and how do you get from a list node to its entry?
   <details><summary>Answer</summary>So moving or evicting an entry is pointer surgery with no allocation and no second lookup. <code>container_of(node, struct entry, lru)</code> subtracts the field's offset.</details>
4. What is the buddy of the order-2 block at pfn 12?
   <details><summary>Answer</summary>12 ^ 4 = 8. Together they form the order-3 block at pfn 8.</details>
5. Why must `buddy_free` check the buddy's order, not just whether it's free?
   <details><summary>Answer</summary>A free buddy may have been split into smaller blocks, some of them allocated. Merging would hand out memory that's in use.</details>
6. Why `while` and not `if` around `pthread_cond_wait`?
   <details><summary>Answer</summary>Spurious wakeups, and another thread can take the item between the signal and this thread getting the mutex back. Re-check the condition every time.</details>
7. Why does `close()` broadcast while `push` only signals?
   <details><summary>Answer</summary>One item can satisfy only one consumer, but every waiter, on both condition variables, must learn about the close.</details>
8. Internal vs. external fragmentation: which do split and coalesce fight?
   <details><summary>Answer</summary>External: free space scattered in unusable pieces. Internal fragmentation is waste inside blocks from rounding and headers.</details>
9. How would you make `free` merge with the previous block in O(1)?
   <details><summary>Answer</summary>Add a footer (boundary tag) holding the block size at its end. The previous block's footer sits right before this header, so you can find its start and check whether it's free.</details>
