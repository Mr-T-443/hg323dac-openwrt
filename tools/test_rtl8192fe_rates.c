// SPDX-License-Identifier: GPL-2.0-only
/* Standalone host C11 test for RTL8192FE TXDESC DW2-DW6, HT40+, and C2H parsers. */
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEED				0x8192fe01U
#define FUZZ_ITERS			250000U

#if defined(__GNUC__) || defined(__clang__)
#define TEST_NOINLINE __attribute__((noinline))
#else
#define TEST_NOINLINE
#endif

/* Exact constants mirrored from openwrt-port/package/kernel/rtl8192fe/src/reg.h. */
#define BIT_C2HCMD_MSK			(1U << 10)
#define BIT_HISR1_IND_MSK		(1U << 11)
#define BIT_FOVW_MSK			(1U << 8)
#define BIT_TXFOVW_MSK			(1U << 9)
#define BIT_RXERR_MSK			(1U << 10)
#define BIT_TXERR_MSK			(1U << 11)
#define FWHW_TXQ_CTRL_AMPDU_RETRY	(1U << 7)
#define FWHW_TXQ_CTRL_TXQ_RPT_EN	0x1fU
#define FWHW_TXQ_CTRL_BCN_RPT_BIT	(1U << 15)
#define DATA_SC_TXSC_20M_MASK		0x0fU
#define DATA_SC_TXSC_40M_SHIFT		4U
#define BIT_WMAC_TRXPTCL_RFMOD_40M	(1U << 7)
#define BIT_WMAC_TRXPTCL_RFMOD_80M	(1U << 8)
#define WMAC_TRXPTCL_RFMOD_MASK		(BIT_WMAC_TRXPTCL_RFMOD_40M | BIT_WMAC_TRXPTCL_RFMOD_80M)

#define TX_DW2_SPE_RPT			(1U << 19)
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

#define TX_DW5_DATA_SC_MASK		0x0fU
#define TX_DW5_DATA_SHORT		(1U << 4)
#define TX_DW5_DATA_BW_SHIFT		5U
#define TX_DW5_DATA_BW_40M		(1U << TX_DW5_DATA_BW_SHIFT)
#define TX_DW5_DATA_BW_MASK		(0x03U << TX_DW5_DATA_BW_SHIFT)
#define TX_DW5_DATA_STBC_SHIFT		8U
#define TX_DW5_DATA_STBC_MASK		(0x03U << TX_DW5_DATA_STBC_SHIFT)
#define TX_DW5_TX_ANT_SHIFT		24U
#define TX_DW5_TX_ANT_MASK		(0x0fU << TX_DW5_TX_ANT_SHIFT)

#define TX_DW6_SW_DEFINE_MASK		0xfffU
#define TX_DW6_SW_DEFINE_SHIFT		0U
#define TX_DW6_SW_DEFINE_CCX_MASK	0xffU

#define TX_DATASC_DONT_CARE		0U
#define TX_DATASC_UPPER			1U
#define TX_DATASC_LOWER			2U
#define TX_DATASC_DUPLICATE		3U

#define RX_DW2_C2HPKT			(1U << 28)
#define RTL92FE_C2H_MAX_LEN		256U
#define RTL92FE_MAX_MACIDS		32U
#define RTL92FE_RX_RING_SIZE		256U
#define RTL92FE_RX_BUF_SIZE		3072U
#define RTL92FE_RXTAG_MASK		0x1fffU
#define RTL92FE_RXTAG_INVALID		0xffffU
#define RTL92FE_TX_RING_SIZE		64U
#define RTL92FE_PWR_GATED16		0xeaeaU
#define RTL92FE_PWR_GATED32		0xeaeaeaeaU
#define C2H_88XX_TX_REPORT		0x03U
#define C2H_88XX_TX_RATE		0x04U
#define C2H_88XX_TX_RETRY		0x0dU
#define C2H_88XX_EXTEND_IND		0xffU
#define EXTEND_C2H_88XX_CCX_RPT		0x0fU
#define C2H_TX_RATE_PKT_MIN_LEN		14U
#define C2H_TX_RETRY_PKT_MIN_LEN	11U
#define C2H_CCX_RPT_PKT_LEN		20U

#define HW_RATE_1M			0x00U
#define HW_RATE_6M			0x04U
#define HW_RATE_54M			0x0bU
#define HW_RATE_MCS0			0x0cU
#define HW_RATE_MCS7			0x13U
#define HW_RATE_MCS8			0x14U
#define HW_RATE_MCS15			0x1bU

#define CHAN_WIDTH_20_NOHT		0U
#define CHAN_WIDTH_20			1U
#define CHAN_WIDTH_40			2U
#define CHAN_WIDTH_80			3U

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
_Static_assert((TX_DW5_DATA_SC_MASK & TX_DW5_DATA_SHORT) == 0U, "DW5 SC/SHORT");
_Static_assert((TX_DW5_DATA_SHORT & TX_DW5_DATA_BW_MASK) == 0U, "DW5 SHORT/BW");
_Static_assert((TX_DW5_DATA_BW_MASK & TX_DW5_DATA_STBC_MASK) == 0U, "DW5 BW/STBC");
_Static_assert((TX_DW5_DATA_STBC_MASK & TX_DW5_TX_ANT_MASK) == 0U, "DW5 STBC/ANT");
_Static_assert((TX_DW2_SPE_RPT & ((1U << 12) | (1U << 17) | (7U << 20))) == 0U,
	       "DW2 SPE_RPT overlap");
_Static_assert((TX_DW6_SW_DEFINE_CCX_MASK & ~TX_DW6_SW_DEFINE_MASK) == 0U,
	       "DW6 SW_DEFINE mask");
_Static_assert(HW_RATE_MCS15 == HW_RATE_MCS0 + 15U, "HT MCS15 encoding");
_Static_assert(HW_RATE_MCS8 == HW_RATE_MCS7 + 1U, "HT 2SS contiguous");

struct tx_rate_case {
	uint8_t hw_rate;
	uint8_t max_agg;
	uint8_t cur_bw;
	uint8_t cur_primary_ch;
	uint8_t data_sc;
	uint8_t sw_define;
	bool is_mgmt;
	bool is_mcast;
	bool no_ack;
	bool no_cck;
	bool fixed_basic;
	bool allow_fb;
	bool use_hw_ra;
	bool use_rts;
	bool agg;
	bool bw40;
	bool sgi;
	bool short_pre;
	bool stbc;
	bool tx2path;
	bool spe_rpt;
	bool seeded;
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
	bool enable_c2h_txrpt;
	bool is_mcast;
};

