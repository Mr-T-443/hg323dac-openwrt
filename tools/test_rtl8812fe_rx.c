// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.h"

#define SEED		0x8812f003U
#define FUZZ_ITERS	200000U
#define BD_SIZE		8U
#define DESC_SIZE	24U
#define MAX_BYTES	0x3fffU
#define COMPLETE	0xc000U
#define DW0_PHYST	(1U << 26)
#define DW0_DRV_SHIFT	16U
#define DW0_SHIFT_SHIFT	24U
#define DW3_OFFSET	12U
#define DW4_OFFSET	16U
#define DW4_BW_SHIFT	4U
#define PHY_MIN		RTL8812FE_RX_PHYSTS_MIN_LEN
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

static void write_frame(u8 *dst, u32 bytes, u32 dw0, u32 dw3, u32 dw4,
			const u8 *phy, size_t phy_len)
{
	memset(dst, 0, bytes < DESC_SIZE ? bytes : DESC_SIZE);
	rtl8812fe_put32(bd, COMPLETE | bytes);
	if (bytes >= 4U)
		rtl8812fe_put32(dst, dw0);
	if (bytes >= DW3_OFFSET + 4U)
		rtl8812fe_put32(dst + DW3_OFFSET, dw3);
	if (bytes >= DW4_OFFSET + 4U)
		rtl8812fe_put32(dst + DW4_OFFSET, dw4);
	if (phy && phy_len && bytes >= DESC_SIZE + phy_len)
		memcpy(dst + DESC_SIZE, phy, phy_len);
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

	CHECK(RTL8812FE_RX_RING_SIZE == 128);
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

static TEST_NOINLINE void test_meta_rates_and_bw(void)
{
	static const u8 rates[] = {
		RTL8812FE_RATE_1M, RTL8812FE_RATE_11M,
		RTL8812FE_RATE_6M, RTL8812FE_RATE_54M,
		RTL8812FE_RATE_MCS0, RTL8812FE_RATE_MCS15,
		RTL8812FE_RATE_VHT1SS_MCS0, RTL8812FE_RATE_VHT1SS_MCS9,
		RTL8812FE_RATE_VHT2SS_MCS0, RTL8812FE_RATE_VHT2SS_MCS9,
		RTL8812FE_RX_RATE_MASK
	};
	static const u8 expected_bw[4] = {
		RTL8812FE_RX_BW_20MHZ,
		RTL8812FE_RX_BW_40MHZ,
		RTL8812FE_RX_BW_80MHZ,
		RTL8812FE_RX_BW_20MHZ
	};
	struct rtl8812fe_rx_metadata meta = { 0 };
	const u32 bytes = DESC_SIZE + 16U;

	for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
		u32 dw3 = 0xffffff00U | 0x80U | rates[i];

		write_frame(buf, bytes, 16U, dw3, 0U, NULL, 0U);
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.rx_rate == rates[i]);
		CHECK(!meta.physt);
		CHECK(!meta.has_rssi);
		CHECK(meta.rssi_dbm == 0);
	}
	for (u32 code = 0; code < 4U; code++) {
		u32 dw4 = 0xffffffcfU | (code << DW4_BW_SHIFT);

		write_frame(buf, bytes, 16U, RTL8812FE_RATE_VHT2SS_MCS9, dw4, NULL, 0U);
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.bw_mhz == expected_bw[code]);
	}
}

static TEST_NOINLINE void test_meta_physts_cck_and_ofdm(void)
{
	static const u8 pwdb_vals[] = { 0U, 10U, 50U, 100U, 110U, 127U };
	static const int8_t exp_rssi[] = { -100, -100, -60, -10, -10, -10 };
	struct rtl8812fe_rx_metadata meta = { 0 };
	u8 phy[PHY_MIN] = { 0 };
	const u32 bytes = DESC_SIZE + PHY_MIN + 1U;
	const u32 dw0 = DW0_PHYST | (1U << DW0_DRV_SHIFT) | 1U;

	for (size_t i = 0; i < sizeof(pwdb_vals); i++) {
		/* Page 0 (CCK): pwdb_a only; pwdb_b ignored even if stronger. */
		phy[0] = 0xf0U;
		phy[1] = pwdb_vals[i];
		phy[2] = 120U;
		write_frame(buf, bytes, dw0, RTL8812FE_RATE_1M, 0U, phy, PHY_MIN);
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.physt && meta.has_rssi);
		CHECK(meta.rssi_dbm == exp_rssi[i]);
	}
	for (u8 page = 1U; page <= 5U; page++) {
		/* Pages 1..5 (OFDM): max of valid paths A/B. */
		phy[0] = page | 0xc0U;
		phy[1] = 40U;
		phy[2] = 65U;
		write_frame(buf, bytes, dw0, RTL8812FE_RATE_VHT1SS_MCS0,
			    2U << DW4_BW_SHIFT, phy, PHY_MIN);
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.has_rssi && meta.rssi_dbm == -45);
		CHECK(meta.bw_mhz == RTL8812FE_RX_BW_80MHZ);
	}
}

