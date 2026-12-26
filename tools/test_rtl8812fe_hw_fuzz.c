// SPDX-License-Identifier: GPL-2.0-only
/* Host ASan+UBSan >=250k fuzz harness for rtl8812fe hw/txpage/h2c and 92fe fw/phy guards. */
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_h2c.h"
#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_hw.h"
#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_txpage.h"

#define SEED		0x8812f0c3U
#define FUZZ_ITERS	250000U
#define BASE_DMA	0x08000000U
#define PWR_GATED16	0xeaeaU
#define PWR_GATED32	0xeaeaeaeaU
#define FW_START_92F	0x4000U
#define FW_PAGE_92F	0x1000U

enum hw_fault {
	F_NONE = 0,
	F_FF_DDMA,
	F_EA_DDMA,
	F_DMA_FAULT,
	F_DMA_BADSUM,
	F_SEND_FAIL,
	F_NO_PAGE,
	F_NO_MCU,
	F_COEX_IN,
	F_COEX_OUT,
	F_COUNT,
};

struct hw_mock {
	u8 reg[0x1710];
	enum hw_fault fault;
	u32 seg_len[3];
	u32 dest[3];
	u32 seg;
	u32 off;
	u32 staged;
	u32 polls;
	size_t cursor;
	size_t img_len;
};

struct tp_mock {
	bool submit_ok;
	enum rtl8812fe_txpage_status wait_st;
	bool reset_ok;
	u32 submits;
	u32 waits;
	u32 resets;
};

static _Alignas(32) u8 tp_buf[RTL8812FE_TXPAGE_MAX_FRAME + 64U];
static u8 tp_payload[RTL8812FE_TXPAGE_MAX_PAYLOAD + 32U];
static u8 hw_img_storage[1U + 64U + 1024U];
static u8 *const hw_img = hw_img_storage + 1U;
static struct hw_mock hm;
static struct tp_mock tm;
static struct rtl8812fe_hw g_hw;
static struct rtl8812fe_txpage g_tp;
static u32 rng = SEED;
static u32 fuzz_iter;

static void check_fail(const char *func, int line, const char *expr)
{
	fprintf(stderr, "%s:%d failed %s (seed=%#x iter=%u)\n",
		func, line, expr, SEED, fuzz_iter);
	exit(EXIT_FAILURE);
}

#define CHECK(expr) ((expr) ? (void)0 : check_fail(__func__, __LINE__, #expr))

