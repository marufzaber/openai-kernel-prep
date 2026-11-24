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
