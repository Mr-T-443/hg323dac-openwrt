// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.h"

#define SEED		0x8812f003U
#define FUZZ_ITERS	250000U
#define BD_SIZE		8U
#define DESC_SIZE	24U
#define DRV_INFO_32B	4U
#define MAX_BYTES	0x3fffU
#define COMPLETE	0xc000U
#define DW0_PHYST	(1U << 26)
#define DW0_DRV_SHIFT	16U
#define DW0_SHIFT_SHIFT	24U
#define DW1_OFFSET	4U
#define DW1_AMSDU	(1U << 13)
#define DW1_PAGGR	(1U << 15)
#define DW1_MF		(1U << 27)
#define DW2_OFFSET	8U
#define DW2_C2H		(1U << 28)
#define DW2_FCS_OK	(1U << 31)
#define DW3_OFFSET	12U
#define DW4_OFFSET	16U
#define PHY_MIN		RTL8812FE_RX_PHYSTS_MIN_LEN
#define PHY_SIZE_32B	32U
#define PHY_PWDB_MAX	0x7fU
#define PHY_RSSI_OFFSET	110
#define MAX_HDR_FUZZ	160U

#if defined(__GNUC__) || defined(__clang__)
#define TEST_NOINLINE __attribute__((noinline))
#else
#define TEST_NOINLINE
#endif

/* Force unaligned reads of both control words and descriptors. */
static _Alignas(4) u8 bd_storage[1 + BD_SIZE];
static _Alignas(4) u8 buf_storage[1 + MAX_BYTES];
static u8 *const bd = bd_storage + 1;
static u8 *const buf = buf_storage + 1;
static u32 rng = SEED;
static u32 iteration;

static void check(bool ok, const char *expr, const char *func, int line)
{
	if (ok)
		return;
	fprintf(stderr, "%s:%d failed %s (seed=%#x iter=%u bd=%#x desc=%#x)\n",
		func, line, expr, SEED, iteration, rtl8812fe_get32(bd), rtl8812fe_get32(buf));
	exit(EXIT_FAILURE);
}

#define CHECK(expr) check((expr), #expr, __func__, __LINE__)

static u32 random_word(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static void write_frame_ext(u8 *dst, u32 bytes, u32 dw0, u32 dw1, u32 dw2,
			    u32 dw3, u32 dw4, const u8 *phy, size_t phy_len)
{
	memset(dst, 0, bytes < DESC_SIZE ? bytes : DESC_SIZE);
	rtl8812fe_put32(bd, COMPLETE | bytes);
	if (bytes >= 4U)
		rtl8812fe_put32(dst, dw0);
	if (bytes >= DW1_OFFSET + 4U)
		rtl8812fe_put32(dst + DW1_OFFSET, dw1);
	if (bytes >= DW2_OFFSET + 4U)
		rtl8812fe_put32(dst + DW2_OFFSET, dw2);
	if (bytes >= DW3_OFFSET + 4U)
		rtl8812fe_put32(dst + DW3_OFFSET, dw3);
	if (bytes >= DW4_OFFSET + 4U)
		rtl8812fe_put32(dst + DW4_OFFSET, dw4);
	if (phy && phy_len && bytes >= DESC_SIZE + phy_len)
		memcpy(dst + DESC_SIZE, phy, phy_len);
}

static void write_frame(u8 *dst, u32 bytes, u32 dw0, u32 dw3, u32 dw4,
			const u8 *phy, size_t phy_len)
{
	write_frame_ext(dst, bytes, dw0, 0U, 0U, dw3, dw4, phy, phy_len);
}

static TEST_NOINLINE void test_lengths(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };

	for (u32 len = 1; len <= 4096; len++) {
		u32 bytes = DESC_SIZE + len;

		rtl8812fe_put32(bd, COMPLETE | bytes);
		rtl8812fe_put32(buf, len);
		CHECK(rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, &rx));
		CHECK(rx.length == len);
		CHECK(rx.offset == DESC_SIZE);
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes - 1, &rx));
		rtl8812fe_put32(bd, COMPLETE | (bytes - 1));
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, &rx));
	}
}