struct c2h_state {
	uint64_t malformed_cnt;
	uint64_t ccx_ok_cnt;
	uint64_t ccx_fail_cnt;
	uint64_t txrpt_cnt;
	uint64_t txrpt_ok_cnt;
	uint64_t txrpt_fail_cnt;
	uint64_t txretry_cnt;
	uint8_t last_cmd;
	uint8_t last_seq;
	uint8_t ccx_last_macid;
	uint8_t ccx_last_swdef;
	uint8_t ccx_last_state;
	uint8_t txrpt_last_macid;
	uint8_t txrpt_last_rate;
};

struct chan_result {
	uint8_t pri_ch;
	uint8_t cen_ch;
	uint8_t bw;
	uint8_t pri_idx;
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

static uint16_t le16_read(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static uint32_t le32_read(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) |
	       ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

static void le32_write(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffU);
	p[1] = (uint8_t)((v >> 8U) & 0xffU);
	p[2] = (uint8_t)((v >> 16U) & 0xffU);
	p[3] = (uint8_t)((v >> 24U) & 0xffU);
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
	p->is_mcast = in->is_mcast;
	p->allow_fb = !in->fixed_basic && !in->no_ack && !in->no_cck && !in->dis_data_fb;
	p->use_hw_ra = p->allow_fb && in->data_use_hw_ra && !in->ctrl_port && !in->req_status;
	p->spe_rpt = in->enable_c2h_txrpt && !in->no_ack && !in->is_mcast;
}

static TEST_NOINLINE uint8_t next_sw_define(uint8_t *seq)
{
	uint8_t cur = *seq;
	uint8_t next = (cur == 0xffU) ? 1U : (uint8_t)(cur + 1U);

	*seq = next;
	return next;
}

static uint32_t pack_dw2(const struct tx_rate_case *p)
{
	uint32_t dw2 = 0U;

	if (p->agg)
		dw2 |= (1U << 12);
	if (p->spe_rpt)
		dw2 |= TX_DW2_SPE_RPT;
	return dw2;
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

static void clamp_ht_caps(struct tx_rate_case *p)
{
	if (p->hw_rate >= HW_RATE_MCS8 && !p->tx2path)
		p->hw_rate = HW_RATE_MCS7;
	if (p->hw_rate < HW_RATE_MCS0 || p->hw_rate >= HW_RATE_MCS8)
		p->stbc = false;
}

static uint32_t pack_dw5(struct tx_rate_case *p)
{
	bool bw40;
	uint32_t dw5;

	clamp_ht_caps(p);
	bw40 = p->bw40 && p->hw_rate >= HW_RATE_MCS0 && p->cur_bw;
	dw5 = p->tx2path ? (3U << TX_DW5_TX_ANT_SHIFT) :
			   (1U << TX_DW5_TX_ANT_SHIFT);

	p->data_sc = TX_DATASC_DONT_CARE;
	if (p->sgi || p->short_pre)
		dw5 |= TX_DW5_DATA_SHORT;
	if (bw40) {
		dw5 |= TX_DW5_DATA_BW_40M;
	} else if (p->cur_bw && p->cur_primary_ch) {
		p->data_sc = (uint8_t)(p->cur_primary_ch & TX_DW5_DATA_SC_MASK);
		dw5 |= p->data_sc;
	}
	if (p->stbc)
		dw5 |= (1U << TX_DW5_DATA_STBC_SHIFT);
	return dw5;
}

static uint32_t pack_dw6(struct tx_rate_case *p, uint8_t *seq)
{
	if (!p->spe_rpt) {
		p->sw_define = 0U;
		return 0U;
	}
	p->sw_define = next_sw_define(seq);
	return ((uint32_t)p->sw_define & TX_DW6_SW_DEFINE_CCX_MASK) <<
	       TX_DW6_SW_DEFINE_SHIFT;
}

static uint32_t sync_wmac_rfmod(uint32_t ctl, uint8_t bw)
{
	if (ctl == 0xffffffffU)
		return ctl;
	ctl &= ~WMAC_TRXPTCL_RFMOD_MASK;
	if (bw)
		ctl |= BIT_WMAC_TRXPTCL_RFMOD_40M;
	return ctl;
}

static int freq_to_ch_2g(int freq)
{
	if (freq < 2412 || freq > 2472 || ((freq - 2407) % 5) != 0)
		return 0;
	return (freq - 2407) / 5;
}

static bool ht40_pri_idx(int pri_freq, int cen_freq, int pri_ch, uint8_t *pri_idx)
{
	if (cen_freq == pri_freq + 10 && pri_ch <= 9) {
		*pri_idx = 2U;
		return true;
	}
	if (cen_freq == pri_freq - 10 && pri_ch >= 5) {
		*pri_idx = 1U;
		return true;
	}
	return false;
}

static bool parse_chandef(int pri_freq, int cen_freq, uint32_t width,
			  struct chan_result *out)
{
	int pri_ch = freq_to_ch_2g(pri_freq);
	int cen_ch = freq_to_ch_2g(cen_freq);

	if (pri_ch < 1 || pri_ch > 13 || cen_ch < 1 || cen_ch > 13)
		return false;
	if (width == CHAN_WIDTH_20_NOHT || width == CHAN_WIDTH_20) {
		out->bw = 0U;
		out->pri_idx = 0U;
	} else if (width == CHAN_WIDTH_40 &&
		   ht40_pri_idx(pri_freq, cen_freq, pri_ch, &out->pri_idx)) {
		out->bw = 1U;
	} else {
		return false;
	}
	out->pri_ch = (uint8_t)pri_ch;
	out->cen_ch = (uint8_t)cen_ch;
	return true;
}

/* Exact mirror of rtl92fe_parse_c2h_* in dma.c. */
static void parse_c2h_tx_rate(struct c2h_state *st, const uint8_t *buf, uint32_t len)
{
	if (len < C2H_TX_RATE_PKT_MIN_LEN) {
		st->malformed_cnt++;
		return;
	}
	for (uint32_t i = 0U; i < 2U; i++) {
		const uint8_t *e = buf + 2U + i * 6U;
		uint8_t macid = e[0];
		uint16_t txok = le16_read(e + 1U);
		uint16_t txfail = le16_read(e + 3U);
		uint8_t init_rate = e[5];

		if (macid == 0U || macid == 0xffU)
			continue;
		if (macid >= RTL92FE_MAX_MACIDS || init_rate > HW_RATE_MCS15) {
			st->malformed_cnt++;
			continue;
		}
		st->txrpt_cnt++;
		st->txrpt_ok_cnt += txok;
		st->txrpt_fail_cnt += txfail;
		st->txrpt_last_macid = macid;
		st->txrpt_last_rate = init_rate;
	}
}

static void parse_c2h_ccx_rpt(struct c2h_state *st, const uint8_t *buf, uint32_t len)
{
	uint32_t dw0, dw1;
	uint8_t macid, swdef, tx_state;

	if (len != C2H_CCX_RPT_PKT_LEN) {
		st->malformed_cnt++;
		return;
	}
	dw0 = le32_read(buf + 4U);
	dw1 = le32_read(buf + 8U);
	macid = (uint8_t)((dw0 >> 16U) & 0x7fU);
	swdef = (uint8_t)((dw1 >> 16U) & 0xffU);
	tx_state = (uint8_t)((dw1 >> 30U) & 0x03U);
	if (macid >= RTL92FE_MAX_MACIDS) {
		st->malformed_cnt++;
		return;
	}
	st->ccx_last_macid = macid;
	st->ccx_last_swdef = swdef;
	st->ccx_last_state = tx_state;
	if (tx_state == 0U)
		st->ccx_ok_cnt++;
	else
		st->ccx_fail_cnt++;
}

static void parse_c2h_pkt(struct c2h_state *st, const uint8_t *buf, uint32_t len)
{
	uint8_t cmd_id;

	if (!buf || len < 2U || len > RTL92FE_C2H_MAX_LEN) {
		st->malformed_cnt++;
		return;
	}
	cmd_id = buf[0];
	st->last_cmd = cmd_id;
	st->last_seq = buf[1];
	if (cmd_id == C2H_88XX_TX_RATE) {
		parse_c2h_tx_rate(st, buf, len);
	} else if (cmd_id == C2H_88XX_TX_RETRY) {
		if (len < C2H_TX_RETRY_PKT_MIN_LEN)
			st->malformed_cnt++;
		else
			st->txretry_cnt++;
	} else if (cmd_id == C2H_88XX_EXTEND_IND) {
		if (len < 3U)
			st->malformed_cnt++;
		else if (buf[2] == EXTEND_C2H_88XX_CCX_RPT)
			parse_c2h_ccx_rpt(st, buf, len);
	}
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
	CHECK(FWHW_TXQ_CTRL_TXQ_RPT_EN == 0x1fU);
	CHECK(FWHW_TXQ_CTRL_BCN_RPT_BIT == (1U << 15));
	CHECK((FWHW_TXQ_CTRL_AMPDU_RETRY & (FWHW_TXQ_CTRL_TXQ_RPT_EN << 8U)) == 0U);
	CHECK(((FWHW_TXQ_CTRL_TXQ_RPT_EN << 8U) & FWHW_TXQ_CTRL_BCN_RPT_BIT) == 0U);
	CHECK(BIT_C2HCMD_MSK == (1U << 10));
	CHECK(BIT_HISR1_IND_MSK == (1U << 11));
	CHECK(RX_DW2_C2HPKT == (1U << 28));
	CHECK(WMAC_TRXPTCL_RFMOD_MASK == ((1U << 7) | (1U << 8)));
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
	sc.seed_param = 12;
	sc.tx2path = false;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS7);
	sc.tx2path = true;
	sc.cal_loaded = false;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS7);
	sc.cal_loaded = true;
	sc.mcs_mask1 = 0U;
	CHECK(seed_ht_data_rate(&sc) == HW_RATE_MCS7);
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

