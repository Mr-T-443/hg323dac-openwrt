// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host mock-MMIO unit test for RTL9607C SDK PBO init/reset ordering,
 * timeout safety cutoff, EPON SID+64 mirroring, and bounded wedge recovery.
 *
 * Mirrors the logic in openwrt-port/target/linux/realtek/files-6.18/drivers/
 * net/pon/rtl9603d_pon.c with strictly synthetic MMIO registers (no HW access).
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint32_t phys_addr_t;

#define BIT(n)				(1U << (n))
#define GENMASK(h, l)			(((~0U) << (l)) & (~0U >> (31U - (h))))

/* Constants matching rtl9603d-pon-regs.h */
#define EPON_TX_DDM_FAIL_LIMIT		3U
#define OAM_DUMP_SLOTS			8U

#define RTL9603D_PBO_US_RX_ERR_CNT	0x004cU
#define RTL9603D_PBO_US_TX_SID_CNT	0x0064U
#define RTL9603D_PBO_US_CNT_MASK(g)	(0x00a4U + 0x10U * (g))
#define RTL9603D_PBO_US_CTRL		0x00e8U
#define RTL9603D_PBO_CTL_PBUF_EN	BIT(0)
#define RTL9603D_PBO_CTL_STOP_RXC_EN	BIT(1)
#define RTL9603D_PBO_CTL_EPON_MODE	BIT(2)
#define RTL9603D_PBO_CTL_US_FEC_ON	BIT(3)
#define RTL9603D_PBO_US_DRN_CMD		0x00f4U
#define RTL9603D_PBO_DRN_FLG		BIT(0)
#define RTL9603D_PBO_US_DRAM_BASE	0x00f8U
#define RTL9603D_PBO_US_FIFO_CFG	0x0100U
#define RTL9603D_PBO_USFIFO_SDK_VAL	((1U << 4) | 3U)
#define RTL9603D_PBO_US_STAT		0x0104U
#define RTL9603D_PBO_US_SID2QID		0x0108U
#define RTL9603D_PBO_US_SIDVALID	0x0188U
#define RTL9603D_PBO_US_BW_THRES	0x019cU
#define RTL9603D_PBO_US_BW_THRES_VAL	0x00050005U
#define RTL9603D_PBO_US_DBA_IFG		0x01b4U
#define RTL9603D_PBO_DBA_IFG_EN		BIT(0)
#define RTL9603D_PBO_US_SCH_CTRL	0x01e0U
#define RTL9603D_PBO_SCH_GEN_PIR_DROP	BIT(18)
#define RTL9603D_PBO_SCH_WFQ_IFG	BIT(16)
#define RTL9603D_PBO_US_CIR_RATE(q)	(0x01e4U + 4U * (q))
#define RTL9603D_PBO_US_PIR_RATE(q)	(0x03e4U + 4U * (q))
#define RTL9603D_PBO_RATE_MAX		0x3ffffU
#define RTL9603D_PBO_US_SCH_QMAP(t)	(0x05e4U + 4U * (t))
#define RTL9603D_PBO_US_TCONT_EN	0x0664U
#define RTL9603D_PBO_US_WFQ_TYPE(q)	(0x0668U + 4U * ((q) / 32U))
#define RTL9603D_PBO_US_WFQ_WEIGHT(q)	(0x067cU + 4U * ((q) / 3U))
#define RTL9603D_PBO_US_DBG_CTRL	0x0930U
#define RTL9603D_PBO_DBG_US_EP_IPG_MASK	GENMASK(18, 11)
#define RTL9603D_PBO_DBG_US_EP_IPG_VAL	(0x0dU << 11)
#define RTL9603D_PBO_NUM_TCONTS		16U
#define RTL9603D_PBO_NUM_QUEUES		128U
#define RTL9603D_PBO_TCONT_QUEUES	8U
#define RTL9603D_EPON_OAM_QUEUE		7U
#define RTL9603D_EPON_LLID_DATA_FLOWS	8U
#define RTL9603D_PBO_US_TX_CFG		0x2040U
#define RTL9603D_PBO_US_RX_CFG		0x2044U
#define RTL9603D_PBO_US_MAC_CFG		0x204cU
#define RTL9603D_PBO_TX_CFG_SDK_VAL	0x0c03U
#define RTL9603D_PBO_RX_AER		BIT(5)
#define RTL9603D_PBO_CFG_SDK_BITS	(BIT(26) | BIT(17) | BIT(16))
#define RTL9603D_PBO_IO_GMII_EN_MASK	(BIT(5) | BIT(4))
#define RTL9603D_PBO_US_DMA_CTRL	0x3434U
#define RTL9603D_PBO_IO_CMD_0_US_SDK_VAL 0x90081070U
#define RTL9603D_PBO_DS_CTRL		0x80bcU
#define RTL9603D_PBO_DS_DRAM_BASE	0x80c8U
#define RTL9603D_PBO_DS_STAT		0x80d0U
#define RTL9603D_PBO_DS_TX_CFG		0xa040U
#define RTL9603D_PBO_DS_RX_CFG		0xa044U
#define RTL9603D_PBO_DS_MAC_CFG		0xa04cU
#define RTL9603D_PBO_DS_DMA_CTRL	0xb434U
#define RTL9603D_PBO_IO_CMD_0_DS_SDK_VAL 0x90081070U
#define RTL9603D_PBO_STAT_INIT_DONE	BIT(0)

#define EPON_WEDGE_CHECK_MS		5000U
#define EPON_WEDGE_STALL_MIN		3U
#define EPON_WEDGE_REG_LOOP_MIN		2U
#define EPON_WEDGE_COOLDOWN_MS		60000U
#define EPON_WEDGE_MAX_REC		5U

#define MOCK_MMIO_WORDS			(0xc000U / 4U)
#define MOCK_LOG_MAX			2048U

struct mmio_rec {
	u32 off;
	u32 val;
};

struct mock_hw {
	u32 regs[MOCK_MMIO_WORDS];
	struct mmio_rec wr_log[MOCK_LOG_MAX];
	size_t wr_len;
	int us_ready_after;
	int ds_ready_after;
	int us_polls;
	int ds_polls;
	bool fail_us_timeout;
	bool fail_ds_timeout;
	bool fail_drain;
	u32 fail_drain_q;
	int fail_oam_mux_err;
	int fail_oam_parser_err;
	bool llid0_valid;
	bool any_llid_valid;
	int cutoff_calls;
	const char *cutoff_reason;
};

struct rtl9603d_oam_log_entry {
	u32 seq;
	u8 valid;
};

enum rtl9603d_wedge_action {
	WEDGE_ACT_NONE = 0,
	WEDGE_ACT_RECOVER,
	WEDGE_ACT_EXHAUSTED,
};

struct rtl9603d_pbo_wedge_sample {
	u32 now_ms;
	u32 gate0;
	u32 tx_sid;
	u32 rx_err;
	u32 reg_done;
	bool llid_valid;
	bool oam_up;
};

struct rtl9603d_pbo_wedge {
	bool primed;
	bool has_recovered;
	bool limit_logged;
	u32 last_sample_ms;
	u32 last_recover_ms;
	u32 prev_gate0;
	u32 prev_tx_sid;
	u32 prev_rx_err;
	u32 prev_reg_done;
	u32 stall_samples;
	u32 reg_loop_cnt;
	u32 recoveries;
};

struct rtl9603d_pon {
	struct mock_hw *hw;
	bool pktbuf_on;
	bool pbo_ready;
	bool epon_mode;
	bool laser_on;
	bool laser_auth;
	bool laser_tx_held;
	bool oam_up;
	bool loopback;
	bool tx_tripped;
	const char *tx_trip_reason;
	u32 tx_trip_count;
	bool telemetry_fault;
	u32 ddm_fail_cnt;
	bool data_hold;
	u8 llid_flows;
	phys_addr_t pbo_us_phys;
	phys_addr_t pbo_ds_phys;
	struct rtl9603d_pbo_wedge pbo_wedge;
};

