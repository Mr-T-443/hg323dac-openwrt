// SPDX-License-Identifier: GPL-2.0-only
/* Standalone host C11 test for RTL8812FE txsc, TXDESC DW3/DW4/DW5, and VHT/HT rates. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_proto.h"

#define SEED		0x8812f005U
#define FUZZ_ITERS	100000U

#if defined(__GNUC__) || defined(__clang__)
#define TEST_NOINLINE __attribute__((noinline))
#else
#define TEST_NOINLINE
#endif

#define DW3_KNOWN_MASK	(RTL8812FE_TX_DW3_USERATE | RTL8812FE_TX_DW3_DISDATAFB | \
			 RTL8812FE_TX_DW3_RTSEN)
#define DW4_RATE_MASK	0x7fU
#define DW4_FB_MASK	(0x1fU << RTL8812FE_TX_DW4_DATA_FB_SH)
#define DW4_RTS_FB_MASK	(0x0fU << RTL8812FE_TX_DW4_RTS_FB_SH)
#define DW4_RTS_MASK	(0x1fU << RTL8812FE_TX_DW4_RTSRATE_SH)
#define DW5_SC_MASK	0x0fU
#define DW5_BW_MASK	(0x03U << RTL8812FE_TX_DW5_DATA_BW_SH)
#define DW5_ANT_MASK	(0x0fU << RTL8812FE_TX_DW5_TX_ANT_SH)

_Static_assert((RTL8812FE_TX_DW3_USERATE & RTL8812FE_TX_DW3_DISDATAFB) == 0U, "DW3");
_Static_assert((RTL8812FE_TX_DW3_USERATE & RTL8812FE_TX_DW3_RTSEN) == 0U, "DW3 RTS");
_Static_assert((DW4_RATE_MASK & DW4_FB_MASK) == 0U, "DW4 rate/fb");
_Static_assert((DW4_FB_MASK & DW4_RTS_FB_MASK) == 0U, "DW4 fb/rtsfb");
_Static_assert((DW4_RTS_FB_MASK & RTL8812FE_TX_DW4_RTY_LMT_EN) == 0U, "DW4 rtsfb/rty");
_Static_assert((RTL8812FE_TX_DW4_RTY_LMT_EN & DW4_RTS_MASK) == 0U, "DW4 rty/rts");
_Static_assert((DW5_SC_MASK & RTL8812FE_TX_DW5_DATA_SHORT) == 0U, "DW5 sc/sgi");
_Static_assert((RTL8812FE_TX_DW5_DATA_SHORT & DW5_BW_MASK) == 0U, "DW5 sgi/bw");
_Static_assert((DW5_BW_MASK & DW5_ANT_MASK) == 0U, "DW5 bw/ant");
_Static_assert(RTL8812FE_TX_RATE_VHT1SS_MCS9 == RTL8812FE_TX_RATE_VHT1SS_MCS0 + 9U, "VHT1SS");
_Static_assert(RTL8812FE_TX_RATE_VHT2SS_MCS0 == RTL8812FE_TX_RATE_VHT1SS_MCS9 + 1U, "VHT2SS");
_Static_assert(RTL8812FE_TX_RATE_VHT2SS_MCS9 == RTL8812FE_TX_RATE_VHT2SS_MCS0 + 9U, "VHT2SS9");

struct chan_expect {
	u8 hw_bw;
	u16 pri_freq;
	u16 center_freq;
	u8 pri20;
	u8 pri40;
	u8 reg_sc;
};

static u32 rng = SEED;
static u32 fuzz_iter;

static void check(bool ok, const char *expr, const char *func, int line)
{
	if (ok)
		return;
	fprintf(stderr, "%s:%d failed %s (seed=%#x iter=%u)\n",
		func, line, expr, SEED, fuzz_iter);
	exit(EXIT_FAILURE);
}

#define CHECK(expr) check((expr), #expr, __func__, __LINE__)

static u32 next_u32(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static void check_chan_table(const struct chan_expect *tbl, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		u8 pri20 = 0xffU;
		u8 pri40 = 0xffU;

		CHECK(rtl8812fe_tx_pri_idx(tbl[i].hw_bw, tbl[i].pri_freq,
					   tbl[i].center_freq, &pri20, &pri40));
		CHECK(pri20 == tbl[i].pri20);
		CHECK(pri40 == tbl[i].pri40);
		CHECK(rtl8812fe_tx_data_sc_byte(pri20, pri40) == tbl[i].reg_sc);
	}
}

static TEST_NOINLINE void test_channels_20(void)
{
	static const struct chan_expect tbl[] = {
		{ RTL8812FE_BW_20MHZ, 5180, 5180, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5200, 5200, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5220, 5220, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5240, 5240, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5745, 5745, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5765, 5765, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5785, 5785, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5805, 5805, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5825, 5825, 0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5180, 0,    0, 0, 0x00 },
		{ RTL8812FE_BW_20MHZ, 5825, 0,    0, 0, 0x00 },
	};

	check_chan_table(tbl, sizeof(tbl) / sizeof(tbl[0]));
}

static TEST_NOINLINE void test_channels_40_80(void)
{
	static const struct chan_expect tbl[] = {
		/* HT40 / VHT40 in UNII-1 and UNII-3 */
		{ RTL8812FE_BW_40MHZ, 5180, 5190, 2, 0, 0x02 },
		{ RTL8812FE_BW_40MHZ, 5200, 5190, 1, 0, 0x01 },
		{ RTL8812FE_BW_40MHZ, 5220, 5230, 2, 0, 0x02 },
		{ RTL8812FE_BW_40MHZ, 5240, 5230, 1, 0, 0x01 },
		{ RTL8812FE_BW_40MHZ, 5745, 5755, 2, 0, 0x02 },
		{ RTL8812FE_BW_40MHZ, 5765, 5755, 1, 0, 0x01 },
		{ RTL8812FE_BW_40MHZ, 5785, 5795, 2, 0, 0x02 },
		{ RTL8812FE_BW_40MHZ, 5805, 5795, 1, 0, 0x01 },
		/* VHT80 in UNII-1 and UNII-3 (all 4 subchannels) */
		{ RTL8812FE_BW_80MHZ, 5180, 5210, 4, 10, 0xa4 },
		{ RTL8812FE_BW_80MHZ, 5200, 5210, 2, 10, 0xa2 },
		{ RTL8812FE_BW_80MHZ, 5220, 5210, 1, 9,  0x91 },
		{ RTL8812FE_BW_80MHZ, 5240, 5210, 3, 9,  0x93 },
		{ RTL8812FE_BW_80MHZ, 5745, 5775, 4, 10, 0xa4 },
		{ RTL8812FE_BW_80MHZ, 5765, 5775, 2, 10, 0xa2 },
		{ RTL8812FE_BW_80MHZ, 5785, 5775, 1, 9,  0x91 },
		{ RTL8812FE_BW_80MHZ, 5805, 5775, 3, 9,  0x93 },
	};

	check_chan_table(tbl, sizeof(tbl) / sizeof(tbl[0]));
}

