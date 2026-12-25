// SPDX-License-Identifier: GPL-2.0-only
/* Standalone host C11 test for RTL8192FE TXDESC DW3/DW4 rate & fallback invariants. */
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define SEED				0x8192fe01U
#define FUZZ_ITERS			100000U

#if defined(__GNUC__) || defined(__clang__)
#define TEST_NOINLINE __attribute__((noinline))
#else
#define TEST_NOINLINE
#endif

/* Exact constants mirrored from openwrt-port/package/kernel/rtl8192fe/src/reg.h. */
#define FWHW_TXQ_CTRL_AMPDU_RETRY	(1U << 7)
#define TX_DW3_USERATE			(1U << 8)
#define TX_DW3_DISRTSFB			(1U << 9)
#define TX_DW3_DISDATAFB		(1U << 10)
#define TX_DW3_RTSEN			(1U << 12)
#define TX_DW3_PORT_ID			(1U << 14)
#define TX_DW3_MAX_AGG_SHIFT		17U
#define TX_DW3_MAX_AGG_MAX		0x1fU
#define TX_DW3_MAX_AGG_MASK		(TX_DW3_MAX_AGG_MAX << TX_DW3_MAX_AGG_SHIFT)

#define TX_DW4_RATE_MASK		0x7fU
/* Realtek 88XX TXDESC DW4[12:8] is DATA_RTY_LOWEST_RATE / DATA_RATE_FB_LMT. */
#define TX_DW4_DATA_RATE_FB_SHIFT	8U
#define TX_DW4_DATA_RATE_FB_MAX		0x1fU
#define TX_DW4_DATA_RATE_FB_MASK	(TX_DW4_DATA_RATE_FB_MAX << TX_DW4_DATA_RATE_FB_SHIFT)
#define TX_DW4_RTS_RATE_FB_SHIFT	13U
#define TX_DW4_RTS_RATE_FB_MAX		0x0fU
#define TX_DW4_RTS_RATE_FB_MASK		(TX_DW4_RTS_RATE_FB_MAX << TX_DW4_RTS_RATE_FB_SHIFT)
#define TX_DW4_RETRY_LIMIT_EN		(1U << 17)
#define TX_DW4_RETRY_LIMIT_SHIFT	18U
#define TX_DW4_RETRY_LIMIT_MAX		0x3fU
#define TX_DW4_RETRY_LIMIT_MASK		(TX_DW4_RETRY_LIMIT_MAX << TX_DW4_RETRY_LIMIT_SHIFT)
#define TX_DW4_RTS_RATE_SHIFT		24U
#define TX_DW4_RTS_RATE_MASK		(0x7fU << TX_DW4_RTS_RATE_SHIFT)
#define TX_DW4_MGMT_RETRY_LIMIT		16U

#define HW_RATE_1M			0x00U
#define HW_RATE_6M			0x04U
#define HW_RATE_54M			0x0bU
#define HW_RATE_MCS0			0x0cU
#define HW_RATE_MCS7			0x13U
#define HW_RATE_MCS8			0x14U
#define HW_RATE_MCS15			0x1bU

_Static_assert((TX_DW3_USERATE & TX_DW3_DISRTSFB) == 0U, "DW3 USERATE/DISRTSFB");
_Static_assert((TX_DW3_USERATE & TX_DW3_DISDATAFB) == 0U, "DW3 USERATE/DISDATAFB");
_Static_assert((TX_DW3_DISRTSFB & TX_DW3_DISDATAFB) == 0U, "DW3 DISRTSFB/DISDATAFB");
_Static_assert((TX_DW3_RTSEN & TX_DW3_PORT_ID) == 0U, "DW3 RTSEN/PORT_ID");
_Static_assert((TX_DW3_MAX_AGG_MASK &
		(TX_DW3_USERATE | TX_DW3_DISRTSFB | TX_DW3_DISDATAFB |
		 TX_DW3_RTSEN | TX_DW3_PORT_ID)) == 0U, "DW3 MAX_AGG overlap");