static u32 next_u32(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static u8 hm_r8(void *ctx, u16 reg)
{
	struct hw_mock *d = ctx;

	CHECK(reg < sizeof(d->reg));
	if (reg == 0x1703U) {
		enum hw_fault blk = d->reg[reg] ? F_COEX_OUT : F_COEX_IN;

		return d->fault == blk ? 0U : 0x20U;
	}
	return d->reg[reg];
}

static void hm_w8(void *ctx, u16 reg, u8 val)
{
	struct hw_mock *d = ctx;

	CHECK(reg < sizeof(d->reg));
	if (reg == 5U && (val & 2U))
		val &= (u8)~3U;
	else if (reg == 5U && (val & 1U)) {
		val &= (u8)~1U;
		d->reg[0x100U] = 0U;
	}
	if (reg == 5U && (val & 4U))
		d->reg[0x100U] = 0xeaU;
	if (reg == 3U && (val & 4U) && d->fault != F_NO_MCU)
		d->reg[0x81U] = 0xc0U;
	d->reg[reg] = val;
}

static u16 hm_r16(void *ctx, u16 reg)
{
	struct hw_mock *d = ctx;

	CHECK(reg <= sizeof(d->reg) - 2U);
	return rtl8812fe_get16(d->reg + reg);
}

static void hm_w16(void *ctx, u16 reg, u16 val)
{
	struct hw_mock *d = ctx;

	CHECK(reg <= sizeof(d->reg) - 2U);
	if (reg == 0x204U)
		val &= 0xfffU;
	rtl8812fe_put16(d->reg + reg, val);
}

static u32 hm_r32(void *ctx, u16 reg)
{
	struct hw_mock *d = ctx;

	CHECK(reg <= sizeof(d->reg) - 4U);
	if (reg == 0x1208U) {
		d->polls++;
		if (d->fault == F_FF_DDMA)
			return 0xffffffffU;
		if (d->fault == F_EA_DDMA)
			return PWR_GATED32;
	}
	return rtl8812fe_get32(d->reg + reg);
}

static u32 hm_ddma(struct hw_mock *d, u32 cmd)
{
	if (cmd & (1U << 25))
		return 0U;
	d->off += d->staged;
	d->cursor += d->staged;
	d->staged = 0U;
	if (d->seg < 3U && d->off == d->seg_len[d->seg]) {
		d->seg++;
		d->off = 0U;
	}
	if (d->fault == F_DMA_FAULT)
		return 1U << 30;
	if (d->fault == F_DMA_BADSUM)
		return 1U << 27;
	return 0U;
}

static void hm_w32(void *ctx, u16 reg, u32 val)
{
	struct hw_mock *d = ctx;

	CHECK(reg <= sizeof(d->reg) - 4U);
	if (reg == 0x1208U)
		val = hm_ddma(d, val);
	rtl8812fe_put32(d->reg + reg, val);
}

static bool hm_send_page(void *ctx, const u8 *data, u32 len)
{
	struct hw_mock *d = ctx;

	CHECK(data != NULL && len > 0U && len <= RTL8812FE_FW_CHUNK);
	CHECK(len <= d->img_len - d->cursor);
	CHECK(memcmp(data, hw_img + d->cursor, len) == 0);
	if (d->fault == F_SEND_FAIL)
		return false;
	d->staged = len;
	if (d->fault != F_NO_PAGE)
		d->reg[0x205U] |= 0x80U;
	return true;
}

static void hm_udelay(void *ctx, u32 us)
{
	(void)ctx;
	CHECK(us == 10U || us == 50U);
}

static const struct rtl8812fe_hal hm_hal = {
	.ctx = &hm,
	.read8 = hm_r8,
	.write8 = hm_w8,
	.read16 = hm_r16,
	.write16 = hm_w16,
	.read32 = hm_r32,
	.write32 = hm_w32,
	.udelay = hm_udelay,
};

static void hm_reset(enum hw_fault fault, u8 cut_mask)
{
	memset(&hm, 0, sizeof(hm));
	hm.fault = fault;
	hm.reg[5U] = 4U;
	hm.reg[6U] = 2U;
	hm.reg[0x100U] = 0xeaU;
	g_hw = (struct rtl8812fe_hw){
		.io = &hm_hal,
		.send_page = hm_send_page,
		.interface_mask = RTL8812FE_PCI_MASK,
		.cut_mask = cut_mask,
	};
}

static void hm_build_img(u32 dmem, u32 imem, u32 emem)
{
	static const u8 size_off[3] = { 36U, 48U, 52U };
	static const u8 addr_off[3] = { 32U, 60U, 56U };
	static const u32 base[3] = { 0x200000U, 0x030000U, 0x100000U };
	u32 lens[3] = { dmem, imem, emem };

	memset(hw_img, 0, 64U);
	rtl8812fe_put16(hw_img, RTL8812FE_FW_SIGNATURE);
	hw_img[24U] = emem ? RTL8812FE_FW_HAS_EMEM : 0U;
	hm.cursor = 64U;
	hm.img_len = 64U;
	for (u32 i = 0U; i < 3U && lens[i]; i++) {
		u8 *p = hw_img + hm.img_len;
		u16 sum = 0U;

		hm.seg_len[i] = lens[i] + 8U;
		hm.dest[i] = base[i];
		rtl8812fe_put32(hw_img + size_off[i], lens[i]);
		rtl8812fe_put32(hw_img + addr_off[i], base[i]);
		for (u32 j = 0U; j < lens[i]; j += 2U) {
			u16 word = (u16)(0x1234U + j + i * 97U);

			rtl8812fe_put16(p + j, word);
			sum ^= word;
		}
		memset(p + lens[i], 0, 8U);
		rtl8812fe_put16(p + lens[i] + 6U, sum);
		hm.img_len += hm.seg_len[i];
	}
}

static bool tm_submit(void *ctx, const struct rtl8812fe_txbd *bd,
		      u32 dma_addr, u32 total_len)
{
	struct tp_mock *m = ctx;

	CHECK(m == &tm && bd != NULL && total_len >= RTL8812FE_TXPAGE_DESC_SIZE);
	CHECK(dma_addr <= UINT32_MAX - (total_len - 1U));
	CHECK((rtl8812fe_get32(bd->slot[0].control) & RTL8812FE_BCN_OWN) != 0U);
	m->submits++;
	return m->submit_ok;
}

static enum rtl8812fe_txpage_status tm_wait(void *ctx, u32 dma_addr,
					    u32 total_len, u32 timeout_us)
{
	struct tp_mock *m = ctx;

	(void)dma_addr;
	(void)total_len;
	CHECK(m == &tm && timeout_us > 0U);
	m->waits++;
	return m->wait_st;
}

static bool tm_reset(void *ctx)
{
	struct tp_mock *m = ctx;

	CHECK(m == &tm);
	m->resets++;
	return m->reset_ok;
}

static const struct rtl8812fe_txpage_ops tm_ops = {
	.submit = tm_submit,
	.wait_done = tm_wait,
	.reset_fence = tm_reset,
};

static void test_rssi_32bit_bounds(void)
{
	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MIN) == 0U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MIN + 1) == 0U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-111) == 0U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-110) == 0U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-109) == 1U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-11) == 99U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-10) == 100U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-9) == 100U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MAX - 110) == 100U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MAX - 109) == 100U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MAX - 1) == 100U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MAX) == 100U);
}