	derive_tx_flags(&in, &p);
	dw3 = pack_dw3(&p);
	dw4 = pack_dw4(&p);
	CHECK((dw3 & TX_DW3_USERATE) != 0U);
	CHECK((dw3 & (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB | TX_DW3_PORT_ID)) == 0U);
	CHECK(((dw4 & TX_DW4_DATA_RATE_FB_MASK) >> TX_DW4_DATA_RATE_FB_SHIFT) == TX_DW4_DATA_RATE_FB_MAX);
	CHECK(((dw4 & TX_DW4_RTS_RATE_FB_MASK) >> TX_DW4_RTS_RATE_FB_SHIFT) == TX_DW4_RTS_RATE_FB_MAX);
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) == 0U);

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

	in = (struct tx_flag_inputs){ .fixed_basic = true, .data_use_hw_ra = true };
	p.is_mgmt = true;
	p.agg = false;
	p.hw_rate = HW_RATE_1M;
	derive_tx_flags(&in, &p);
	dw3 = pack_dw3(&p);
	dw4 = pack_dw4(&p);
	CHECK((dw3 & (TX_DW3_USERATE | TX_DW3_DISDATAFB | TX_DW3_DISRTSFB)) ==
	      (TX_DW3_USERATE | TX_DW3_DISDATAFB | TX_DW3_DISRTSFB));
	CHECK((dw4 & (TX_DW4_DATA_RATE_FB_MASK | TX_DW4_RTS_RATE_FB_MASK)) == 0U);
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) != 0U);
	CHECK(((dw4 & TX_DW4_RETRY_LIMIT_MASK) >> TX_DW4_RETRY_LIMIT_SHIFT) ==
	      TX_DW4_MGMT_RETRY_LIMIT);

	p.is_mgmt = false;
	in = (struct tx_flag_inputs){ .no_ack = true };
	derive_tx_flags(&in, &p);
	dw3 = pack_dw3(&p);
	dw4 = pack_dw4(&p);
	CHECK((dw3 & (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB)) ==
	      (TX_DW3_DISDATAFB | TX_DW3_DISRTSFB));
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) != 0U);
	CHECK((dw4 & TX_DW4_RETRY_LIMIT_MASK) == 0U);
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

static TEST_NOINLINE void check_chandef_ok(int pri_f, int cen_f, uint32_t w,
					   uint8_t exp_bw, uint8_t exp_pri)
{
	static struct chan_result cr;

	CHECK(parse_chandef(pri_f, cen_f, w, &cr));
	CHECK(cr.bw == exp_bw && cr.pri_idx == exp_pri);
}

static TEST_NOINLINE void test_chandef_and_rfmod(void)
{
	static struct chan_result cr;

	check_chandef_ok(2412, 2412, CHAN_WIDTH_20, 0U, 0U);
	check_chandef_ok(2412, 2422, CHAN_WIDTH_40, 1U, 2U);
	check_chandef_ok(2452, 2462, CHAN_WIDTH_40, 1U, 2U);
	check_chandef_ok(2432, 2422, CHAN_WIDTH_40, 1U, 1U);
	check_chandef_ok(2472, 2462, CHAN_WIDTH_40, 1U, 1U);
	CHECK(!parse_chandef(2457, 2467, CHAN_WIDTH_40, &cr)); /* ch10 HT40+ invalid */
	CHECK(!parse_chandef(2427, 2417, CHAN_WIDTH_40, &cr)); /* ch4 HT40- invalid */
	CHECK(!parse_chandef(2412, 2412, CHAN_WIDTH_80, &cr));
	CHECK(sync_wmac_rfmod(0x00050100U, 1U) == 0x00050080U);
	CHECK(sync_wmac_rfmod(0x00050180U, 0U) == 0x00050000U);
	CHECK(sync_wmac_rfmod(0xffffffffU, 1U) == 0xffffffffU);
}