_Static_assert((TX_DW4_RATE_MASK & TX_DW4_DATA_RATE_FB_MASK) == 0U, "DW4 RATE/FB");
_Static_assert((TX_DW4_DATA_RATE_FB_MASK & TX_DW4_RTS_RATE_FB_MASK) == 0U, "DW4 FB/RTS_FB");
_Static_assert((TX_DW4_RTS_RATE_FB_MASK & TX_DW4_RETRY_LIMIT_EN) == 0U, "DW4 RTS_FB/RL_EN");
_Static_assert((TX_DW4_RETRY_LIMIT_EN & TX_DW4_RETRY_LIMIT_MASK) == 0U, "DW4 RL_EN/RL");
_Static_assert((TX_DW4_RETRY_LIMIT_MASK & TX_DW4_RTS_RATE_MASK) == 0U, "DW4 RL/RTS_RATE");
_Static_assert(HW_RATE_MCS15 == HW_RATE_MCS0 + 15U, "HT MCS15 encoding");
_Static_assert(HW_RATE_MCS8 == HW_RATE_MCS7 + 1U, "HT 2SS contiguous");

struct tx_rate_case {
	uint8_t hw_rate;
	uint8_t max_agg;
	bool is_mgmt;
	bool is_mcast;
	bool no_ack;
	bool no_cck;
	bool fixed_basic;
	bool allow_fb;
	bool use_hw_ra;
	bool use_rts;
	bool agg;
};

struct seed_case {
	int seed_param;
	bool ht_supported;
	uint8_t mcs_mask0;
	uint8_t mcs_mask1;
	bool cal_loaded;
	bool tx2path;
	uint8_t fallback;
};

struct tx_flag_inputs {
	bool fixed_basic;
	bool no_ack;
	bool no_cck;
	bool dis_data_fb;
	bool data_use_hw_ra;
	bool ctrl_port;
	bool req_status;
};

static uint32_t rng = SEED;
static uint32_t iteration;

static void check(bool ok, const char *expr, const char *func, int line)
{
	if (ok)
		return;
	fprintf(stderr, "%s:%d failed %s (seed=%#x iter=%u)\n",
		func, line, expr, SEED, iteration);
	exit(EXIT_FAILURE);
}

#define CHECK(expr) check((expr), #expr, __func__, __LINE__)