static int tx_max_temp_c = 85;
static unsigned int tx_max_bias_ma = 80U;

static struct mock_hw g_hw;
static struct rtl9603d_pon g_pon;
static struct rtl9603d_pbo_wedge g_w;
static struct rtl9603d_pbo_wedge_sample g_s;
static struct rtl9603d_oam_log_entry g_oam_ring[OAM_DUMP_SLOTS];
static struct rtl9603d_oam_log_entry g_oam_snap[OAM_DUMP_SLOTS];

static unsigned int rtl9603d_epon_oam_flow(unsigned int idx)
{
	return 16U * idx + 8U;
}

static void mock_update_drain_reg(struct mock_hw *hw, u32 off)
{
	u32 q = hw->regs[off / 4U] >> 3U;

	if (hw->fail_drain && q == hw->fail_drain_q)
		hw->regs[off / 4U] |= RTL9603D_PBO_DRN_FLG;
	else
		hw->regs[off / 4U] &= ~RTL9603D_PBO_DRN_FLG;
}

static u32 mock_readl(struct rtl9603d_pon *p, u32 off)
{
	struct mock_hw *hw = p->hw;

	assert((off & 3U) == 0 && (off / 4U) < MOCK_MMIO_WORDS);
	if (off == RTL9603D_PBO_US_STAT) {
		hw->us_polls++;
		if (hw->fail_us_timeout)
			return 0;
		if (hw->us_polls >= hw->us_ready_after)
			hw->regs[off / 4U] |= RTL9603D_PBO_STAT_INIT_DONE;
	} else if (off == RTL9603D_PBO_DS_STAT) {
		hw->ds_polls++;
		if (hw->fail_ds_timeout)
			return 0;
		if (hw->ds_polls >= hw->ds_ready_after)
			hw->regs[off / 4U] |= RTL9603D_PBO_STAT_INIT_DONE;
	} else if (off == RTL9603D_PBO_US_DRN_CMD) {
		mock_update_drain_reg(hw, off);
	}
	return hw->regs[off / 4U];
}

static void mock_writel(struct rtl9603d_pon *p, u32 val, u32 off)
{
	struct mock_hw *hw = p->hw;
	u32 prev;

	assert((off & 3U) == 0 && (off / 4U) < MOCK_MMIO_WORDS);
	prev = hw->regs[off / 4U];
	hw->regs[off / 4U] = val;
	if (hw->wr_len < MOCK_LOG_MAX) {
		hw->wr_log[hw->wr_len].off = off;
		hw->wr_log[hw->wr_len].val = val;
		hw->wr_len++;
	}
	if (off == RTL9603D_PBO_US_CTRL &&
	    !(prev & RTL9603D_PBO_CTL_PBUF_EN) &&
	    (val & RTL9603D_PBO_CTL_PBUF_EN)) {
		hw->regs[RTL9603D_PBO_US_STAT / 4U] = 0;
		hw->us_polls = 0;
	}
	if (off == RTL9603D_PBO_DS_CTRL &&
	    !(prev & RTL9603D_PBO_CTL_PBUF_EN) &&
	    (val & RTL9603D_PBO_CTL_PBUF_EN)) {
		hw->regs[RTL9603D_PBO_DS_STAT / 4U] = 0;
		hw->ds_polls = 0;
	}
}

static void rtl9603d_pbo_rmw(struct rtl9603d_pon *p, u32 off, u32 mask, u32 val)
{
	u32 v = mock_readl(p, off);

	mock_writel(p, (v & ~mask) | (val & mask), off);
}

static void rtl9603d_tx_safety_cutoff(struct rtl9603d_pon *p, const char *reason)
{
	p->laser_on = false;
	p->laser_auth = false;
	p->laser_tx_held = false;
	p->tx_tripped = true;
	p->tx_trip_reason = reason;
	p->tx_trip_count++;
	p->hw->cutoff_calls++;
	p->hw->cutoff_reason = reason;
}

static void rtl9603d_tx_safety_clear(struct rtl9603d_pon *p)
{
	p->tx_tripped = false;
	p->tx_trip_reason = "none";
	p->telemetry_fault = false;
	p->ddm_fail_cnt = 0;
}

static const char *rtl9603d_ddm_temp_fault(long temp_mc, bool t_ok,
					   bool *telemetry_err)
{
	if (tx_max_temp_c < 0)
		return "thermal_config_invalid";
	if (tx_max_temp_c == 0)
		return NULL;
	if (!t_ok) {
		*telemetry_err = true;
		return "telemetry_temp_unavailable";
	}
	if ((int64_t)temp_mc >= (int64_t)tx_max_temp_c * 1000LL)
		return "thermal_alarm";
	return NULL;
}

static const char *rtl9603d_ddm_bias_fault(long bias_ma, bool b_ok,
					   bool *telemetry_err)
{
	if (tx_max_bias_ma == 0)
		return NULL;
	if (!b_ok) {
		*telemetry_err = true;
		return "telemetry_bias_unavailable";
	}
	if ((int64_t)bias_ma >= (int64_t)tx_max_bias_ma)
		return "bias_overcurrent";
	return NULL;
}

static const char *rtl9603d_ddm_fault_reason(long temp_mc, bool t_ok,
					     long bias_ma, bool b_ok,
					     bool *telemetry_err)
{
	bool t_err = false, b_err = false;
	const char *t_fault = rtl9603d_ddm_temp_fault(temp_mc, t_ok, &t_err);
	const char *b_fault = rtl9603d_ddm_bias_fault(bias_ma, b_ok, &b_err);

	*telemetry_err = t_err || b_err;
	if (t_fault && !t_err)
		return t_fault;
	if (b_fault && !b_err)
		return b_fault;
	if (t_err)
		return b_err ? "telemetry_unavailable" : t_fault;
	return b_fault;
}

static bool rtl9603d_tx_safety_step(struct rtl9603d_pon *p,
				    const char *fault, bool telemetry_err)
{
	if (fault && !telemetry_err) {
		rtl9603d_tx_safety_cutoff(p, fault);
		return false;
	}
	if (fault) {
		p->telemetry_fault = true;
		if (p->ddm_fail_cnt < EPON_TX_DDM_FAIL_LIMIT)
			p->ddm_fail_cnt++;
		if (p->ddm_fail_cnt >= EPON_TX_DDM_FAIL_LIMIT) {
			rtl9603d_tx_safety_cutoff(p, fault);
			return false;
		}
		return true;
	}
	p->ddm_fail_cnt = 0;
	p->telemetry_fault = false;
	return true;
}

static int rtl9603d_laser_try_enable(struct rtl9603d_pon *p, const char *fault,
				     bool telemetry_err, bool require_epon)
{
	if ((require_epon && !p->epon_mode) || p->tx_tripped)
		return -EPERM;
	if (fault) {
		if (telemetry_err)
			p->telemetry_fault = true;
		rtl9603d_tx_safety_cutoff(p, fault);
		return -EIO;
	}
	p->ddm_fail_cnt = 0;
	p->telemetry_fault = false;
	p->laser_auth = true;
	p->laser_tx_held = false;
	p->laser_on = true;
	return 0;
}

static int rtl9603d_tx_power_resume(struct rtl9603d_pon *p, const char *fault,
				    bool telemetry_err)
{
	p->laser_tx_held = false;
	if (!p->laser_auth || p->tx_tripped)
		return 0;
	if (fault) {
		if (telemetry_err)
			p->telemetry_fault = true;
		rtl9603d_tx_safety_cutoff(p, fault);
		return -EIO;
	}
	p->ddm_fail_cnt = 0;
	p->telemetry_fault = false;
	p->laser_on = true;
	return 0;
}