static TEST_NOINLINE void check_matrix_entry(uint8_t cur_bw, uint8_t pri,
					     uint8_t rate, bool tx2path, uint8_t *seq)
{
	static struct tx_rate_case p;
	uint32_t dw2, dw3, dw4, dw5, dw6;
	bool expect_bw40 = cur_bw && rate >= HW_RATE_MCS0;

	uint8_t eff_rate = (rate >= HW_RATE_MCS8 && !tx2path) ? HW_RATE_MCS7 : rate;

	p = (struct tx_rate_case){
		.hw_rate = rate, .cur_bw = cur_bw, .cur_primary_ch = pri,
		.allow_fb = true, .bw40 = true, .sgi = true,
		.stbc = true, .tx2path = tx2path, .spe_rpt = true
	};
	dw2 = pack_dw2(&p);
	dw3 = pack_dw3(&p);
	dw5 = pack_dw5(&p);
	dw4 = pack_dw4(&p);
	dw6 = pack_dw6(&p, seq);
	CHECK((dw2 & TX_DW2_SPE_RPT) != 0U);
	CHECK((dw3 & TX_DW3_USERATE) != 0U);
	CHECK(((dw5 & TX_DW5_DATA_BW_MASK) != 0U) == expect_bw40);
	CHECK((dw5 & TX_DW5_DATA_SC_MASK) == (expect_bw40 ? TX_DATASC_DONT_CARE : pri));
	CHECK((dw5 & TX_DW5_DATA_SHORT) != 0U);
	CHECK(((dw5 & TX_DW5_DATA_STBC_MASK) >> TX_DW5_DATA_STBC_SHIFT) ==
	      ((eff_rate >= HW_RATE_MCS0 && eff_rate < HW_RATE_MCS8) ? 1U : 0U));
	CHECK(((dw5 & TX_DW5_TX_ANT_MASK) >> TX_DW5_TX_ANT_SHIFT) == (tx2path ? 3U : 1U));
	CHECK(p.sw_define != 0U && dw6 == p.sw_define);
	CHECK(p.hw_rate == eff_rate && (dw4 & TX_DW4_RATE_MASK) == eff_rate);
}

static TEST_NOINLINE void test_ht_bw_sc_matrix(void)
{
	static const uint8_t rates[] = { HW_RATE_1M, HW_RATE_6M, HW_RATE_54M,
					 HW_RATE_MCS0, HW_RATE_MCS7, HW_RATE_MCS8, HW_RATE_MCS15 };
	static const struct { uint8_t cur_bw; uint8_t pri; } modes[] = {
		{ 0U, 0U }, /* HT20 */
		{ 1U, 2U }, /* HT40+ (pri lower, txsc_20=2) */
		{ 1U, 1U }, /* HT40- (pri upper, txsc_20=1) */
	};
	uint8_t seq = 0xfeU;

	test_chandef_and_rfmod();
	for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
		for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
			check_matrix_entry(modes[m].cur_bw, modes[m].pri,
					   rates[r], (r & 1U) != 0U, &seq);
	seq = 0xfeU;
	CHECK(next_sw_define(&seq) == 0xffU);
	CHECK(next_sw_define(&seq) == 0x01U);
}

static void build_valid_ccx(uint8_t *buf, uint8_t seq, uint8_t macid,
			    uint8_t swdef, uint8_t state)
{
	memset(buf, 0, C2H_CCX_RPT_PKT_LEN);
	buf[0] = C2H_88XX_EXTEND_IND;
	buf[1] = seq;
	buf[2] = EXTEND_C2H_88XX_CCX_RPT;
	buf[3] = 0x10U;
	le32_write(buf + 4U, ((uint32_t)macid << 16U));
	le32_write(buf + 8U, ((uint32_t)swdef << 16U) | ((uint32_t)state << 30U));
}

static TEST_NOINLINE void test_c2h_valid_frames(struct c2h_state *st, uint8_t *buf)
{
	buf[0] = C2H_88XX_TX_RATE;
	buf[1] = 0x22U;
	buf[2] = 3U; buf[3] = 0x05U; buf[4] = 0x01U; buf[5] = 0x02U; buf[6] = 0x00U; buf[7] = HW_RATE_MCS7;
	buf[8] = 0xffU;
	parse_c2h_pkt(st, buf, 14U);
	CHECK(st->last_cmd == C2H_88XX_TX_RATE && st->last_seq == 0x22U);
	CHECK(st->txrpt_cnt == 1U && st->txrpt_ok_cnt == 0x0105U && st->txrpt_fail_cnt == 2U);
	CHECK(st->txrpt_last_macid == 3U && st->txrpt_last_rate == HW_RATE_MCS7);
	buf[8] = 0U;
	parse_c2h_pkt(st, buf, 16U);
	CHECK(st->txrpt_cnt == 2U && st->malformed_cnt == 0U);
	memset(buf, 0, 11U);
	buf[0] = C2H_88XX_TX_RETRY;
	buf[1] = 0x33U;
	parse_c2h_pkt(st, buf, 11U);
	CHECK(st->txretry_cnt == 1U && st->malformed_cnt == 0U);
	build_valid_ccx(buf, 0x44U, 5U, 0x7aU, 0U);
	parse_c2h_pkt(st, buf, C2H_CCX_RPT_PKT_LEN);
	build_valid_ccx(buf, 0x45U, 5U, 0x7bU, 2U);
	parse_c2h_pkt(st, buf, C2H_CCX_RPT_PKT_LEN);
	CHECK(st->ccx_ok_cnt == 1U && st->ccx_fail_cnt == 1U && st->ccx_last_state == 2U);
}

static TEST_NOINLINE void test_c2h_parsers_valid_and_errors(void)
{
	static uint8_t buf[RTL92FE_C2H_MAX_LEN + 16U];
	static struct c2h_state st;

	memset(&st, 0, sizeof(st));
	memset(buf, 0, sizeof(buf));
	test_c2h_valid_frames(&st, buf);
	buf[0] = C2H_88XX_TX_REPORT;
	buf[1] = 0x55U;
	parse_c2h_pkt(&st, buf, 8U);
	buf[0] = C2H_88XX_EXTEND_IND;
	buf[2] = 0x1dU;
	parse_c2h_pkt(&st, buf, 6U);
	CHECK(st.malformed_cnt == 0U);
	parse_c2h_pkt(&st, NULL, 10U);
	parse_c2h_pkt(&st, buf, 0U);
	parse_c2h_pkt(&st, buf, 1U);
	parse_c2h_pkt(&st, buf, RTL92FE_C2H_MAX_LEN + 1U);
	parse_c2h_pkt(&st, buf, UINT32_MAX);
	buf[0] = C2H_88XX_EXTEND_IND;
	parse_c2h_pkt(&st, buf, 2U);
	buf[2] = EXTEND_C2H_88XX_CCX_RPT;
	parse_c2h_pkt(&st, buf, 19U);
	parse_c2h_pkt(&st, buf, 21U);
	buf[0] = C2H_88XX_TX_RATE;
	parse_c2h_pkt(&st, buf, 13U);
	buf[0] = C2H_88XX_TX_RETRY;
	parse_c2h_pkt(&st, buf, 10U);
	build_valid_ccx(buf, 1U, 32U, 9U, 0U);
	parse_c2h_pkt(&st, buf, C2H_CCX_RPT_PKT_LEN);
	memset(buf, 0, 14U);
	buf[0] = C2H_88XX_TX_RATE;
	buf[2] = 1U;
	buf[7] = HW_RATE_MCS15 + 1U;
	buf[8] = 0xffU;
	parse_c2h_pkt(&st, buf, 14U);
	CHECK(st.malformed_cnt == 12U);
}