static uint32_t random_word(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static int clamp_int(int val, int lo, int hi)
{
	if (val < lo)
		return lo;
	if (val > hi)
		return hi;
	return val;
}

static uint8_t clamp_u8(uint8_t val, uint8_t lo, uint8_t hi)
{
	if (val < lo)
		return lo;
	if (val > hi)
		return hi;
	return val;
}

static uint8_t fls8(uint8_t mask)
{
	uint8_t pos = 0U;

	while (mask) {
		pos++;
		mask >>= 1U;
	}
	return pos;
}

static uint8_t hw_rate_from_txinfo(int idx, bool is_mcs, uint8_t fallback)
{
	if (idx < 0)
		return fallback;
	if (is_mcs) {
		uint8_t mcs = (idx > 15) ? 15U : (uint8_t)idx;

		return (uint8_t)(HW_RATE_MCS0 + mcs);
	}
	if (idx <= 11)
		return (uint8_t)idx;
	return fallback;
}

static uint8_t seed_ht_data_rate(const struct seed_case *sc)
{
	int seed = clamp_int(sc->seed_param, 0, 15);
	uint8_t max_ss0;

	if (!seed || !sc->ht_supported || !sc->mcs_mask0)
		return sc->fallback;
	if (seed >= 8 && sc->mcs_mask1 && sc->cal_loaded && sc->tx2path) {
		uint8_t max_ss1 = (uint8_t)(fls8(sc->mcs_mask1) - 1U);

		return (uint8_t)(HW_RATE_MCS8 + clamp_u8((uint8_t)(seed - 8), 0U, max_ss1));
	}
	max_ss0 = (uint8_t)(fls8(sc->mcs_mask0) - 1U);
	return (uint8_t)(HW_RATE_MCS0 + clamp_u8((uint8_t)seed, 0U, max_ss0));
}

static bool can_seed(bool allow_fb, bool use_hw_ra, bool has_sta,
		     bool ctrl_port, bool req_status, bool rate_probe,
		     bool is_mcs, int r0_idx)
{
	if (!allow_fb || use_hw_ra || !has_sta)
		return false;
	if (ctrl_port || req_status || rate_probe)
		return false;
	return is_mcs && r0_idx == 0;
}

static void derive_tx_flags(const struct tx_flag_inputs *in, struct tx_rate_case *p)
{
	p->fixed_basic = in->fixed_basic;
	p->no_ack = in->no_ack;
	p->no_cck = in->no_cck;
	p->allow_fb = !in->fixed_basic && !in->no_ack && !in->no_cck && !in->dis_data_fb;
	p->use_hw_ra = p->allow_fb && in->data_use_hw_ra && !in->ctrl_port && !in->req_status;
}

static uint32_t pack_dw3(const struct tx_rate_case *p)
{
	uint32_t dw3 = 0U;

	if (!p->use_hw_ra)
		dw3 |= TX_DW3_USERATE;
	if (!p->allow_fb)
		dw3 |= TX_DW3_DISDATAFB | TX_DW3_DISRTSFB;
	if (p->use_rts && !p->is_mcast)
		dw3 |= TX_DW3_RTSEN;
	if (p->agg)
		dw3 |= (uint32_t)clamp_u8(p->max_agg, 1U, TX_DW3_MAX_AGG_MAX)
		       << TX_DW3_MAX_AGG_SHIFT;
	return dw3;
}

static uint32_t pack_dw4_with_fb(const struct tx_rate_case *p,
				 uint8_t data_fb_lmt, uint8_t rts_fb_lmt)
{
	uint32_t dw4 = ((uint32_t)p->hw_rate & TX_DW4_RATE_MASK) |
		       (HW_RATE_6M << TX_DW4_RTS_RATE_SHIFT);

	if (p->no_ack)
		return dw4 | TX_DW4_RETRY_LIMIT_EN;
	if (p->is_mgmt)
		return dw4 | TX_DW4_RETRY_LIMIT_EN |
		       (TX_DW4_MGMT_RETRY_LIMIT << TX_DW4_RETRY_LIMIT_SHIFT);
	if (p->allow_fb) {
		uint32_t dfb = clamp_u8(data_fb_lmt, 0U, TX_DW4_DATA_RATE_FB_MAX);
		uint32_t rfb = clamp_u8(rts_fb_lmt, 0U, TX_DW4_RTS_RATE_FB_MAX);

		dw4 |= (dfb << TX_DW4_DATA_RATE_FB_SHIFT) |
		       (rfb << TX_DW4_RTS_RATE_FB_SHIFT);
	}
	return dw4;
}

static uint32_t pack_dw4(const struct tx_rate_case *p)
{
	return pack_dw4_with_fb(p, TX_DW4_DATA_RATE_FB_MAX, TX_DW4_RTS_RATE_FB_MAX);
}

static TEST_NOINLINE void test_bitfield_invariants(void)
{
	static const uint32_t dw4_fields[] = {
		TX_DW4_RATE_MASK,
		TX_DW4_DATA_RATE_FB_MASK,
		TX_DW4_RTS_RATE_FB_MASK,
		TX_DW4_RETRY_LIMIT_EN,
		TX_DW4_RETRY_LIMIT_MASK,
		TX_DW4_RTS_RATE_MASK
	};
	uint32_t seen = 0U;

	for (size_t i = 0; i < sizeof(dw4_fields) / sizeof(dw4_fields[0]); i++) {
		CHECK((seen & dw4_fields[i]) == 0U);
		seen |= dw4_fields[i];
	}
	CHECK(FWHW_TXQ_CTRL_AMPDU_RETRY == 0x80U);
	CHECK((seen & (1U << 7)) == 0U);
	CHECK((seen & (1U << 31)) == 0U);
}

static TEST_NOINLINE void test_ht_mcs_clamping(void)
{
	static const int seeds[] = { INT_MIN, -16, -1, 0, 1, 5, 7, 8, 12, 15, 16, 255, INT_MAX };
	struct seed_case sc = {
		.ht_supported = true,
		.mcs_mask0 = 0xffU,
		.mcs_mask1 = 0xffU,
		.cal_loaded = true,
		.tx2path = true,
		.fallback = HW_RATE_MCS0
	};

	CHECK(hw_rate_from_txinfo(-1, true, HW_RATE_1M) == HW_RATE_1M);
	CHECK(hw_rate_from_txinfo(0, true, HW_RATE_1M) == HW_RATE_MCS0);
	CHECK(hw_rate_from_txinfo(7, true, HW_RATE_1M) == HW_RATE_MCS7);
	CHECK(hw_rate_from_txinfo(15, true, HW_RATE_1M) == HW_RATE_MCS15);
	CHECK(hw_rate_from_txinfo(99, true, HW_RATE_1M) == HW_RATE_MCS15);
	CHECK(hw_rate_from_txinfo(11, false, HW_RATE_1M) == HW_RATE_54M);
	CHECK(hw_rate_from_txinfo(12, false, HW_RATE_6M) == HW_RATE_6M);

	for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); i++) {
		uint8_t r;

		sc.seed_param = seeds[i];
		r = seed_ht_data_rate(&sc);
		if (seeds[i] <= 0)
			CHECK(r == HW_RATE_MCS0);
		else if (seeds[i] >= 15)
			CHECK(r == HW_RATE_MCS15);
		else
			CHECK(r == (uint8_t)(HW_RATE_MCS0 + seeds[i]));
	}
	/* 1SS fallback when tx2path, calibration, or peer mcs_mask1 is absent. */
	sc.seed_param = 12;
	sc.tx2path = false;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS7);
	sc.tx2path = true;
	sc.cal_loaded = false;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS7);
	sc.cal_loaded = true;
	sc.mcs_mask1 = 0U;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS7);
	/* Lower peer mask caps seed; missing HT support or mask0 keeps fallback. */
	sc.mcs_mask0 = 0x0fU;
	CHECK(seed_ht_data_rate(&sc) == (uint8_t)(HW_RATE_MCS0 + 3U));
	sc.mcs_mask0 = 0U;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS0);
	sc.mcs_mask0 = 0xffU;
	sc.ht_supported = false;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS0);
}