static TEST_NOINLINE void test_meta_physts_disabled(void)
{
	struct rtl8812fe_rx_metadata meta = { 0 };
	const u8 phy[PHY_MIN] = { 1U, 55U, 55U, 0U, 0U, 0U, 0U, 0U };
	const u32 bytes = DESC_SIZE + PHY_MIN + 1U;

	/* PHYST=0 with valid PHYSTS bytes still reports has_rssi=false. */
	write_frame(buf, bytes, (1U << DW0_DRV_SHIFT) | 1U, 0U, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(!meta.physt && !meta.has_rssi && meta.rssi_dbm == 0);

	/* PHYST=1 with drv_info=0 (< 8) reports physt=true, has_rssi=false. */
	write_frame(buf, bytes, DW0_PHYST | 1U, 0U, 0U, NULL, 0U);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.physt && !meta.has_rssi && meta.rssi_dbm == 0);
}

static TEST_NOINLINE void test_meta_physts_corrupt_pages(void)
{
	struct rtl8812fe_rx_metadata meta = { 0 };
	u8 phy[PHY_MIN] = { 1U, 0xffU, 52U, 0U, 0U, 0U, 0U, 0U };
	const u32 bytes = DESC_SIZE + PHY_MIN + 1U;
	const u32 dw0_phy = DW0_PHYST | (1U << DW0_DRV_SHIFT) | 1U;

	/* One corrupt path (>0x7f) on OFDM falls back to valid path. */
	write_frame(buf, bytes, dw0_phy, 0U, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.has_rssi && meta.rssi_dbm == -58);

	/* Both paths corrupt (>0x7f), and CCK corrupt path, yield has_rssi=false. */
	phy[1] = 0x80U;
	phy[2] = 0xeaU;
	write_frame(buf, bytes, dw0_phy, 0U, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.physt && !meta.has_rssi && meta.rssi_dbm == 0);
	phy[0] = 0U;
	phy[2] = 50U;
	write_frame(buf, bytes, dw0_phy, 0U, 0U, phy, PHY_MIN);
	CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
	CHECK(meta.physt && !meta.has_rssi && meta.rssi_dbm == 0);

	/* Unsupported Jaguar3 pages 6..15 yield has_rssi=false. */
	phy[1] = 50U;
	phy[2] = 50U;
	for (u8 page = 6U; page <= 15U; page++) {
		phy[0] = page;
		write_frame(buf, bytes, dw0_phy, 0U, 0U, phy, PHY_MIN);
		CHECK(rtl8812fe_rx_meta(bd, BD_SIZE, buf, bytes, &meta));
		CHECK(meta.physt && !meta.has_rssi && meta.rssi_dbm == 0);
	}
}

