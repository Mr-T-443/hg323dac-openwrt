// SPDX-License-Identifier: GPL-2.0-only
/* Standalone host C11 test for RTL8812FE txsc, TXDESC DW3/DW4/DW5, and VHT/HT rates. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_proto.h"
#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_h2c.h"

#define SEED		0x8812f005U
#define FUZZ_ITERS	250000U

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
		.flags = (w >> 22) & 0x7fU,
	};
	struct rtl8812fe_tx_dw345 dw = { 0 };
	u8 dbw = (u8)0;
	u8 dsc = (u8)0;
	bool exp_hw_ra = r.idx >= 0 && (r.flags & RTL8812FE_TX_RC_HW_RA);

	rtl8812fe_tx_data_bw_sc(ch_bw, p20, p40, &r, &dbw, &dsc);
	CHECK(dbw <= (ch_bw > 2U ? 0U : ch_bw));
	CHECK(dsc <= 0x0fU);
	rtl8812fe_tx_data_dw345(ch_bw, p20, p40, &r, &dw);
	CHECK((dw.dw3 & ~DW3_KNOWN_MASK) == 0U);
	CHECK(((dw.dw3 & RTL8812FE_TX_DW3_USERATE) == 0U) == exp_hw_ra);
	CHECK(((dw.dw3 & RTL8812FE_TX_DW3_RTSEN) != 0U) ==
	      ((r.flags & RTL8812FE_TX_RC_USE_RTS) != 0U));
	CHECK((dw.dw4 & DW4_RATE_MASK) <= RTL8812FE_TX_RATE_VHT2SS_MCS9);
	CHECK(((dw.dw5 & DW5_ANT_MASK) >> RTL8812FE_TX_DW5_TX_ANT_SH) == RTL8812FE_TX_ANT_AB);
	CHECK(((dw.dw5 & DW5_BW_MASK) >> RTL8812FE_TX_DW5_DATA_BW_SH) == dbw);
	CHECK((dw.dw5 & DW5_SC_MASK) == dsc);
}

static TEST_NOINLINE void test_h2c_raid_and_mask(void)
{
	u8 raid = 0U;
	u32 mask = 0U;

	CHECK(rtl8812fe_h2c_select_raid(false, false, 1U, &raid) == RTL8812FE_H2C_OK);
	CHECK(raid == RTL8812FE_RAID_OFDM);
	CHECK(rtl8812fe_h2c_select_raid(false, true, 1U, &raid) == RTL8812FE_H2C_OK);
	CHECK(raid == RTL8812FE_RAID_HT_1SS);
	CHECK(rtl8812fe_h2c_select_raid(false, true, 2U, &raid) == RTL8812FE_H2C_OK);
	CHECK(raid == RTL8812FE_RAID_HT_2SS);
	CHECK(rtl8812fe_h2c_select_raid(true, true, 1U, &raid) == RTL8812FE_H2C_OK);
	CHECK(raid == RTL8812FE_RAID_VHT_1SS);
	CHECK(rtl8812fe_h2c_select_raid(true, true, 2U, &raid) == RTL8812FE_H2C_OK);
	CHECK(raid == RTL8812FE_RAID_VHT_2SS);
	CHECK(rtl8812fe_h2c_select_raid(true, true, 0U, &raid) == RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_h2c_select_raid(true, true, 3U, &raid) == RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_h2c_select_raid(true, true, 1U, NULL) == RTL8812FE_H2C_ERR_ARG);

	CHECK(rtl8812fe_h2c_rate_mask(RTL8812FE_RAID_OFDM, RTL8812FE_BW_20MHZ,
				      1U, 7U, &mask) == RTL8812FE_H2C_OK);
	CHECK(mask == RTL8812FE_RMASK_OFDM_ALL);
	CHECK(rtl8812fe_h2c_rate_mask(RTL8812FE_RAID_HT_2SS, RTL8812FE_BW_40MHZ,
				      2U, 15U, &mask) == RTL8812FE_H2C_OK);
	CHECK((mask & RTL8812FE_RMASK_HT_1SS_ALL) == RTL8812FE_RMASK_HT_1SS_ALL);
	CHECK((mask & RTL8812FE_RMASK_HT_2SS_ALL) == RTL8812FE_RMASK_HT_2SS_ALL);
	/* VHT 20 MHz clamps MCS9 -> MCS8. */
	CHECK(rtl8812fe_h2c_rate_mask(RTL8812FE_RAID_VHT_2SS, RTL8812FE_BW_20MHZ,
				      2U, 9U, &mask) == RTL8812FE_H2C_OK);
	CHECK(((mask >> RTL8812FE_RMASK_VHT_1SS_SHIFT) & 0x3ffU) == 0x1ffU);
	CHECK(((mask >> RTL8812FE_RMASK_VHT_2SS_SHIFT) & 0x3ffU) == 0x1ffU);
	/* VHT 80 MHz allows MCS9. */
	CHECK(rtl8812fe_h2c_rate_mask(RTL8812FE_RAID_VHT_2SS, RTL8812FE_BW_80MHZ,
				      2U, 9U, &mask) == RTL8812FE_H2C_OK);
	CHECK(((mask >> RTL8812FE_RMASK_VHT_1SS_SHIFT) & 0x3ffU) == 0x3ffU);
	CHECK(((mask >> RTL8812FE_RMASK_VHT_2SS_SHIFT) & 0x3ffU) == 0x3ffU);
	CHECK(rtl8812fe_h2c_rate_mask(0xffU, 0U, 1U, 7U, &mask) == RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_h2c_rate_mask(RTL8812FE_RAID_VHT_1SS, 3U, 1U, 7U, &mask) == RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_h2c_rate_mask(RTL8812FE_RAID_VHT_1SS, 0U, 1U, 7U, NULL) == RTL8812FE_H2C_ERR_ARG);
}