static TEST_NOINLINE void test_no_fallback_modes(void)
{
	struct tx_rate_case p = { .hw_rate = HW_RATE_MCS7, .max_agg = 16U, .agg = true };
	struct tx_flag_inputs in = { 0 };
	uint32_t dw3, dw4;

	/* Bulk HT data with fallback enabled and default USERATE=1. */
	derive_tx_flags(&in, &p);
	dw3 = pack_dw3(&p);
	dw4 = pack_dw4(&p);
	CHECK((dw3 & TX_DW3_USERATE) != 0U);
	CHECK((dw3 & (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB | TX_DW3_PORT_ID)) == 0U);
	CHECK(((dw4 & TX_DW4_DATA_RATE_FB_MASK) >> TX_DW4_DATA_RATE_FB_SHIFT) == TX_DW4_DATA_RATE_FB_MAX);
	CHECK(((dw4 & TX_DW4_RTS_RATE_FB_MASK) >> TX_DW4_RTS_RATE_FB_SHIFT) == TX_DW4_RTS_RATE_FB_MAX);
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) == 0U);

	/* Bench FW RA mode clears USERATE only on eligible bulk data. */
	in.data_use_hw_ra = true;
	derive_tx_flags(&in, &p);
	CHECK((pack_dw3(&p) & TX_DW3_USERATE) == 0U);
	in.ctrl_port = true;
	derive_tx_flags(&in, &p);
	CHECK((pack_dw3(&p) & TX_DW3_USERATE) != 0U);
	in.ctrl_port = false;
	in.req_status = true;
	derive_tx_flags(&in, &p);
	CHECK((pack_dw3(&p) & TX_DW3_USERATE) != 0U);

	/* Management frame: no fallback, retry limit enabled at 16. */
	in = (struct tx_flag_inputs){ .fixed_basic = true, .data_use_hw_ra = true };
	p.is_mgmt = true;
	p.agg = false;
	p.hw_rate = HW_RATE_1M;
	derive_tx_flags(&in, &p);
	dw3 = pack_dw3(&p);
	dw4 = pack_dw4(&p);
	CHECK((dw3 & (TX_DW3_USERATE | TX_DW3_DISDATAFB | TX_DW3_DISRTSFB)) ==
	      (TX_DW3_USERATE | TX_DW3_DISDATAFB | TX_DW3_DISRTSFB));
	CHECK((dw4 & TX_DW4_DATA_RATE_FB_MASK) == 0U);
	CHECK((dw4 & TX_DW4_RTS_RATE_FB_MASK) == 0U);
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) != 0U);
	CHECK(((dw4 & TX_DW4_RETRY_LIMIT_MASK) >> TX_DW4_RETRY_LIMIT_SHIFT) ==
	      TX_DW4_MGMT_RETRY_LIMIT);

	/* No-ACK frame: no fallback, retry limit enabled at 0. */
	p.is_mgmt = false;
	in = (struct tx_flag_inputs){ .no_ack = true };
	derive_tx_flags(&in, &p);
	dw3 = pack_dw3(&p);
	dw4 = pack_dw4(&p);
	CHECK((dw3 & (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB)) ==
	      (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB));
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) != 0U);
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_MASK) == 0U);
	CHECK((dw4 & (TX_DW4_DATA_RATE_FB_MASK | TX_DW4_RTS_RATE_FB_MASK)) == 0U);
}