static TEST_NOINLINE void test_c2h_bit_flips(void)
{
	static uint8_t base[C2H_CCX_RPT_PKT_LEN];
	static uint8_t tmp[C2H_CCX_RPT_PKT_LEN];
	struct c2h_state st;

	build_valid_ccx(base, 0x11U, 4U, 0x55U, 0U);
	for (size_t i = 0; i < sizeof(base); i++) {
		for (unsigned b = 0; b < 8U; b++) {
			memcpy(tmp, base, sizeof(base));
			tmp[i] ^= (uint8_t)(1U << b);
			memset(&st, 0, sizeof(st));
			parse_c2h_pkt(&st, tmp, sizeof(tmp));
			CHECK(st.ccx_last_macid < RTL92FE_MAX_MACIDS);
			CHECK(st.ccx_last_state <= 3U);
			CHECK((st.ccx_ok_cnt + st.ccx_fail_cnt) <= 1U);
		}
	}
}

static TEST_NOINLINE void verify_fuzz_dw4_retry(const struct tx_rate_case *p, uint32_t dw4)
{
	CHECK(((dw4 & TX_DW4_RTS_RATE_MASK) >> TX_DW4_RTS_RATE_SHIFT) == HW_RATE_6M);
	CHECK((dw4 & TX_DW4_RATE_MASK) == (p->hw_rate & TX_DW4_RATE_MASK));
	if (p->no_ack)
		CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) && !(dw4 & TX_DW4_RETRY_LIMIT_MASK));
	else if (p->is_mgmt)
		CHECK((dw4 & TX_DW4_RETRY_LIMIT_EN) &&
		      ((dw4 & TX_DW4_RETRY_LIMIT_MASK) >> TX_DW4_RETRY_LIMIT_SHIFT) ==
		      TX_DW4_MGMT_RETRY_LIMIT);
	else
		CHECK((dw4 & (TX_DW4_RETRY_LIMIT_EN | TX_DW4_RETRY_LIMIT_MASK)) == 0U);
}

static TEST_NOINLINE void verify_fuzz_ht_caps(const struct tx_rate_case *p, uint32_t dw5)
{
	CHECK(p->hw_rate <= HW_RATE_MCS15);
	CHECK((p->hw_rate < HW_RATE_MCS8) || p->tx2path);
	CHECK((p->hw_rate >= HW_RATE_MCS0 && p->hw_rate < HW_RATE_MCS8) ||
	      ((dw5 & TX_DW5_DATA_STBC_MASK) == 0U));
	CHECK(((dw5 & TX_DW5_TX_ANT_MASK) >> TX_DW5_TX_ANT_SHIFT) ==
	      (p->tx2path ? 3U : 1U));
}

static TEST_NOINLINE void verify_fuzz_descriptors(const struct tx_rate_case *p,
						  uint32_t dw2, uint32_t dw3,
						  uint32_t dw4, uint32_t dw5,
						  uint32_t dw6)
{
	bool expect_bw40 = p->bw40 && p->hw_rate >= HW_RATE_MCS0 && p->cur_bw;
	uint32_t magg = (dw3 & TX_DW3_MAX_AGG_MASK) >> TX_DW3_MAX_AGG_SHIFT;
	uint32_t exp_sc = expect_bw40 ? 0U : (p->cur_bw ? (p->cur_primary_ch & 0x0fU) : 0U);

	CHECK(((dw2 & TX_DW2_SPE_RPT) != 0U) == p->spe_rpt);
	CHECK((dw3 & TX_DW3_PORT_ID) == 0U);
	CHECK(((dw3 & TX_DW3_USERATE) != 0U) == !p->use_hw_ra);
	CHECK(((dw3 & TX_DW3_DISDATAFB) != 0U) == !p->allow_fb);
	CHECK(((dw3 & TX_DW3_DISRTSFB) != 0U) == !p->allow_fb);
	CHECK(((dw3 & TX_DW3_RTSEN) != 0U) == (p->use_rts && !p->is_mcast));
	CHECK(p->agg ? (magg >= 1U && magg <= TX_DW3_MAX_AGG_MAX) : (magg == 0U));
	CHECK(((dw5 & TX_DW5_DATA_BW_MASK) != 0U) == expect_bw40);
	CHECK((dw5 & TX_DW5_DATA_SC_MASK) == exp_sc);
	CHECK(p->spe_rpt ? (dw6 >= 1U && dw6 <= 255U) : (dw6 == 0U));
	verify_fuzz_ht_caps(p, dw5);
	verify_fuzz_dw4_retry(p, dw4);
}

static TEST_NOINLINE void fuzz_one_c2h(struct c2h_state *st, uint32_t w0, uint32_t w1)
{
	static uint8_t pkt[RTL92FE_C2H_MAX_LEN + 44U];
	uint32_t len = w0 % sizeof(pkt);
	uint32_t mode = (w1 >> 28U) & 3U;

	for (uint32_t i = 0U; i < len && i < 24U; i++)
		pkt[i] = (uint8_t)((w0 ^ (w1 >> (i & 15U))) + i * 17U);
	if (mode == 0U && len >= 3U) {
		pkt[0] = C2H_88XX_EXTEND_IND;
		pkt[2] = EXTEND_C2H_88XX_CCX_RPT;
	} else if (mode == 1U && len >= 1U) {
		pkt[0] = C2H_88XX_TX_RATE;
	} else if (mode == 2U && len >= 1U) {
		pkt[0] = C2H_88XX_TX_RETRY;
	}
	parse_c2h_pkt(st, pkt, len);
	CHECK(st->ccx_last_macid < RTL92FE_MAX_MACIDS);
	CHECK(st->txrpt_last_macid < RTL92FE_MAX_MACIDS);
}

struct fuzz_stats {
	uint32_t fb_enabled;
	uint32_t seeded_2ss;
	uint32_t bw40_cnt;
};