static TEST_NOINLINE void test_pri_invalid_and_bounds(void)
{
	u8 p20 = 99U;
	u8 p40 = 99U;

	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_20MHZ, 5180, 5180, NULL, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_20MHZ, 5180, 5180, &p20, NULL));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_20MHZ, 5180, 5200, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_40MHZ, 0, 5190, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_40MHZ, 5180, 0, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_40MHZ, 5180, 5180, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_40MHZ, 5180, 5210, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_80MHZ, 5825, 5775, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_80MHZ, 5210, 5210, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_80MHZ, 5190, 5210, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_80MHZ, 0xffffffffU, 0xfffffff0U, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(RTL8812FE_BW_80MHZ, 0, 0xffffffffU, &p20, &p40));
	CHECK(!rtl8812fe_tx_pri_idx(3U, 5180, 5210, &p20, &p40));
	CHECK(p20 == 0U && p40 == 0U);
	CHECK(rtl8812fe_tx_data_sc_byte(0xf4U, 0xfaU) == 0xa4U);
}

static TEST_NOINLINE void test_bcn_mgmt_dw345(void)
{
	static const u8 pri_list[] = { 0U, 1U, 2U, 3U, 4U };
	const u32 exp_dw4 = RTL8812FE_TX_RATE_6M |
			    (RTL8812FE_TX_RATE_6M << RTL8812FE_TX_DW4_RTS_FB_SH) |
			    (RTL8812FE_TX_RATE_6M << RTL8812FE_TX_DW4_RTSRATE_SH);
	struct rtl8812fe_tx_dw345 bcn = { 0 };
	struct rtl8812fe_tx_dw345 mgmt = { 0 };
	struct rtl8812fe_tx_dw345 bmc = { 0 };

	rtl8812fe_tx_bcn_dw345(RTL8812FE_BW_80MHZ, 4U, NULL);
	rtl8812fe_tx_mgmt_dw345(RTL8812FE_BW_80MHZ, 4U, false, NULL);
	rtl8812fe_tx_data_dw345(RTL8812FE_BW_80MHZ, 4U, 10U, NULL, NULL);

	for (u8 bw = 0; bw <= RTL8812FE_BW_80MHZ; bw++) {
		for (size_t i = 0; i < sizeof(pri_list) / sizeof(pri_list[0]); i++) {
			u8 exp_sc = bw == RTL8812FE_BW_20MHZ ? 0U : pri_list[i];
			u32 exp_dw5 = (u32)exp_sc | (RTL8812FE_TX_ANT_AB << 24);

			rtl8812fe_tx_bcn_dw345(bw, pri_list[i], &bcn);
			rtl8812fe_tx_mgmt_dw345(bw, pri_list[i], false, &mgmt);
			rtl8812fe_tx_mgmt_dw345(bw, pri_list[i], true, &bmc);

			CHECK(bcn.dw3 == (RTL8812FE_TX_DW3_USERATE | RTL8812FE_TX_DW3_DISDATAFB));
			CHECK(bcn.dw4 == exp_dw4);
			CHECK(bcn.dw5 == exp_dw5);
			CHECK(mgmt.dw3 == bcn.dw3 && mgmt.dw4 == bcn.dw4 && mgmt.dw5 == bcn.dw5);
			CHECK(bmc.dw3 == bcn.dw3 && bmc.dw5 == bcn.dw5);
			CHECK(bmc.dw4 == (exp_dw4 | RTL8812FE_TX_DW4_RTY_LMT_EN));
		}
	}
}