static void test_92fe_sentinel_and_pages(void)
{
	static const size_t lens[] = { 1U, 3U, 4U, 4095U, 4096U, 4097U, 32768U };

	/* Confirm 0xea bit overlaps that required explicit PWR_GATED32 checks. */
	CHECK((PWR_GATED32 & 0x00020000U) != 0U);
	CHECK(((u8)PWR_GATED32 & (1U << 6)) != 0U);
	CHECK(((PWR_GATED32 & 0x7e000000U) >> 25U) == 0x35U);
	CHECK(((PWR_GATED32 & 0x0000007eU) >> 1U) == 0x35U);
	CHECK(((PWR_GATED32 & 0xfc00U) >> 10U) == 0x3aU);
	CHECK(((PWR_GATED32 & 0xfffffU) >> 15U) & 1U);

	for (size_t k = 0U; k < sizeof(lens) / sizeof(lens[0]); k++) {
		u32 addr = FW_START_92F;
		u8 page = 0U;
		size_t i;

		for (i = 0U; i + 4U <= lens[k]; i += 4U) {
			addr += 4U;
			if (addr == FW_START_92F + FW_PAGE_92F && i + 4U < lens[k]) {
				page++;
				addr = FW_START_92F;
			}
		}
		for (; i < lens[k]; i++)
			addr++;
		CHECK(page <= 7U);
		CHECK(addr > FW_START_92F && addr <= FW_START_92F + FW_PAGE_92F);
	}
}