static TEST_NOINLINE void test_fixed_and_rty_bounds(void)
{
	struct tx_rate_case p = { .hw_rate = HW_RATE_6M, .max_agg = 0U, .agg = true };
	struct tx_flag_inputs in = { .no_cck = true };

	derive_tx_flags(&in, &p);
	CHECK((pack_dw3(&p) & (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB)) ==
	      (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB));
	CHECK(((pack_dw3(&p) & TX_DW3_MAX_AGG_MASK) >> TX_DW3_MAX_AGG_SHIFT) == 1U);
	p.max_agg = 255U;
	CHECK(((pack_dw3(&p) & TX_DW3_MAX_AGG_MASK) >> TX_DW3_MAX_AGG_SHIFT) ==
	      TX_DW3_MAX_AGG_MAX);

	in = (struct tx_flag_inputs){ .dis_data_fb = true };
	derive_tx_flags(&in, &p);
	CHECK((pack_dw4(&p) & (TX_DW4_DATA_RATE_FB_MASK | TX_DW4_RTS_RATE_FB_MASK)) == 0U);

	/* DATA_RTY_LOWEST_RATE bounds never bleed into adjacent DW4 fields. */
	in = (struct tx_flag_inputs){ 0 };
	derive_tx_flags(&in, &p);
	for (uint32_t dfb = 0U; dfb <= 0xffU; dfb++) {
		uint32_t exp = dfb > TX_DW4_DATA_RATE_FB_MAX ? TX_DW4_DATA_RATE_FB_MAX : dfb;
		uint32_t dw4 = pack_dw4_with_fb(&p, (uint8_t)dfb, 0xffU);

		CHECK((dw4 & TX_DW4_RATE_MASK) == HW_RATE_6M);
		CHECK(((dw4 & TX_DW4_DATA_RATE_FB_MASK) >> TX_DW4_DATA_RATE_FB_SHIFT) == exp);
		CHECK(((dw4 & TX_DW4_RTS_RATE_FB_MASK) >> TX_DW4_RTS_RATE_FB_SHIFT) ==
		      TX_DW4_RTS_RATE_FB_MAX);
		CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) == 0U);
		CHECK(((dw4 & TX_DW4_RTS_RATE_MASK) >> TX_DW4_RTS_RATE_SHIFT) == HW_RATE_6M);
	}
	CHECK(!can_seed(true, false, true, true, false, false, true, 0));
	CHECK(!can_seed(true, false, true, false, true, false, true, 0));
	CHECK(!can_seed(true, false, true, false, false, true, true, 0));
	CHECK(!can_seed(true, false, true, false, false, false, false, 0));
	CHECK(!can_seed(true, false, true, false, false, false, true, 1));
	CHECK(can_seed(true, false, true, false, false, false, true, 0));
}

static TEST_NOINLINE void verify_fuzz_descriptors(const struct tx_rate_case *p,
						  uint32_t dw3, uint32_t dw4)
{
	CHECK((dw3 & TX_DW3_PORT_ID) == 0U);
	CHECK(((dw4 & TX_DW4_RTS_RATE_MASK) >> TX_DW4_RTS_RATE_SHIFT) == HW_RATE_6M);
	CHECK((dw4 & TX_DW4_RATE_MASK) == (p->hw_rate & TX_DW4_RATE_MASK));
	CHECK(((dw3 & TX_DW3_USERATE) != 0U) == !p->use_hw_ra);
	CHECK(((dw3 & TX_DW3_DISDATAFB) != 0U) == !p->allow_fb);
	CHECK(((dw3 & TX_DW3_DISRTSFB) != 0U) == !p->allow_fb);
	CHECK(((dw3 & TX_DW3_RTSEN) != 0U) == (p->use_rts && !p->is_mcast));
	if (p->agg) {
		uint32_t magg = (dw3 & TX_DW3_MAX_AGG_MASK) >> TX_DW3_MAX_AGG_SHIFT;

		CHECK(magg >= 1U && magg <= TX_DW3_MAX_AGG_MAX);
	} else {
		CHECK((dw3 & TX_DW3_MAX_AGG_MASK) == 0U);
	}
	if (p->no_ack)
		CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) && !(dw4 & TX_DW4_RETRY_LIMIT_MASK));
	else if (p->is_mgmt)
		CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) &&
		      ((dw4 & TX_DW4_RETRY_LIMIT_MASK) >> TX_DW4_RETRY_LIMIT_SHIFT) ==
		      TX_DW4_MGMT_RETRY_LIMIT);
	else
		CHECK((dw4 & (TX_DW4_RETRY_LIMIT_EN | TX_DW4_RETRY_LIMIT_MASK)) == 0U);
}

