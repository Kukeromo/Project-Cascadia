/* SPDX-License-Identifier: GPL-2.0-only */
/* Interface between the PPN controller driver and the Swiss FTL. */
#ifndef APPLE_PPN_H
#define APPLE_PPN_H

#include <linux/types.h>

struct apple_ppn;
struct sftl_prog;

/* Grab the single bound controller, or NULL if none is bound. */
/* An older installer embeds the Hynix FTL. It must not bind this writer. */
#if defined(SFTL_080100P_WRITE) || defined(CONFIG_APPLE_SFTL_080100P_WRITE)
#define apple_ppn_get apple_ppn_get_080100p_v1
#endif
struct apple_ppn *apple_ppn_get(void);
void apple_ppn_put(struct apple_ppn *ppn);

/* True when the controller was loaded with allow_write=1. */
bool apple_ppn_write_allowed(struct apple_ppn *ppn);

int apple_ppn_read_page(struct apple_ppn *ppn, unsigned int bank,
			unsigned int block, unsigned int page, bool slc,
			u8 *data, u8 *meta, u8 *status);
int apple_ppn_erase(struct apple_ppn *ppn, unsigned int bank,
		    unsigned int block);
int apple_ppn_program(struct apple_ppn *ppn, const struct sftl_prog *pages,
		      unsigned int n);

#endif