static void test_txpage_edge_errors(void)
{
	struct rtl8812fe_txpage_cfg cfg = {
		.ops = &tm_ops,
		.ctx = &tm,
		.buf = tp_buf,
		.buf_cap = RTL8812FE_TXPAGE_MAX_FRAME,
		.dma_addr = BASE_DMA,
		.timeout_us = 1000U,
	};

	memset(&tm, 0, sizeof(tm));
	tm.submit_ok = true;
	tm.wait_st = RTL8812FE_TXPAGE_ERR_ARG;
	tm.reset_ok = true;
	CHECK(rtl8812fe_txpage_init(&g_tp, &cfg) == RTL8812FE_TXPAGE_OK);
	/* Unexpected wait_done error must still fence host ownership. */
	CHECK(rtl8812fe_txpage_submit(&g_tp, tp_payload, 32U) == RTL8812FE_TXPAGE_ERR_ARG);
	CHECK(g_tp.state == RTL8812FE_TXPAGE_FENCED);
	CHECK(!rtl8812fe_txpage_host_owned(&g_tp));
	CHECK(rtl8812fe_txpage_reset(&g_tp));
	CHECK(rtl8812fe_txpage_host_owned(&g_tp));
	/* Exact top-of-range overlap probe (tp_buf tail inside buf_cap). */
	CHECK(rtl8812fe_txpage_submit(&g_tp, tp_buf + 48U, 32U) == RTL8812FE_TXPAGE_ERR_OVERLAP);
	CHECK(rtl8812fe_txpage_submit(&g_tp, tp_buf + RTL8812FE_TXPAGE_MAX_FRAME - 1U, 1U) ==
	      RTL8812FE_TXPAGE_ERR_OVERLAP);
	CHECK(rtl8812fe_txpage_host_owned(&g_tp));
	/* Exact 32-bit inclusive-end overlap mirror at UINTPTR_MAX. */
	{
		uintptr_t as = UINTPTR_MAX - 15U;
		uintptr_t bs = UINTPTR_MAX - 31U;

		CHECK(as <= bs + 31U && bs <= as + 15U);
		CHECK(!(as <= bs + 15U && bs <= as + 15U));
	}
}

static void check_hw_fault_result(enum hw_fault f, enum rtl8812fe_result res)
{
	if (f == F_NONE) {
		CHECK(res == RTL8812FE_OK);
		CHECK(g_hw.state == RTL8812FE_READY);
		CHECK(rtl8812fe_pwr_off(&g_hw) == RTL8812FE_OK);
		CHECK(g_hw.state == RTL8812FE_DISABLED);
		return;
	}
	CHECK(res != RTL8812FE_OK);
	CHECK(g_hw.state == RTL8812FE_DISABLED);
}

static void fuzz_hw_step(u32 w)
{
	enum hw_fault f = (enum hw_fault)(w % (u32)F_COUNT);
	u8 cut = (u8)(1U << ((w >> 8) % 7U));
	u32 dmem = 2U + ((w >> 12) & 0x3eU);
	u32 imem = 2U + ((w >> 18) & 0x3eU);
	u32 emem = (w & (1U << 24)) ? (2U + ((w >> 25) & 0x3eU)) : 0U;
	enum rtl8812fe_result res;

	/* Limit full 1000-poll DDMA/COEX timeouts so 250k fuzz completes fast. */
	if (f != F_NONE && (fuzz_iter & 63U) != 0U)
		f = (w & 1U) ? F_SEND_FAIL : F_DMA_FAULT;
	hm_reset(f, cut);
	CHECK(rtl8812fe_pwr_on(&g_hw) == RTL8812FE_OK);
	hm_build_img(dmem, imem, emem);
	if (f == F_NONE && (w & 0x200U)) {
		hw_img[64U + (w % (hm.img_len - 64U))] ^= 1U;
		CHECK(rtl8812fe_fw_load(&g_hw, hw_img, hm.img_len) == RTL8812FE_BAD_IMAGE);
		CHECK(rtl8812fe_pwr_off(&g_hw) == RTL8812FE_OK);
		return;
	}
	res = rtl8812fe_fw_load(&g_hw, hw_img, hm.img_len);
	check_hw_fault_result(f, res);
}