static TEST_NOINLINE void test_h2c_encode(void)
{
	u8 pkt[RTL8812FE_H2C_PKT_LEN];
	struct rtl8812fe_macid_cfg mcfg = {
		.macid = 1U,
		.raid = RTL8812FE_RAID_VHT_2SS,
		.bw = RTL8812FE_BW_80MHZ,
		.sgi = true,
		.ldpc = true,
		.stbc = false,
		.no_update = false,
		.rate_mask = 0xffc3ff0fU,
	};
	struct rtl8812fe_rssi_cfg rcfg = { .macid = 1U, .rssi = 65U, .is_ra_reset = true };
	struct rtl8812fe_txrpt_req treq = { .macid = 1U, .rpt_type = 1U };

	CHECK(rtl8812fe_h2c_encode_macid_cfg(&mcfg, pkt) == RTL8812FE_H2C_OK);
	CHECK(pkt[0] == RTL8812FE_H2C_CMD_MACID_CFG && pkt[1] == 1U);
	CHECK(pkt[2] == (RTL8812FE_RAID_VHT_2SS | RTL8812FE_MACID_CFG_SGI_BIT));
	CHECK(pkt[3] == (RTL8812FE_BW_80MHZ | RTL8812FE_MACID_CFG_LDPC_BIT |
			 RTL8812FE_MACID_CFG_VHT_EN | RTL8812FE_MACID_CFG_DISPT));
	CHECK(rtl8812fe_get32(pkt + 4) == 0xffc3ff0fU);

	mcfg.macid = 128U;
	CHECK(rtl8812fe_h2c_encode_macid_cfg(&mcfg, pkt) == RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_h2c_encode_macid_cfg(NULL, pkt) == RTL8812FE_H2C_ERR_ARG);

	CHECK(rtl8812fe_h2c_encode_rssi(&rcfg, pkt) == RTL8812FE_H2C_OK);
	CHECK(pkt[0] == RTL8812FE_H2C_CMD_RSSI_SETTING && pkt[2] == 0U &&
	      pkt[3] == 65U && pkt[4] == 1U);
	rcfg.rssi = 101U;
	CHECK(rtl8812fe_h2c_encode_rssi(&rcfg, pkt) == RTL8812FE_H2C_ERR_RANGE);

	CHECK(rtl8812fe_h2c_encode_txrpt_req(&treq, pkt) == RTL8812FE_H2C_OK);
	CHECK(pkt[0] == RTL8812FE_H2C_CMD_AP_REQ_TXRPT && pkt[0] == 0x43U &&
	      pkt[2] == 0xffU && pkt[3] == 1U);
	treq.rpt_type = 2U;
	CHECK(rtl8812fe_h2c_encode_txrpt_req(&treq, pkt) == RTL8812FE_H2C_ERR_RANGE);
}

static TEST_NOINLINE void test_h2c_ra_helpers(void)
{
	u8 pkt[RTL8812FE_H2C_PKT_LEN];
	u16 box_reg = 0U;
	u16 ext_reg = 0U;
	struct rtl8812fe_h2c_ra_params vht80 = {
		.macid = 2U, .bw = RTL8812FE_BW_80MHZ,
		.is_vht = true, .is_ht = true, .nss = 2U, .max_mcs = 9U,
		.sgi = true, .ldpc = true, .stbc = false,
	};
	static const struct rtl8812fe_h2c_ra_params vht20 = {
		.macid = 3U, .bw = RTL8812FE_BW_20MHZ,
		.is_vht = true, .is_ht = true, .nss = 1U, .max_mcs = 9U,
	};
	static const struct rtl8812fe_h2c_ra_params ht40 = {
		.macid = 4U, .bw = RTL8812FE_BW_40MHZ,
		.is_vht = false, .is_ht = true, .nss = 2U, .max_mcs = 15U,
		.sgi = true,
	};
	static const struct rtl8812fe_h2c_ra_params ofdm = {
		.macid = 5U, .bw = RTL8812FE_BW_20MHZ,
		.is_vht = false, .is_ht = false, .nss = 1U, .max_mcs = 7U,
	};

	CHECK(rtl8812fe_h2c_build_ra_pkt(&vht80, pkt) == RTL8812FE_H2C_OK);
	CHECK(pkt[0] == RTL8812FE_H2C_CMD_MACID_CFG && pkt[1] == 2U);
	CHECK(pkt[2] == (RTL8812FE_RAID_VHT_2SS | RTL8812FE_MACID_CFG_SGI_BIT));
	CHECK(pkt[2] == 0x89U);
	CHECK(pkt[3] == (RTL8812FE_BW_80MHZ | RTL8812FE_MACID_CFG_LDPC_BIT |
			 RTL8812FE_MACID_CFG_VHT_EN | RTL8812FE_MACID_CFG_DISPT));
	CHECK(pkt[3] == 0x56U);
	CHECK(rtl8812fe_get32(pkt + 4) == 0xfffffff0U);

	CHECK(rtl8812fe_h2c_build_ra_pkt(&vht20, pkt) == RTL8812FE_H2C_OK);
	CHECK(pkt[2] == RTL8812FE_RAID_VHT_1SS && pkt[2] == 10U);
	CHECK(pkt[3] == (RTL8812FE_BW_20MHZ | RTL8812FE_MACID_CFG_VHT_EN |
			 RTL8812FE_MACID_CFG_DISPT));
	CHECK(((rtl8812fe_get32(pkt + 4) >> RTL8812FE_RMASK_VHT_1SS_SHIFT) & 0x3ffU) == 0x1ffU);

	CHECK(rtl8812fe_h2c_build_ra_pkt(&ht40, pkt) == RTL8812FE_H2C_OK);
	CHECK(pkt[2] == (RTL8812FE_RAID_HT_2SS | RTL8812FE_MACID_CFG_SGI_BIT));
	CHECK(pkt[3] == (RTL8812FE_BW_40MHZ | RTL8812FE_MACID_CFG_DISPT));
	CHECK(rtl8812fe_get32(pkt + 4) == (RTL8812FE_RMASK_OFDM_ALL |
					   RTL8812FE_RMASK_HT_1SS_ALL |
					   RTL8812FE_RMASK_HT_2SS_ALL));

	CHECK(rtl8812fe_h2c_build_ra_pkt(&ofdm, pkt) == RTL8812FE_H2C_OK);
	CHECK(pkt[2] == RTL8812FE_RAID_OFDM && pkt[2] == 7U);
	CHECK(pkt[3] == RTL8812FE_MACID_CFG_DISPT);
	CHECK(rtl8812fe_get32(pkt + 4) == RTL8812FE_RMASK_OFDM_ALL);

	CHECK(rtl8812fe_h2c_build_ra_pkt(NULL, pkt) == RTL8812FE_H2C_ERR_ARG);
	CHECK(rtl8812fe_h2c_build_ra_pkt(&vht80, NULL) == RTL8812FE_H2C_ERR_ARG);
	vht80.nss = 0U;
	CHECK(rtl8812fe_h2c_build_ra_pkt(&vht80, pkt) == RTL8812FE_H2C_ERR_RANGE);
	vht80.nss = 2U;
	vht80.bw = 3U;
	CHECK(rtl8812fe_h2c_build_ra_pkt(&vht80, pkt) == RTL8812FE_H2C_ERR_RANGE);

	for (u8 slot = 0U; slot < RTL8812FE_H2C_MAX_HMEBOX; slot++) {
		CHECK(rtl8812fe_h2c_box_regs(slot, &box_reg, &ext_reg) == RTL8812FE_H2C_OK);
		CHECK(box_reg == (u16)(RTL8812FE_REG_HMEBOX0 + (u16)slot * 4U));
		CHECK(ext_reg == (u16)(RTL8812FE_REG_HMEBOX0_EX + (u16)slot * 4U));
	}
	CHECK(rtl8812fe_h2c_box_regs(RTL8812FE_H2C_MAX_HMEBOX, &box_reg, &ext_reg) ==
	      RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_h2c_box_regs(0U, NULL, &ext_reg) == RTL8812FE_H2C_ERR_ARG);
	CHECK(rtl8812fe_h2c_box_regs(0U, &box_reg, NULL) == RTL8812FE_H2C_ERR_ARG);
}