static TEST_NOINLINE void test_bounds(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };
	const u32 bytes = DESC_SIZE + 1;

	rtl8812fe_put32(buf, 1);
	for (u32 flags = 0; flags < 3; flags++) {
		rtl8812fe_put32(bd, (flags << 14) | bytes);
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, &rx));
	}
	rtl8812fe_put32(bd, COMPLETE | bytes);
	CHECK(!rtl8812fe_rx_parse(NULL, BD_SIZE, buf, bytes, &rx));
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, NULL, bytes, &rx));
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, NULL));
	for (size_t i = 0; i < BD_SIZE; i++)
		CHECK(!rtl8812fe_rx_parse(bd + (BD_SIZE - i), i, buf, bytes, &rx));
	for (size_t i = 0; i < bytes; i++) {
		rtl8812fe_put32(bd, COMPLETE | i);
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf + (MAX_BYTES - i), i, &rx));
	}
	rtl8812fe_put32(bd, COMPLETE | MAX_BYTES);
	rtl8812fe_put32(buf, 0);
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, MAX_BYTES, &rx));
	rtl8812fe_put32(buf, MAX_BYTES - DESC_SIZE);
	CHECK(rtl8812fe_rx_parse(bd, BD_SIZE, buf, MAX_BYTES, &rx));
	rtl8812fe_put32(buf, MAX_BYTES);
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, MAX_BYTES, &rx));
}

static TEST_NOINLINE void test_metadata(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };
	const u32 offset = DESC_SIZE + 15 * 8 + 3;
	u16 expected = 0;

	for (u32 tag = 0; tag < 8192; tag++) {
		rtl8812fe_put32(bd, 0xe000c000U | (tag << 16) | (offset + 1));
		rtl8812fe_put32(buf, 0x030f0001U | ((tag % 4) << 14));
		CHECK(rtl8812fe_rx_parse(bd, BD_SIZE, buf, offset + 1, &rx));
		CHECK(rx.tag == tag);
		CHECK(rx.tag == expected);
		CHECK(rx.crc_error == !!(tag & 1));
		CHECK(rx.icv_error == !!(tag & 2));
		CHECK(rx.offset == offset);
		CHECK(rx.length == 1);
		expected = rtl8812fe_rx_next_tag(rx.tag);
	}
	CHECK(expected == 0);
	rtl8812fe_put32(bd, COMPLETE | (offset - 1));
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, offset + 1, &rx));
}

static TEST_NOINLINE void test_ring(void)
{
	static const u16 sizes[] = { 1, 2, RTL8812FE_RX_RING_SIZE, 256 };

	CHECK(RTL8812FE_RX_RING_SIZE == 256);
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		u16 size = sizes[i];

		for (u16 host = 0; host < size; host++) {
			CHECK(rtl8812fe_rx_next(host, size) == (host + 1) % size);
			for (u16 n = 0; n < size; n++)
				CHECK(rtl8812fe_rx_pending(host, (host + n) % size, size) == n);
		}
		CHECK(rtl8812fe_rx_next(size, size) == -1);
		CHECK(rtl8812fe_rx_pending(size, 0, size) == -1);
		CHECK(rtl8812fe_rx_pending(0, size, size) == -1);
	}
	CHECK(rtl8812fe_rx_next(0, 0) == -1);
	CHECK(rtl8812fe_rx_pending(0, 0, 0) == -1);
	CHECK(rtl8812fe_rx_next(0, 3) == -1);
	CHECK(rtl8812fe_rx_pending(0, 0, 127) == -1);
}

static TEST_NOINLINE void test_meta_dw1_dw2_c2h(void)
{
	struct rtl8812fe_rx_metadata meta = { 0 };
	u8 phy[PHY_SIZE_32B] = { 1U, 60U, 62U, 0U, 0U, 0xd0U, 0U, 0U };
	u32 dw0 = DW0_PHYST | (DRV_INFO_32B << DW0_DRV_SHIFT) | 16U;
	u32 dw1 = DW1_AMSDU | DW1_PAGGR | DW1_MF;
	u32 dw2 = DW2_FCS_OK | DW2_C2H;

	write_frame_ext(buf, DESC_SIZE + PHY_SIZE_32B + 16U, dw0, dw1, dw2,
			RTL8812FE_RATE_VHT2SS_MCS9, 0xffffffffU, phy, sizeof(phy));
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, DESC_SIZE + PHY_SIZE_32B + 16U, &meta));
	CHECK(meta.is_amsdu && meta.is_agg && meta.more_frag);
	CHECK(meta.is_c2h && meta.fcs_ok);
	CHECK(meta.physt && !meta.has_rssi && !meta.has_bw && meta.rssi_dbm == 0);
}

