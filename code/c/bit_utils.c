/* Bit, address and input utilities: reverse bits, CIDR, range-to-CIDR, debounce. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Reverse 32 bits by swapping ever-larger groups: five steps, no loop. */
static uint32_t reverse_bits(uint32_t x)
{
	x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);    /* neighbours */
	x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);    /* pairs */
	x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);    /* nibbles */
	x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);    /* bytes */
	return (x >> 16) | (x << 16);                               /* halves */
}

/* Parse "a.b.c.d" into host byte order. Returns false on malformed input. */
static bool parse_ipv4(const char *s, uint32_t *out)
{
	uint32_t ip = 0;

	for (int i = 0; i < 4; i++) {
		unsigned v = 0, digits = 0;

		while (*s >= '0' && *s <= '9') {
			if (digits && v == 0)
				return false;   /* leading zero: inet_aton() reads "010" as octal */
			v = v * 10 + (unsigned)(*s++ - '0');
			if (++digits > 3 || v > 255)
				return false;
		}
		if (!digits || *s != (i < 3 ? '.' : '\0'))
			return false;
		if (i < 3)
			s++;
		ip = ip << 8 | v;
	}
	*out = ip;
	return true;
}

/* Is ip inside net/prefix? Shifting by 32 is undefined, so /0 is special-cased. */
static bool in_cidr(uint32_t ip, uint32_t net, unsigned prefix)
{
	uint32_t mask;

	if (prefix > 32)
		return false;
	mask = prefix ? ~UINT32_C(0) << (32 - prefix) : 0;
	return (ip & mask) == (net & mask);
}

/* Cover [first, last] with the fewest CIDR blocks. Returns how many were written. */
struct cidr {
	uint32_t net;
	unsigned prefix;
};

static unsigned range_to_cidr(uint32_t first, uint32_t last, struct cidr *out, unsigned max)
{
	uint64_t start = first, end = (uint64_t)last + 1;   /* half-open; 64-bit so 2^32 fits */
	unsigned n = 0;

	while (first <= last && start < end && n < max) {
		/* Biggest block aligned at start (its lowest set bit), shrunk to fit. */
		uint64_t size = start ? (start & -start) : UINT64_C(1) << 32;
		unsigned prefix = 32;

		while (size > end - start)
			size >>= 1;
		for (uint64_t s = size; s > 1; s >>= 1)
			prefix--;
		out[n].net = (uint32_t)start;
		out[n++].prefix = prefix;
		start += size;
	}
	return n;
}

/* Debounce: accept a new level only after `threshold` consecutive samples of it. */
struct debounce {
	bool state;             /* debounced output */
	unsigned count;         /* consecutive samples that disagree with state */
};

static bool debounce_sample(struct debounce *d, bool raw, unsigned threshold)
{
	if (raw == d->state) {
		d->count = 0;
	} else if (++d->count >= threshold) {
		d->state = raw;
		d->count = 0;
	}
	return d->state;
}

int main(void)
{
	uint32_t ip, net, scratch, lo, hi;
	struct cidr c[64];
	struct debounce d = { 0 };
	bool noisy[] = { 1, 0, 1, 1, 0, 1, 1, 1, 1, 0, 1 };
	bool want[]  = { 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1 };

	assert(reverse_bits(0x00000001u) == 0x80000000u);
	assert(reverse_bits(0x12345678u) == 0x1E6A2C48u);
	assert(reverse_bits(reverse_bits(0xDEADBEEFu)) == 0xDEADBEEFu);

	assert(parse_ipv4("192.168.1.77", &ip) && ip == 0xC0A8014Du);
	assert(parse_ipv4("192.168.0.0", &net));
	assert(in_cidr(ip, net, 16) && !in_cidr(ip, net, 24));
	assert(in_cidr(ip, 0, 0));              /* 0.0.0.0/0 matches everything */
	assert(in_cidr(ip, ip, 32) && !in_cidr(ip, ip, 33));
	assert(!parse_ipv4("256.1.1.1", &scratch));
	assert(!parse_ipv4("1.2.3", &scratch));
	assert(!parse_ipv4("1.2.3.4.5", &scratch));
	assert(!parse_ipv4("1..2.3", &scratch));
	assert(!parse_ipv4("010.0.0.1", &scratch));    /* octal or decimal? refuse */
	assert(parse_ipv4("10.0.0.0", &scratch) && scratch == 0x0A000000u);

	/* 255.0.0.7 .. 255.0.0.16 -> 255.0.0.7/32, 255.0.0.8/29, 255.0.0.16/32 */
	assert(parse_ipv4("255.0.0.7", &lo) && parse_ipv4("255.0.0.16", &hi));
	assert(range_to_cidr(lo, hi, c, 64) == 3);
	assert(c[0].net == lo && c[0].prefix == 32);
	assert(c[1].net == lo + 1 && c[1].prefix == 29);
	assert(c[2].net == hi && c[2].prefix == 32);
	assert(range_to_cidr(0, UINT32_MAX, c, 64) == 1 && c[0].prefix == 0);
	assert(range_to_cidr(0x0A000000u, 0x0A0000FFu, c, 64) == 1 && c[0].prefix == 24);
	assert(range_to_cidr(1, UINT32_MAX - 1, c, 64) == 62);     /* the worst case */
	assert(range_to_cidr(5, 4, c, 64) == 0);

	for (unsigned i = 0; i < sizeof(noisy) / sizeof(noisy[0]); i++)
		assert(debounce_sample(&d, noisy[i], 3) == want[i]);
	puts("bits ok");
	return 0;
}
