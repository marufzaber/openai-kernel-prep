# Chapter 11: Systems coding patterns in C

> **Why it matters:** a kernel team's coding round rewards C fluency: clear ownership of memory, correct locking, and tests. These five programs are the likeliest shapes, alone or inside a bigger question. The blocking queue and malloc are reported for OpenAI embedded roles ([Dataford](https://dataford.io/interview-guides/openai/embedded-engineer)).

## At a glance

A systems coding round usually asks you to build one small piece of infrastructure in C and then extend it. Five shapes come up again and again. Each one teaches a single idea that you'll meet everywhere in an operating system, so learn the idea, not just the code.

- **A queue between two threads that needs no lock (11.1).** Two threads share a fixed-size array used as a circle, called a *ring buffer*. One thread only adds items and the other only removes them, so each of the two position counters is written by exactly one thread, and no lock is needed. What *is* needed is ordering. The compiler and the CPU are allowed to make memory writes visible to other cores in a different order than you wrote them, so the adding thread must make sure the item is visible *before* the counter that announces it. Two special memory operations, a *release store* and an *acquire load*, give exactly that guarantee.
- **A cache that throws out the entry used least recently (11.2).** A hash table finds an entry by key. A doubly linked list keeps the entries in the order they were last used, so the oldest is always at one end. The list's link fields live inside each entry (an *intrusive* list), so moving an entry to the front is four pointer writes and never allocates memory.
- **A page allocator that splits and merges blocks (11.3).** Memory is handed out in blocks of 1, 2, 4, 8 … pages, where a *page* is the fixed-size unit (usually 4 KB) in which an OS manages memory. A large free block is cut in half again and again until it is the right size. When a block is freed, it merges with its other half (its *buddy*) if that half is free too, so free memory heals back into large blocks. Because every block is aligned to its own size, the buddy's position is one bit flip away.
- **A queue that puts threads to sleep when it is full or empty (11.5).** One lock (a *mutex*) protects all of the queue's fields. Two *condition variables* let threads sleep until "the queue is not empty" or "the queue is not full" becomes true. A thread that wakes up must re-check the condition in a `while` loop, because waking up does not guarantee the condition holds.
- **malloc and free over a fixed block of memory (11.6).** A small header in front of every block records its size and whether it is in use. Allocation takes the first free block that is big enough and splits off what's left. Freeing merges neighbouring free blocks, so free space doesn't end up as crumbs too small to use (*fragmentation*).

### Key terms

- **Ring buffer** — a fixed-size array used as a queue whose positions wrap around from the last slot back to slot 0. It never allocates after creation, which is why devices and kernels love it.
- **Producer / consumer** — the thread that puts items into a queue and the thread that takes them out.
- **Lock-free** — a data structure that threads can use at the same time without any of them ever waiting for a lock. It relies on atomic memory operations and careful ordering instead.
- **Atomic operation** — a memory read or write (or read-modify-write) that other threads see either completely or not at all, never half-done.
- **Memory reordering** — the compiler and CPU making your loads and stores take effect, as seen by *other* cores, in a different order from the source code. It is invisible to the thread that does it, and it is the source of most lock-free bugs.
- **Release store / acquire load** — a write and a read with ordering promises. If a reader's acquire load sees the value of a writer's release store, the reader is guaranteed to also see every write the writer made before that store.
- **Cache line** — the block of memory (typically 64 bytes) that CPU caches copy between cores as a unit.
- **False sharing** — two threads writing *different* variables that happen to share one cache line, so the line keeps bouncing between their cores and both slow down.
- **LRU (least recently used)** — the rule "when the cache is full, evict the entry that has gone unused the longest".
- **Intrusive list** — a linked list whose `prev`/`next` pointers are fields inside the objects themselves, instead of in separately allocated list nodes.
- **`container_of`** — a C macro that takes a pointer to a field inside a struct and gives back a pointer to the whole struct, by subtracting the field's offset.
- **Page / page frame number (pfn)** — a page is the OS's unit of memory, usually 4 KB. The pfn is a page's index in physical memory: its physical address divided by the page size.
- **Order** — the size of a buddy-allocator block as a power of two: an order-*k* block is 2^*k* pages.
- **Buddy** — the other half of the block that a block was split from. Two free buddies can merge back into their parent.
- **Fragmentation** — memory that is free but can't be used. *Internal* fragmentation is waste inside a block (you asked for 5 pages and got 8). *External* fragmentation is free memory scattered in pieces too small for the request.
- **Mutex** — a lock that only one thread can hold at a time. Other threads that try to take it sleep until it is released.
- **Condition variable** — a place where threads sleep until another thread tells them that some shared state may have changed. It is always used together with a mutex.
- **Spurious wakeup** — a thread returning from a condition-variable wait although nobody signalled it. POSIX allows this, so code must tolerate it.
- **Heap / arena** — the region of memory that `malloc` carves blocks out of. In 11.6 it is one fixed 4 KB array.
- **First fit** — an allocation rule: scan the blocks in address order and take the first free one that is big enough.
- **Coalescing** — merging adjacent free blocks into one bigger free block.
- **Gate** — one stage of an interview problem. The interviewer adds a requirement (thread safety, expiry, a new operation) each time you finish the previous one.

**How to run the round.** One problem grows through about four gates, and passing roughly two with clean code is the reported bar (Chapter 13).

1. Restate the problem and ask about sizes, threads and what to do on failure. Say the invariants out loud: who owns each allocation, what each lock protects, which thread writes each field.
2. Get a simple, correct version running first. Handle allocation failure and bad arguments, because kernel reviewers look for those before anything else.
3. Write the empty, full and one-element tests before you say "done". Then state the complexity and what you'd change for production.

## 11.1 Lock-free single-producer, single-consumer ring

