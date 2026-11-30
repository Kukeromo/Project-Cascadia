// SPDX-License-Identifier: GPL-2.0-only
/* Memory-only checkpoint, remount and error-injection tests for the 080100P. */
#include "sftl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(SFTL_NUM_SB == 1056, "requires the 080100P writer profile");

#define SOURCE_SB 1u
#define TARGET_SB (SFTL_NUM_SB - 1)
#define TEST_ROWS (SFTL_BANKS * SFTL_MLC_PAGES)

struct page {
	u8 bytes[SFTL_PAGE_SIZE];
	u8 meta[SFTL_META_PAGE];
};

struct media {
	struct page *pages[SFTL_NUM_SB][TEST_ROWS];
	unsigned int programs, erases;
	bool interrupted, corrupt_meta, fail_erase;
};

static int read_page(void *hw, unsigned int bank, unsigned int block, unsigned int page,
		     bool slc, u8 *bytes, u8 *meta, u8 *st)
{
	struct media *m = hw;
	u32 row = page * SFTL_BANKS + bank;
	struct page *p;

	if (slc) {
		static const u32 signature[] = {
			0x776d7278, 0, 6, 1, 1, 0, 2, 2, 0x20000, 0, 1, 0, 16, 2,
		};
		unsigned int i;

		assert(bank == 0 && block == SFTL_BLOCKS - 1 && page == 0);
		memset(bytes, 0, SFTL_PAGE_SIZE);
		sftl_put32(bytes + 32, 1);
		sftl_put32(bytes + 36, 0x600);
		for (i = 0; i < sizeof(signature) / sizeof(signature[0]); i++)
			sftl_put32(bytes + 128 + 4 * i, signature[i]);
		*st = SFTL_ST_OK;
		return 0;
	}
	assert(block < SFTL_NUM_SB && bank < SFTL_BANKS);
	p = row < TEST_ROWS ? m->pages[block][row] : NULL;
	*st = p ? SFTL_ST_OK : SFTL_ST_ERASED;
	if (p) {
		memcpy(bytes, p->bytes, SFTL_PAGE_SIZE);
		memcpy(meta, p->meta, SFTL_META_PAGE);
		if (m->corrupt_meta)
			meta[1] ^= 1;
	} else {
		memset(bytes, 0xff, SFTL_PAGE_SIZE);
		memset(meta, 0xff, SFTL_META_PAGE);
	}
	return 0;
}

static int program(void *hw, const struct sftl_prog *prog, unsigned int n)
{
	struct media *m = hw;
	unsigned int i;

	m->programs++;
	for (i = 0; i < n; i++) {
		const struct sftl_prog *p = &prog[i];
		u32 row = p->page * SFTL_BANKS + p->bank;
		struct page *stored;

		assert(!p->slc && p->block < SFTL_NUM_SB && row < TEST_ROWS);
		assert(!m->pages[p->block][row]);
		stored = malloc(sizeof(*stored));
		assert(stored);
		memcpy(stored->bytes, p->data, SFTL_PAGE_SIZE);
		memcpy(stored->meta, p->meta, SFTL_META_PAGE);
		m->pages[p->block][row] = stored;
		if (m->interrupted)
			return -EIO;
	}
	return 0;
}

static int erase(void *hw, unsigned int bank, unsigned int sb)
{
	struct media *m = hw;
	unsigned int row;

	assert(sb < SFTL_NUM_SB && bank < SFTL_BANKS);
	m->erases++;
	if (m->fail_erase)
		return -EIO;
	for (row = bank; row < TEST_ROWS; row += SFTL_BANKS) {
		free(m->pages[sb][row]);
		m->pages[sb][row] = NULL;
	}
	return 0;
}

