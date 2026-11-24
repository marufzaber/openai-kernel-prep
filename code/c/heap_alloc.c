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
