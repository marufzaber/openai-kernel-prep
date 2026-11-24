// SPDX-License-Identifier: GPL-2.0
#include <linux/dma-mapping.h>
#include <linux/module.h>

static int demo_setup_dma(struct device *dev)
{
	/* Declare what the device can address. Fall back to 32 bits. */
	if (dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64)) &&
	    dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32)))
		return -ENODEV;         /* no usable DMA: don't use it at all */
	return 0;
}

/* Streaming mapping: one buffer, one transfer, one direction. */
static int demo_tx(struct device *dev, void *buf, size_t len)
{
	dma_addr_t handle;

	handle = dma_map_single(dev, buf, len, DMA_TO_DEVICE);
	if (dma_mapping_error(dev, handle))
		return -ENOMEM;

	/*
	 * The device owns the buffer now. Program `handle` (not a virtual or
	 * physical address) into the hardware, start the transfer, and wait
	 * for its completion interrupt. The CPU must not touch buf meanwhile.
	 */

	dma_unmap_single(dev, handle, len, DMA_TO_DEVICE);      /* CPU owns it again */
	return 0;
}

static int __init demo_init(void) { (void)demo_setup_dma; (void)demo_tx; return 0; }
module_init(demo_init);
MODULE_LICENSE("GPL");