static TEST_NOINLINE void test_c2h_decode(void)
{
	u8 c2h[RTL8812FE_C2H_CCX_RPT_LEN];
	struct rtl8812fe_c2h_report rpt = { 0 };

	/* C2H TX_REPORT round-trip + truncation. */
	memset(c2h, 0, sizeof(c2h));
	c2h[0] = RTL8812FE_C2H_TX_REPORT;
	c2h[1] = 7U;
	c2h[2] = 3U;
	rtl8812fe_put16(c2h + 3, 42U);
	rtl8812fe_put16(c2h + 5, 0U);
	CHECK(rtl8812fe_c2h_decode(c2h, 8U, &rpt) == RTL8812FE_H2C_OK);
	CHECK(rpt.kind == RTL8812FE_C2H_KIND_TX_REPORT && rpt.macid == 3U && rpt.tx_ok_cnt == 42U && rpt.tx_ok);
	CHECK(rtl8812fe_c2h_decode(c2h, 7U, &rpt) == RTL8812FE_H2C_ERR_TRUNC);

	/* C2H CCX extended report. */
	memset(c2h, 0, sizeof(c2h));
	c2h[0] = RTL8812FE_C2H_EXTEND_IND;
	c2h[1] = 9U;
	c2h[2] = RTL8812FE_EXT_C2H_CCX_RPT;
	c2h[4] = 0x01U | 0x40U;
	c2h[5] = RTL8812FE_TX_RATE_VHT2SS_MCS9;
	c2h[6] = 0x5aU;
	c2h[7] = 2U;
	c2h[8] = 5U;
	CHECK(rtl8812fe_c2h_decode(c2h, RTL8812FE_C2H_CCX_RPT_LEN, &rpt) == RTL8812FE_H2C_OK);
	CHECK(rpt.kind == RTL8812FE_C2H_KIND_CCX_RPT && rpt.tx_ok && rpt.drop_retry_limit);
	CHECK(rpt.final_rate == RTL8812FE_TX_RATE_VHT2SS_MCS9 && rpt.sw_define == 0x5aU);
	CHECK(rtl8812fe_c2h_decode(c2h, 19U, &rpt) == RTL8812FE_H2C_ERR_TRUNC);

	/* C2H TX_RATE, TX_RETRY, unknown, oversized, NULL. */
	c2h[0] = RTL8812FE_C2H_TX_RATE;
	c2h[2] = 4U;
	c2h[3] = RTL8812FE_TX_RATE_MCS15;
	CHECK(rtl8812fe_c2h_decode(c2h, 14U, &rpt) == RTL8812FE_H2C_OK);
	CHECK(rpt.kind == RTL8812FE_C2H_KIND_TX_RATE && rpt.final_rate == RTL8812FE_TX_RATE_MCS15);
	CHECK(rtl8812fe_c2h_decode(c2h, 13U, &rpt) == RTL8812FE_H2C_ERR_TRUNC);

	c2h[0] = RTL8812FE_C2H_TX_RETRY;
	c2h[2] = 2U;
	c2h[3] = 6U;
	CHECK(rtl8812fe_c2h_decode(c2h, 11U, &rpt) == RTL8812FE_H2C_OK);
	CHECK(rpt.kind == RTL8812FE_C2H_KIND_TX_RETRY && rpt.retry_cnt == 6U);

	c2h[0] = 0x99U;
	CHECK(rtl8812fe_c2h_decode(c2h, 16U, &rpt) == RTL8812FE_H2C_ERR_UNKNOWN_CMD);
	CHECK(rtl8812fe_c2h_decode(c2h, RTL8812FE_C2H_MAX_LEN + 1U, &rpt) == RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_c2h_decode(c2h, 1U, &rpt) == RTL8812FE_H2C_ERR_TRUNC);
	CHECK(rtl8812fe_c2h_decode(NULL, 10U, &rpt) == RTL8812FE_H2C_ERR_ARG);
}

static TEST_NOINLINE void check_fuzz_h2c(u32 w)
{
	u8 buf[32];
	struct rtl8812fe_c2h_report rpt;
	enum rtl8812fe_h2c_status st;
	size_t len = (size_t)(w & 0x1fU);

	for (size_t i = 0; i < sizeof(buf); i++)
		buf[i] = (u8)((next_u32() >> 8) & 0xffU);
	st = rtl8812fe_c2h_decode(buf, len, &rpt);
	if (st == RTL8812FE_H2C_OK)
		CHECK(rpt.macid <= RTL8812FE_H2C_MAX_MACID);
}