### The concept

**Prompt and gates.** A fixed-size queue between exactly two threads, with no locks. Likely gates: (1) `push` and `pop` that report "full" or "empty"; (2) correct when the two run on different cores at the same time; (3) block instead of spinning when the queue is empty or full; (4) several producers.

**What it is.** A single-producer, single-consumer (SPSC) ring is a fixed-size array shared by exactly two threads: one only adds items, the other only removes them, and both wrap around to slot 0 when they pass the end.

**Why it exists.** Handing data from one thread to another normally needs a lock, and a lock has costs. Every lock and unlock is an atomic instruction that the cores must coordinate on. Worse, if the thread holding the lock is descheduled, the other thread waits for it. When there is exactly one producer and one consumer, you can drop the lock entirely, because the two threads never write the same variable. That makes the SPSC ring the cheapest way to move data between two parties. Network cards, audio drivers, the kernel's tracing buffers and virtio queues are all built on this shape.

**When you'd use it.** Whenever one fixed producer feeds one fixed consumer: an audio callback feeding a mixer thread, a logging front end feeding a writer thread, a device feeding its driver, or a vCPU thread handing requests to a single I/O thread.

**How it works.** The ring has two counters:

- **`head`** counts every item ever pushed. Only the producer writes it. `head` is also the number of the next slot to write.
- **`tail`** counts every item ever popped. Only the consumer writes it. `tail` is the number of the next slot to read.

The counters are **free-running**: they are never reset to 0 at the end of the array, they just keep growing. To find a counter's slot, mask it: `slot = counter & (SIZE - 1)`. This equals `counter % SIZE` because `SIZE` is a power of two: for `SIZE` = 2^*k*, the remainder of a division by 2^*k* is exactly the low *k* bits of the number, and `SIZE - 1` is a mask of exactly those bits (8 − 1 = 7 = binary 111). So 14 & 7 = 6, the same as 14 % 8, but one AND instruction instead of a division.

The number of items in the ring is simply `head - tail`, because `head` counts everything ever added and `tail` everything ever removed. So "empty" is `head - tail == 0` and "full" is `head - tail == SIZE`.

The counters are 32-bit unsigned, so after 4,294,967,295 they wrap to 0. That's harmless. Unsigned arithmetic in C is defined modulo 2^32, so `head - tail` is also computed modulo 2^32, and since the true fill level is always between 0 and `SIZE`, the modular answer equals the true one. Example: `tail` = 4,294,967,294 (2^32 − 2) and the producer has pushed 4 more items, so `head` wrapped to 2. Then 2 − 4,294,967,294 modulo 2^32 = 4, which is correct. The slot numbering also continues smoothly across the wrap, because 2^32 is a multiple of `SIZE`.

Compare a ring whose indexes reset to 0 at the end: then `head == tail` could mean empty *or* full, and the usual fix is to waste one slot. Free-running counters avoid that.

Follow one example with `SIZE = 8`. The consumer has read 10 items (`tail = 10`) and the producer has written 14 (`head = 14`), so four items (10 to 13) are waiting.

1. **The producer pushes item 14.** It reads its own `head` (14) and the consumer's `tail` (10). 14 − 10 = 4, which is less than 8, so there is room. It writes the item into slot 14 & 7 = 6. Then it stores `head = 15`. That store is what *publishes* the item: until the consumer sees 15, it doesn't know slot 6 holds anything.
2. **The consumer pops.** It reads its own `tail` (10) and the producer's `head` (15). They differ, so the ring isn't empty. It reads slot 10 & 7 = 2, which holds item 10. Then it stores `tail = 11`, which tells the producer that slot 2 may be reused.
3. **The producer fills the ring.** After it pushes items 15 to 17, `head = 18` while `tail` is still 11. 18 − 11 = 7, so one more push fits. After item 18, `head = 19`, and 19 − 11 = 8 = `SIZE`, so the next `push` returns "full" until the consumer advances `tail`.

![Figure 11.1: SPSC ring with free-running head and tail](../figures/fig-11-1-spsc-ring.svg)

*Figure 11.1: the counters only grow, and the slot is the counter masked by size − 1. Each counter has exactly one writer.*

**The hidden problem: memory reordering.**

- **What it is.** The compiler and the CPU may make your loads and stores take effect, as seen by other cores, in a different order from your source code. They only promise that the *current* thread can't tell the difference.
- **Why it exists.** Speed. The compiler moves loads and stores around to schedule instructions better. The CPU parks stores in a private *store buffer* and lets them reach the shared cache later. A weakly ordered CPU such as arm64 may drain them in any order; x86 keeps stores in order but lets a later load run ahead of an earlier store.
- **What goes wrong here.** The producer writes the slot, then `head`. If another core sees the new `head` first, the consumer reads slot 6 before item 14 has arrived and returns whatever was there before. Nothing crashes: the consumer silently gets stale data, maybe once in a million runs, and maybe only on arm64.

```mermaid
sequenceDiagram
    participant P as Producer core
    participant M as Memory seen by other cores
    participant C as Consumer core
    P->>P: buf[6] = item 14 (still in store buffer)
    P->>M: head = 15 (reaches memory first)
    C->>M: load head: 15, so slot 6 must be ready
    C->>M: read buf[6]: OLD value
    P->>M: buf[6] = item 14 (arrives too late)
    Note over C: consumer returned stale data, no error
```

*Figure 11.2: with plain stores nothing stops `head` from becoming visible before the slot. The bug is silent and rare.*

**The fix: release and acquire.**