static TEST_NOINLINE void test_rates_and_clamps(void)
{
	struct rtl8812fe_tx_rate_spec r = { 0 };

	CHECK(rtl8812fe_tx_hw_rate(NULL) == RTL8812FE_TX_RATE_6M);
	r.idx = -1;
	CHECK(rtl8812fe_tx_hw_rate(&r) == RTL8812FE_TX_RATE_6M);

	for (int i = 0; i < 8; i++) {
		r = (struct rtl8812fe_tx_rate_spec){ .idx = i };
		CHECK(rtl8812fe_tx_hw_rate(&r) == (u8)(RTL8812FE_TX_RATE_6M + i));
	}
	r = (struct rtl8812fe_tx_rate_spec){ .idx = 12 };
	CHECK(rtl8812fe_tx_hw_rate(&r) == RTL8812FE_TX_RATE_54M);

	for (int mcs = 0; mcs < 16; mcs++) {
		r = (struct rtl8812fe_tx_rate_spec){ .idx = mcs, .flags = RTL8812FE_TX_RC_MCS };
		CHECK(rtl8812fe_tx_hw_rate(&r) == (u8)(RTL8812FE_TX_RATE_MCS0 + mcs));
	}
	r = (struct rtl8812fe_tx_rate_spec){ .idx = 23, .flags = RTL8812FE_TX_RC_MCS };
	CHECK(rtl8812fe_tx_hw_rate(&r) == RTL8812FE_TX_RATE_MCS15);

	for (u8 mcs = 0; mcs <= 9U; mcs++) {
		r = (struct rtl8812fe_tx_rate_spec){
			.idx = 0, .vht_mcs = mcs, .vht_nss = 1U,
			.flags = RTL8812FE_TX_RC_VHT_MCS,
		};
		CHECK(rtl8812fe_tx_hw_rate(&r) == (u8)(RTL8812FE_TX_RATE_VHT1SS_MCS0 + mcs));
		r.vht_nss = 2U;
		CHECK(rtl8812fe_tx_hw_rate(&r) == (u8)(RTL8812FE_TX_RATE_VHT2SS_MCS0 + mcs));
	}
	r = (struct rtl8812fe_tx_rate_spec){
		.idx = 0, .vht_mcs = 15U, .vht_nss = 0U, .flags = RTL8812FE_TX_RC_VHT_MCS,
	};
	CHECK(rtl8812fe_tx_hw_rate(&r) == RTL8812FE_TX_RATE_VHT1SS_MCS9);
	r.vht_nss = 4U;
	CHECK(rtl8812fe_tx_hw_rate(&r) == RTL8812FE_TX_RATE_VHT2SS_MCS9);
}