static TEST_NOINLINE void fuzz_tx_rates(void)
{
	uint32_t fb_enabled = 0U;
	uint32_t seeded_2ss = 0U;

	for (iteration = 0U; iteration < FUZZ_ITERS; iteration++) {
		uint32_t w0 = random_word();
		uint32_t w1 = random_word();
		static struct tx_flag_inputs in;
		static struct seed_case sc;
		static struct tx_rate_case p;
		bool may_seed;
		uint32_t dw3, dw4;

		in = (struct tx_flag_inputs){
			.fixed_basic = !!(w0 & 1U),
			.no_ack = !!(w0 & 2U),
			.no_cck = !!(w0 & 4U),
			.dis_data_fb = !!(w0 & 8U),
			.data_use_hw_ra = !!(w0 & 16U),
			.ctrl_port = !!(w0 & 32U),
			.req_status = !!(w0 & 64U)
		};
		sc = (struct seed_case){
			.seed_param = (int)(w1 & 0x3fU) - 16,
			.ht_supported = !!(w0 & 128U),
			.mcs_mask0 = (uint8_t)((w1 >> 8) & 0xffU),
			.mcs_mask1 = (uint8_t)((w1 >> 16) & 0xffU),
			.cal_loaded = !!(w0 & 256U),
			.tx2path = !!(w0 & 512U),
			.fallback = hw_rate_from_txinfo((int)((w1 >> 24) & 0x1fU) - 4,
							!!(w0 & 1024U), HW_RATE_1M)
		};
		p = (struct tx_rate_case){
			.hw_rate = sc.fallback,
			.max_agg = (uint8_t)((w0 >> 16) & 0xffU),
			.is_mgmt = !!(w0 & 2048U),
			.is_mcast = !!(w0 & 4096U),
			.use_rts = !!(w0 & 8192U),
			.agg = !!(w0 & 16384U)
		};

		derive_tx_flags(&in, &p);
		may_seed = can_seed(p.allow_fb, p.use_hw_ra, !!(w0 & 32768U),
				    in.ctrl_port, in.req_status, !!(w0 & 65536U),
				    !!(w0 & 1024U), (int)((w1 >> 24) & 3U));
		if (may_seed) {
			p.hw_rate = seed_ht_data_rate(&sc);
			CHECK(p.hw_rate <= HW_RATE_MCS15);
			if (p.hw_rate >= HW_RATE_MCS8)
				seeded_2ss++;
		}
		dw3 = pack_dw3(&p);
		dw4 = pack_dw4_with_fb(&p, (uint8_t)(w1 >> 2), (uint8_t)(w1 >> 10));
		verify_fuzz_descriptors(&p, dw3, dw4);
		if (p.allow_fb && !p.no_ack && !p.is_mgmt)
			fb_enabled++;
	}
	CHECK(fb_enabled > 0U && seeded_2ss > 0U);
	printf("Fuzz TX rates: %u total, %u fallback-enabled, %u 2SS-seeded\n",
	       FUZZ_ITERS, fb_enabled, seeded_2ss);
}

int main(void)
{
	test_bitfield_invariants();
	test_ht_mcs_clamping();
	test_no_fallback_modes();
	test_fixed_and_rty_bounds();
	fuzz_tx_rates();
	printf("rtl8192fe TX rates passed (%u fuzz iterations)\n", FUZZ_ITERS);
	return 0;
}