static TEST_NOINLINE void test_meta_rates_and_flags(void)
{
	static const u8 rates[] = {
		RTL8812FE_RATE_1M, RTL8812FE_RATE_11M,
		RTL8812FE_RATE_6M, RTL8812FE_RATE_54M,
		RTL8812FE_RATE_MCS0, RTL8812FE_RATE_MCS15,
		RTL8812FE_RATE_VHT1SS_MCS0, RTL8812FE_RATE_VHT1SS_MCS9,
		RTL8812FE_RATE_VHT2SS_MCS0, RTL8812FE_RATE_VHT2SS_MCS9,
		RTL8812FE_RX_RATE_MASK
	};
	struct rtl8812fe_rx_metadata meta = { 0 };
	const u32 bytes = DESC_SIZE + 16U;

	for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
		u32 dw3 = 0xffffff00U | 0x80U | rates[i];

		write_frame(buf, bytes, 16U, dw3, 0xffffffffU, NULL, 0U);
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.rx_rate == rates[i]);
		CHECK(meta.bw_mhz == RTL8812FE_RX_BW_20MHZ);
		CHECK(!meta.has_bw && !meta.physt && !meta.has_rssi);
		CHECK(meta.rssi_dbm == 0 && meta.rxsc == 0);
	}
	test_meta_dw1_dw2_c2h();
}

static u8 test_phy[PHY_SIZE_32B];
static struct rtl8812fe_rx_completion fuzz_rx_out;
static struct rtl8812fe_rx_metadata fuzz_meta_out;

static TEST_NOINLINE void test_meta_physts_ofdm_pages(u32 dw0, u32 bytes)
{
	struct rtl8812fe_rx_metadata meta = { 0 };
	u8 *phy = test_phy;

	for (u8 page = 1U; page <= 5U; page++) {
		/* Pages 1..5 (OFDM) with drv_info=32 B: real 0x2c VHT 1SS MCS0 & 0x3f 2SS MCS9. */
		phy[0] = page | 0xc0U;
		phy[1] = 40U;
		phy[2] = 65U;
		phy[5] = (u8)(13U << 4); /* ht_rxsc=13 -> 80 MHz */
		write_frame(buf, bytes, dw0, RTL8812FE_RATE_VHT1SS_MCS0, 0U, phy, sizeof(test_phy));
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.rx_rate == RTL8812FE_RATE_VHT1SS_MCS0);
		CHECK(meta.has_rssi && meta.rssi_dbm == -45);
		CHECK(meta.has_bw && meta.bw_mhz == RTL8812FE_RX_BW_80MHZ && meta.rxsc == 13U);

		/* DW4[5:4] is ignored on RTL8812F; ht_rxsc=9 -> 40 MHz wins. */
		phy[5] = (u8)(9U << 4);
		write_frame(buf, bytes, dw0, RTL8812FE_RATE_VHT2SS_MCS9, 0x00000020U, phy, sizeof(test_phy));
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.rx_rate == RTL8812FE_RATE_VHT2SS_MCS9);
		CHECK(meta.has_bw && meta.bw_mhz == RTL8812FE_RX_BW_40MHZ && meta.rxsc == 9U);

		/* rxsc=0 means full channel BW: has_bw=false, default bw_mhz=20. */
		phy[5] = 0x00U;
		write_frame(buf, bytes, dw0, RTL8812FE_RATE_VHT1SS_MCS0, 0x00000020U, phy, sizeof(test_phy));
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(!meta.has_bw && meta.bw_mhz == RTL8812FE_RX_BW_20MHZ && meta.rxsc == 0U);
	}
}