static TEST_NOINLINE void test_hw_ra_gating(void)
{
	static const u32 blocked[] = {
		RTL8812FE_TX_CTX_MCAST,
		RTL8812FE_TX_CTX_CTRL_PORT,
		RTL8812FE_TX_CTX_REQ_STATUS,
		RTL8812FE_TX_CTX_PROBE,
		RTL8812FE_TX_CTX_MINRATE,
		RTL8812FE_TX_CTX_NO_ACK,
		RTL8812FE_TX_CTX_NO_CCK,
	};
	const u32 base = RTL8812FE_TX_CTX_DATA | RTL8812FE_TX_CTX_HAS_STA |
			 RTL8812FE_TX_CTX_RA_READY;
	struct rtl8812fe_tx_dw345 dw = { 0 };
	struct rtl8812fe_tx_rate_spec r = {
		.idx = 0x20, .vht_mcs = 0U, .vht_nss = 2U,
		.flags = RTL8812FE_TX_RC_VHT_MCS | RTL8812FE_TX_RC_BW_80 |
			 RTL8812FE_TX_RC_USE_RTS | RTL8812FE_TX_RC_HW_RA,
	};

	CHECK(rtl8812fe_tx_can_hw_ra(true, 1U, base));
	CHECK(rtl8812fe_tx_can_hw_ra(true, 127U, base));
	CHECK(!rtl8812fe_tx_can_hw_ra(false, 1U, base));
	CHECK(!rtl8812fe_tx_can_hw_ra(true, 0U, base));
	CHECK(!rtl8812fe_tx_can_hw_ra(true, 128U, base));
	CHECK(!rtl8812fe_tx_can_hw_ra(true, 1U, base & ~RTL8812FE_TX_CTX_DATA));
	CHECK(!rtl8812fe_tx_can_hw_ra(true, 1U, base & ~RTL8812FE_TX_CTX_HAS_STA));
	CHECK(!rtl8812fe_tx_can_hw_ra(true, 1U, base & ~RTL8812FE_TX_CTX_RA_READY));
	for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++)
		CHECK(!rtl8812fe_tx_can_hw_ra(true, 1U, base | blocked[i]));

	rtl8812fe_tx_data_dw345(RTL8812FE_BW_80MHZ, 4U, 10U, &r, &dw);
	CHECK(dw.dw3 == RTL8812FE_TX_DW3_RTSEN);
	r.idx = -1;
	rtl8812fe_tx_data_dw345(RTL8812FE_BW_80MHZ, 4U, 10U, &r, &dw);
	CHECK((dw.dw3 & RTL8812FE_TX_DW3_USERATE) != 0U);
	rtl8812fe_tx_mgmt_dw345(RTL8812FE_BW_80MHZ, 4U, false, &dw);
	CHECK(dw.dw3 == (RTL8812FE_TX_DW3_USERATE | RTL8812FE_TX_DW3_DISDATAFB));
}

static TEST_NOINLINE void test_vht_seed(void)
{
	const u32 ok_ctx = RTL8812FE_TX_CTX_DATA | RTL8812FE_TX_CTX_HAS_STA;
	struct rtl8812fe_vht_peer_cap cap2 = {
		.max_nss = 2U, .max_mcs_1ss = 9U, .max_mcs_2ss = 9U, .allow_2ss = true,
	};
	struct rtl8812fe_vht_peer_cap cap1 = {
		.max_nss = 2U, .max_mcs_1ss = 8U, .max_mcs_2ss = 0xffU, .allow_2ss = true,
	};
	struct rtl8812fe_vht_peer_cap cap_none = {
		.max_nss = 1U, .max_mcs_1ss = 0xffU, .max_mcs_2ss = 0xffU, .allow_2ss = false,
	};
	struct rtl8812fe_tx_rate_spec r = {
		.idx = 0x20, .vht_mcs = 0U, .vht_nss = 2U,
		.flags = RTL8812FE_TX_RC_VHT_MCS | RTL8812FE_TX_RC_BW_80 |
			 RTL8812FE_TX_RC_SHORT_GI,
	};

	CHECK(rtl8812fe_tx_can_seed_vht(false, 7, ok_ctx, &r));
	CHECK(!rtl8812fe_tx_can_seed_vht(true, 7, ok_ctx, &r));
	CHECK(!rtl8812fe_tx_can_seed_vht(false, 0, ok_ctx, &r));
	CHECK(!rtl8812fe_tx_can_seed_vht(false, -1, ok_ctx, &r));
	CHECK(!rtl8812fe_tx_can_seed_vht(false, 7, ok_ctx | RTL8812FE_TX_CTX_CTRL_PORT, &r));
	CHECK(!rtl8812fe_tx_can_seed_vht(false, 7, ok_ctx | RTL8812FE_TX_CTX_PROBE, &r));
	CHECK(!rtl8812fe_tx_can_seed_vht(false, 7, RTL8812FE_TX_CTX_DATA, &r));

	/* Seed 2SS MCS0 -> 2SS MCS7, clearing SGI. */
	CHECK(rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 7, -1, &cap2, &r));
	CHECK(r.vht_nss == 2U && r.vht_mcs == 7U &&
	      !(r.flags & RTL8812FE_TX_RC_SHORT_GI));
	CHECK(!rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 9, -1, &cap2, &r));

	/* Clamp to vht_max_mcs cap and 20 MHz MCS8 limit. */
	r.vht_mcs = 0U;
	CHECK(rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 9, 5, &cap2, &r));
	CHECK(r.vht_nss == 2U && r.vht_mcs == 5U);
	r.vht_mcs = 0U;
	r.flags = RTL8812FE_TX_RC_VHT_MCS;
	CHECK(rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 9, -1, &cap2, &r));
	CHECK(r.vht_nss == 2U && r.vht_mcs == 8U);

	/* Drop to 1SS when uncalibrated or 2SS unsupported. */
	r.vht_mcs = 0U;
	r.vht_nss = 2U;
	r.flags = RTL8812FE_TX_RC_VHT_MCS | RTL8812FE_TX_RC_BW_80;
	cap2.allow_2ss = false;
	CHECK(rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 9, -1, &cap2, &r));
	CHECK(r.vht_nss == 1U && r.vht_mcs == 9U);
	r.vht_mcs = 0U;
	r.vht_nss = 2U;
	CHECK(rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 9, -1, &cap1, &r));
	CHECK(r.vht_nss == 1U && r.vht_mcs == 8U);
	r.vht_mcs = 0U;
	CHECK(!rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 7, -1, &cap_none, &r));
	r.vht_mcs = 0U;
	r.vht_nss = 1U;
	CHECK(!rtl8812fe_tx_apply_vht_seed(RTL8812FE_BW_80MHZ, 7, 0, &cap1, &r));
}