- A **release store** is a write with a promise: every memory write this thread made *before* it becomes visible to other threads no later than the store itself.
- An **acquire load** is a read with the matching promise: no memory access this thread makes *after* it can happen before it.
- **Used as a pair on the same variable**, they give the rule "if you see my flag, you see my data". If the consumer's acquire load of `head` returns 15, the consumer is guaranteed to see item 14 in slot 6. Section 2.10 covers this in more depth.
- The same pair on `tail` protects the other direction: the producer must not overwrite a slot that the consumer is still reading.
- A **relaxed** atomic access has no ordering promise. It's fine for reading your *own* counter, because no other thread writes it.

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

*Figure 11.3: release publishes the slot and acquire consumes it. The same pair on `tail` stops the producer from overwriting a slot still being read.*

**What it costs.** On x86 a release store and an acquire load are ordinary move instructions, because x86 hardware already keeps stores in order and never lets a load pass an earlier load; the annotation only stops the *compiler* from reordering. On arm64 the hardware does reorder, so they compile to special store-release and load-acquire instructions (`stlr` and `ldar`). Those order only what the rule needs, so they're cheaper than a full memory barrier (an instruction that forbids *all* reordering across it, in both directions). `push` and `pop` are O(1), take no locks and never allocate. Memory is fixed at `SIZE` slots.

**One more trap: false sharing.**

- **What it is.** CPU caches copy memory between cores in blocks called **cache lines**, typically 64 bytes. **False sharing** is when two threads write different variables that sit in the same line.
- **Why it hurts here.** Caches keep copies consistent with one rule: a core may write a line only while it holds the *only* copy, so a write first invalidates the line in every other core's cache. The producer writes `head` on every push and the consumer writes `tail` on every pop. If both sit in one line, each write invalidates the other core's copy, and that core's next access must fetch the line back across the chip. Every push and every pop then pays a cross-core cache miss, even though the threads never touch each other's variable.
- **The fix.** The sample puts each counter on its own line with `_Alignas(64)`.
- **How you'd notice.** Throughput that drops sharply when the two threads run on different cores. On Linux, `perf c2c` reports cache lines that bounce between cores.

### In Linux