static TEST_NOINLINE void fuzz_one_tx(uint32_t w0, uint32_t w1,
				      uint8_t *seq, struct fuzz_stats *fs)
{
	static struct tx_flag_inputs in;
	static struct seed_case sc;
	static struct tx_rate_case p;
	uint32_t dw2, dw3, dw4, dw5, dw6;

	in = (struct tx_flag_inputs){
		.fixed_basic = !!(w0 & 1U), .no_ack = !!(w0 & 2U),
		.no_cck = !!(w0 & 4U), .dis_data_fb = !!(w0 & 8U),
		.data_use_hw_ra = !!(w0 & 16U), .ctrl_port = !!(w0 & 32U),
		.req_status = !!(w0 & 64U), .enable_c2h_txrpt = !!(w0 & (1U << 24)),
		.is_mcast = !!(w0 & 4096U)
	};
	sc = (struct seed_case){
		.seed_param = (int)(w1 & 0x3fU) - 16, .ht_supported = !!(w0 & 128U),
		.mcs_mask0 = (uint8_t)((w1 >> 8) & 0xffU),
		.mcs_mask1 = (uint8_t)((w1 >> 16) & 0xffU),
		.cal_loaded = !!(w0 & 256U), .tx2path = !!(w0 & 512U),
		.fallback = hw_rate_from_txinfo((int)((w1 >> 24) & 0x1fU) - 4,
						!!(w0 & 1024U), HW_RATE_1M)
	};
	p = (struct tx_rate_case){
		.hw_rate = sc.fallback, .max_agg = (uint8_t)((w0 >> 16) & 0xffU),
		.cur_bw = (uint8_t)(!!(w0 & (1U << 25))),
		.cur_primary_ch = (uint8_t)((w0 >> 26) & 3U),
		.is_mgmt = !!(w0 & 2048U), .use_rts = !!(w0 & 8192U),
		.agg = !!(w0 & 16384U), .bw40 = !!(w0 & (1U << 28)),
		.sgi = !!(w0 & (1U << 29)), .short_pre = !!(w0 & (1U << 30)),
		.stbc = !!(w0 & (1U << 31)), .tx2path = sc.cal_loaded && sc.tx2path
	};
	derive_tx_flags(&in, &p);
	if (can_seed(p.allow_fb, p.use_hw_ra, !!(w0 & 32768U),
		     in.ctrl_port, in.req_status, !!(w0 & 65536U),
		     !!(w0 & 1024U), (int)((w1 >> 24) & 3U))) {
		uint8_t seeded = seed_ht_data_rate(&sc);

		if (seeded != p.hw_rate) {
			p.hw_rate = seeded;
			p.sgi = false;
			p.seeded = true;
		}
		CHECK(p.hw_rate <= HW_RATE_MCS15);
		fs->seeded_2ss += (p.hw_rate >= HW_RATE_MCS8) ? 1U : 0U;
	}
	dw2 = pack_dw2(&p);
	dw3 = pack_dw3(&p);
	dw5 = pack_dw5(&p);
	dw4 = pack_dw4_with_fb(&p, (uint8_t)(w1 >> 2), (uint8_t)(w1 >> 10));
	dw6 = pack_dw6(&p, seq);
	verify_fuzz_descriptors(&p, dw2, dw3, dw4, dw5, dw6);
	fs->fb_enabled += (p.allow_fb && !p.no_ack && !p.is_mgmt) ? 1U : 0U;
	fs->bw40_cnt += (dw5 & TX_DW5_DATA_BW_40M) ? 1U : 0U;
}

static TEST_NOINLINE void fuzz_tx_and_c2h(void)
{
	static struct c2h_state st;
	static struct fuzz_stats fs;
	uint8_t seq = 0U;

	memset(&st, 0, sizeof(st));
	memset(&fs, 0, sizeof(fs));
	for (iteration = 0U; iteration < FUZZ_ITERS; iteration++) {
		uint32_t w0 = random_word();
		uint32_t w1 = random_word();

		fuzz_one_tx(w0, w1, &seq, &fs);
		fuzz_one_c2h(&st, w0 ^ 0x5a5a5a5aU, w1);
	}
	CHECK(fs.fb_enabled > 0U && fs.seeded_2ss > 0U && fs.bw40_cnt > 0U);
	CHECK(st.malformed_cnt > 0U && (st.ccx_ok_cnt + st.ccx_fail_cnt) > 0U);
	CHECK(st.txrpt_cnt > 0U && st.txretry_cnt > 0U);
	printf("Fuzz: %u iters, fb=%u, 2ss=%u, bw40=%u, ccx=%llu/%llu, txrpt=%llu, malformed=%llu\n",
	       FUZZ_ITERS, fs.fb_enabled, fs.seeded_2ss, fs.bw40_cnt,
	       (unsigned long long)st.ccx_ok_cnt, (unsigned long long)st.ccx_fail_cnt,
	       (unsigned long long)st.txrpt_cnt, (unsigned long long)st.malformed_cnt);
}

static uint8_t expected_seed_rate(int seed, bool ht, uint8_t m0, uint8_t m1,
				  bool cal, bool tx2path)
{
	if (!seed || !ht || !m0)
		return HW_RATE_MCS0;
	if (seed >= 8 && m1 && cal && tx2path)
		return (uint8_t)(HW_RATE_MCS8 + clamp_u8((uint8_t)(seed - 8), 0U,
							 (uint8_t)(fls8(m1) - 1U)));
	return (uint8_t)(HW_RATE_MCS0 + clamp_u8((uint8_t)seed, 0U,
						 (uint8_t)(fls8(m0) - 1U)));
}

static void check_seed_case(int seed, uint8_t m0, uint8_t m1, bool cal, bool tx2path)
{
	struct seed_case sc = {
		.seed_param = seed, .ht_supported = true,
		.mcs_mask0 = m0, .mcs_mask1 = m1,
		.cal_loaded = cal, .tx2path = tx2path,
		.fallback = HW_RATE_MCS0
	};
	struct tx_rate_case p = {
		.hw_rate = HW_RATE_MCS0, .allow_fb = true, .sgi = true,
		.stbc = true, .tx2path = cal && tx2path
	};
	uint8_t r = seed_ht_data_rate(&sc);
	uint8_t exp = expected_seed_rate(seed, true, m0, m1, cal, tx2path);
	uint32_t dw5;

	CHECK(r == exp);
	if (r != p.hw_rate) {
		p.hw_rate = r;
		p.sgi = false;
		p.seeded = true;
	}
	CHECK(p.seeded == (r != HW_RATE_MCS0));
	CHECK(p.sgi == (r == HW_RATE_MCS0));
	dw5 = pack_dw5(&p);
	CHECK(((dw5 & TX_DW5_DATA_STBC_MASK) != 0U) == (r < HW_RATE_MCS8));
	CHECK(((dw5 & TX_DW5_TX_ANT_MASK) >> TX_DW5_TX_ANT_SHIFT) ==
	      ((cal && tx2path) ? 3U : 1U));
}