static TEST_NOINLINE void check_rssi_pkt_fields(const u8 pkt[RTL8812FE_H2C_PKT_LEN],
						  u8 macid, u8 pwdb, bool reset)
{
	CHECK(pkt[0] == 0x42U);
	CHECK(pkt[1] == macid);
	CHECK(pkt[2] == 0U);
	CHECK(pkt[3] == pwdb);
	CHECK(pkt[4] == (reset ? 1U : 0U));
	CHECK(pkt[5] == 0U);
	CHECK(pkt[6] == 0U);
	CHECK(pkt[7] == 0U);
}

static TEST_NOINLINE void test_h2c_rssi_packets(void)
{
	u8 pkt[RTL8812FE_H2C_PKT_LEN];

	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MIN) == 0U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-111) == 0U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-110) == 0U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-100) == 10U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-60) == 50U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-22) == 88U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(-10) == 100U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(0) == 100U);
	CHECK(rtl8812fe_h2c_rssi_from_dbm(INT_MAX) == 100U);

	CHECK(rtl8812fe_h2c_build_rssi_pkt(3U, -62, true, pkt) == RTL8812FE_H2C_OK);
	check_rssi_pkt_fields(pkt, 3U, 48U, true);
	CHECK(rtl8812fe_h2c_build_rssi_pkt(127U, -100, false, pkt) == RTL8812FE_H2C_OK);
	check_rssi_pkt_fields(pkt, 127U, 10U, false);
	CHECK(rtl8812fe_h2c_build_rssi_pkt(0U, -10, false, pkt) == RTL8812FE_H2C_OK);
	check_rssi_pkt_fields(pkt, 0U, 100U, false);
	CHECK(rtl8812fe_h2c_build_rssi_pkt(128U, -60, false, pkt) == RTL8812FE_H2C_ERR_RANGE);
	CHECK(rtl8812fe_h2c_build_rssi_pkt(1U, -60, false, NULL) == RTL8812FE_H2C_ERR_ARG);
}

static void check_fuzz_seed_result(u8 ch_bw, int cap_mcs,
				   const struct rtl8812fe_tx_rate_spec *r)
{
	CHECK(r->vht_nss == 1U || r->vht_nss == 2U);
	CHECK(r->vht_mcs <= 9U);
	CHECK((r->flags & RTL8812FE_TX_RC_SHORT_GI) == 0U);
	if (cap_mcs >= 0 && cap_mcs <= 9)
		CHECK(r->vht_mcs <= (u8)cap_mcs);
	if (ch_bw == RTL8812FE_BW_20MHZ || ch_bw > RTL8812FE_BW_80MHZ)
		CHECK(r->vht_mcs <= 8U);
}

static u8 fuzz_peer_mcs(u32 nibble)
{
	return (u8)(nibble <= 9U ? nibble : 0xffU);
}

static TEST_NOINLINE void check_fuzz_hw_ra_seed(u32 w)
{
	u8 macid = (u8)(w & 0xffU);
	u32 ctx = (w >> 8) & 0x3ffU;
	bool en = ((w >> 18) & 1U) != 0U;
	u8 ch_bw = (u8)((w >> 19) & 3U);
	int seed = (int)((w >> 21) & 0x0fU) - 2;
	int cap_mcs = (int)((w >> 25) & 0x0fU) - 2;
	struct rtl8812fe_vht_peer_cap cap = {
		.max_nss = (u8)(w & 3U),
		.max_mcs_1ss = fuzz_peer_mcs((w >> 2) & 0x0fU),
		.max_mcs_2ss = fuzz_peer_mcs((w >> 6) & 0x0fU),
		.allow_2ss = ((w >> 29) & 1U) != 0U,
	};
	struct rtl8812fe_tx_rate_spec r = {
		.idx = 0x20,
		.vht_mcs = 0U,
		.vht_nss = (u8)((w >> 30) & 3U),
		.flags = RTL8812FE_TX_RC_VHT_MCS |
			 (((w >> 20) & 1U) ? RTL8812FE_TX_RC_BW_80 : 0U) |
			 RTL8812FE_TX_RC_SHORT_GI,
	};

	if (rtl8812fe_tx_can_hw_ra(en, macid, ctx)) {
		CHECK(en && macid >= 1U && macid <= 127U);
		CHECK((ctx & RTL8812FE_TX_CTX_SPECIAL) == 0U);
		CHECK(!rtl8812fe_tx_can_seed_vht(true, seed, ctx, &r));
	}
	if (rtl8812fe_tx_apply_vht_seed(ch_bw, seed, cap_mcs, &cap, &r))
		check_fuzz_seed_result(ch_bw, cap_mcs, &r);
}

static TEST_NOINLINE void check_fuzz_rssi_pkt(u32 w)
{
	u8 pkt[RTL8812FE_H2C_PKT_LEN];
	u8 macid = (u8)(w & 0xffU);
	int dbm = (int)(w >> 8) - 200;
	bool reset = (w & 0x100U) != 0U;
	enum rtl8812fe_h2c_status st = rtl8812fe_h2c_build_rssi_pkt(macid, dbm, reset, pkt);

	if (macid <= RTL8812FE_H2C_MAX_MACID) {
		CHECK(st == RTL8812FE_H2C_OK);
		CHECK(pkt[0] == RTL8812FE_H2C_CMD_RSSI_SETTING);
		CHECK(pkt[1] == macid && pkt[2] == 0U);
		CHECK(pkt[3] <= RTL8812FE_H2C_MAX_RSSI);
		CHECK(pkt[4] == (reset ? 1U : 0U));
		CHECK(pkt[5] == 0U && pkt[6] == 0U && pkt[7] == 0U);
	} else {
		CHECK(st == RTL8812FE_H2C_ERR_RANGE);
	}
}

static void check_fuzz_wd(u32 w);

static TEST_NOINLINE void test_fuzz(void)
{
	for (fuzz_iter = 0; fuzz_iter < FUZZ_ITERS; fuzz_iter++) {
		u32 w = next_u32();

		check_fuzz_pri(w);
		check_fuzz_tx(next_u32());
		check_fuzz_h2c(w);
		check_fuzz_hw_ra_seed(next_u32());
		check_fuzz_rssi_pkt(w);
		check_fuzz_wd(next_u32());
	}
}

#define TX_RING_SZ	128U
#define TX_STOP_THRESH	4U
#define TX_WAKE_THRESH	16U
#define TX_PWR_GATED16	0xeaeaU
#define TX_STALL_TO_32	200U /* 2000 ms at HZ=100 */
#define TX_MAX_RECOV	5U