static TEST_NOINLINE void test_meta_bounds_and_truncation(void)
{
	struct rtl8812fe_rx_metadata sentinel = {
		.rx_rate = 0x55U, .bw_mhz = 80U, .rssi_dbm = -42,
		.physt = true, .has_rssi = true
	};
	struct rtl8812fe_rx_metadata meta = sentinel;
	const u8 phy[PHY_MIN] = { 1U, 50U, 50U, 0U, 0U, 0U, 0U, 0U };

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

static bool ref_meta_rssi(const u8 *phy, u16 phy_len, int8_t *out)
{
	u8 page;
	int best = -1;
	int dbm;

	if (phy_len < PHY_MIN)
		return false;
	page = phy[0] & 0x0fU;
	if (page > 5U)
		return false;
	if (phy[1] <= PHY_PWDB_MAX)
		best = phy[1];
	if (page != 0U && phy[2] <= PHY_PWDB_MAX && phy[2] > best)
		best = phy[2];
	if (best < 0)
		return false;
	dbm = best - PHY_RSSI_OFFSET;
	if (dbm < RTL8812FE_RX_RSSI_MIN_DBM)
		dbm = RTL8812FE_RX_RSSI_MIN_DBM;
	if (dbm > RTL8812FE_RX_RSSI_MAX_DBM)
		dbm = RTL8812FE_RX_RSSI_MAX_DBM;
	*out = (int8_t)dbm;
	return true;
}

static u8 ref_bw_mhz(u32 dw4)
{
	u32 code = (dw4 >> DW4_BW_SHIFT) & 3U;

	if (code == 1U)
		return RTL8812FE_RX_BW_40MHZ;
	if (code == 2U)
		return RTL8812FE_RX_BW_80MHZ;
	return RTL8812FE_RX_BW_20MHZ;
}

static TEST_NOINLINE void check_fuzz_meta_valid(const u8 *frame, u32 dw0, u32 dw3, u32 dw4,
				  u16 drv_info, const struct rtl8812fe_rx_metadata *meta)
{
	int8_t exp_rssi = 0;
	bool exp_has_rssi = false;
	bool physt = !!(dw0 & DW0_PHYST);

	CHECK(meta->rx_rate == (u8)(dw3 & RTL8812FE_RX_RATE_MASK));
	CHECK(meta->bw_mhz == ref_bw_mhz(dw4));
	CHECK(meta->physt == physt);
	if (physt && drv_info >= PHY_MIN)
		exp_has_rssi = ref_meta_rssi(frame + DESC_SIZE, drv_info, &exp_rssi);
	CHECK(meta->has_rssi == exp_has_rssi);
	CHECK(meta->rssi_dbm == exp_rssi);
}

static void fill_fuzz_bytes(u8 *dst, size_t cap, u32 dw0, u32 dw3, u32 dw4)
{
	size_t fill = cap < MAX_HDR_FUZZ ? cap : MAX_HDR_FUZZ;

	for (size_t i = 0; i < fill; i++)
		dst[i] = (u8)random_word();
	if (cap >= 4U)
		rtl8812fe_put32(dst, dw0);
	if (cap >= DW3_OFFSET + 4U)
		rtl8812fe_put32(dst + DW3_OFFSET, dw3);
	if (cap >= DW4_OFFSET + 4U)
		rtl8812fe_put32(dst + DW4_OFFSET, dw4);
}

static TEST_NOINLINE void fuzz_rx_and_meta(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };
	struct rtl8812fe_rx_metadata meta = { 0 };
	u32 accepted = 0;

	for (iteration = 0; iteration < FUZZ_ITERS; iteration++) {
		u32 control = random_word();
		u32 dw0 = random_word();
		u32 dw3 = random_word();
		u32 dw4 = random_word();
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
		fill_fuzz_bytes(frame, cap, dw0, dw3, dw4);
		CHECK(rtl8812fe_rx_parse(bd, bd_len, frame, cap, &rx) == valid);
		CHECK(rtl8812fe_rx_meta(bd, bd_len, frame, cap, &meta) == valid);
		if (valid) {
			accepted++;
			CHECK(rx.length == len);
			CHECK(rx.offset == offset);
			CHECK(rx.tag == (control >> 16) % 8192U);
			CHECK(rx.crc_error == !!(dw0 & 0x4000U));
			CHECK(rx.icv_error == !!(dw0 & 0x8000U));
			check_fuzz_meta_valid(frame, dw0, dw3, dw4, drv_info, &meta);
		}
	}
	CHECK(accepted > 0U);
	printf("Fuzz completions: %u accepted, %u rejected\n", accepted, FUZZ_ITERS - accepted);
}

int main(void)
{
	test_lengths();
	test_bounds();
	test_metadata();
	test_ring();
	test_meta_rates_and_bw();
	test_meta_physts_cck_and_ofdm();
	test_meta_physts_disabled();
	test_meta_physts_corrupt_pages();
	test_meta_bounds_and_truncation();
	fuzz_rx_and_meta();
	printf("rtl8812fe RX passed (%u fuzz iterations)\n", FUZZ_ITERS);
	return 0;
}