static int rtl9603d_pbo_queue_drain(struct rtl9603d_pon *p, unsigned int q)
{
	u32 cmd;
	int tries;

	if (!p->pbo_ready || !p->hw || q >= 128U)
		return 0;
	cmd = (q << 3U) | BIT(2) | BIT(1);
	mock_writel(p, cmd, RTL9603D_PBO_US_DRN_CMD);
	for (tries = 0; tries < 4; tries++) {
		if (!(mock_readl(p, RTL9603D_PBO_US_DRN_CMD) & RTL9603D_PBO_DRN_FLG))
			return 0;
	}
	return -ETIMEDOUT;
}

static int rtl9603d_epon_llid_drain_data(struct rtl9603d_pon *p,
					 unsigned int idx)
{
	unsigned int first = 16U * (idx / 2U), i;
	int err;

	if (idx >= 8U || (idx & 1U))
		return 0;
	for (i = 0; i < RTL9603D_EPON_LLID_DATA_FLOWS; i++) {
		err = rtl9603d_pbo_queue_drain(p, first + i);
		if (err)
			return err;
	}
	return 0;
}

static int rtl9603d_epon_reg_drain(struct rtl9603d_pon *p, unsigned int idx)
{
	int err;

	if (p->hw->any_llid_valid)
		return 0;
	err = rtl9603d_epon_llid_drain_data(p, idx);
	if (err)
		return err;
	return rtl9603d_pbo_queue_drain(p, rtl9603d_epon_oam_flow(idx));
}

static int rtl9603d_epon_oam_hw_up(struct rtl9603d_pon *p)
{
	if (p->hw->fail_oam_mux_err) {
		p->oam_up = false;
		return p->hw->fail_oam_mux_err;
	}
	p->oam_up = true;
	return 0;
}

static int rtl9603d_epon_oam_hw_loopback(struct rtl9603d_pon *p, bool on)
{
	if (p->hw->fail_oam_parser_err)
		return p->hw->fail_oam_parser_err;
	p->loopback = on;
	return 0;
}

static u32 rtl9603d_oam_ring_snapshot(const struct rtl9603d_oam_log_entry *ring,
				      u32 seq, u32 valid,
				      struct rtl9603d_oam_log_entry *out)
{
	u32 count = valid < OAM_DUMP_SLOTS ? valid : OAM_DUMP_SLOTS;
	u32 start = (u32)(seq - count);
	u32 off;

	for (off = 0; off < count; off++)
		out[off] = ring[(u32)(start + off) % OAM_DUMP_SLOTS];
	return count;
}

static void rtl9603d_pbo_sidvalid_write(struct rtl9603d_pon *p,
					unsigned int sid, bool valid)
{
	u32 off = RTL9603D_PBO_US_SIDVALID + 4U * (sid / 32U);
	u32 bit = BIT(sid % 32U);
	u32 v = mock_readl(p, off);

	mock_writel(p, valid ? (v | bit) : (v & ~bit), off);
}

static void rtl9603d_pbo_sidvalid_set(struct rtl9603d_pon *p,
				      unsigned int sid, bool valid)
{
	if (!p->pbo_ready || !p->hw || sid >= 128U)
		return;
	rtl9603d_pbo_sidvalid_write(p, sid, valid);
	if (p->epon_mode && sid < 64U)
		rtl9603d_pbo_sidvalid_write(p, sid + 64U, valid);
}

static void rtl9603d_pbo_sid2qid_write(struct rtl9603d_pon *p,
				       unsigned int sid, unsigned int qid)
{
	u32 off = RTL9603D_PBO_US_SID2QID + 4U * (sid / 4U);
	u32 shift = (sid % 4U) * 7U;
	u32 v = mock_readl(p, off);

	mock_writel(p, (v & ~(0x7fU << shift)) | ((qid & 0x7fU) << shift), off);
}

static void rtl9603d_pbo_sid2qid_set(struct rtl9603d_pon *p,
				     unsigned int sid, unsigned int qid)
{
	if (!p->pbo_ready || !p->hw || sid >= RTL9603D_PBO_NUM_QUEUES ||
	    qid >= RTL9603D_PBO_NUM_QUEUES)
		return;
	rtl9603d_pbo_sid2qid_write(p, sid, qid);
	if (p->epon_mode && sid < 64U)
		rtl9603d_pbo_sid2qid_write(p, sid + 64U, qid);
}

static void rtl9603d_pbo_tcont_en_set(struct rtl9603d_pon *p,
				      unsigned int tcont, bool on)
{
	u32 bit, v;

	if (!p->pbo_ready || !p->hw || tcont >= RTL9603D_PBO_NUM_TCONTS)
		return;
	bit = BIT(tcont);
	v = mock_readl(p, RTL9603D_PBO_US_TCONT_EN);
	mock_writel(p, on ? (v | bit) : (v & ~bit), RTL9603D_PBO_US_TCONT_EN);
}

static void rtl9603d_pbo_qmap_set(struct rtl9603d_pon *p,
				  unsigned int tcont, u8 qmask)
{
	if (!p->pbo_ready || !p->hw || tcont >= RTL9603D_PBO_NUM_TCONTS)
		return;
	mock_writel(p, (u32)qmask, RTL9603D_PBO_US_SCH_QMAP(tcont));
}

static void rtl9603d_pbo_wfq_weight_set(struct rtl9603d_pon *p,
					unsigned int q, unsigned int weight)
{
	u32 off = RTL9603D_PBO_US_WFQ_WEIGHT(q);
	u32 shift = (q % 3U) * 10U;
	u32 v = mock_readl(p, off);

	mock_writel(p, (v & ~(0x3ffU << shift)) | ((weight & 0x3ffU) << shift), off);
}

static void rtl9603d_pbo_us_sched_reset(struct rtl9603d_pon *p)
{
	unsigned int t, q;
	u32 v;

	mock_writel(p, RTL9603D_PBO_US_BW_THRES_VAL, RTL9603D_PBO_US_BW_THRES);
	for (t = 0; t < RTL9603D_PBO_NUM_TCONTS; t++) {
		rtl9603d_pbo_tcont_en_set(p, t, false);
		rtl9603d_pbo_qmap_set(p, t, 0);
	}
	v = mock_readl(p, RTL9603D_PBO_US_SCH_CTRL);
	mock_writel(p, v | RTL9603D_PBO_SCH_GEN_PIR_DROP | RTL9603D_PBO_SCH_WFQ_IFG,
		    RTL9603D_PBO_US_SCH_CTRL);
	for (q = 0; q < RTL9603D_PBO_NUM_QUEUES / 32U; q++)
		mock_writel(p, 0, RTL9603D_PBO_US_WFQ_TYPE(q * 32U));
	for (q = 0; q < RTL9603D_PBO_NUM_QUEUES; q++) {
		mock_writel(p, 0, RTL9603D_PBO_US_CIR_RATE(q));
		mock_writel(p, RTL9603D_PBO_RATE_MAX, RTL9603D_PBO_US_PIR_RATE(q));
		rtl9603d_pbo_wfq_weight_set(p, q, 1U);
	}
}