static TEST_NOINLINE void test_meta_physts_cck_and_ofdm(void)
{
	static const u8 pwdb_vals[] = { 0U, 10U, 50U, 100U, 110U, 127U };
	static const int8_t exp_rssi[] = { -100, -100, -60, -10, -10, -10 };
	struct rtl8812fe_rx_metadata meta = { 0 };
	u8 *phy = test_phy;
	const u32 bytes = DESC_SIZE + PHY_SIZE_32B + 16U;
	const u32 dw0 = DW0_PHYST | (DRV_INFO_32B << DW0_DRV_SHIFT) | 16U;

	memset(test_phy, 0, sizeof(test_phy));
	for (size_t i = 0; i < sizeof(pwdb_vals); i++) {
		/* Page 0 (CCK): pwdb_a only; pwdb_b ignored even if stronger. */
		phy[0] = 0xf0U;
		phy[1] = pwdb_vals[i];
		phy[2] = 120U;
		phy[5] = 0xf2U;
		write_frame(buf, bytes, dw0, RTL8812FE_RATE_1M, 0x00000020U, phy, sizeof(test_phy));
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.physt && meta.has_rssi && meta.has_bw);
		CHECK(meta.bw_mhz == RTL8812FE_RX_BW_20MHZ && meta.rxsc == 2U);
		CHECK(meta.rssi_dbm == exp_rssi[i]);
	}
	test_meta_physts_ofdm_pages(dw0, bytes);
	/* Legacy OFDM uses l_rxsc (low nibble), not ht_rxsc (high nibble). */
	phy[0] = 1U;
	phy[1] = 52U;
	phy[2] = 50U;
	phy[5] = 0xdaU; /* ht=13 (80M), l=10 (40M) */
	write_frame(buf, bytes, dw0, RTL8812FE_RATE_6M, 0U, phy, sizeof(test_phy));
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.has_bw && meta.bw_mhz == RTL8812FE_RX_BW_40MHZ && meta.rxsc == 10U);
}

static TEST_NOINLINE void test_meta_physts_disabled(void)
{
	struct rtl8812fe_rx_metadata meta = { 0 };
	const u8 phy[PHY_MIN] = { 1U, 55U, 55U, 0U, 0U, 0xd0U, 0U, 0U };
	const u32 bytes = DESC_SIZE + PHY_MIN + 1U;

	/* PHYST=0 with valid PHYSTS bytes still reports has_rssi=false, has_bw=false. */
	write_frame(buf, bytes, (1U << DW0_DRV_SHIFT) | 1U, 0U, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(!meta.physt && !meta.has_rssi && !meta.has_bw && meta.rssi_dbm == 0);

	/* PHYST=1 with drv_info=0 (< 8) reports physt=true, has_rssi=false, has_bw=false. */
	write_frame(buf, bytes, DW0_PHYST | 1U, 0U, 0U, NULL, 0U);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.physt && !meta.has_rssi && !meta.has_bw && meta.rssi_dbm == 0);
}

static TEST_NOINLINE void test_meta_physts_unsupported_pages(u8 *phy, u32 dw0_phy, u32 bytes)
{
	struct rtl8812fe_rx_metadata meta = { 0 };

	phy[1] = 50U;
	phy[2] = 50U;
	for (u8 page = 6U; page <= 15U; page++) {
		phy[0] = page;
		write_frame(buf, bytes, dw0_phy, RTL8812FE_RATE_VHT1SS_MCS0, 0U, phy, PHY_MIN);
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.physt && !meta.has_rssi && !meta.has_bw && meta.rssi_dbm == 0);
	}
}

static TEST_NOINLINE void test_meta_physts_corrupt_pages(void)
{
	struct rtl8812fe_rx_metadata meta = { 0 };
	u8 phy[PHY_MIN] = { 1U, 0xffU, 52U, 0U, 0U, 0xd0U, 0U, 0U };
	const u32 bytes = DESC_SIZE + PHY_MIN + 1U;
	const u32 dw0_phy = DW0_PHYST | (1U << DW0_DRV_SHIFT) | 1U;

	/* One corrupt path (>0x7f) on OFDM falls back to valid path. */
	write_frame(buf, bytes, dw0_phy, RTL8812FE_RATE_VHT1SS_MCS0, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.has_rssi && meta.rssi_dbm == -58);
	CHECK(meta.has_bw && meta.bw_mhz == RTL8812FE_RX_BW_80MHZ);

	/* Both paths corrupt (>0x7f), and CCK corrupt path, yield has_rssi=false. */
	phy[1] = 0x80U;
	phy[2] = 0xeaU;
	write_frame(buf, bytes, dw0_phy, RTL8812FE_RATE_VHT1SS_MCS0, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.physt && !meta.has_rssi && meta.rssi_dbm == 0);
	phy[0] = 0U;
	phy[2] = 50U;
	write_frame(buf, bytes, dw0_phy, RTL8812FE_RATE_1M, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.physt && !meta.has_rssi && meta.rssi_dbm == 0);

	test_meta_physts_unsupported_pages(phy, dw0_phy, bytes);
}