static TEST_NOINLINE void test_seed_matrix_1ss_2ss(void)
{
	static const int seeds[] = { 0, 7, 12, 15 };
	static const struct { uint8_t m0; uint8_t m1; } peers[] = {
		{ 0xffU, 0x00U }, /* 1SS full */
		{ 0x0fU, 0x00U }, /* 1SS MCS0..3 */
		{ 0xffU, 0x0fU }, /* 2SS MCS8..11 */
		{ 0xffU, 0xffU }, /* 2SS full MCS8..15 */
	};

	for (size_t s = 0; s < sizeof(seeds) / sizeof(seeds[0]); s++) {
		for (size_t p = 0; p < sizeof(peers) / sizeof(peers[0]); p++) {
			check_seed_case(seeds[s], peers[p].m0, peers[p].m1, true, false);
			check_seed_case(seeds[s], peers[p].m0, peers[p].m1, true, true);
			check_seed_case(seeds[s], peers[p].m0, peers[p].m1, false, true);
		}
	}
}

static TEST_NOINLINE void test_hw_ra_dw345(void)
{
	static const struct { bool tx2path; bool use_ra; bool ctrl; bool req; bool dis_fb; } cases[] = {
		{ true,  true,  false, false, false },
		{ false, true,  false, false, false },
		{ true,  true,  true,  false, false },
		{ true,  true,  false, true,  false },
		{ true,  true,  false, false, true  },
		{ true,  false, false, false, false },
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		struct tx_flag_inputs in = {
			.data_use_hw_ra = cases[i].use_ra,
			.ctrl_port = cases[i].ctrl,
			.req_status = cases[i].req,
			.dis_data_fb = cases[i].dis_fb
		};
		struct tx_rate_case p = {
			.hw_rate = HW_RATE_MCS15, .agg = true, .max_agg = 31U,
			.stbc = true, .tx2path = cases[i].tx2path
		};
		uint32_t dw3, dw4, dw5;

		derive_tx_flags(&in, &p);
		dw3 = pack_dw3(&p);
		dw5 = pack_dw5(&p);
		dw4 = pack_dw4(&p);
		CHECK(((dw3 & TX_DW3_USERATE) == 0U) == p.use_hw_ra);
		CHECK(((dw3 & TX_DW3_DISDATAFB) != 0U) == cases[i].dis_fb);
		CHECK(((dw4 & TX_DW4_DATA_RATE_FB_MASK) >> TX_DW4_DATA_RATE_FB_SHIFT) ==
		      (cases[i].dis_fb ? 0U : TX_DW4_DATA_RATE_FB_MAX));
		CHECK(((dw4 & TX_DW4_RTS_RATE_FB_MASK) >> TX_DW4_RTS_RATE_FB_SHIFT) ==
		      (cases[i].dis_fb ? 0U : TX_DW4_RTS_RATE_FB_MAX));
		CHECK((dw4 & TX_DW4_RATE_MASK) ==
		      (cases[i].tx2path ? HW_RATE_MCS15 : HW_RATE_MCS7));
		CHECK(((dw5 & TX_DW5_TX_ANT_MASK) >> TX_DW5_TX_ANT_SHIFT) ==
		      (cases[i].tx2path ? 3U : 1U));
		CHECK(((dw5 & TX_DW5_DATA_STBC_MASK) != 0U) == !cases[i].tx2path);
	}
}

static void c2h_sync_model(bool want, bool *active, uint8_t *reg_0421, uint32_t *himr0)
{
	if (want == *active)
		return;
	if (want)
		*reg_0421 |= FWHW_TXQ_CTRL_TXQ_RPT_EN;
	else
		*reg_0421 &= (uint8_t)~FWHW_TXQ_CTRL_TXQ_RPT_EN;
	*active = want;
	if (want)
		*himr0 |= BIT_C2HCMD_MSK;
	else
		*himr0 &= ~BIT_C2HCMD_MSK;
}

static TEST_NOINLINE void test_c2h_sync_model(void)
{
	uint8_t reg_0421 = 0x80U;
	uint32_t himr0 = 0U;
	bool active = false;

	c2h_sync_model(false, &active, &reg_0421, &himr0);
	CHECK(!active && reg_0421 == 0x80U && (himr0 & BIT_C2HCMD_MSK) == 0U);
	c2h_sync_model(true, &active, &reg_0421, &himr0);
	CHECK(active && reg_0421 == 0x9fU && (himr0 & BIT_C2HCMD_MSK) != 0U);
	c2h_sync_model(false, &active, &reg_0421, &himr0);
	CHECK(!active && reg_0421 == 0x80U && (himr0 & BIT_C2HCMD_MSK) == 0U);
}

static TEST_NOINLINE void test_c2h_txrpt_bounds(void)
{
	static uint8_t buf[RTL92FE_C2H_MAX_LEN + 4U];
	struct c2h_state st;

	test_c2h_sync_model();
	memset(&st, 0, sizeof(st));
	memset(buf, 0, sizeof(buf));
	buf[0] = C2H_88XX_TX_RATE;
	buf[1] = 0x10U;
	/* Entry 0: valid macid=31, txok=0xffff, txfail=0xffff, rate=MCS15 */
	buf[2] = 31U; buf[3] = 0xffU; buf[4] = 0xffU; buf[5] = 0xffU; buf[6] = 0xffU; buf[7] = HW_RATE_MCS15;
	/* Entry 1: invalid macid=32 */
	buf[8] = 32U; buf[9] = 0x01U; buf[13] = HW_RATE_MCS7;
	parse_c2h_pkt(&st, buf, RTL92FE_C2H_MAX_LEN);
	CHECK(st.txrpt_cnt == 1U && st.txrpt_ok_cnt == 0xffffU && st.txrpt_fail_cnt == 0xffffU);
	CHECK(st.txrpt_last_macid == 31U && st.txrpt_last_rate == HW_RATE_MCS15);
	CHECK(st.malformed_cnt == 1U);
	parse_c2h_pkt(&st, buf, RTL92FE_C2H_MAX_LEN + 1U);
	CHECK(st.malformed_cnt == 2U);
	/* Entry 0 macid=0 (skip), Entry 1 macid=1 valid */
	buf[2] = 0U; buf[8] = 1U; buf[13] = HW_RATE_MCS8;
	parse_c2h_pkt(&st, buf, C2H_TX_RATE_PKT_MIN_LEN);
	CHECK(st.txrpt_cnt == 2U && st.txrpt_last_macid == 1U && st.txrpt_last_rate == HW_RATE_MCS8);
	CHECK(st.malformed_cnt == 2U);
	build_valid_ccx(buf, 0x77U, 31U, 0xfeU, 3U);
	parse_c2h_pkt(&st, buf, C2H_CCX_RPT_PKT_LEN);
	CHECK(st.ccx_fail_cnt == 1U && st.ccx_last_macid == 31U && st.ccx_last_state == 3U);
}