static int rtl9603d_pbo_mode_apply(struct rtl9603d_pon *p)
{
	u32 us = mock_readl(p, RTL9603D_PBO_US_CTRL);
	u32 ds = mock_readl(p, RTL9603D_PBO_DS_CTRL);
	unsigned int q;
	u32 v, old_qmap;
	int err;

	if (p->epon_mode) {
		us |= RTL9603D_PBO_CTL_EPON_MODE | RTL9603D_PBO_CTL_PBUF_EN;
		ds |= RTL9603D_PBO_CTL_EPON_MODE | RTL9603D_PBO_CTL_PBUF_EN;
	} else {
		us &= ~RTL9603D_PBO_CTL_EPON_MODE;
		ds &= ~RTL9603D_PBO_CTL_EPON_MODE;
	}
	mock_writel(p, us, RTL9603D_PBO_US_CTRL);
	mock_writel(p, ds, RTL9603D_PBO_DS_CTRL);
	if (!p->epon_mode)
		return 0;
	v = mock_readl(p, RTL9603D_PBO_US_DBA_IFG);
	mock_writel(p, v | RTL9603D_PBO_DBA_IFG_EN, RTL9603D_PBO_US_DBA_IFG);
	v = mock_readl(p, RTL9603D_PBO_US_DBG_CTRL);
	mock_writel(p, (v & ~RTL9603D_PBO_DBG_US_EP_IPG_MASK) |
		       RTL9603D_PBO_DBG_US_EP_IPG_VAL, RTL9603D_PBO_US_DBG_CTRL);
	old_qmap = mock_readl(p, RTL9603D_PBO_US_SCH_QMAP(0)) & 0xffU;
	rtl9603d_pbo_tcont_en_set(p, 0, true);
	for (q = 0; q < RTL9603D_PBO_TCONT_QUEUES; q++) {
		if (old_qmap & BIT(q))
			continue;
		err = rtl9603d_pbo_queue_drain(p, q);
		if (err) {
			rtl9603d_pbo_tcont_en_set(p, 0, false);
			return err;
		}
	}
	for (q = 0; q < RTL9603D_PBO_TCONT_QUEUES; q++)
		rtl9603d_pbo_sid2qid_set(p, q, q);
	rtl9603d_pbo_qmap_set(p, 0, 0xffU);
	rtl9603d_pbo_sid2qid_set(p, rtl9603d_epon_oam_flow(0),
				 RTL9603D_EPON_OAM_QUEUE);
	rtl9603d_pbo_sid2qid_set(p, rtl9603d_epon_oam_flow(0) + 1U,
				 RTL9603D_EPON_OAM_QUEUE);
	rtl9603d_pbo_sidvalid_set(p, rtl9603d_epon_oam_flow(0), true);
	return 0;
}

static void rtl9603d_epon_llid_flows(struct rtl9603d_pon *p, bool on)
{
	unsigned int i;

	for (i = 0; i < RTL9603D_EPON_LLID_DATA_FLOWS; i++)
		rtl9603d_pbo_sidvalid_set(p, i, on);
	if (on)
		p->llid_flows |= BIT(0);
	else
		p->llid_flows &= (u8)~BIT(0);
}

static void rtl9603d_pbo_gmii_disable(struct rtl9603d_pon *p, bool cold_init)
{
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK, 0);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK, 0);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_CTRL, RTL9603D_PBO_CTL_PBUF_EN, 0);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_CTRL, RTL9603D_PBO_CTL_PBUF_EN, 0);
	if (cold_init) {
		mock_writel(p, RTL9603D_PBO_IO_CMD_0_US_SDK_VAL &
			       ~RTL9603D_PBO_IO_GMII_EN_MASK,
			    RTL9603D_PBO_US_DMA_CTRL);
		mock_writel(p, RTL9603D_PBO_IO_CMD_0_DS_SDK_VAL &
			       ~RTL9603D_PBO_IO_GMII_EN_MASK,
			    RTL9603D_PBO_DS_DMA_CTRL);
	}
}

static void rtl9603d_pbo_program_base(struct rtl9603d_pon *p)
{
	u32 us_fec = 0;

	if (p->pbo_ready)
		us_fec = mock_readl(p, RTL9603D_PBO_US_CTRL) &
			 RTL9603D_PBO_CTL_US_FEC_ON;
	mock_writel(p, p->pbo_us_phys, RTL9603D_PBO_US_DRAM_BASE);
	mock_writel(p, p->pbo_ds_phys, RTL9603D_PBO_DS_DRAM_BASE);
	mock_writel(p, RTL9603D_PBO_CTL_STOP_RXC_EN | us_fec |
		       (p->epon_mode ? RTL9603D_PBO_CTL_EPON_MODE : 0),
		    RTL9603D_PBO_US_CTRL);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_CTRL,
			 RTL9603D_PBO_CTL_EPON_MODE | RTL9603D_PBO_CTL_PBUF_EN,
			 p->epon_mode ? RTL9603D_PBO_CTL_EPON_MODE : 0);
}

static int rtl9603d_pbo_wait_init_done(struct rtl9603d_pon *p)
{
	int tries;
	bool us_ok = false, ds_ok = false;

	for (tries = 0; tries < 10; tries++) {
		if (mock_readl(p, RTL9603D_PBO_US_STAT) & RTL9603D_PBO_STAT_INIT_DONE) {
			us_ok = true;
			break;
		}
	}
	for (tries = 0; tries < 10; tries++) {
		if (mock_readl(p, RTL9603D_PBO_DS_STAT) & RTL9603D_PBO_STAT_INIT_DONE) {
			ds_ok = true;
			break;
		}
	}
	if (!us_ok || !ds_ok) {
		p->pbo_ready = false;
		rtl9603d_tx_safety_cutoff(p, "pbo_init_timeout");
		return -ETIMEDOUT;
	}
	return 0;
}

static void rtl9603d_pbo_apply_sdk_mac_cfg(struct rtl9603d_pon *p)
{
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_MAC_CFG,
			 RTL9603D_PBO_CFG_SDK_BITS, RTL9603D_PBO_CFG_SDK_BITS);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_MAC_CFG,
			 RTL9603D_PBO_CFG_SDK_BITS, RTL9603D_PBO_CFG_SDK_BITS);
	mock_writel(p, RTL9603D_PBO_TX_CFG_SDK_VAL, RTL9603D_PBO_US_TX_CFG);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_RX_CFG,
			 RTL9603D_PBO_RX_AER, RTL9603D_PBO_RX_AER);
	mock_writel(p, RTL9603D_PBO_TX_CFG_SDK_VAL, RTL9603D_PBO_DS_TX_CFG);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_RX_CFG,
			 RTL9603D_PBO_RX_AER, RTL9603D_PBO_RX_AER);
}

static int rtl9603d_pbo_post_cold_init(struct rtl9603d_pon *p)
{
	int err;

	mock_writel(p, BIT(rtl9603d_epon_oam_flow(0)), RTL9603D_PBO_US_CNT_MASK(0));
	mock_writel(p, 0xffU, RTL9603D_PBO_US_CNT_MASK(1));
	mock_writel(p, BIT(0), RTL9603D_PBO_US_CNT_MASK(2));
	mock_writel(p, 0xfffffe00U, RTL9603D_PBO_US_CNT_MASK(3) + 0);
	mock_writel(p, 0xffffffffU, RTL9603D_PBO_US_CNT_MASK(3) + 4);
	mock_writel(p, 0xffffffffU, RTL9603D_PBO_US_CNT_MASK(3) + 8);
	mock_writel(p, 0xffffffffU, RTL9603D_PBO_US_CNT_MASK(3) + 12);
	p->pbo_ready = true;
	rtl9603d_pbo_us_sched_reset(p);
	err = rtl9603d_pbo_mode_apply(p);
	if (err) {
		p->pbo_ready = false;
		return err;
	}
	if (p->epon_mode && (p->llid_flows & BIT(0)) && !p->data_hold &&
	    p->hw->llid0_valid)
		rtl9603d_epon_llid_flows(p, true);
	return 0;
}

static void rtl9603d_pbo_gmii_enable(struct rtl9603d_pon *p, bool cold_init)
{
	if (cold_init) {
		mock_writel(p, RTL9603D_PBO_IO_CMD_0_US_SDK_VAL,
			    RTL9603D_PBO_US_DMA_CTRL);
		mock_writel(p, RTL9603D_PBO_IO_CMD_0_DS_SDK_VAL,
			    RTL9603D_PBO_DS_DMA_CTRL);
		return;
	}
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK,
			 RTL9603D_PBO_IO_GMII_EN_MASK);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK,
			 RTL9603D_PBO_IO_GMII_EN_MASK);
}