static void init(struct sftl *fs, struct media *m)
{
	static const struct sftl_ops ops = { read_page, erase, program };
	u32 sb, b;

	assert(!sftl_init(fs, &ops, m));
	fs->reported_lbas = SFTL_TOTAL_LBAS - 16;
	fs->sig_bank = 0;
	fs->sig_block = SFTL_BLOCKS - 1;
	for (sb = 0; sb < SFTL_NUM_SB; sb++) {
		if ((sb < SOURCE_SB || sb > 16) && sb != TARGET_SB)
			continue;
		fs->shape[sb].width = SFTL_BANKS;
		for (b = 0; b < SFTL_BANKS; b++)
			fs->shape[sb].bank[b] = b;
		fs->rec[sb].type = SFTL_SB_ERASED;
	}
}

static void seed(struct media *m, u32 length)
{
	struct sftl fs;
	u32 n, i;
	u8 *pages = malloc(SFTL_CTX_MAX_PAGES * SFTL_PAGE_SIZE);
	u8 *metas = malloc(SFTL_CTX_MAX_PAGES * SFTL_META_PAGE);

	assert(pages && metas);
	init(&fs, m);
	fs.total_lbas = SFTL_TOTAL_LBAS;
	assert(!sftl_map_init(&fs.map, fs.total_lbas));
	fs.ctx_lbas = length;
	fs.rec[SOURCE_SB].type = SFTL_SB_CONTEXT;
	assert(!sftl_ctx_build(&fs, SOURCE_SB, 100, pages, metas, &n));
	assert(n == length);
	for (i = 0; i < n / SFTL_LBAS_PER_PAGE; i++) {
		struct page *p = malloc(sizeof(*p));

		assert(p);
		memcpy(p->bytes, pages + i * SFTL_PAGE_SIZE, SFTL_PAGE_SIZE);
		memcpy(p->meta, metas + i * SFTL_META_PAGE, SFTL_META_PAGE);
		m->pages[SOURCE_SB][i] = p;
	}
	free(pages);
	free(metas);
	sftl_exit(&fs);
}

static void reopen(struct sftl *fs, struct media *m)
{
	init(fs, m);
	assert(!sftl_scan(fs));
	assert(!sftl_load_context(fs));
	assert(!sftl_replay(fs));
}

enum scenario {
	CHECKPOINT, GROW, PARTIAL, BAD_VERIFY, BAD_ERASE, UNKNOWN, FRAGMENTED,
	CONFLICTING_MAP, MAPPED_SPARES,
};