static TEST_NOINLINE void test_meta_bounds_and_truncation(void)
{
	struct rtl8812fe_rx_metadata sentinel = {
		.rx_rate = 0x55U, .bw_mhz = 80U, .rssi_dbm = -42,
		.physt = true, .has_rssi = true, .rxsc = 13U, .has_bw = true
	};
	struct rtl8812fe_rx_metadata meta = sentinel;
	const u8 phy[PHY_MIN] = { 1U, 50U, 50U, 0U, 0U, 0xd0U, 0U, 0U };

	/* drv_info exceeds bytes (120 > 40 - 24). */
	write_frame(buf, DESC_SIZE + 16U, DW0_PHYST | (15U << DW0_DRV_SHIFT) | 1U,
		    0U, 0U, phy, PHY_MIN);
	CHECK(!rtl8812fe_rx_meta(bd, BD_SIZE, buf, DESC_SIZE + 16U, &meta));
	CHECK(memcmp(&meta, &sentinel, sizeof(meta)) == 0);

	/* Truncated drv_info (bytes covers only 7 bytes of claimed 8-byte PHYSTS). */
	write_frame(buf, DESC_SIZE + 7U, DW0_PHYST | (1U << DW0_DRV_SHIFT) | 1U,
		    0U, 0U, NULL, 0U);
	CHECK(!rtl8812fe_rx_meta(bd, BD_SIZE, buf, DESC_SIZE + 7U, &meta));
	CHECK(!rtl8812fe_rx_meta(bd, BD_SIZE, buf, DESC_SIZE + 8U, &meta));
	/* Exact 8-byte PHYSTS with length=1 requires bytes=33. */
	write_frame(buf, DESC_SIZE + 8U, DW0_PHYST | (1U << DW0_DRV_SHIFT) | 1U,
		    0U, 0U, phy, PHY_MIN);
	CHECK(!rtl8812fe_rx_meta(bd, BD_SIZE, buf, DESC_SIZE + 8U, &meta));
	CHECK(!rtl8812fe_rx_meta(bd, BD_SIZE - 1U, buf, DESC_SIZE + 16U, &meta));
	CHECK(!rtl8812fe_rx_meta(NULL, BD_SIZE, buf, DESC_SIZE + 16U, &meta));
	CHECK(!rtl8812fe_rx_meta(bd, BD_SIZE, NULL, DESC_SIZE + 16U, &meta));
	CHECK(!rtl8812fe_rx_meta(bd, BD_SIZE, buf, DESC_SIZE + 16U, NULL));
	CHECK(memcmp(&meta, &sentinel, sizeof(meta)) == 0);
}

static void ref_meta_bw(const u8 *phy, u8 page, u8 rate,
			struct rtl8812fe_rx_metadata *exp)
{
	if (page == 0U) {
		exp->rxsc = phy[5] & 0x0fU;
		exp->bw_mhz = RTL8812FE_RX_BW_20MHZ;
		exp->has_bw = true;
		return;
	}
	exp->rxsc = (rate <= RTL8812FE_RATE_54M) ? (phy[5] & 0x0fU) : (u8)(phy[5] >> 4);
	if (exp->rxsc == 0U) {
		exp->bw_mhz = RTL8812FE_RX_BW_20MHZ;
		exp->has_bw = false;
	} else if (exp->rxsc <= 8U) {
		exp->bw_mhz = RTL8812FE_RX_BW_20MHZ;
		exp->has_bw = true;
	} else if (exp->rxsc <= 12U) {
		exp->bw_mhz = RTL8812FE_RX_BW_40MHZ;
		exp->has_bw = true;
	} else {
		exp->bw_mhz = RTL8812FE_RX_BW_80MHZ;
		exp->has_bw = true;
	}
}

static void ref_meta_physts(const u8 *phy, u16 phy_len, u8 rate,
			    struct rtl8812fe_rx_metadata *exp)
{
	u8 page;
	int best = -1;
	int dbm;

	if (phy_len < PHY_MIN)
		return;
	page = phy[0] & 0x0fU;
	if (page > 5U)
		return;
	ref_meta_bw(phy, page, rate, exp);
	if (phy[1] <= PHY_PWDB_MAX)
		best = phy[1];
	if (page != 0U && phy[2] <= PHY_PWDB_MAX && phy[2] > best)
		best = phy[2];
	if (best < 0)
		return;
	dbm = best - PHY_RSSI_OFFSET;
	if (dbm < RTL8812FE_RX_RSSI_MIN_DBM)
		dbm = RTL8812FE_RX_RSSI_MIN_DBM;
	if (dbm > RTL8812FE_RX_RSSI_MAX_DBM)
		dbm = RTL8812FE_RX_RSSI_MAX_DBM;
	exp->rssi_dbm = (int8_t)dbm;
	exp->has_rssi = true;
}