struct tx_q_model {
	bool started;
	bool q_stopped;
	bool dma_quarantined;
	bool last_hw_invalid;
	u16 host_idx;
	u16 hw_idx;
	u16 last_raw_hw;
	u32 mapped_skbs;
	u32 freed_skbs;
	u32 tx_drop_full;
	u32 tx_q_stop;
	u32 invalid_hw_idx_cnt;
	u32 tx_stall_cnt;
	u32 tx_recovery_cnt;
	u32 tx_stall_consec;
	uint32_t last_progress;
};

static u16 tx_free_128(u16 host, u16 hw)
{
	return (u16)((hw + TX_RING_SZ - host - 1U) & (TX_RING_SZ - 1U));
}

static u16 tx_pending_128(u16 host, u16 hw)
{
	return (u16)((host - hw) & (TX_RING_SZ - 1U));
}

/* Wraparound mirrors of Linux time_after_eq() + unsigned delta check. */
static bool tx_time_after_eq_32(uint32_t a, uint32_t b)
{
	return (uint32_t)(a - b) < 0x80000000U;
}

static bool tx_ring_stalled_32(u16 pending, uint32_t now, uint32_t last_progress,
			       uint32_t timeout)
{
	if (!pending)
		return false;
	return tx_time_after_eq_32(now, last_progress) &&
	       (uint32_t)(now - last_progress) >= timeout;
}

static bool tx_ring_stalled_ul(u16 pending, unsigned long now,
			       unsigned long last_progress,
			       unsigned long timeout)
{
	if (!pending)
		return false;
	return (unsigned long)(now - last_progress) <= (unsigned long)LONG_MAX &&
	       (unsigned long)(now - last_progress) >= timeout;
}

static bool tx_hw_idx_valid_128(u16 host, u16 hw, u16 raw_hw, u16 *out_idx)
{
	u16 idx, pending, adv;

	if (raw_hw == 0xffffU || raw_hw == TX_PWR_GATED16)
		return false;
	idx = raw_hw & 0xfffU;
	if (idx >= TX_RING_SZ)
		return false;
	pending = tx_pending_128(host, hw);
	adv = (u16)((idx - hw) & (TX_RING_SZ - 1U));
	if (adv > pending)
		return false;
	*out_idx = idx;
	return true;
}

static bool tx_submit_model(struct tx_q_model *q)
{
	u16 next = (u16)((q->host_idx + 1U) & (TX_RING_SZ - 1U));

	if (!q->started)
		return false;
	if (next == q->hw_idx) {
		q->tx_drop_full++;
		q->q_stopped = true;
		q->tx_q_stop++;
		return false;
	}
	q->mapped_skbs++;
	q->host_idx = next;
	if (tx_free_128(q->host_idx, q->hw_idx) < TX_STOP_THRESH) {
		q->q_stopped = true;
		q->tx_q_stop++;
	}
	return true;
}

static bool tx_submit_at(struct tx_q_model *q, uint32_t now)
{
	bool was_empty = q->host_idx == q->hw_idx;

	if (!tx_submit_model(q))
		return false;
	if (was_empty)
		q->last_progress = now;
	return true;
}

static int tx_reclaim_raw(struct tx_q_model *q, u16 raw_hw, uint32_t now)
{
	u16 new_hw = 0U;
	u16 count;

	if (!q->started)
		return -1;
	q->last_raw_hw = raw_hw;
	if (!tx_hw_idx_valid_128(q->host_idx, q->hw_idx, raw_hw, &new_hw)) {
		q->invalid_hw_idx_cnt++;
		q->last_hw_invalid = true;
		return -1;
	}
	q->last_hw_invalid = false;
	count = (u16)((new_hw - q->hw_idx) & (TX_RING_SZ - 1U));
	q->hw_idx = new_hw;
	q->mapped_skbs -= count;
	q->freed_skbs += count;
	if (count) {
		q->last_progress = now;
		q->tx_stall_consec = 0U;
		if (tx_free_128(q->host_idx, q->hw_idx) >= TX_WAKE_THRESH)
			q->q_stopped = false;
	}
	return (int)count;
}

static void tx_reclaim_model(struct tx_q_model *q, u16 count)
{
	q->hw_idx = (u16)((q->hw_idx + count) & (TX_RING_SZ - 1U));
	if (count && tx_free_128(q->host_idx, q->hw_idx) >= TX_WAKE_THRESH)
		q->q_stopped = false;
}

/* Mirrors tx_wd_check_ring() + r8812f_recover_tx_stall_locked(). */
static bool tx_wd_step(struct tx_q_model *q, u16 raw_hw, uint32_t now,
		       bool fence_ok, bool bar_ok)
{
	u16 pending;

	if (!q->started)
		return false;
	pending = tx_pending_128(q->host_idx, q->hw_idx);
	if (!tx_ring_stalled_32(pending, now, q->last_progress, TX_STALL_TO_32))
		return false;
	(void)tx_reclaim_raw(q, raw_hw, now);
	pending = tx_pending_128(q->host_idx, q->hw_idx);
	if (!tx_ring_stalled_32(pending, now, q->last_progress, TX_STALL_TO_32))
		return false;

	q->tx_stall_cnt++;
	q->q_stopped = true;
	q->started = false;
	if (!fence_ok) {
		q->dma_quarantined = true;
		return false;
	}
	q->freed_skbs += q->mapped_skbs;
	q->mapped_skbs = 0U;
	q->host_idx = 0U;
	q->hw_idx = 0U;
	q->last_hw_invalid = false;
	q->last_progress = now;
	q->dma_quarantined = false;
	if (!bar_ok || q->tx_stall_consec >= TX_MAX_RECOV)
		return false;
	q->tx_stall_consec++;
	q->tx_recovery_cnt++;
	q->started = true;
	q->q_stopped = false;
	return true;
}

struct ampdu_sta_model {
	bool valid;
	u16 tid_mask;
};

static u32 hweight16_local(u16 v)
{
	u32 n = 0U;

	while (v) {
		n += v & 1U;
		v >>= 1U;
	}
	return n;
}

static bool ampdu_start_ok(bool started, const struct ampdu_sta_model *sta, u16 tid)
{
	return started && sta && sta->valid && tid < 8U;
}

static bool ampdu_op_model(struct ampdu_sta_model *sta, u16 tid, u32 *active)
{
	if (!sta || !sta->valid || tid >= 8U)
		return false;
	if (!(sta->tid_mask & (u16)(1U << tid))) {
		(*active)++;
		sta->tid_mask |= (u16)(1U << tid);
	}
	return true;
}