static void check(u32 length, enum scenario scenario)
{
	struct media *m = calloc(1, sizeof(*m));
	struct sftl fs;
	u32 sb, i;
	u8 bytes[SFTL_LBA_SIZE] = { 0 };

	assert(m);
	seed(m, length);
	reopen(&fs, m);
	assert(fs.ctx_sb == SOURCE_SB && fs.ctx_lbas == length);
	if (scenario == UNKNOWN) {
		fs.probe[2].first_type = 0;
		assert(sftl_writer_start(&fs, 16) < 0 && !fs.wr);
		assert(!m->programs && !m->erases);
		goto out;
	}
	if (scenario == CONFLICTING_MAP) {
		/* Original checkpoint marks this block erased, yet it contains
		 * an older user page and the reconstructed map uses its LBA. */
		fs.probe[2].first_type = SFTL_MT_USER;
		assert(!sftl_map_set(&fs.map, 0, sftl_vba(2, 0)));
		assert(sftl_writer_start(&fs, 16) < 0 && !fs.wr);
		assert(!m->programs && !m->erases);
		goto out;
	}
	assert(!sftl_writer_start(&fs, 16) && fs.wr->verify_every == 1);
	if (scenario == MAPPED_SPARES) {
		for (sb = 0; sb < SFTL_NUM_SB; sb++)
			if (fs.shape[sb].width && fs.rec[sb].type == SFTL_SB_ERASED)
				fs.rec[sb].valid = 1;
		assert(sftl_write(&fs, 0, 1, bytes) == -ENOSPC);
		assert(!m->programs && !m->erases);
		goto out;
	}
	if (scenario == FRAGMENTED) {
		/* Two scattered LBAs per page, in separate passes. The second
		 * frontier needs four entries per page plus its final PAD runs. */
		memset(bytes, 0xa5, sizeof(bytes));
		for (i = 0; i < 620; i++)
			assert(!sftl_write(&fs, i * 4 + 3, 1, bytes));
		assert(!sftl_writer_seal(&fs));
		memset(bytes, 0x36, sizeof(bytes));
		for (i = 0; i < 620; i++)
			assert(!sftl_write(&fs, i * 4 + 1, 1, bytes));
		assert(!sftl_checkpoint(&fs));
		sftl_writer_stop(&fs);
		sftl_exit(&fs);
		reopen(&fs, m);
		assert(!fs.replay_applied);
		for (i = 0; i < 620; i++) {
			assert(!sftl_read_lba(&fs, i * 4 + 1, bytes, NULL));
			assert(bytes[0] == 0x36);
			assert(!sftl_read_lba(&fs, i * 4 + 3, bytes, NULL));
			assert(bytes[0] == 0xa5);
		}
		goto out;
	}
	if (scenario == BAD_ERASE || scenario == BAD_VERIFY) {
		m->fail_erase = scenario == BAD_ERASE;
		m->corrupt_meta = scenario == BAD_VERIFY;
		assert(sftl_write(&fs, 0, 1, bytes) < 0);
		assert(fs.wr->wedged && sftl_checkpoint(&fs) < 0);
		assert(m->programs == (scenario == BAD_VERIFY ? 1u : 0u));
		assert(m->erases == (scenario == BAD_VERIFY ? SFTL_BANKS : 1u));
		goto out;
	}
	if (scenario == GROW) {
		/* At one mapped LBA every other LBA, 4097 entries exceed 16
		 * tree LBAs. All VBAs stay inside the declared bank geometry. */
		for (i = 0; i < 4097; i++)
			assert(!sftl_map_set(&fs.map, i * 2, sftl_vba(2, 0) + i));
	}
	m->interrupted = scenario == PARTIAL;
	fs.rec[TARGET_SB].type = SFTL_SB_CONTEXT;
	if (m->interrupted) {
		assert(sftl_context_write(&fs, TARGET_SB) < 0 && fs.wr->wedged);
		assert(sftl_checkpoint(&fs) < 0);
	} else {
		assert(!sftl_context_write(&fs, TARGET_SB));
	}
	assert(m->programs == 1 && !m->erases);
	sftl_writer_stop(&fs);
	sftl_exit(&fs);
	reopen(&fs, m);
	if (m->interrupted) {
		assert(fs.ctx_sb == SOURCE_SB && fs.ctx_lbas == length);
		assert(sftl_writer_start(&fs, 16) < 0 && !fs.wr);
		assert(m->programs == 1 && !m->erases);
	} else {
		assert(fs.ctx_sb == TARGET_SB);
		assert(fs.ctx_lbas == (scenario == GROW ? 56u : length));
		if (scenario == GROW) {
			for (i = 0; i < 4097; i++)
				assert(sftl_map_get(&fs.map, i * 2) == sftl_vba(2, 0) + i);
		}
	}
out:
	sftl_writer_stop(&fs);
	sftl_exit(&fs);
	for (sb = 0; sb < SFTL_NUM_SB; sb++)
		for (i = 0; i < TEST_ROWS; i++)
			free(m->pages[sb][i]);
	free(m);
}

int main(void)
{
	check(40, CHECKPOINT);
	check(56, CHECKPOINT);
	check(40, GROW);
	check(40, PARTIAL);
	check(40, BAD_VERIFY);
	check(40, BAD_ERASE);
	check(40, UNKNOWN);
	check(40, FRAGMENTED);
	check(40, CONFLICTING_MAP);
	check(40, MAPPED_SPARES);
	puts("080100P memory-only writer tests passed");
	return 0;
}