static TEST_NOINLINE void check_fuzz_meta_valid(const u8 *frame, u32 dw0, u32 dw1, u32 dw2,
				  u32 dw3, u16 drv_info,
				  const struct rtl8812fe_rx_metadata *meta)
{
	struct rtl8812fe_rx_metadata exp = { 0 };

	exp.rx_rate = (u8)(dw3 & RTL8812FE_RX_RATE_MASK);
	exp.bw_mhz = RTL8812FE_RX_BW_20MHZ;
	exp.physt = !!(dw0 & DW0_PHYST);
	exp.is_amsdu = !!(dw1 & DW1_AMSDU);
	exp.is_agg = !!(dw1 & DW1_PAGGR);
	exp.more_frag = !!(dw1 & DW1_MF);
	exp.is_c2h = !!(dw2 & DW2_C2H);
	exp.fcs_ok = !!(dw2 & DW2_FCS_OK);

	if (exp.physt && !exp.is_c2h && drv_info >= PHY_MIN)
		ref_meta_physts(frame + DESC_SIZE, drv_info, exp.rx_rate, &exp);

	CHECK(meta->rx_rate == exp.rx_rate);
	CHECK(meta->bw_mhz == exp.bw_mhz);
	CHECK(meta->rssi_dbm == exp.rssi_dbm);
	CHECK(meta->physt == exp.physt);
	CHECK(meta->has_rssi == exp.has_rssi);
	CHECK(meta->rxsc == exp.rxsc);
	CHECK(meta->has_bw == exp.has_bw);
	CHECK(meta->is_agg == exp.is_agg);
	CHECK(meta->is_amsdu == exp.is_amsdu);
	CHECK(meta->more_frag == exp.more_frag);
	CHECK(meta->is_c2h == exp.is_c2h);
	CHECK(meta->fcs_ok == exp.fcs_ok);
}

static void fill_fuzz_bytes(u8 *dst, size_t cap, u32 dw0, u32 dw1, u32 dw2, u32 dw3)
{
	size_t fill = cap < MAX_HDR_FUZZ ? cap : MAX_HDR_FUZZ;

	for (size_t i = 0; i < fill; i++)
		dst[i] = (u8)random_word();
	if (cap >= 4U)
		rtl8812fe_put32(dst, dw0);
	if (cap >= DW1_OFFSET + 4U)
		rtl8812fe_put32(dst + DW1_OFFSET, dw1);
	if (cap >= DW2_OFFSET + 4U)
		rtl8812fe_put32(dst + DW2_OFFSET, dw2);
	if (cap >= DW3_OFFSET + 4U)
		rtl8812fe_put32(dst + DW3_OFFSET, dw3);
}

static TEST_NOINLINE void fuzz_rx_and_meta(void)
{
	u32 accepted = 0;

	memset(&fuzz_rx_out, 0, sizeof(fuzz_rx_out));
	memset(&fuzz_meta_out, 0, sizeof(fuzz_meta_out));
	for (iteration = 0; iteration < FUZZ_ITERS; iteration++) {
		u32 control = random_word();
		u32 dw0 = random_word();
		u32 dw1 = random_word();
		u32 dw2 = random_word();
		u32 dw3 = random_word();
		size_t bd_len = (iteration & 1U) ? BD_SIZE : random_word() % BD_SIZE;
		size_t cap = (iteration % 3U == 0U) ?
			     (random_word() % (MAX_HDR_FUZZ + 1U)) :
			     (random_word() % (MAX_BYTES + 1U));
		u8 *frame = buf_storage + sizeof(buf_storage) - cap;
		u32 bytes = control % 16384U;
		u32 len = dw0 % 16384U;
		u16 drv_info = (u16)(((dw0 >> DW0_DRV_SHIFT) % 16U) * 8U);
		u32 offset = DESC_SIZE + drv_info + (dw0 >> DW0_SHIFT_SHIFT) % 4U;
		bool valid = bd_len >= BD_SIZE && (control & COMPLETE) == COMPLETE &&
			     bytes >= DESC_SIZE && bytes <= cap && len &&
			     offset + len <= bytes;

		rtl8812fe_put32(bd, control);
		fill_fuzz_bytes(frame, cap, dw0, dw1, dw2, dw3);
		CHECK(rtl8812fe_rx_parse(bd, bd_len, frame, cap, &fuzz_rx_out) == valid);
		CHECK(rtl8812fe_rx_meta(bd, bd_len, frame, cap, &fuzz_meta_out) == valid);
		if (valid) {
			accepted++;
			CHECK(fuzz_rx_out.length == len);
			CHECK(fuzz_rx_out.offset == offset);
			CHECK(fuzz_rx_out.tag == (control >> 16) % 8192U);
			CHECK(fuzz_rx_out.crc_error == !!(dw0 & 0x4000U));
			CHECK(fuzz_rx_out.icv_error == !!(dw0 & 0x8000U));
			check_fuzz_meta_valid(frame, dw0, dw1, dw2, dw3, drv_info,
					      &fuzz_meta_out);
		}
	}
	CHECK(accepted > 0U);
	printf("Fuzz completions: %u accepted, %u rejected\n", accepted, FUZZ_ITERS - accepted);
}

