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
