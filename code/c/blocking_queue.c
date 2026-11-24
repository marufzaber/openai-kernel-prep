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