static TEST_NOINLINE void test_warm_restart_and_rdu_batch(void)
{
	struct rtl8812fe_rxbd ring[RTL8812FE_RX_RING_SIZE];
	struct rtl8812fe_rx_completion rx = { 0 };
	u8 frame[DESC_SIZE + 16U];
	u16 raw_cases[] = { 0U, 1U, 255U, 256U, 0x0fffU, 0xffffU };

	memset(frame, 0, sizeof(frame));
	rtl8812fe_put32(frame, 16U);
	for (u32 i = 0U; i < RTL8812FE_RX_RING_SIZE; i++) {
		/* Seed stale FS|LS, length, and tag before warm restart re-init. */
		rtl8812fe_put32(ring[i].buffer.control, 0x1234c040U);
		rtl8812fe_put32(ring[i].buffer.address, 0xdead0000U);
		CHECK(rtl8812fe_rxbd_init(&ring[i], 0x81000000U + i * 3072U, 3072U));
		CHECK(rtl8812fe_get32(ring[i].buffer.control) == 3072U);
		CHECK(rtl8812fe_rx_tag(&ring[i]) == 0U);
		CHECK(!rtl8812fe_rx_parse((const u8 *)&ring[i], sizeof(ring[i]),
					  frame, sizeof(frame), &rx));
	}
	for (size_t i = 0U; i < sizeof(raw_cases) / sizeof(raw_cases[0]); i++) {
		u16 hw = raw_cases[i] & 0xfffU;
		u16 aligned = hw < RTL8812FE_RX_RING_SIZE ? hw : 0U;

		CHECK(aligned < RTL8812FE_RX_RING_SIZE);
		CHECK(rtl8812fe_rx_pending(aligned, aligned, RTL8812FE_RX_RING_SIZE) == 0);
	}
	/* Full 255-pending RDU drain in NAPI budget=64 / replenish batch=8 chunks. */
	for (u16 start = 0U; start < RTL8812FE_RX_RING_SIZE; start++) {
		u16 host = start;
		u16 hw = (u16)((start + RTL8812FE_RX_RING_SIZE - 1U) &
			       (RTL8812FE_RX_RING_SIZE - 1U));
		u32 flushes = 0U;
		int pending = rtl8812fe_rx_pending(host, hw, RTL8812FE_RX_RING_SIZE);
		u16 batch = 0U;

		CHECK(pending == 255);
		while (host != hw) {
			int next = rtl8812fe_rx_next(host, RTL8812FE_RX_RING_SIZE);

			CHECK(next >= 0);
			host = (u16)next;
			batch++;
			if (batch == 8U || host == hw) {
				flushes++;
				batch = 0U;
			}
		}
		CHECK(flushes == 32U);
		CHECK(rtl8812fe_rx_pending(host, hw, RTL8812FE_RX_RING_SIZE) == 0);
	}
}

int main(void)
{
	test_lengths();
	test_bounds();
	test_metadata();
	test_ring();
	test_meta_rates_and_flags();
	test_meta_physts_cck_and_ofdm();
	test_meta_physts_disabled();
	test_meta_physts_corrupt_pages();
	test_meta_bounds_and_truncation();
	test_warm_restart_and_rdu_batch();
	fuzz_rx_and_meta();
	printf("rtl8812fe RX passed (%u fuzz iterations)\n", FUZZ_ITERS);
	return 0;
}
