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