static int rtl9603d_pbo_sdk_reset(struct rtl9603d_pon *p, bool cold_init)
{
	int err;

	if (!p->hw)
		return -ENODEV;
	rtl9603d_pbo_gmii_disable(p, cold_init);
	if (cold_init)
		rtl9603d_pbo_program_base(p);
	mock_writel(p, RTL9603D_PBO_USFIFO_SDK_VAL, RTL9603D_PBO_US_FIFO_CFG);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_CTRL, RTL9603D_PBO_CTL_PBUF_EN,
			 RTL9603D_PBO_CTL_PBUF_EN);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_CTRL, RTL9603D_PBO_CTL_PBUF_EN,
			 RTL9603D_PBO_CTL_PBUF_EN);
	err = rtl9603d_pbo_wait_init_done(p);
	if (err)
		return err;
	rtl9603d_pbo_apply_sdk_mac_cfg(p);
	err = rtl9603d_pbo_post_cold_init(p);
	if (err)
		return err;
	rtl9603d_pbo_gmii_enable(p, cold_init);
	return 0;
}

static int rtl9603d_pbo_init(struct rtl9603d_pon *p)
{
	if (!p->pktbuf_on || !p->hw || !p->pbo_us_phys || !p->pbo_ds_phys)
		return -ENODEV;
	return rtl9603d_pbo_sdk_reset(p, true);
}

static int rtl9603d_pbo_diag_sdk(struct rtl9603d_pon *p)
{
	int err;

	if (!p->pbo_ready || !p->hw)
		return -ENODEV;
	err = rtl9603d_pbo_sdk_reset(p, false);
	if (err)
		return err;
	memset(&p->pbo_wedge, 0, sizeof(p->pbo_wedge));
	return 0;
}

static void rtl9603d_pbo_wedge_disarm(struct rtl9603d_pbo_wedge *w)
{
	w->primed = false;
	w->stall_samples = 0;
	w->reg_loop_cnt = 0;
}

static void rtl9603d_pbo_wedge_reset(struct rtl9603d_pbo_wedge *w)
{
	rtl9603d_pbo_wedge_disarm(w);
	w->has_recovered = false;
	w->limit_logged = false;
	w->last_recover_ms = 0;
	w->recoveries = 0;
}

static void rtl9603d_pbo_wedge_update_stall(struct rtl9603d_pbo_wedge *w,
					    const struct rtl9603d_pbo_wedge_sample *in)
{
	u32 d_gate = in->gate0 - w->prev_gate0;
	u32 d_tx_sid = in->tx_sid - w->prev_tx_sid;
	u32 d_rx_err = in->rx_err - w->prev_rx_err;
	u32 d_reg = in->reg_done - w->prev_reg_done;
	bool reg_loop;

	if (!d_gate || d_tx_sid) {
		w->stall_samples = 0;
		w->reg_loop_cnt = 0;
		return;
	}
	if (in->oam_up)
		w->reg_loop_cnt = 0;
	else
		w->reg_loop_cnt += d_reg;
	reg_loop = !in->oam_up && w->reg_loop_cnt >= EPON_WEDGE_REG_LOOP_MIN;
	if (d_rx_err || reg_loop)
		w->stall_samples++;
	else
		w->stall_samples = 0;
}

static enum rtl9603d_wedge_action
rtl9603d_pbo_wedge_check_budget(struct rtl9603d_pbo_wedge *w, u32 now_ms)
{
	if (w->has_recovered &&
	    (u32)(now_ms - w->last_recover_ms) < EPON_WEDGE_COOLDOWN_MS)
		return WEDGE_ACT_NONE;
	if (w->recoveries >= EPON_WEDGE_MAX_REC) {
		if (w->limit_logged)
			return WEDGE_ACT_NONE;
		w->limit_logged = true;
		return WEDGE_ACT_EXHAUSTED;
	}
	w->recoveries++;
	w->has_recovered = true;
	w->last_recover_ms = now_ms;
	rtl9603d_pbo_wedge_disarm(w);
	return WEDGE_ACT_RECOVER;
}

static enum rtl9603d_wedge_action
rtl9603d_pbo_wedge_eval(struct rtl9603d_pbo_wedge *w,
			const struct rtl9603d_pbo_wedge_sample *in)
{
	if (!w->primed) {
		w->primed = true;
		w->last_sample_ms = in->now_ms;
		w->prev_gate0 = in->gate0;
		w->prev_tx_sid = in->tx_sid;
		w->prev_rx_err = in->rx_err;
		w->prev_reg_done = in->reg_done;
		return WEDGE_ACT_NONE;
	}
	if ((u32)(in->now_ms - w->last_sample_ms) < EPON_WEDGE_CHECK_MS)
		return WEDGE_ACT_NONE;
	rtl9603d_pbo_wedge_update_stall(w, in);
	w->last_sample_ms = in->now_ms;
	w->prev_gate0 = in->gate0;
	w->prev_tx_sid = in->tx_sid;
	w->prev_rx_err = in->rx_err;
	w->prev_reg_done = in->reg_done;
	if (!in->llid_valid || w->stall_samples < EPON_WEDGE_STALL_MIN)
		return WEDGE_ACT_NONE;
	return rtl9603d_pbo_wedge_check_budget(w, in->now_ms);
}

static void reset_mock(void)
{
	memset(&g_hw, 0, sizeof(g_hw));
	memset(&g_pon, 0, sizeof(g_pon));
	g_pon.hw = &g_hw;
	g_pon.pktbuf_on = true;
	g_pon.epon_mode = true;
	g_pon.pbo_us_phys = 0x07c00000U;
	g_pon.pbo_ds_phys = 0x07d00000U;
	g_hw.us_ready_after = 3;
	g_hw.ds_ready_after = 2;
	/* RTL9607C hardware reset defaults from docs/PBO_8100_DEBUG.md */
	g_hw.regs[RTL9603D_PBO_US_FIFO_CFG / 4U] = 0x0U;
	g_hw.regs[RTL9603D_PBO_US_TX_CFG / 4U] = 0x0U;
	g_hw.regs[RTL9603D_PBO_US_RX_CFG / 4U] = 0x5fU;
	g_hw.regs[RTL9603D_PBO_US_MAC_CFG / 4U] = 0x2000007fU;
	g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] = 0x90101070U;
	g_hw.regs[RTL9603D_PBO_DS_TX_CFG / 4U] = 0x0U;
	g_hw.regs[RTL9603D_PBO_DS_RX_CFG / 4U] = 0x5fU;
	g_hw.regs[RTL9603D_PBO_DS_MAC_CFG / 4U] = 0x2000007fU;
	g_hw.regs[RTL9603D_PBO_DS_DMA_CTRL / 4U] = 0x90081070U;
	g_hw.regs[RTL9603D_PBO_US_STAT / 4U] = RTL9603D_PBO_STAT_INIT_DONE;
	g_hw.regs[RTL9603D_PBO_DS_STAT / 4U] = RTL9603D_PBO_STAT_INIT_DONE;
}

static size_t find_wr(u32 off, u32 mask, u32 expect, size_t start)
{
	size_t i;

	for (i = start; i < g_hw.wr_len; i++) {
		if (g_hw.wr_log[i].off == off &&
		    (g_hw.wr_log[i].val & mask) == expect)
			return i;
	}
	return (size_t)-1;
}

