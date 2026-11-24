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
