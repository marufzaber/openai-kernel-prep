/* Harvest one vCPU's KVM dirty ring (user-space side). */
#include <linux/kvm.h>
#include <stdint.h>
#include <sys/ioctl.h>

/*
 * ring:      mmap(vcpu_fd, offset = KVM_DIRTY_LOG_PAGE_OFFSET * page_size)
 * ring_size: number of entries (a power of two), fixed when the cap is enabled
 * fetch:     this vCPU's read index, kept by user space across calls
 */
static uint32_t dirty_ring_harvest(struct kvm_dirty_gfn *ring, uint32_t ring_size,
				   uint32_t *fetch,
				   void (*mark_dirty)(uint32_t slot, uint64_t offset))
{
	uint32_t n = 0;

	for (;;) {
		struct kvm_dirty_gfn *e = &ring[*fetch & (ring_size - 1)];

		/* acquire/release: needed on arm64, harmless on x86 */
		if (__atomic_load_n(&e->flags, __ATOMIC_ACQUIRE) != KVM_DIRTY_GFN_F_DIRTY)
			break;                  /* unused or already harvested */
		mark_dirty(e->slot, e->offset);
		__atomic_store_n(&e->flags, KVM_DIRTY_GFN_F_RESET, __ATOMIC_RELEASE);
		(*fetch)++;
		n++;
	}
	return n;
}

/* After harvesting every vCPU: re-protect the pages, then read their data. */
static int dirty_ring_reset(int vm_fd)
{
	return ioctl(vm_fd, KVM_RESET_DIRTY_RINGS, 0);
}

static void mark(uint32_t slot, uint64_t offset) { (void)slot; (void)offset; }
int main(void)
{
	static struct kvm_dirty_gfn ring[4096];
	uint32_t fetch = 0;

	ring[0].flags = KVM_DIRTY_GFN_F_DIRTY; ring[0].offset = 7;
	ring[1].flags = KVM_DIRTY_GFN_F_DIRTY; ring[1].offset = 9;
	uint32_t n = dirty_ring_harvest(ring, 4096, &fetch, mark);
	(void)dirty_ring_reset;
	return !(n == 2 && fetch == 2 && ring[0].flags == KVM_DIRTY_GFN_F_RESET);
}