static void test_cold_pbo_init_order(void)
{
	size_t i_gmii_off, i_pbuf_off, i_fifo, i_pbuf_on, i_cfg, i_tx, i_rx, i_gmii_on;

	reset_mock();
	assert(rtl9603d_pbo_init(&g_pon) == 0);
	assert(g_pon.pbo_ready);
	assert(!g_pon.laser_on && !g_pon.tx_tripped);
	assert(g_hw.cutoff_calls == 0);
	assert(g_hw.us_polls == 3 && g_hw.ds_polls == 2);

	i_gmii_off = find_wr(RTL9603D_PBO_US_DMA_CTRL, RTL9603D_PBO_IO_GMII_EN_MASK, 0, 0);
	i_pbuf_off = find_wr(RTL9603D_PBO_US_CTRL, RTL9603D_PBO_CTL_PBUF_EN, 0, 0);
	i_fifo = find_wr(RTL9603D_PBO_US_FIFO_CFG, 0xffffffffU, 0x13U, 0);
	i_pbuf_on = find_wr(RTL9603D_PBO_US_CTRL, RTL9603D_PBO_CTL_PBUF_EN,
			    RTL9603D_PBO_CTL_PBUF_EN, i_fifo);
	i_cfg = find_wr(RTL9603D_PBO_US_MAC_CFG, 0xffffffffU, 0x2403007fU, i_pbuf_on);
	i_tx = find_wr(RTL9603D_PBO_US_TX_CFG, 0xffffffffU, 0x0c03U, i_pbuf_on);
	i_rx = find_wr(RTL9603D_PBO_US_RX_CFG, 0xffffffffU, 0x7fU, i_pbuf_on);
	i_gmii_on = find_wr(RTL9603D_PBO_US_DMA_CTRL, 0xffffffffU, 0x90081070U, i_rx);

	assert(i_gmii_off < i_pbuf_off && i_pbuf_off < i_fifo);
	assert(i_fifo < i_pbuf_on && i_pbuf_on < i_cfg);
	assert(i_cfg < i_tx && i_tx < i_rx && i_rx < i_gmii_on);
	assert(g_hw.wr_log[g_hw.wr_len - 1U].off == RTL9603D_PBO_DS_DMA_CTRL);
	assert(g_hw.regs[RTL9603D_PBO_US_DRAM_BASE / 4U] == 0x07c00000U);
	assert(g_hw.regs[RTL9603D_PBO_DS_DRAM_BASE / 4U] == 0x07d00000U);
	assert(g_hw.regs[RTL9603D_PBO_US_FIFO_CFG / 4U] == 0x13U);
	assert(g_hw.regs[RTL9603D_PBO_US_TX_CFG / 4U] == 0x0c03U);
	assert(g_hw.regs[RTL9603D_PBO_DS_TX_CFG / 4U] == 0x0c03U);
	assert(g_hw.regs[RTL9603D_PBO_US_RX_CFG / 4U] == 0x7fU);
	assert(g_hw.regs[RTL9603D_PBO_DS_RX_CFG / 4U] == 0x7fU);
	assert(g_hw.regs[RTL9603D_PBO_US_MAC_CFG / 4U] == 0x2403007fU);
	assert(g_hw.regs[RTL9603D_PBO_DS_MAC_CFG / 4U] == 0x2403007fU);
	assert(g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] == 0x90081070U);
	assert(g_hw.regs[RTL9603D_PBO_DS_DMA_CTRL / 4U] == 0x90081070U);
	/* Verify SID 8 mirrored to SID 72 (word 2 bit 8) and CNT_MASK_US[0..3] */
	assert(g_hw.regs[RTL9603D_PBO_US_SIDVALID / 4U] == BIT(8));
	assert(g_hw.regs[(RTL9603D_PBO_US_SIDVALID + 8U) / 4U] == BIT(8));
	assert(g_hw.regs[RTL9603D_PBO_US_CNT_MASK(0) / 4U] == BIT(8));
	assert(g_hw.regs[RTL9603D_PBO_US_CNT_MASK(1) / 4U] == 0xffU);
	assert(g_hw.regs[RTL9603D_PBO_US_CNT_MASK(2) / 4U] == BIT(0));
	assert(g_hw.regs[RTL9603D_PBO_US_CNT_MASK(3) / 4U] == 0xfffffe00U);
	assert(g_hw.regs[(RTL9603D_PBO_US_CNT_MASK(3) + 12U) / 4U] == 0xffffffffU);
}

static void test_diag_sdk_and_runtime_pbo_init(void)
{
	reset_mock();
	assert(rtl9603d_pbo_diag_sdk(&g_pon) == -ENODEV);
	assert(g_hw.wr_len == 0);

	g_pon.pbo_ready = true;
	g_pon.laser_on = true;
	g_hw.regs[RTL9603D_PBO_US_DRAM_BASE / 4U] = 0x07c00000U;
	g_hw.regs[RTL9603D_PBO_US_CTRL / 4U] =
		RTL9603D_PBO_CTL_PBUF_EN | RTL9603D_PBO_CTL_EPON_MODE |
		RTL9603D_PBO_CTL_US_FEC_ON;
	g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] = 0x90101070U;
	g_pon.pbo_wedge.recoveries = 3;

	g_pon.llid_flows = BIT(0);
	g_hw.llid0_valid = true;
	g_hw.regs[RTL9603D_PBO_US_SIDVALID / 4U] = 0;
	g_hw.regs[(RTL9603D_PBO_US_SIDVALID + 8U) / 4U] = 0;
	assert(rtl9603d_pbo_diag_sdk(&g_pon) == 0);
	assert(g_pon.laser_on && !g_pon.tx_tripped);
	assert(g_pon.pbo_wedge.recoveries == 0);
	assert(g_hw.regs[RTL9603D_PBO_US_DRAM_BASE / 4U] == 0x07c00000U);
	assert(g_hw.regs[RTL9603D_PBO_US_CTRL / 4U] & RTL9603D_PBO_CTL_US_FEC_ON);
	assert(g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] == 0x90101070U);
	assert(g_hw.regs[RTL9603D_PBO_US_FIFO_CFG / 4U] == 0x13U);
	/* Runtime SDK reset must restore scheduler, CNT_MASK, SID+64, and active LLID0 flows. */
	assert(g_hw.regs[RTL9603D_PBO_US_SCH_QMAP(0) / 4U] == 0xffU);
	assert(g_hw.regs[RTL9603D_PBO_US_TCONT_EN / 4U] == BIT(0));
	assert(g_hw.regs[RTL9603D_PBO_US_SIDVALID / 4U] == 0x1ffU);
	assert(g_hw.regs[(RTL9603D_PBO_US_SIDVALID + 8U) / 4U] == 0x1ffU);
	/* Group 0 (us_rx_good) tracks only SID 8; group 3 tracks disjoint SIDs 9..127. */
	assert(g_hw.regs[RTL9603D_PBO_US_CNT_MASK(0) / 4U] == BIT(8));
	assert(g_hw.regs[RTL9603D_PBO_US_CNT_MASK(3) / 4U] == 0xfffffe00U);
	assert((g_hw.regs[RTL9603D_PBO_US_CNT_MASK(0) / 4U] &
		g_hw.regs[RTL9603D_PBO_US_CNT_MASK(3) / 4U]) == 0U);

	/* Runtime pbo_init preserves US_FEC_ON and restores active LLID0 flows. */
	g_pon.llid_flows = BIT(0);
	g_hw.llid0_valid = true;
	g_hw.regs[RTL9603D_PBO_US_SIDVALID / 4U] = 0;
	g_hw.regs[(RTL9603D_PBO_US_SIDVALID + 8U) / 4U] = 0;
	assert(rtl9603d_pbo_init(&g_pon) == 0);
	assert(g_hw.regs[RTL9603D_PBO_US_CTRL / 4U] & RTL9603D_PBO_CTL_US_FEC_ON);
	assert(g_hw.regs[RTL9603D_PBO_US_SIDVALID / 4U] == 0x1ffU);
	assert(g_hw.regs[(RTL9603D_PBO_US_SIDVALID + 8U) / 4U] == 0x1ffU);
	/* Guard off-by-one: T-CONT 16 must not be written. */
	g_hw.regs[RTL9603D_PBO_US_TCONT_EN / 4U] = 0;
	rtl9603d_pbo_tcont_en_set(&g_pon, 16U, true);
	assert(g_hw.regs[RTL9603D_PBO_US_TCONT_EN / 4U] == 0);
}