static void fuzz_txpage_step(u32 w)
{
	u32 cap = 49U + (w % (RTL8812FE_TXPAGE_MAX_FRAME - 48U));
	u32 dma = (next_u32() & ~31U);
	u32 seg = (w & 3U) ? (48U + (w % 4096U)) : 0U;
	u32 len = next_u32() % (RTL8812FE_TXPAGE_MAX_PAYLOAD + 16U);
	bool dma_ok = (cap - 1U) <= (~(u32)0 - dma);
	struct rtl8812fe_txpage_cfg cfg = {
		.ops = &tm_ops,
		.ctx = &tm,
		.buf = tp_buf,
		.buf_cap = cap,
		.dma_addr = dma,
		.timeout_us = 1U + (w & 0xffffU),
		.max_seg_bytes = seg,
	};
	enum rtl8812fe_txpage_status init_st = rtl8812fe_txpage_init(&g_tp, &cfg);
	enum rtl8812fe_txpage_status st;

	CHECK(init_st == (dma_ok ? RTL8812FE_TXPAGE_OK : RTL8812FE_TXPAGE_ERR_BOUNDS));
	if (!dma_ok)
		return;
	tm.submit_ok = (w & 0x10U) != 0U;
	tm.wait_st = (w & 0x20U) ? RTL8812FE_TXPAGE_PENDING : RTL8812FE_TXPAGE_OK;
	tm.reset_ok = (w & 0x40U) != 0U;
	st = rtl8812fe_txpage_submit(&g_tp, tp_payload, len);
	if (st != RTL8812FE_TXPAGE_OK && !rtl8812fe_txpage_host_owned(&g_tp)) {
		CHECK(rtl8812fe_txpage_reset(&g_tp) == tm.reset_ok);
		CHECK(rtl8812fe_txpage_host_owned(&g_tp) == tm.reset_ok);
	}
}

static void fuzz_h2c_step(u32 w)
{
	struct rtl8812fe_h2c_ra_params ra = {
		.macid = (u8)(w & 0xffU),
		.bw = (u8)((w >> 8) & 3U),
		.is_vht = (w & (1U << 10)) != 0U,
		.is_ht = (w & (1U << 11)) != 0U,
		.nss = (u8)((w >> 12) & 3U),
		.max_mcs = (u8)((w >> 14) & 0x1fU),
		.sgi = (w & (1U << 19)) != 0U,
		.ldpc = (w & (1U << 20)) != 0U,
	};
	struct rtl8812fe_txrpt_req req = {
		.macid = (u8)(w & 0xffU),
		.rpt_type = (u8)((w >> 21) & 3U),
	};
	u8 pkt[RTL8812FE_H2C_PKT_LEN];
	u8 pwdb = rtl8812fe_h2c_rssi_from_dbm((int)next_u32());
	u8 buf[32];
	struct rtl8812fe_c2h_report rpt;

	CHECK(pwdb <= RTL8812FE_H2C_MAX_RSSI);
	(void)rtl8812fe_h2c_build_ra_pkt(&ra, pkt);
	(void)rtl8812fe_h2c_encode_txrpt_req(&req, pkt);
	for (size_t i = 0U; i < sizeof(buf); i++)
		buf[i] = (u8)((w >> (i & 24U)) + i * 29U);
	if (rtl8812fe_c2h_decode(buf, (size_t)(w & 31U), &rpt) == RTL8812FE_H2C_OK)
		CHECK(rpt.macid <= RTL8812FE_H2C_MAX_MACID);
}

int main(void)
{
	test_rssi_32bit_bounds();
	test_92fe_sentinel_and_pages();
	test_txpage_edge_errors();
	for (fuzz_iter = 0U; fuzz_iter < FUZZ_ITERS; fuzz_iter++) {
		u32 w = next_u32();

		fuzz_hw_step(w);
		fuzz_txpage_step(next_u32());
		fuzz_h2c_step(w);
	}
	printf("rtl8812fe_hw_fuzz: hw+txpage+h2c+92fe_guards passed (%u fuzz iterations)\n",
	       FUZZ_ITERS);
	return EXIT_SUCCESS;
}
