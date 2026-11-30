// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the 080100P context parser on fabricated pages without a raw dump. */
#include "sftl.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum sample {
	COMPACT, FULL, GAP, BAD_BASE, BAD_ORDER, TRUNCATED, OVERFLOW, BAD_VBA, BAD_PADDING,
};

static int read_sample(void *arg, unsigned int bank, unsigned int block,
		       unsigned int page, bool slc, u8 *data, u8 *meta, u8 *status)
{
	static const u8 flags[] = {1, 2, 3, 5, 5, 6, 4, 4, 4, 4, 4, 4, 4, 4};
	enum sample mode = *(const enum sample *)arg;
	u32 row = page * SFTL_BANKS + bank;
	u32 rows = mode == FULL ? 14 : 10;
	u32 slot;

	assert(block == 1 && !slc);
	memset(data, 0xff, SFTL_PAGE_SIZE);
	memset(meta, 0xff, SFTL_META_PAGE);
	if (row >= rows && !(mode == GAP && row == 12)) {
		*status = SFTL_ST_ERASED;
		return 0;
	}
	*status = SFTL_ST_OK;
	for (slot = 0; slot < 4; slot++) {
		u8 *m = meta + slot * SFTL_META_LBA;

		m[0] = SFTL_MT_CONTEXT;
		m[1] = flags[row];
		sftl_put48(m + 2, 100 + row * 4 + slot);
	}
	if (!row) {
		sftl_put32(data, 1);
		sftl_put32(data + 4, mode == BAD_BASE ? 2 : 1);
		sftl_put32(data + SFTL_PAGE_SIZE - 4, SFTL_NUM_SB);
	}
	if (row == 6) {
		/* Header LBA 0 mapped to sb 2's final available slot, then holes. */
		sftl_put32(data, 0);
		sftl_put32(data + 4, 0xfffffff0u);
		sftl_put32(data + 8, sftl_vba(2, mode == BAD_VBA ? 1024 : 1023));
		sftl_put32(data + 12, 1);
		sftl_put32(data + 16, SFTL_UNMAPPED);
		sftl_put32(data + 20, mode == OVERFLOW ? 0xffffffffu :
			   SFTL_TOTAL_LBAS - 1 - (mode == TRUNCATED));
		if (mode == BAD_ORDER)
			sftl_put48(meta + 2, 101);
		if (mode == BAD_PADDING)
			sftl_put32(data + 2 * SFTL_LBA_SIZE, 0);
	}
	return 0;
}

static void check(enum sample mode)
{
	static const struct sftl_ops ops = { .read_page = read_sample };
	static struct sftl fs;
	unsigned int b;
	int ret;

	assert(!sftl_init(&fs, &ops, &mode));
	fs.n_ctx = 1;
	fs.ctx_list[0] = 1;
	fs.probe[1].first_weave = 100;
	fs.shape[1].width = SFTL_BANKS;
	for (b = 0; b < SFTL_BANKS; b++)
		fs.shape[1].bank[b] = b;
	fs.shape[2].width = 1;
	fs.shape[2].bank[0] = 0;
	ret = sftl_load_context(&fs);
	if (mode == COMPACT || mode == FULL) {
		assert(!ret && fs.mapped_before == 1);
		assert(fs.ctx_lbas == (mode == COMPACT ? 40u : 56u));
		assert(sftl_map_get(&fs.map, 0) == sftl_vba(2, 1023));
		assert(sftl_map_get(&fs.map, SFTL_TOTAL_LBAS - 1) == SFTL_UNMAPPED);
	} else {
		assert(ret != 0);
	}
	sftl_exit(&fs);
}

int main(void)
{
	enum sample mode;

	for (mode = COMPACT; mode <= BAD_PADDING; mode++)
		check(mode);
	puts("080100P read-only context tests passed");
	return 0;
}