static TEST_NOINLINE void test_data_dw345_modes(void)
{
	struct rtl8812fe_tx_dw345 dw = { 0 };
	struct rtl8812fe_tx_rate_spec ht20_m15 = {
		.idx = 15, .flags = RTL8812FE_TX_RC_MCS | RTL8812FE_TX_RC_SHORT_GI,
	};
	struct rtl8812fe_tx_rate_spec ht40_m15 = {
		.idx = 15, .flags = RTL8812FE_TX_RC_MCS | RTL8812FE_TX_RC_BW_80,
	};
	struct rtl8812fe_tx_rate_spec vht80_2s9 = {
		.idx = 0, .vht_mcs = 9U, .vht_nss = 2U,
		.flags = RTL8812FE_TX_RC_VHT_MCS | RTL8812FE_TX_RC_BW_80 |
			 RTL8812FE_TX_RC_SHORT_GI | RTL8812FE_TX_RC_USE_RTS,
	};
	struct rtl8812fe_tx_rate_spec leg_bad_bw = {
		.idx = 0, .flags = RTL8812FE_TX_RC_BW_80 | RTL8812FE_TX_RC_SHORT_GI,
	};

	rtl8812fe_tx_data_dw345(RTL8812FE_BW_20MHZ, 0U, 0U, &ht20_m15, &dw);
	CHECK(dw.dw3 == RTL8812FE_TX_DW3_USERATE);
	CHECK(dw.dw4 == 0x0400841bU);
	CHECK(dw.dw5 == 0x03000010U);

	rtl8812fe_tx_data_dw345(RTL8812FE_BW_80MHZ, 4U, 10U, &ht40_m15, &dw);
	CHECK((dw.dw5 & DW5_BW_MASK) == (1U << RTL8812FE_TX_DW5_DATA_BW_SH));
	CHECK((dw.dw5 & DW5_SC_MASK) == 10U);

	rtl8812fe_tx_data_dw345(RTL8812FE_BW_80MHZ, 4U, 10U, &vht80_2s9, &dw);
	CHECK(dw.dw3 == (RTL8812FE_TX_DW3_USERATE | RTL8812FE_TX_DW3_RTSEN));
	CHECK(dw.dw4 == 0x0400843fU);
	CHECK(dw.dw5 == 0x03000050U);

	rtl8812fe_tx_data_dw345(RTL8812FE_BW_80MHZ, 4U, 10U, &leg_bad_bw, &dw);
	CHECK((dw.dw5 & DW5_BW_MASK) == 0U);
	CHECK((dw.dw5 & DW5_SC_MASK) == 4U);
	CHECK((dw.dw5 & RTL8812FE_TX_DW5_DATA_SHORT) == 0U);
	CHECK((dw.dw4 & DW4_RATE_MASK) == RTL8812FE_TX_RATE_6M);

	rtl8812fe_tx_data_dw345(RTL8812FE_BW_40MHZ, 2U, 0U, &vht80_2s9, &dw);
	CHECK((dw.dw5 & DW5_BW_MASK) == (1U << RTL8812FE_TX_DW5_DATA_BW_SH));
	CHECK((dw.dw5 & DW5_SC_MASK) == 0U);
}