static void test_init_timeouts_trigger_cutoff(void)
{
	reset_mock();
	g_pon.laser_on = true;
	g_hw.fail_us_timeout = true;
	assert(rtl9603d_pbo_init(&g_pon) == -ETIMEDOUT);
	assert(!g_pon.pbo_ready && !g_pon.laser_on && g_pon.tx_tripped);
	assert(g_hw.cutoff_calls == 1);
	assert(strcmp(g_hw.cutoff_reason, "pbo_init_timeout") == 0);
	assert(!(g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] & RTL9603D_PBO_IO_GMII_EN_MASK));

	reset_mock();
	g_pon.pbo_ready = true;
	g_pon.laser_on = true;
	g_hw.fail_ds_timeout = true;
	assert(rtl9603d_pbo_diag_sdk(&g_pon) == -ETIMEDOUT);
	assert(!g_pon.pbo_ready && !g_pon.laser_on && g_pon.tx_tripped);
	assert(g_hw.cutoff_calls == 1);
	assert(!(g_hw.regs[RTL9603D_PBO_DS_DMA_CTRL / 4U] & RTL9603D_PBO_IO_GMII_EN_MASK));
}

static void test_wedge_rx_err_and_wraparound(void)
{
	memset(&g_w, 0, sizeof(g_w));
	g_s = (struct rtl9603d_pbo_wedge_sample){
		.now_ms = 0xfffff000U, .gate0 = 0xffffff00U,
		.tx_sid = 0xffffffffU, .rx_err = 0xfffffffeU,
		.reg_done = 0xffffffffU, .llid_valid = true, .oam_up = true,
	};
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	/* Sub-interval sample ignored */
	g_s.now_ms += 4999U;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	/* 3 stalled samples across u32 wraparound of now_ms, gate0, rx_err */
	g_s.now_ms = 0x00000400U;
	g_s.gate0 = 0x00000100U;
	g_s.rx_err = 0x00000002U;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	g_s.now_ms += 5000U;
	g_s.gate0 += 100U;
	g_s.rx_err += 3U;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	g_s.now_ms += 5000U;
	g_s.gate0 += 100U;
	g_s.rx_err += 2U;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_RECOVER);
	assert(g_w.recoveries == 1 && !g_w.primed);
}

static void test_wedge_reg_loop_and_false_positives(void)
{
	memset(&g_w, 0, sizeof(g_w));
	g_s = (struct rtl9603d_pbo_wedge_sample){
		.now_ms = 1000U, .gate0 = 10U, .tx_sid = 24804U,
		.rx_err = 153U, .reg_done = 240U,
		.llid_valid = true, .oam_up = false,
	};
	/* Prime + reg loop across brief !llid_valid gap */
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	g_s.now_ms += 5000U; g_s.gate0 += 50U; g_s.reg_done++;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	g_s.now_ms += 5000U; g_s.gate0 += 50U; g_s.reg_done++; g_s.llid_valid = false;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	g_s.now_ms += 5000U; g_s.gate0 += 50U; g_s.llid_valid = true;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	g_s.now_ms += 5000U; g_s.gate0 += 50U; g_s.reg_done++;
	assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_RECOVER);

	/* Healthy tx_sid advancing even with rx_err climbing must not trigger */
	rtl9603d_pbo_wedge_reset(&g_w);
	g_s.oam_up = true;
	g_s.llid_valid = true;
	for (int i = 0; i < 6; i++) {
		g_s.now_ms += 5000U; g_s.gate0 += 50U; g_s.tx_sid += 5U; g_s.rx_err += 2U;
		assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	}
	/* Idle oam_up=0 without reg loop or rx_err rise must not trigger */
	rtl9603d_pbo_wedge_reset(&g_w);
	g_s.oam_up = false;
	for (int i = 0; i < 6; i++) {
		g_s.now_ms += 5000U; g_s.gate0 += 50U;
		assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	}
	/* Silent OLT (gate0 flat) must not trigger */
	rtl9603d_pbo_wedge_reset(&g_w);
	for (int i = 0; i < 6; i++) {
		g_s.now_ms += 5000U; g_s.rx_err += 5U; g_s.reg_done++;
		assert(rtl9603d_pbo_wedge_eval(&g_w, &g_s) == WEDGE_ACT_NONE);
	}
}

static enum rtl9603d_wedge_action drive_wedge_burst(struct rtl9603d_pbo_wedge *w,
						    u32 *now, u32 *gate, u32 *err)
{
	enum rtl9603d_wedge_action act = WEDGE_ACT_NONE;
	int i;

	g_s = (struct rtl9603d_pbo_wedge_sample){
		.now_ms = *now, .gate0 = *gate, .tx_sid = 100U,
		.rx_err = *err, .reg_done = 5U, .llid_valid = true, .oam_up = true,
	};
	for (i = 0; i < 4; i++) {
		act = rtl9603d_pbo_wedge_eval(w, &g_s);
		if (act != WEDGE_ACT_NONE)
			break;
		g_s.now_ms += 5000U;
		g_s.gate0 += 50U;
		g_s.rx_err += 1U;
	}
	*now = g_s.now_ms;
	*gate = g_s.gate0;
	*err = g_s.rx_err;
	return act;
}

static void test_wedge_cooldown_and_budget(void)
{
	u32 now = 0xffffe000U, gate = 1U, err = 1U;
	int r;

	memset(&g_w, 0, sizeof(g_w));
	assert(drive_wedge_burst(&g_w, &now, &gate, &err) == WEDGE_ACT_RECOVER);
	assert(g_w.recoveries == 1);
	/* Within 60 s cooldown across u32 ms wraparound: suppressed */
	now += 20000U;
	assert(drive_wedge_burst(&g_w, &now, &gate, &err) == WEDGE_ACT_NONE);
	/* After cooldown expires: recoveries 2..5 succeed */
	for (r = 2; r <= (int)EPON_WEDGE_MAX_REC; r++) {
		now += EPON_WEDGE_COOLDOWN_MS;
		assert(drive_wedge_burst(&g_w, &now, &gate, &err) == WEDGE_ACT_RECOVER);
		assert(g_w.recoveries == (u32)r);
	}
	/* 6th emits EXHAUSTED once, 7th stays quiet */
	now += EPON_WEDGE_COOLDOWN_MS;
	assert(drive_wedge_burst(&g_w, &now, &gate, &err) == WEDGE_ACT_EXHAUSTED);
	now += EPON_WEDGE_COOLDOWN_MS;
	assert(drive_wedge_burst(&g_w, &now, &gate, &err) == WEDGE_ACT_NONE);
	/* Manual reset restores budget */
	rtl9603d_pbo_wedge_reset(&g_w);
	assert(drive_wedge_burst(&g_w, &now, &gate, &err) == WEDGE_ACT_RECOVER);
	assert(g_w.recoveries == 1);
}

static void assert_ddm_fault(long temp_mc, bool t_ok, long bias_ma, bool b_ok,
			     const char *want, bool want_t_err)
{
	bool t_err = false;
	const char *f = rtl9603d_ddm_fault_reason(temp_mc, t_ok, bias_ma, b_ok,
						  &t_err);

	assert(t_err == want_t_err);
	if (!want) {
		assert(!f);
		return;
	}
	assert(f && strcmp(f, want) == 0);
}

