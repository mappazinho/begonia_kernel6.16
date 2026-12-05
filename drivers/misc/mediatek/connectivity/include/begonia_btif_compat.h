/* SPDX-License-Identifier: GPL-2.0 */
/* Replacements for the vendor platform headers used by BTIF (included via begonia_connsys_compat.h) */
#ifndef BEGONIA_BTIF_COMPAT_H
#define BEGONIA_BTIF_COMPAT_H

#include <linux/io.h>
#include "begonia_connsys_compat.h"

#define IOMEM(a) ((void __force __iomem *)(a))
#define mt_reg_sync_writeb(v, a) do { writeb(v, IOMEM(a)); mb(); } while (0)
#define mt_reg_sync_writew(v, a) do { writew(v, IOMEM(a)); mb(); } while (0)
#define mt_reg_sync_writel(v, a) do { writel(v, IOMEM(a)); mb(); } while (0)

/* DMA buffers come from a 32-bit mask, so the 4 GB high-address bits stay unused */
static inline unsigned int enable_4G(void)
{
	return 0;
}

static inline void mt_irq_dump_status(unsigned int irq)
{
	pr_info("begonia-connsys: GIC status dump for irq %u not implemented\n", irq);
}

#endif /* BEGONIA_BTIF_COMPAT_H */