static TEST_NOINLINE void check_fuzz_pri(u32 w)
{
	u8 bw = (u8)(w & 3U);
	u32 pri = 5000U + ((w >> 2) & 0x3ffU);
	u32 ctr = 5000U + ((w >> 12) & 0x3ffU);
	u8 p20 = 0x55U;
	u8 p40 = 0x55U;

	if (rtl8812fe_tx_pri_idx(bw, pri, ctr, &p20, &p40)) {
		CHECK(bw <= RTL8812FE_BW_80MHZ);
		if (bw == RTL8812FE_BW_20MHZ) {
			CHECK(p20 == 0U && p40 == 0U);
		} else if (bw == RTL8812FE_BW_40MHZ) {
			CHECK((p20 == 1U || p20 == 2U) && p40 == 0U);
		} else {
			CHECK(p20 >= 1U && p20 <= 4U);
			CHECK(p40 == 9U || p40 == 10U);
		}
	} else {
		CHECK(p20 == 0U && p40 == 0U);
	}
}

static TEST_NOINLINE void check_fuzz_tx(u32 w)
{
	u8 ch_bw = (u8)(w & 3U);
	u8 p20 = (u8)((w >> 2) & 0x0fU);
	u8 p40 = (u8)((w >> 6) & 0x0fU);
	struct rtl8812fe_tx_rate_spec r = {
		.idx = (int)((w >> 10) & 0x1fU) - 4,
		.vht_mcs = (u8)((w >> 15) & 0x0fU),
		.vht_nss = (u8)((w >> 19) & 0x07U),
		.flags = (w >> 22) & 0x3fU,
	};
	struct rtl8812fe_tx_dw345 dw = { 0 };
	u8 dbw = (u8)0;
	u8 dsc = (u8)0;

	rtl8812fe_tx_data_bw_sc(ch_bw, p20, p40, &r, &dbw, &dsc);
	CHECK(dbw <= (ch_bw > 2U ? 0U : ch_bw));
	CHECK(dsc <= 0x0fU);
	rtl8812fe_tx_data_dw345(ch_bw, p20, p40, &r, &dw);
	CHECK((dw.dw3 & ~DW3_KNOWN_MASK) == 0U);
	CHECK((dw.dw4 & DW4_RATE_MASK) <= RTL8812FE_TX_RATE_VHT2SS_MCS9);
	CHECK(((dw.dw5 & DW5_ANT_MASK) >> RTL8812FE_TX_DW5_TX_ANT_SH) == RTL8812FE_TX_ANT_AB);
	CHECK(((dw.dw5 & DW5_BW_MASK) >> RTL8812FE_TX_DW5_DATA_BW_SH) == dbw);
	CHECK((dw.dw5 & DW5_SC_MASK) == dsc);
}

static TEST_NOINLINE void test_fuzz(void)
{
	for (fuzz_iter = 0; fuzz_iter < FUZZ_ITERS; fuzz_iter++) {
		u32 w = next_u32();

		check_fuzz_pri(w);
		check_fuzz_tx(next_u32());
	}
}

int main(void)
{
	test_channels_20();
	test_channels_40_80();
	test_pri_invalid_and_bounds();
	test_bcn_mgmt_dw345();
	test_rates_and_clamps();
	test_data_dw345_modes();
	test_fuzz();
	printf("rtl8812fe_tx: all tests + %u fuzz iterations passed\n", FUZZ_ITERS);
	return EXIT_SUCCESS;
}