- **`smp_store_release(p, v)` and `smp_load_acquire(p)`** are the kernel's release-store and acquire-load macros, equivalent to C11's `memory_order_release` and `memory_order_acquire`. You'd use them exactly where this ring uses C11 atomics: publish an index with the first, read the other side's index with the second.
- **`kfifo`** is the kernel's generic first-in, first-out queue, a ring buffer with free-running indexes and a power-of-two size, just like this one. Its header notes that with exactly one reader and one writer it needs no extra locking. Before you write your own ring in driver code, check whether `kfifo` already fits.
- **Rings shared with a device** (nice to know). When the consumer is hardware reading descriptors through DMA (the device reading RAM directly, without the CPU), the driver writes the descriptor, issues `dma_wmb()` (a barrier that orders writes to DMA-shared memory as the device sees them, [memory-barriers](https://docs.kernel.org/core-api/wrappers/memory-barriers.html)), and only then marks the descriptor as owned by the device. It then rings the device's *doorbell* (a device register the driver writes to say "there is new work") with `writel()`, which is ordered against the driver's earlier DMA memory accesses; `writel_relaxed()` only orders against other register accesses ([device I/O docs](https://docs.kernel.org/driver-api/device-io.html)).

**VMM bridge.** You've seen this ring from the other side. A virtio split virtqueue holds two such rings in guest memory: the guest driver produces into the *available* ring and the device produces into the *used* ring. The driver writes the descriptor and the ring entry, issues a memory barrier, then increases `avail.idx` ([virtio 1.2, §2.7.13](https://docs.oasis-open.org/virtio/virtio/v1.2/csd01/virtio-v1.2-csd01.html)). vhost, the in-kernel virtio backend, does the same on the used side: it calls `smp_wmb()` (a write barrier: every write before it becomes visible before any write after it) and only then writes `used.idx`. In the interview, say: "It's the vring rule: fill the slot, barrier, then publish the index."

### Code and follow-ups

File: [`code/c/spsc_ring.c`](../code/c/spsc_ring.c). Notice the three `_Alignas(64)`, the relaxed load of each side's own counter, and the release store that publishes it.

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

- *Make it blocking.* Use a condition variable or a futex (the Linux system call that lets a thread sleep until another thread changes a given memory word), but only when the ring is empty or full. The fast path stays lock-free.
- *Several producers.* Either put a lock on the producer side only, or give each slot a sequence number so producers claim slots with a compare-and-swap (an atomic "write this value only if the variable still holds that value").
- *Batching.* Write several slots, then publish them all with one release store of `head`. Fewer stores means fewer cache-line transfers.
- *Why is the load of your own index relaxed?* Nobody else writes it, so there's nothing to synchronize with.

## 11.2 O(1) LRU cache with an intrusive list

### The concept

**Prompt and gates.** `get(key)` and `put(key, value)` with a fixed capacity. When the cache is full, `put` evicts the **least recently used** entry. Likely gates: (1) both operations O(1); (2) thread safety; (3) expiry times; (4) LFU, which evicts the least *frequently* used entry instead.

**What it is.** An LRU cache holds at most *N* entries and, when a new entry needs room, throws out the one that has gone unused for the longest time.

**Why it exists.** Programs tend to reuse what they used recently. So when space runs out, the entry untouched for the longest is the best guess for "won't be needed soon". Operating systems apply this idea (approximately) to file data kept in RAM, to cached directory lookups, and to which memory pages to push out when RAM is short.

**When eviction happens.** Only inside `put`, when the key is new and the cache already holds `capacity` entries. A `get` never evicts, but it does make its entry the most recent.

**How it works.** Two structures share the same entries:

1. A **hash table** maps key → entry, so finding an entry is O(1) on average. Collisions are chained through a `hnext` pointer in the entry.
2. A **doubly linked list** orders the entries from most to least recently used. `get` and `put` move their entry to the front, and eviction takes the entry at the back.

The list is **intrusive**: the `prev`/`next` pointers are a field *inside* each entry (`struct list_head lru`), not a separate node. That matters for three reasons. Moving an entry is four pointer writes with no allocation, because the link storage was allocated together with the entry and stays with it. Given an entry from the hash table, you already hold its list links, so there's no second search. And one entry could sit on several lists at once by embedding several link fields.

The list is **circular with a sentinel**: a dummy `head` node that is always present and links to both ends. Every touch inserts at `head.next`, so the most recent entry is always there. Entries that aren't touched get pushed further along as others are inserted in front of them, so the one touched longest ago ends up at the far end, which in a circular list is `head.prev`. Because the sentinel is always there, the list is never truly empty, so insert and delete never have to check for NULL neighbours.

**`container_of`** gets you back from a link to its entry. The list only stores pointers to `lru` fields, but eviction needs the whole entry. `container_of(ptr, struct entry, lru)` subtracts the offset of `lru` within `struct entry` from `ptr`. In the sample, `key` and `val` are 8 bytes each and `hnext` is a pointer, so `lru` sits at offset 24. A link at address `0x1018` belongs to the entry at `0x1000`.

![Figure 11.4: LRU hash table plus intrusive recency list](../figures/fig-11-3-lru-hash-list.svg)

*Figure 11.4: every entry sits in one hash chain and in the recency list. The hash chain answers "where is key k?" and the list answers "who is oldest?".*

Follow the sample's test with capacity 2:

1. `put(1, 10)` and `put(2, 20)`: both are new and there is room, so each is allocated, hashed, and added at the front. List from newest: 2, 1.
2. `get(1)`: the hash finds entry 1. It's unlinked from the list and re-added at the front. List: 1, 2.
3. `put(3, 30)`: key 3 is new and the cache is full. The victim is `head.prev`, entry 2. It is unlinked from the list and from its hash chain, and *its memory is reused* for key 3, so a full cache never calls `malloc`. List: 3, 1.
4. `get(2)` now misses and returns −1.

```mermaid
flowchart TD
    A["put(key, value)"] --> B{"key already in<br/>the hash table?"}
    B -->|"yes"| C["update value,<br/>move entry to front"]
    B -->|"no"| D{"cache full?"}
    D -->|"no"| E["malloc a new entry"]
    D -->|"yes"| F["victim = head.prev (oldest)<br/>unlink from list and hash chain,<br/>reuse its memory"]
    E --> G["fill key and value,<br/>add to hash chain,<br/>add at front of list"]
    F --> G
```

*Figure 11.5: `put` has three cases. Only the "new key, not full" case allocates.*

**Edge cases.** `lru_create(0)` is refused: with zero capacity the first `put` would "evict" the sentinel itself. Updating an existing key must also move it to the front.

**What it costs.** `get` and `put` are O(1) on average, and O(n) in the worst case if every key lands in one hash bucket. Each entry carries three pointers of overhead (24 bytes on a 64-bit machine). The bucket count is a power of two of at least twice the capacity: with at most `cap` entries spread over `2 × cap` buckets, the average chain holds half an entry or less, so a lookup usually checks one entry. The power of two lets `bucket_of` pick a bucket with a mask instead of a division, for the same reason as the ring's mask.

### In Linux

- **`struct list_head`** is the kernel's intrusive doubly linked list node: two pointers, `next` and `prev`, that you embed in your own struct. Thousands of kernel structs embed one or more, and the sample copies its design, including the circular list with a sentinel head. `list_add()` inserts after a given node and `list_del()` unlinks one.
- **`container_of(ptr, type, member)`** is the macro the sample reimplements: it turns a pointer to an embedded field back into a pointer to the containing struct. It is how almost every kernel callback finds its own data. For example, a driver gets a pointer to a generic embedded struct and uses `container_of` to reach its private device struct.

### Code and follow-ups

File: [`code/c/lru_cache.c`](../code/c/lru_cache.c). Notice that eviction reuses the victim's memory, and that `unhash` walks the chain with a pointer-to-pointer so the first entry needs no special case.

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

- *Thread safety:* start with one mutex around both operations. If it becomes a bottleneck, split the cache into shards by hash, each with its own lock and its own LRU list. Note that `get` modifies the list, so even reads need the lock.
- *Expiry:* store a deadline in each entry. `get` checks it and treats an expired entry as a miss, evicting it on the spot ("lazy" expiry).
- *LFU:* keep one list per use count plus the current minimum count. Touching an entry moves it to the next count's list, and eviction takes from the minimum-count list. Still O(1).

## 11.3 Buddy page allocator

### The concept

**Prompt and gates.** Manage a region of pages. Likely gates: (1) allocate and free blocks of 2^order pages; (2) merge freed blocks back together; (3) report fragmentation; (4) make it thread-safe.

**What it is.** A buddy allocator hands out runs of physically consecutive pages whose size is a power of two (1, 2, 4, … pages), and merges freed runs back into larger ones automatically.

**Why it exists.** An OS manages physical memory in **pages**, usually 4 KB each. Most requests want one page, but some need many *consecutive* pages: a buffer for a device that can only address one contiguous range, or a 2 MB "huge page" (see the VMM bridge at the end of this section). A plain list of free pages can't help there: 16 free pages scattered across RAM don't make one 16-page run. The buddy allocator keeps free memory organized in aligned power-of-two blocks so that consecutive free pages are always merged back into the largest block possible, and allocation and free stay fast.

**The terms you need.**

- A page's **page frame number (pfn)** is its index in physical memory: physical address ÷ 4096.
- A block's **order** is log₂ of its size in pages: order 0 is 1 page, order 3 is 8 pages, order 10 is 1024 pages (4 MB). The sample allows orders 0 to `MAX_ORDER` = 10.
- Every block of order *k* starts at a pfn that is a multiple of 2^*k*. An 8-page block can start at pfn 0, 8, 16 …, never at 4. This holds automatically, because blocks are only ever made by halving: the region starts as one aligned block, and the two halves of an aligned 2^(*k*+1)-page block start at multiples of 2^*k*.
- A block's **buddy** is the other half of the block it was split from. Because of the alignment rule, the buddy's pfn is one bit flip away: `buddy = pfn ^ (1 << order)`. Bit *k* of the pfn says whether the block is the lower half (0) or the upper half (1) of its parent, and flipping it gives the other half. For example, the order-2 block at pfn 4 (pages 4–7) has buddy 4 ^ 4 = 0 (pages 0–3), and their parent is the order-3 block at pfn 0.

The allocator keeps one **free list per order**: a list of all free blocks of that size.

**How allocation works.** Request: one page (order 0). Only one 16-page block (order 4, pfn 0) is free.

1. Look at the free lists from order 0 upward and take the first non-empty one. Here that's order 4: pages 0–15.
2. The block is too big, so split it: the upper half (pages 8–15, order 3) goes on the order-3 free list, and you keep the lower half (pages 0–7).
3. Split again: pages 4–7 go on the order-2 list. Keep 0–3.
4. Split again: pages 2–3 go on the order-1 list. Keep 0–1.
5. Split once more: page 1 goes on the order-0 list. Return page 0.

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

*Figure 11.6: allocating one page from a free 16-page block leaves exactly one free block at each smaller order.*

**How free works.** Free page 0 (order 0) again:

1. Its buddy is 0 ^ 1 = page 1. Page 1 is free *and* is an order-0 block, so take it off the order-0 list and merge. The merged block starts at the lower of the two pfns, because that's where the parent block started; the code gets it with `pfn & ~(1 << order)`, which clears bit *k*. Result: order 1 at pfn 0.
2. Its buddy is 0 ^ 2 = pfn 2, a free order-1 block. Merge into order 2 at pfn 0.
3. Buddy 0 ^ 4 = pfn 4, a free order-2 block. Merge into order 3 at pfn 0.
4. Buddy 0 ^ 8 = pfn 8, a free order-3 block. Merge into order 4 at pfn 0.
5. Stop when the buddy is busy, is a different order, or you reach `MAX_ORDER`. Put the final block on its order's free list.

```mermaid
flowchart LR
    S["free(pfn 0, order 0)"] --> Q{"buddy = pfn ^ (1 << order)<br/>free AND same order?"}
    Q -->|"yes"| M["remove buddy from its list,<br/>pfn = lower of the two,<br/>order = order + 1"]
    M --> Q
    Q -->|"no, or order == MAX_ORDER"| P["add block (pfn, order)<br/>to that order's free list"]
```

*Figure 11.7: free keeps merging upward while the buddy is a free block of the same size. In the example it loops four times and ends with the original 16-page block.*

**Why the "same order" check matters.** A buddy can be free but split. Suppose you free the order-2 block at pfn 0 while page 4 is a free order-0 block and pages 5–7 are allocated. Page 4 is "free", but merging would create an order-3 block covering pages 5–7, which are in use. The next allocation would hand them out twice.

**What it costs and how you'd notice.**

- Allocation and free each loop at most `MAX_ORDER` times, because each step changes the order by one. With n pages there are log₂ n orders (1024 pages give orders 0 to 10), so both are O(log n). Memory overhead is one small struct per page.
- **Internal fragmentation:** a request for 5 pages gets an 8-page block, wasting 3 (37.5%).
- **External fragmentation:** after a long uptime, free memory is often many order-0 and order-1 blocks with nothing large. A 64 KB (order-4) request can then fail even though hundreds of megabytes are free. On Linux, `cat /proc/buddyinfo` shows the free-block count for each order (columns are order 0, 1, 2 …), which makes this visible at a glance.

### In Linux

- **`alloc_pages(gfp, order)`** is the buddy allocator's main entry point: it returns 2^order physically consecutive pages, or NULL. The `gfp` flags say what the allocator may do to find memory (for example, whether it may sleep). **`free_pages(addr, order)`** returns them, and you must pass the same order you allocated with, because the allocator doesn't record it for you.
- **`/proc/buddyinfo`** prints, for each memory zone (a range of physical memory the kernel manages separately), how many free blocks exist at each order. It's the quickest look at external fragmentation.
- **Nice to know:** on a default x86-64 build the largest block is order 10, 4 MB with 4 KB pages. Since 6.8 the kernel calls that limit `MAX_PAGE_ORDER` ([LWN](https://lwn.net/Articles/956321/)).

**VMM bridge.** You've probably backed guest RAM with **transparent huge pages (THP)**: the kernel automatically maps a memory region with 2 MB pages instead of 4 KB pages when it can. The TLB is the CPU's small cache of address translations. One TLB entry for a 2 MB page covers what would take 512 entries with 4 KB pages (2 MB ÷ 4 KB = 512), so the same TLB covers 512 times more memory and the guest takes far fewer TLB misses. Each 2 MB page is an order-9 block, because 512 = 2^9. On a fragmented, long-running host no order-9 block may be free, so the page fault (the kernel supplying memory the first time the guest touches it) falls back to 4 KB pages, counted in `thp_fault_fallback` in `/proc/vmstat` ([THP docs](https://docs.kernel.org/admin-guide/mm/transhuge.html)). The guest gets slower with no error anywhere: that's external fragmentation, seen from the VMM side.

### Code and follow-ups

File: [`code/c/buddy_alloc.c`](../code/c/buddy_alloc.c). Notice the split loop in `buddy_alloc`, the merge loop and its two-part stop condition in `buddy_free`, and the shuffle test that frees 1024 pages in random order and still ends with one block.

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

- *Fragmentation report:* print the number of free blocks per order, as `/proc/buddyinfo` does. Many order-0 blocks and no order-4 blocks means a 64 KB allocation can fail while plenty of memory is free.
- *Thread safety:* one spinlock around the free lists, which is what the kernel does per memory zone. A spinlock is a lock that waits by looping instead of sleeping; that wastes CPU while waiting, so it only pays off when the lock is held for less time than sleeping and waking would cost (microseconds). Then add a small per-CPU list of free single pages. Each CPU touches only its own list, so no other CPU competes for it and no shared lock is needed, which makes most one-page allocations lock-free. The kernel does that too.

## 11.5 Bounded blocking queue

### The concept

**Prompt and gates.** A fixed-capacity queue shared by many producer and consumer threads. Likely gates: (1) `push` blocks while the queue is full and `pop` blocks while it's empty; (2) `close()` for a clean shutdown; (3) a `pop` with a timeout; (4) a producer that isn't allowed to block, such as an interrupt handler (code the CPU runs the instant a device signals it, interrupting whatever was running; it must finish quickly and must never sleep).

**What it is.** A bounded blocking queue is a first-in, first-out queue with a maximum size, where `push` puts the calling thread to sleep while the queue is full and `pop` puts it to sleep while the queue is empty.

**Why it exists.** It gives you **back-pressure**: a producer that runs faster than its consumers is slowed down instead of filling memory without limit. And waiting threads *sleep*, so they use no CPU, unlike a thread spinning on "is there anything yet?". Thread pools, I/O worker threads and logging pipelines are all built on it.

**The tools.**

- A **mutex** is a lock that only one thread can hold. A thread that tries to take a held mutex sleeps until it's released. Here one mutex protects every field of the queue.
- A **condition variable** is a place where threads sleep until some condition about shared data may have become true. It has three operations:
  - `wait(cv, mutex)`: *in one atomic step*, release the mutex and go to sleep. Before returning, take the mutex again.
  - `signal(cv)`: wake one thread sleeping on `cv`, if there is one.
  - `broadcast(cv)`: wake every thread sleeping on `cv`.
- A condition variable **has no memory**. A `signal` when nobody is waiting does nothing at all, so the waiting thread must look at the real state (here, `len`) under the mutex, not rely on having been signalled.
- A mutex plus condition variables guarding a piece of state is called a **monitor**.

**Why `wait` releases the mutex atomically.** Suppose the consumer checked `len == 0`, then unlocked, then went to sleep as separate steps. A producer could push and signal in the gap between unlock and sleep. The signal would find no sleeper and be lost, and the consumer would sleep forever with an item in the queue. That bug is called a **lost wakeup**, and `wait` closes the gap by making "unlock and sleep" one step.

**How it works, following one example.** Capacity 2, the queue already holds A and B, and producer P1 wants to push C.

1. P1 locks the mutex and sees `len == cap`. It calls `wait(not_full, mutex)`, which releases the mutex and puts P1 to sleep.
2. Consumer C1 locks the mutex, takes A (the oldest), and sets `len = 1`. It calls `signal(not_full)`, which marks P1 runnable, then unlocks.
3. P1 wakes up inside `wait`, which takes the mutex again before returning.
4. P1 re-checks the condition in its `while` loop: `len` is 1, less than 2, so it adds C, sets `len = 2`, calls `signal(not_empty)` in case a consumer is sleeping, and unlocks.

```mermaid
sequenceDiagram
    participant P as Producer P1
    participant Q as Queue (mutex + 2 condvars)
    participant C as Consumer C1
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

*Figure 11.8: a waiter releases the mutex while it sleeps and holds it again when it wakes, so the re-check happens under the lock.*

**The rules, and why each exists.**

- **`while`, not `if`, around every wait.** Two reasons. First, between C1's signal and P1 getting the mutex back, another producer P2 can take the mutex and fill the free slot; with `if`, P1 would then push into a full queue. Second, POSIX allows **spurious wakeups**: `pthread_cond_wait` may return with nobody having signalled, and the standard tells you to re-check the condition in a loop ([pthread_cond_wait(3p)](https://man7.org/linux/man-pages/man3/pthread_cond_wait.3p.html)).
- **Two condition variables**, `not_empty` for consumers and `not_full` for producers. With one shared variable, a `signal` after a push might wake another producer, which finds the queue still full and goes back to sleep, while the consumer that could have used the item keeps sleeping.
- **`signal` for one item, `broadcast` for close.** One new item can satisfy only one consumer, so waking one is enough. A close must reach every waiter on both variables.
- **Close lets consumers drain.** `close()` sets `closed` and broadcasts. `pop` returns "closed" only when the queue is closed *and* empty, so items already queued are not lost. `push` after close fails.

**What it costs and how you'd notice.** `push` and `pop` are O(1) apart from waiting, and memory is `cap` pointers. Capacity 0 is refused, because `len == cap` would always be true and every push would block forever. The real cost is the handoff. A sleeping thread can only be woken by the kernel: the waker makes a system call, the kernel marks the sleeper runnable, and the scheduler later switches a CPU to it. That's a few microseconds, compared with nanoseconds for an uncontended lock. With many threads, the single mutex becomes the bottleneck. On Linux, pthread mutexes and condition variables sleep through the `futex` system call, so a heavily contended queue shows up as many `futex` calls in `strace -c` or `perf trace`.

### In Linux

- **A wait queue** is the kernel's list of sleeping tasks waiting for something, the in-kernel equivalent of a condition variable. A driver declares one with `wait_queue_head_t`.
- **`wait_event_interruptible(wq, condition)`** puts the current task to sleep on `wq` until `condition` is true. It re-checks the condition after every wakeup, exactly like the `while` loop. It returns 0 when the condition is true, or `-ERESTARTSYS` if a signal interrupted the sleep, in which case the caller usually returns that error so the system call can be restarted.
- **`wake_up(&wq)`** wakes tasks sleeping on the wait queue. Together, these two are the kernel's version of `pthread_cond_wait` and `pthread_cond_signal`. The difference: the kernel version takes the condition as an expression, not a mutex, so you need your own lock or ordering to make the condition safe to read.

**VMM bridge.** vCPU threads handing I/O requests to I/O threads is this queue. vhost does the same inside the kernel. The guest's "kick" (its notification that new buffers are ready) signals an **eventfd**, a file descriptor that holds a counter and wakes anyone waiting on it when the counter is incremented. That wakeup queues work for the vhost worker thread and wakes it.

### Code and follow-ups

File: [`code/c/blocking_queue.c`](../code/c/blocking_queue.c). Notice `while (...) pthread_cond_wait`, the `closed` checks in both loops, and that `pop` refuses only when the queue is both closed and empty.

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

- *Timed pop:* use `pthread_cond_timedwait()` with a deadline on `CLOCK_MONOTONIC` (set it with `pthread_condattr_setclock`). Monotonic time only moves forward, while wall-clock time can jump when the clock is corrected.
- *Interrupt-context producer:* code running in an interrupt handler must not sleep, so it can't wait for space. It either drops the item or overwrites the oldest, and counts what it lost.
- *Lost wakeup:* a signal sent *before* the consumer waits is not lost here, because the consumer checks `len` under the mutex before it waits. Without the mutex, the check and the sleep could be split by the producer's signal, and the consumer could sleep forever.

## 11.6 malloc and free

### The concept

**Prompt and gates.** "Implement malloc and free, and explain how you handle fragmentation." Likely gates: (1) allocate from a fixed arena; (2) free and reuse; (3) merge free neighbours; (4) make `free` O(1), or make it thread-safe.

**What it is.** A heap allocator manages one large region of memory (the **arena**) and hands out variable-sized pieces of it on request, taking them back when they're freed.

**Why it exists.** Getting memory from the OS is coarse and slow: the OS hands out whole pages through system calls. Programs want many small blocks of arbitrary size, quickly. The allocator gets big regions from the OS once and carves them up in user space.

**How a block is laid out.** A small **header** in front of every block records the payload size and a "used" bit. In the sample the header is 16 bytes. Blocks lie back to back, so the next header is at `header + sizeof(header) + size`. That makes the arena an *implicit* list: you can walk every block from the start without any pointers. Every size is rounded up to a multiple of 16 bytes, because 64-bit `malloc` must return memory aligned for any type, and 16 bytes is what glibc guarantees there. The header itself is 16 bytes (a 4-byte size, a 4-byte used flag and 8 bytes of padding) for the same reason: if every header and every payload is a multiple of 16, every payload starts on a 16-byte boundary. The round-up is `(n + 15) & ~15`: adding 15 pushes any size that isn't a multiple of 16 past the next multiple, and clearing the low 4 bits drops it back onto that multiple. For 100: 100 + 15 = 115, and clearing the low 4 bits gives 112.

**How it works, following the sample's test** (a 4096-byte arena):

1. **Allocate 100, 200, 300.** 100 rounds up to 112, 200 to 208, 300 to 304. Each time, **first fit** walks the blocks from the start and takes the first free block that's big enough; at first that's the single free block covering the arena. If what's left over can hold a header plus 16 bytes, it is **split** off as a new free block. A smaller leftover isn't split, because a block with no room for even the smallest payload could never be handed out; it's left inside the allocated block as waste. Result: `a` (112), `b` (208), `c` (304), then one free block with the rest.
2. **Free `b`.** Its header's used bit is cleared. Its neighbours `a` and `c` are both in use, so nothing merges. There is now a 208-byte hole between `a` and `c`.
3. **Allocate 150.** It rounds to 160. First fit reaches the hole first: 208 ≥ 160, so it's used. The leftover, 208 − 160 − 16 = 32 bytes, is big enough to split, so it becomes a 32-byte free block. The new pointer `d` equals the old `b`.
4. **Free `c`.** Now the 32-byte crumb before it and the big free block after it are both free, so three free blocks sit side by side. **Coalescing** merges them into one free block, and the two headers it swallows become free space too.

![Figure 11.9: first-fit heap with splitting and coalescing](../figures/fig-11-6-heap-coalesce.svg)

*Figure 11.9: the same idea in its simplest order (free `b`, then `c`, without the 150-byte allocation between). Freeing `b` leaves a hole; freeing `c` next to free space merges the blocks, headers included.*

**The two kinds of fragmentation.**

- **Internal:** waste *inside* blocks. Asking for 100 bytes uses 112 plus a 16-byte header, so 28 bytes are overhead.
- **External:** enough free memory in total, but in pieces too small for the request. Ten free 32-byte crumbs can't satisfy one 200-byte request. Splitting and coalescing fight this kind.

**What it costs.** `heap_alloc` and `heap_free` are both O(number of blocks). Allocation walks from the start until it finds a fit. `free` rescans the whole arena to merge, because a header only tells you where the *next* block starts, so from a freed block you can't step back to the one before it. Say how to improve it:

- A **footer** that repeats the size at the end of each block (a "boundary tag") lets `free` find the *previous* block's start and merge with it in O(1), without a rescan.
- **Segregated free lists**, one list per size class (for example 16, 32, 64 … bytes), make allocation close to O(1): jump straight to the right list. **Best fit** (take the smallest block that fits) wastes less space than first fit but searches more.

### In Linux

- **`kmalloc(size, flags)`** is the kernel's general-purpose `malloc`. Instead of headers and free lists, it rounds the request up to one of a set of fixed sizes and takes an object from a **slab cache** for that size. A slab cache is a pool of same-sized objects carved out of whole pages. Because every object in a cache has the same size, any freed slot fits the next request exactly, so there is no external fragmentation within a cache. The price is internal fragmentation: a 65-byte request takes a 96-byte object if 96 is the next size up. `kfree()` returns the object.
- **The flags say whether the allocator may sleep.** `GFP_KERNEL` lets it sleep while it frees up memory (for example, by writing dirty file data to disk), which is fine in normal kernel code. `GFP_ATOMIC` never sleeps, so it can only use memory that is free right now and fails more often. It's required where sleeping is forbidden: in an interrupt handler (which interrupted some other task and has no task of its own to put to sleep), or while holding a spinlock (because another CPU may be spinning, waiting for you to release it). Interviewers like this question: "which flag in an interrupt handler?" Answer: `GFP_ATOMIC`, and handle failure.
- **`kmem_cache_create()`** makes a dedicated slab cache for one struct type, when you allocate and free many objects of the same type. You'd see the caches and their sizes in `/proc/slabinfo` or with `slabtop`.

### Code and follow-ups

File: [`code/c/heap_alloc.c`](../code/c/heap_alloc.c). Notice the round-up mask, the split condition, and that `heap_free` merges every run of adjacent free blocks in one pass.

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

- *Thread safety:* first one lock around the whole heap. Then per-thread caches of small free blocks so the common case takes no lock, which is what glibc's tcache and jemalloc do.
- *Catching bugs:* `assert(h->used)` catches a simple double free. **Red zones** (guard bytes around each block, checked on free) catch writes past the end. AddressSanitizer in user space and KASAN (its kernel equivalent) build on this idea: the compiler adds a check before every memory access, and the check reports any access to such "poisoned" bytes at the moment it happens.
- *Getting memory from the OS:* grow the arena with `mmap` or `brk`, and give very large requests their own `mmap`, so freeing them returns the memory to the OS at once.

## Self-test

1. Why can the SPSC ring tell full from empty without wasting a slot?
   <details><summary>Answer</summary>The counters run freely and are only masked when indexing, so <code>head - tail</code> is the exact fill level (0 = empty, SIZE = full), even across unsigned wrap.</details>
2. Why does an SPSC ring need no lock, but still need ordering?
   <details><summary>Answer</summary>Each counter has exactly one writer, so no two threads ever write the same variable. But the CPU and compiler may make the counter update visible before the slot data, so the consumer could read a stale slot. Release on the publishing store and acquire on the reading load prevent that.</details>
3. What goes wrong on arm64 if the producer stores `head` with a relaxed store?
   <details><summary>Answer</summary>The new <code>head</code> can become visible before the slot data, so the consumer reads a stale slot. Release on the store and acquire on the load fix it.</details>
4. What is false sharing, and how does the ring avoid it?
   <details><summary>Answer</summary>Two threads writing different variables in the same cache line, so the line bounces between cores on every write. The ring puts <code>head</code> and <code>tail</code> on separate 64-byte lines with <code>_Alignas(64)</code>.</details>
5. In the LRU cache, why is the list intrusive, and how do you get from a list node to its entry?
   <details><summary>Answer</summary>So moving or evicting is pointer surgery with no allocation or second lookup. <code>container_of(node, struct entry, lru)</code> subtracts the field's offset.</details>
6. What is the buddy of the order-2 block at pfn 12?
   <details><summary>Answer</summary>12 ^ 4 = 8. Together they form the order-3 block at pfn 8.</details>
7. Why must `buddy_free` check the buddy's order, not just whether it's free?
   <details><summary>Answer</summary>A free buddy may have been split into smaller blocks, some of them allocated. Merging would hand out memory that's in use.</details>
8. A machine has 2 GB free, but a 64 KB physically contiguous allocation fails. Why, and how would you check?
   <details><summary>Answer</summary>External fragmentation: the free memory is scattered in small blocks and no order-4 (16-page) block is free. <code>/proc/buddyinfo</code> shows the free-block count per order.</details>
9. Why `while` and not `if` around `pthread_cond_wait`?
   <details><summary>Answer</summary>Spurious wakeups are allowed, and another thread can take the item (or the free slot) before this one gets the mutex back.</details>
10. What is a lost wakeup, and what prevents it in the blocking queue?
    <details><summary>Answer</summary>A signal sent between a thread checking the condition and going to sleep: nobody is waiting yet, so the signal does nothing and the thread sleeps forever. Checking under the mutex, and <code>wait</code> releasing the mutex and sleeping in one atomic step, close the gap.</details>
11. Why does `close()` broadcast while `push` only signals?
    <details><summary>Answer</summary>One item can satisfy only one consumer, but every waiter, on both condition variables, must learn about the close.</details>
12. Internal vs. external fragmentation: which do split and coalesce fight?
    <details><summary>Answer</summary>External: free space scattered in unusable pieces. Internal fragmentation is waste inside blocks from rounding and headers.</details>
13. How would you make `free` merge with the previous block in O(1)?
    <details><summary>Answer</summary>A footer (boundary tag) with the block size at its end. The previous block's footer sits right before this header, so you can find its start and check whether it's free.</details>
14. Which allocation flag do you pass to `kmalloc` in an interrupt handler, and why?
    <details><summary>Answer</summary><code>GFP_ATOMIC</code>, because an interrupt handler must not sleep and <code>GFP_KERNEL</code> may sleep to free memory. Expect it to fail more often, and handle NULL.</details>