static void test_ddm_fail_closed_enable(void)
{
	reset_mock();
	tx_max_temp_c = 85;
	tx_max_bias_ma = 80U;
	/* Missing hwmon (both readings invalid) rejects enable and cuts off. */
	assert_ddm_fault(0, false, 0, false, "telemetry_unavailable", true);
	assert(rtl9603d_laser_try_enable(&g_pon, "telemetry_unavailable",
					 true, true) == -EIO);
	assert(!g_pon.laser_on && g_pon.tx_tripped && g_pon.telemetry_fault);
	/* Missing temp only rejects enable. */
	rtl9603d_tx_safety_clear(&g_pon);
	assert_ddm_fault(0, false, 20, true, "telemetry_temp_unavailable", true);
	assert(rtl9603d_laser_try_enable(&g_pon, "telemetry_temp_unavailable",
					 true, true) == -EIO);
	/* Missing bias only rejects enable; hard temp alarm takes priority. */
	rtl9603d_tx_safety_clear(&g_pon);
	assert_ddm_fault(90000, true, 0, false, "thermal_alarm", true);
	assert_ddm_fault(40000, true, 0, false, "telemetry_bias_unavailable", true);
	/* Negative threshold fails closed immediately without telemetry_err. */
	tx_max_temp_c = -1;
	assert_ddm_fault(40000, true, 20, true, "thermal_config_invalid", false);
	tx_max_temp_c = 85;
	/* Healthy readings allow enable and clear prior telemetry latch. */
	assert_ddm_fault(40000, true, 20, true, NULL, false);
	assert(rtl9603d_laser_try_enable(&g_pon, NULL, false, true) == 0);
	assert(g_pon.laser_on && !g_pon.telemetry_fault && !g_pon.tx_tripped);
}

static void test_ddm_active_loss_and_resume(void)
{
	bool t_err = false;
	const char *f;

	reset_mock();
	tx_max_temp_c = 85;
	tx_max_bias_ma = 80U;
	assert(rtl9603d_laser_try_enable(&g_pon, NULL, false, true) == 0);
	/* Two failed reads latch fault without cutting TX yet; valid read clears. */
	f = rtl9603d_ddm_fault_reason(0, false, 0, false, &t_err);
	assert(rtl9603d_tx_safety_step(&g_pon, f, t_err));
	assert(rtl9603d_tx_safety_step(&g_pon, f, t_err));
	assert(g_pon.laser_on && g_pon.telemetry_fault && g_pon.ddm_fail_cnt == 2U);
	assert(rtl9603d_tx_safety_step(&g_pon, NULL, false));
	assert(!g_pon.telemetry_fault && g_pon.ddm_fail_cnt == 0U);
	/* Three consecutive failures cut TX off permanently until cleared. */
	assert(rtl9603d_tx_safety_step(&g_pon, f, t_err));
	assert(rtl9603d_tx_safety_step(&g_pon, f, t_err));
	assert(!rtl9603d_tx_safety_step(&g_pon, f, t_err));
	assert(!g_pon.laser_on && !g_pon.laser_auth && g_pon.tx_tripped);
	assert(strcmp(g_pon.tx_trip_reason, "telemetry_unavailable") == 0);
	/* Unauthorized tx_power resume is a no-op; authorized fails closed. */
	assert(rtl9603d_tx_power_resume(&g_pon, f, t_err) == 0);
	rtl9603d_tx_safety_clear(&g_pon);
	g_pon.laser_auth = true;
	g_pon.laser_tx_held = true;
	assert(rtl9603d_tx_power_resume(&g_pon, f, t_err) == -EIO);
	assert(!g_pon.laser_on && !g_pon.laser_auth && g_pon.tx_tripped);
	assert(g_pon.telemetry_fault);
}

static void test_drain_errors_and_oam_mux(void)
{
	reset_mock();
	/* Cold init drain timeout clears pbo_ready and leaves GMII disabled. */
	g_hw.fail_drain = true;
	g_hw.fail_drain_q = 3U;
	assert(rtl9603d_pbo_init(&g_pon) == -ETIMEDOUT);
	assert(!g_pon.pbo_ready);
	assert(!(g_hw.regs[RTL9603D_PBO_US_TCONT_EN / 4U] & BIT(0)));
	assert(g_hw.regs[RTL9603D_PBO_US_SCH_QMAP(0) / 4U] == 0U);
	assert(!(g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] & RTL9603D_PBO_IO_GMII_EN_MASK));
	assert(rtl9603d_pbo_diag_sdk(&g_pon) == -ENODEV);
	/* Runtime SDK reset drain timeout must fail closed without re-enabling GMII. */
	g_pon.pbo_ready = true;
	g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] = 0x90101070U;
	assert(rtl9603d_pbo_diag_sdk(&g_pon) == -ETIMEDOUT);
	assert(!g_pon.pbo_ready);
	assert(!(g_hw.regs[RTL9603D_PBO_US_DMA_CTRL / 4U] & RTL9603D_PBO_IO_GMII_EN_MASK));

	/* Re-registration drain propagates both data and OAM queue timeouts. */
	reset_mock();
	assert(rtl9603d_pbo_init(&g_pon) == 0);
	g_hw.fail_drain = true;
	g_hw.fail_drain_q = 2U;
	assert(rtl9603d_epon_reg_drain(&g_pon, 0U) == -ETIMEDOUT);
	g_hw.fail_drain_q = rtl9603d_epon_oam_flow(0U);
	assert(rtl9603d_epon_reg_drain(&g_pon, 0U) == -ETIMEDOUT);
	g_hw.fail_drain = false;
	assert(rtl9603d_epon_reg_drain(&g_pon, 0U) == 0);

	/* OAM mux / parser errors propagate without flipping software state. */
	g_hw.fail_oam_mux_err = -EIO;
	assert(rtl9603d_epon_oam_hw_up(&g_pon) == -EIO);
	assert(!g_pon.oam_up);
	g_hw.fail_oam_mux_err = 0;
	assert(rtl9603d_epon_oam_hw_up(&g_pon) == 0);
	assert(g_pon.oam_up);
	g_hw.fail_oam_parser_err = -EIO;
	assert(rtl9603d_epon_oam_hw_loopback(&g_pon, true) == -EIO);
	assert(!g_pon.loopback);
	g_hw.fail_oam_parser_err = 0;
	assert(rtl9603d_epon_oam_hw_loopback(&g_pon, true) == 0);
	assert(g_pon.loopback);
}

static void oam_ring_push(u32 *seq, u32 *valid)
{
	struct rtl9603d_oam_log_entry *e = &g_oam_ring[*seq % OAM_DUMP_SLOTS];

	e->seq = (*seq)++;
	e->valid = 1U;
	if (*valid < OAM_DUMP_SLOTS)
		(*valid)++;
}

static void test_oam_dump_seq_rollover(void)
{
	u32 seq = 0U, valid = 0U, n, i;

	memset(g_oam_ring, 0, sizeof(g_oam_ring));
	assert(rtl9603d_oam_ring_snapshot(g_oam_ring, seq, valid, g_oam_snap) == 0U);
	for (i = 0; i < 3U; i++)
		oam_ring_push(&seq, &valid);
	n = rtl9603d_oam_ring_snapshot(g_oam_ring, seq, valid, g_oam_snap);
	assert(n == 3U && g_oam_snap[0].seq == 0U && g_oam_snap[2].seq == 2U);

	/* Simulate pre-wrap saturation then rollover past 0xffffffffU -> 0x00000002U. */
	memset(g_oam_ring, 0, sizeof(g_oam_ring));
	seq = 0xfffffff9U;
	valid = 0U;
	for (i = 0; i < 10U; i++)
		oam_ring_push(&seq, &valid);
	assert(seq == 3U && valid == OAM_DUMP_SLOTS);
	n = rtl9603d_oam_ring_snapshot(g_oam_ring, seq, valid, g_oam_snap);
	assert(n == OAM_DUMP_SLOTS);
	for (i = 0; i < n; i++) {
		u32 expected = (u32)(0xfffffffbU + i);

		assert(g_oam_snap[i].valid == 1U && g_oam_snap[i].seq == expected);
	}
}

int main(void)
{
	test_cold_pbo_init_order();
	test_diag_sdk_and_runtime_pbo_init();
	test_init_timeouts_trigger_cutoff();
	test_wedge_rx_err_and_wraparound();
	test_wedge_reg_loop_and_false_positives();
	test_wedge_cooldown_and_budget();
	test_ddm_fail_closed_enable();
	test_ddm_active_loss_and_resume();
	test_drain_errors_and_oam_mux();
	test_oam_dump_seq_rollover();
	puts("test_pbo_init: PASS (10/10)");
	return 0;
}