static void ampdu_stop_model(struct ampdu_sta_model *sta, u16 tid, u32 *active)
{
	if (!sta || tid >= 8U)
		return;
	if (sta->tid_mask & (u16)(1U << tid)) {
		sta->tid_mask &= (u16)~(1U << tid);
		if (*active)
			(*active)--;
	}
}

static void ampdu_sta_remove_model(struct ampdu_sta_model *sta, u32 *active)
{
	u32 n = hweight16_local(sta->tid_mask);

	*active = *active > n ? *active - n : 0U;
	sta->tid_mask = 0U;
	sta->valid = false;
}

static TEST_NOINLINE void test_tx_queue_balance_and_ampdu_state(void)
{
	struct tx_q_model q = { .started = false, .host_idx = 120U, .hw_idx = 120U };
	struct ampdu_sta_model s1 = { .valid = true };
	struct ampdu_sta_model s2 = { .valid = true };
	u32 active = 0U;

	/* !started drops cleanly without counting full-ring drops or queue stops. */
	CHECK(!tx_submit_model(&q));
	CHECK(q.tx_drop_full == 0U && q.tx_q_stop == 0U && !q.q_stopped);
	CHECK(tx_free_128(127U, 0U) == 0U && tx_free_128(0U, 1U) == 0U);
	q.started = true;
	for (u32 i = 0U; i < TX_RING_SZ - 1U; i++)
		CHECK(tx_submit_model(&q));
	CHECK(q.q_stopped && q.tx_drop_full == 0U);
	CHECK(!tx_submit_model(&q));
	CHECK(q.tx_drop_full == 1U && q.tx_q_stop > 0U);
	tx_reclaim_model(&q, 15U);
	CHECK(q.q_stopped);
	tx_reclaim_model(&q, 1U);
	CHECK(!q.q_stopped);

	/* AMPDU start/op/stop/sta_remove accounting stays exact. */
	CHECK(!ampdu_start_ok(false, &s1, 0U));
	CHECK(!ampdu_start_ok(true, &s1, 8U));
	CHECK(ampdu_start_ok(true, &s1, 0U));
	CHECK(ampdu_op_model(&s1, 0U, &active) && ampdu_op_model(&s1, 0U, &active));
	CHECK(ampdu_op_model(&s1, 3U, &active) && ampdu_op_model(&s2, 0U, &active));
	CHECK(!ampdu_op_model(&s2, 8U, &active) && active == 3U);
	ampdu_stop_model(&s1, 0U, &active);
	ampdu_stop_model(&s1, 0U, &active);
	CHECK(active == 2U);
	ampdu_sta_remove_model(&s1, &active);
	CHECK(active == 1U && !s1.valid && s1.tid_mask == 0U);
	CHECK(!ampdu_op_model(&s1, 1U, &active) && active == 1U);
	ampdu_sta_remove_model(&s2, &active);
	CHECK(active == 0U && !s2.valid);
}

static TEST_NOINLINE void test_wd_jiffies_wrap_and_healthy(void)
{
	struct tx_q_model q = { .started = true, .host_idx = 120U, .hw_idx = 120U };
	const uint32_t t0 = UINT32_MAX - 50U;
	const unsigned long ul0 = ULONG_MAX - 50UL;
	u16 idx = 0U;

	/* Wraparound boundary checks near ULONG_MAX (both 32-bit MIPS and host UL). */
	CHECK(!tx_ring_stalled_32(0U, t0 + 500U, t0, TX_STALL_TO_32));
	CHECK(!tx_ring_stalled_32(1U, t0 - 1U, t0, TX_STALL_TO_32));
	CHECK(!tx_ring_stalled_32(1U, t0 + TX_STALL_TO_32 - 1U, t0, TX_STALL_TO_32));
	CHECK(tx_ring_stalled_32(1U, t0 + TX_STALL_TO_32, t0, TX_STALL_TO_32));
	CHECK(tx_ring_stalled_32(1U, t0 + TX_STALL_TO_32 + 50U, t0, TX_STALL_TO_32));
	CHECK(!tx_ring_stalled_ul(1U, ul0 - 1UL, ul0, TX_STALL_TO_32));
	CHECK(!tx_ring_stalled_ul(1U, ul0 + TX_STALL_TO_32 - 1UL, ul0, TX_STALL_TO_32));
	CHECK(tx_ring_stalled_ul(1U, ul0 + TX_STALL_TO_32, ul0, TX_STALL_TO_32));
	CHECK(!tx_hw_idx_valid_128(10U, 5U, 0xffffU, &idx));
	CHECK(!tx_hw_idx_valid_128(10U, 5U, TX_PWR_GATED16, &idx));
	CHECK(!tx_hw_idx_valid_128(10U, 5U, 128U, &idx));
	CHECK(!tx_hw_idx_valid_128(10U, 5U, 11U, &idx));
	CHECK(tx_hw_idx_valid_128(2U, 125U, 1U, &idx) && idx == 1U);

	/* Healthy progress (lost IRQ reclaimed at deadline) never resets ring. */
	for (u32 i = 0U; i < TX_RING_SZ - 1U; i++)
		CHECK(tx_submit_at(&q, t0));
	CHECK(q.q_stopped && q.mapped_skbs == TX_RING_SZ - 1U);
	CHECK(!tx_wd_step(&q, q.hw_idx, t0 + 199U, true, true));
	CHECK(q.tx_stall_cnt == 0U && q.tx_recovery_cnt == 0U);
	CHECK(!tx_wd_step(&q, (u16)((q.hw_idx + 16U) & 127U), t0 + 200U, true, true));
	CHECK(q.started && !q.q_stopped && q.tx_stall_cnt == 0U);
	CHECK(q.freed_skbs == 16U && q.mapped_skbs == TX_RING_SZ - 1U - 16U);
	/* Empty ring never stalls even long past timeout. */
	CHECK(tx_reclaim_raw(&q, q.host_idx, t0 + 200U) == (int)(TX_RING_SZ - 1U - 16U));
	CHECK(!tx_wd_step(&q, 0xffffU, t0 + 5000U, true, true));
	CHECK(q.tx_stall_cnt == 0U && q.mapped_skbs == 0U);
}