struct rx_frag_model {
	uint16_t target_len;
	uint8_t phy_len;
	uint8_t rx_rate;
	uint8_t ch;
	bool crc32;
	bool c2h;
};

static void rx_frag_reset_model(struct rx_frag_model *f)
{
	f->target_len = 0U;
	f->phy_len = 0U;
	f->rx_rate = 0U;
	f->ch = 0U;
	f->crc32 = false;
	f->c2h = false;
}

static TEST_NOINLINE void test_rxtag_recycle_and_frag_reset(void)
{
	uint32_t bd_stale[RTL92FE_RX_RING_SIZE];
	uint32_t bd_fixed[RTL92FE_RX_RING_SIZE];
	struct rx_frag_model frag = {
		.target_len = 2400U, .phy_len = 16U, .rx_rate = HW_RATE_MCS7,
		.ch = 6U, .crc32 = true, .c2h = true
	};
	uint16_t rx_tag = 0U;

	for (uint32_t i = 0U; i < RTL92FE_RX_RING_SIZE; i++) {
		bd_stale[i] = RTL92FE_RX_BUF_SIZE | (RTL92FE_RXTAG_INVALID << 16U);
		bd_fixed[i] = RTL92FE_RX_BUF_SIZE | (RTL92FE_RXTAG_INVALID << 16U);
	}
	for (uint32_t frame = 0U; frame < 16384U; frame++) {
		uint32_t slot = frame % RTL92FE_RX_RING_SIZE;

		/* Recycled stale slot retains a valid 13-bit tag (rx_tag - 256). */
		if (frame >= RTL92FE_RX_RING_SIZE) {
			uint16_t prev_tag = (uint16_t)((rx_tag + RTL92FE_RXTAG_MASK + 1U -
							RTL92FE_RX_RING_SIZE) &
						       RTL92FE_RXTAG_MASK);

			CHECK((bd_stale[slot] >> 16U) == prev_tag);
			CHECK((bd_stale[slot] >> 16U) <= RTL92FE_RXTAG_MASK);
		}
		CHECK((bd_fixed[slot] >> 16U) == RTL92FE_RXTAG_INVALID);
		CHECK((bd_fixed[slot] >> 16U) != rx_tag);
		bd_stale[slot] = RTL92FE_RX_BUF_SIZE | ((uint32_t)rx_tag << 16U);
		bd_fixed[slot] = RTL92FE_RX_BUF_SIZE | (RTL92FE_RXTAG_INVALID << 16U);
		rx_tag = (uint16_t)((rx_tag + 1U) & RTL92FE_RXTAG_MASK);
	}
	CHECK(rx_tag == 0U);
	for (uint32_t i = 0U; i < RTL92FE_RX_RING_SIZE; i++)
		CHECK((bd_fixed[i] >> 16U) == RTL92FE_RXTAG_INVALID);

	rx_frag_reset_model(&frag);
	CHECK(!frag.target_len && !frag.phy_len && !frag.rx_rate &&
	      !frag.ch && !frag.crc32 && !frag.c2h);
}

static bool pwr_gated_power_off_skip(uint16_t func_en, uint32_t pcie_ctrl)
{
	return func_en == RTL92FE_PWR_GATED16 && pcie_ctrl == RTL92FE_PWR_GATED32;
}

static bool pwr_bar_ready(uint32_t reg_05f8, bool offline)
{
	return !offline && reg_05f8 != 0xffffffffU && reg_05f8 != RTL92FE_PWR_GATED32;
}

static bool pwr_arm_ok(uint16_t func_en, uint32_t himr_rb, bool offline)
{
	if (offline || func_en == 0xffffU || func_en == RTL92FE_PWR_GATED16)
		return false;
	return himr_rb != 0xffffffffU && himr_rb != RTL92FE_PWR_GATED32;
}

static uint16_t txq_free_slots_92f(uint16_t host, uint16_t hw)
{
	return (uint16_t)((hw + RTL92FE_TX_RING_SIZE - host - 1U) %
			  RTL92FE_TX_RING_SIZE);
}

static TEST_NOINLINE void test_pwr_gated_and_tx_balance(void)
{
	bool stopped = false;

	CHECK(pwr_gated_power_off_skip(RTL92FE_PWR_GATED16, RTL92FE_PWR_GATED32));
	CHECK(!pwr_gated_power_off_skip(RTL92FE_PWR_GATED16, 0x00000000U));
	CHECK(!pwr_bar_ready(0xffffffffU, false));
	CHECK(!pwr_bar_ready(RTL92FE_PWR_GATED32, false));
	CHECK(!pwr_bar_ready(0U, true));
	CHECK(pwr_bar_ready(0U, false));
	CHECK(!pwr_arm_ok(RTL92FE_PWR_GATED16, 0x00000001U, false));
	CHECK(!pwr_arm_ok(0xffffU, 0x00000001U, false));
	CHECK(!pwr_arm_ok(0x0c01U, RTL92FE_PWR_GATED32, false));
	CHECK(!pwr_arm_ok(0x0c01U, 0xffffffffU, false));
	CHECK(pwr_arm_ok(0x0c01U, 0x000000ffU, false));

	CHECK(txq_free_slots_92f(0U, 0U) == RTL92FE_TX_RING_SIZE - 1U);
	CHECK(txq_free_slots_92f(63U, 0U) == 0U);
	CHECK(txq_free_slots_92f(0U, 1U) == 0U);
	for (uint16_t fill = 0U; fill < RTL92FE_TX_RING_SIZE; fill++) {
		uint16_t host = (uint16_t)((50U + fill) % RTL92FE_TX_RING_SIZE);
		uint16_t free_s = txq_free_slots_92f(host, 50U);

		CHECK(free_s == (uint16_t)(RTL92FE_TX_RING_SIZE - 1U - fill));
		if (free_s <= 2U)
			stopped = true;
	}
	CHECK(stopped);
	for (uint16_t adv = 1U; adv <= 16U; adv++) {
		uint16_t hw = (uint16_t)((50U + adv) % RTL92FE_TX_RING_SIZE);
		uint16_t free_s = txq_free_slots_92f(49U, hw);

		if (free_s >= 8U)
			stopped = false;
	}
	CHECK(!stopped);
}

int main(void)
{
	test_bitfield_invariants();
	test_ht_mcs_clamping();
	test_seed_matrix_1ss_2ss();
	test_no_fallback_modes();
	test_hw_ra_dw345();
	test_fixed_and_rty_bounds();
	test_ht_bw_sc_matrix();
	test_c2h_parsers_valid_and_errors();
	test_c2h_txrpt_bounds();
	test_c2h_bit_flips();
	test_rxtag_recycle_and_frag_reset();
	test_pwr_gated_and_tx_balance();
	fuzz_tx_and_c2h();
	printf("rtl8192fe TX rates + HT40 + C2H + stability passed (%u fuzz iterations)\n",
	       FUZZ_ITERS);
	return 0;
}
