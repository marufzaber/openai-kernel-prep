/* NIC-style receive descriptor ring with NAPI-style budgeted polling.
 * Single-threaded model: nic_rx() plays the hardware, rx_irq() the interrupt
 * handler, rx_poll() the driver's poll method. Every lost frame is counted. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RING_SIZE 256u                  /* descriptors; a power of two */
#define RING_MASK (RING_SIZE - 1)
#define BUF_SIZE  64u                   /* bytes per posted receive buffer */

enum { DESC_OWNED_BY_NIC = 1u << 0, DESC_DONE = 1u << 1 };

struct rx_desc {                        /* the slot the NIC reads and writes */
	uint16_t buf;                   /* which posted buffer this slot uses */
	uint16_t len;                   /* written by the NIC */
	uint16_t flags;                 /* OWNED_BY_NIC (empty) or DONE (full) */
};

struct rx_ring {
	struct rx_desc desc[RING_SIZE];
	uint8_t bufs[RING_SIZE][BUF_SIZE];
	unsigned nic_next;              /* next slot the NIC fills */
	unsigned drv_next;              /* next slot the driver cleans */
	bool irq_enabled;               /* may the NIC interrupt the CPU? */
	bool poll_scheduled;            /* a poll is pending ("scheduled") */
	uint64_t irqs, polls, rx_packets;
	uint64_t rx_missed;             /* NIC had no posted buffer: ring full */
	uint64_t rx_dropped;            /* the stack refused it: backlog full */
	uint64_t budget_exhausted;      /* poll stopped with work left */
};

typedef bool (*deliver_fn)(void *ctx, const uint8_t *data, uint16_t len);

static void ring_init(struct rx_ring *r)
{
	memset(r, 0, sizeof(*r));
	for (unsigned i = 0; i < RING_SIZE; i++) {
		r->desc[i].buf = (uint16_t)i;
		r->desc[i].flags = DESC_OWNED_BY_NIC;   /* post every buffer */
	}
	r->irq_enabled = true;
}

/* Interrupt handler ("top half"): mask the interrupt, schedule a poll. */
static void rx_irq(struct rx_ring *r)
{
	r->irqs++;
	r->irq_enabled = false;
	r->poll_scheduled = true;
}

/* Hardware: one frame arrives from the wire. */
static void nic_rx(struct rx_ring *r, const void *frame, uint16_t len)
{
	struct rx_desc *d = &r->desc[r->nic_next & RING_MASK];

	if (!(d->flags & DESC_OWNED_BY_NIC)) {  /* driver hasn't refilled */
		r->rx_missed++;
		return;
	}
	if (len > BUF_SIZE)
		len = BUF_SIZE;
	memcpy(r->bufs[d->buf], frame, len);    /* the DMA write */
	d->len = len;
	d->flags = DESC_DONE;                   /* hand the slot to the driver */
	r->nic_next++;
	if (r->irq_enabled)
		rx_irq(r);
}

/* Driver poll: clean at most 'budget' frames, refill each slot, and unmask
 * the interrupt only when the ring is empty and budget is left over. */
static int rx_poll(struct rx_ring *r, int budget, deliver_fn deliver, void *ctx)
{
	int done = 0;

	r->polls++;
	while (done < budget) {
		struct rx_desc *d = &r->desc[r->drv_next & RING_MASK];

		if (!(d->flags & DESC_DONE))
			break;                          /* nothing more */
		if (deliver(ctx, r->bufs[d->buf], d->len))
			r->rx_packets++;
		else
			r->rx_dropped++;
		d->flags = DESC_OWNED_BY_NIC;           /* refill: repost buffer */
		r->drv_next++;
		done++;
	}
	if (done < budget) {
		r->poll_scheduled = false;              /* "complete" */
		r->irq_enabled = true;
	} else {
		r->budget_exhausted++;                  /* stay scheduled */
	}
	return done;
}

/* ---- test ---- */
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", \
			__LINE__, #c); exit(1); } } while (0)

struct stack {                  /* the protocol stack's input queue */
	uint32_t next_seq;      /* frames must arrive in order */
	unsigned queued, limit;
};

static bool to_stack(void *ctx, const uint8_t *data, uint16_t len)
{
	struct stack *s = ctx;
	uint32_t seq;

	CHECK(len == sizeof(seq));
	memcpy(&seq, data, sizeof(seq));
	CHECK(seq >= s->next_seq);             /* never reordered */
	s->next_seq = seq + 1;
	if (s->queued == s->limit)
		return false;
	s->queued++;
	return true;
}

static uint32_t seq;

static void send_frames(struct rx_ring *r, unsigned n)
{
	for (unsigned i = 0; i < n; i++, seq++)
		nic_rx(r, &seq, sizeof(seq));
}

int main(void)
{
	static struct rx_ring r;
	struct stack s = { .limit = 100000 };

	ring_init(&r);

	/* 10 frames: one interrupt (masked after the first), one poll. */
	send_frames(&r, 10);
	CHECK(r.irqs == 1 && !r.irq_enabled && r.poll_scheduled);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 10);
	CHECK(r.irq_enabled && !r.poll_scheduled);

	/* 100 frames: the first poll uses its whole budget and stays scheduled. */
	send_frames(&r, 100);
	CHECK(r.irqs == 2);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 64 && r.poll_scheduled);
	CHECK(!r.irq_enabled);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 36 && r.irq_enabled);

	/* Exactly 64 frames: a full poll can't tell it is done; one more empty
	 * poll completes it (the NAPI "work == budget" case). */
	send_frames(&r, 64);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 64 && r.poll_scheduled);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 0 && r.irq_enabled);

	/* Nobody polls while 300 frames arrive: the ring holds 256, the NIC
	 * drops 44 and counts them. One interrupt for the whole burst. */
	uint64_t irqs = r.irqs;
	send_frames(&r, 300);
	CHECK(r.rx_missed == 44 && r.irqs == irqs + 1);
	int total = 0, n;
	while ((n = rx_poll(&r, 64, to_stack, &s)) > 0)
		total += n;
	CHECK(total == 256 && r.irq_enabled);

	/* A full stack queue drops after the ring: a different counter. */
	s.limit = s.queued + 5;
	send_frames(&r, 20);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 20);
	CHECK(r.rx_dropped == 15);

	/* Conservation: every frame sent is delivered or counted as a drop. */
	CHECK(r.rx_packets + r.rx_dropped + r.rx_missed == seq);
	CHECK(r.nic_next == r.drv_next);       /* ring empty again */

	printf("pkt_ring: %u frames, %llu irqs, %llu polls, %llu missed, "
	       "%llu dropped, %llu budget-exhausted polls\n", (unsigned)seq,
	       (unsigned long long)r.irqs, (unsigned long long)r.polls,
	       (unsigned long long)r.rx_missed, (unsigned long long)r.rx_dropped,
	       (unsigned long long)r.budget_exhausted);
	return 0;
}