static TEST_NOINLINE void test_wd_cap_and_fence(struct tx_q_model *q, uint32_t t0)
{
	for (u32 r = 2U; r < TX_MAX_RECOV; r++) {
		CHECK(tx_submit_at(q, t0 + 600U + r * 300U));
		CHECK(tx_wd_step(q, 0xffffU, t0 + 800U + r * 300U, true, true));
	}
	CHECK(q->started && q->tx_stall_consec == TX_MAX_RECOV);
	CHECK(tx_submit_at(q, t0 + 4000U));
	CHECK(!tx_wd_step(q, 0xffffU, t0 + 4200U, true, true));
	CHECK(!q->started && q->q_stopped && q->mapped_skbs == 0U);

	/* Failed DMA fence retains mapped SKBs and keeps queues stopped. */
	*q = (struct tx_q_model){ .started = true };
	CHECK(tx_submit_at(q, 100U));
	CHECK(!tx_wd_step(q, 0U, 300U, false, true));
	CHECK(!q->started && q->q_stopped && q->dma_quarantined);
	CHECK(q->mapped_skbs == 1U);

	/* Dead BAR unwinds SKBs after fence succeeds, leaving queues stopped. */
	*q = (struct tx_q_model){ .started = true };
	CHECK(tx_submit_at(q, 100U));
	CHECK(!tx_wd_step(q, 0xffffU, 300U, true, false));
	CHECK(!q->started && q->q_stopped && !q->dma_quarantined);
	CHECK(q->mapped_skbs == 0U);
}

static TEST_NOINLINE void test_wd_stall_invalid_and_fence(void)
{
	struct tx_q_model q = { .started = true, .host_idx = 0U, .hw_idx = 0U };
	const uint32_t t0 = UINT32_MAX - 10U;

	/* Stationary HW_IDX on stopped AC unwinds, frees SKBs, and wakes queue. */
	for (u32 i = 0U; i < TX_RING_SZ - 1U; i++)
		CHECK(tx_submit_at(&q, t0));
	CHECK(q.q_stopped);
	CHECK(tx_wd_step(&q, q.hw_idx, t0 + TX_STALL_TO_32, true, true));
	CHECK(q.started && !q.q_stopped);
	CHECK(q.tx_stall_cnt == 1U && q.tx_recovery_cnt == 1U);
	CHECK(q.mapped_skbs == 0U && q.freed_skbs == TX_RING_SZ - 1U);

	/* Invalid 0xffff HW_IDX with live BAR counts invalid & recovers cleanly. */
	CHECK(tx_submit_at(&q, t0 + 300U));
	CHECK(tx_wd_step(&q, 0xffffU, t0 + 500U, true, true));
	CHECK(q.invalid_hw_idx_cnt == 1U && q.tx_recovery_cnt == 2U);
	CHECK(q.mapped_skbs == 0U);

	test_wd_cap_and_fence(&q, t0);
}

static void verify_wd_fuzz_no_stall(const struct tx_q_model *q, bool recov)
{
	CHECK(!recov);
	CHECK(q->tx_stall_cnt == 0U);
	CHECK(q->started);
}

static void verify_wd_fuzz_aborted(const struct tx_q_model *q, u16 pending,
				   bool fence_ok, bool recov)
{
	CHECK(!recov);
	CHECK(!q->started);
	CHECK(q->q_stopped);
	CHECK(q->dma_quarantined == !fence_ok);
	CHECK(q->mapped_skbs == (fence_ok ? 0U : pending));
	CHECK(q->freed_skbs == (fence_ok ? pending : 0U));
}

static void verify_wd_fuzz_result(const struct tx_q_model *q, u16 pending,
				  uint32_t delta, bool can_advance,
				  bool fence_ok, bool bar_ok, bool recov)
{
	if (!pending || delta < TX_STALL_TO_32 || can_advance) {
		verify_wd_fuzz_no_stall(q, recov);
		return;
	}
	if (!fence_ok || !bar_ok) {
		verify_wd_fuzz_aborted(q, pending, fence_ok, recov);
		return;
	}
	CHECK(recov);
	CHECK(q->started);
	CHECK(!q->q_stopped);
	CHECK(q->mapped_skbs == 0U);
	CHECK(q->freed_skbs == pending);
}

static u16 fuzz_wd_raw_hw(u32 w)
{
	if (w & (1U << 30))
		return 0xffffU;
	if (w & (1U << 31))
		return TX_PWR_GATED16;
	return (u16)((w >> 20) & 0x1ffU);
}

static void check_fuzz_wd(u32 w)
{
	struct tx_q_model q = {
		.started = true,
		.host_idx = (u16)(w & 127U),
		.hw_idx = (u16)((w >> 7) & 127U),
		.last_progress = (w & (1U << 29)) ? (UINT32_MAX - (w & 255U)) : w,
	};
	u16 pending = tx_pending_128(q.host_idx, q.hw_idx);
	uint32_t delta = (w >> 14) & 511U;
	u16 raw_hw = fuzz_wd_raw_hw(w);
	u16 valid_idx = 0U;
	bool can_advance = tx_hw_idx_valid_128(q.host_idx, q.hw_idx, raw_hw, &valid_idx) &&
			   valid_idx != q.hw_idx;
	bool fence_ok = (w & (1U << 28)) != 0U;
	bool bar_ok = (w & (1U << 27)) != 0U;
	bool recov;

	q.mapped_skbs = pending;
	q.q_stopped = pending > 0U && tx_free_128(q.host_idx, q.hw_idx) < TX_STOP_THRESH;
	recov = tx_wd_step(&q, raw_hw, q.last_progress + delta, fence_ok, bar_ok);
	verify_wd_fuzz_result(&q, pending, delta, can_advance, fence_ok, bar_ok, recov);
}

int main(void)
{
	test_channels_20();
	test_channels_40_80();
	test_pri_invalid_and_bounds();
	test_bcn_mgmt_dw345();
	test_rates_and_clamps();
	test_data_dw345_modes();
	test_hw_ra_gating();
	test_vht_seed();
	test_h2c_raid_and_mask();
	test_h2c_encode();
	test_h2c_rssi_packets();
	test_h2c_ra_helpers();
	test_c2h_decode();
	test_tx_queue_balance_and_ampdu_state();
	test_wd_jiffies_wrap_and_healthy();
	test_wd_stall_invalid_and_fence();
	test_fuzz();
	printf("rtl8812fe_tx: all tests + H2C/C2H/RA/RSSI + balance/AMPDU/WD + %u fuzz iterations passed\n",
	       FUZZ_ITERS);
	return EXIT_SUCCESS;
}
