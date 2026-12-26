// SPDX-License-Identifier: GPL-2.0-only
/* BB/RF/RFE3 initialization, XCAP ramp, ETSI TXAGC clamping, LCK, and CH/BW control. */
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/string.h>

#include "rtl8192fe.h"
#include "tables.h"

u32 rtl92fe_get_bb_reg(struct rtl92fe_priv *priv, u16 reg, u32 mask)
{
	u32 val;

	if (!mask)
		return 0;
	val = rtl_r32(priv, reg);
	if (mask == 0xffffffffu)
		return val;
	return (val & mask) >> __ffs(mask);
}

void rtl92fe_set_bb_reg(struct rtl92fe_priv *priv, u16 reg, u32 mask, u32 val)
{
	u32 orig, shift;

	if (!mask)
		return;
	if (mask == 0xffffffffu) {
		rtl_w32(priv, reg, val);
		return;
	}
	orig = rtl_r32(priv, reg);
	shift = __ffs(mask);
	orig = (orig & ~mask) | ((val << shift) & mask);
	rtl_w32(priv, reg, orig);
}

u32 rtl92fe_get_rf_reg(struct rtl92fe_priv *priv, u8 path, u8 addr, u32 mask)
{
	u16 base = (path == 0) ? 0x2800u : 0x2c00u;
	u32 val;

	if (!mask)
		return 0;
	val = rtl_r32(priv, base + ((addr & 0xffu) << 2)) & 0x000fffffu;
	if (mask == 0x000fffffu || mask == 0xffffffffu)
		return val;
	return (val & mask) >> __ffs(mask);
}

void rtl92fe_set_rf_reg(struct rtl92fe_priv *priv, u8 path, u8 addr, u32 mask, u32 val)
{
	u16 pi_reg = (path == 0) ? REG_FPGA0_XA_LSSI_PARA : REG_FPGA0_XB_LSSI_PARA;

	mask &= 0x000fffffu;
	if (!mask)
		return;
	if (mask != 0x000fffffu) {
		u32 orig = rtl92fe_get_rf_reg(priv, path, addr, 0x000fffffu);
		u32 shift = __ffs(mask);

		val = (orig & ~mask) | ((val << shift) & mask);
	}
	rtl_w32(priv, pi_reg, ((u32)(addr & 0xffu) << 20) | (val & 0x000fffffu));
	udelay(1);
}

static inline int rtl92fe_sign_offset(u8 base, u8 nib)
{
	int b = (int)base;

	if (nib & 0x08u)
		return b - (int)(0x10u - (nib & 0x0fu));
	return b + (int)(nib & 0x0fu);
}

static inline u8 rtl92fe_clamp_pwr(int v)
{
	if (v < 0)
		return 0;
	if (v > 0x3f)
		return 0x3f;
	return (u8)v;
}

static u8 rtl92fe_txagc_cap(int ref, int delta, u8 attenuation)
{
	return rtl92fe_clamp_pwr(rtl92fe_clamp_pwr(ref) + delta - attenuation);
}

static u32 rtl92fe_txagc_word(int base, const int *offsets, u8 cap)
{
	u32 word = 0;
	int i;

	for (i = 0; i < 4; i++)
		word = (word << 8) | min(rtl92fe_clamp_pwr(base + offsets[i]), cap);
	return word;
}

static void rtl92fe_write_txagc_rates(struct rtl92fe_priv *priv,
				     u16 low_reg, u16 high_reg, int base,
				     const int offsets[8], int delta)
{
	u8 cap = rtl92fe_txagc_cap(base + offsets[4], delta, priv->tx_pwr_atten);

	rtl_w32(priv, low_reg, rtl92fe_txagc_word(base, offsets, cap));
	rtl_w32(priv, high_reg, rtl92fe_txagc_word(base, offsets + 4, cap));
}

static void rtl92fe_ramp_xcap(struct rtl92fe_priv *priv, int org, u8 target_xcap)
{
	int step = (org > target_xcap) ? -1 : 1;
	int cur;

	for (cur = org; ; cur += step) {
		rtl92fe_set_bb_reg(priv, REG_AFE_CTRL1, 0x7e000000u, (u32)cur & 0x3fu);
		rtl92fe_set_bb_reg(priv, REG_AFE_CTRL2, 0x0000007eu, (u32)cur & 0x3fu);
		usleep_range(10, 20);
		if (cur == target_xcap)
			break;
	}
}

static bool rtl92fe_reg32_invalid(u32 val)
{
	return val == 0xffffffffu || val == RTL92FE_PWR_GATED32;
}

static int rtl92fe_program_xcap(struct rtl92fe_priv *priv, u8 target_xcap)
{
	u32 raw1, raw2, rb1, rb2;
	int org;

	if (pci_channel_offline(priv->pdev))
		return -EIO;

	raw1 = rtl_r32(priv, REG_AFE_CTRL1);
	if (rtl92fe_reg32_invalid(raw1))
		return -EIO;
	org = (raw1 & 0x7e000000u) >> 25;
	rtl92fe_ramp_xcap(priv, org, target_xcap);

	raw1 = rtl_r32(priv, REG_AFE_CTRL1);
	raw2 = rtl_r32(priv, REG_AFE_CTRL2);
	if (rtl92fe_reg32_invalid(raw1) || rtl92fe_reg32_invalid(raw2) ||
	    pci_channel_offline(priv->pdev))
		return -EIO;
	rb1 = (raw1 & 0x7e000000u) >> 25;
	rb2 = (raw2 & 0x0000007eu) >> 1;
	if (rb1 != target_xcap || rb2 != target_xcap) {
		pci_err(priv->pdev, "XCAP register readback did not match calibration\n");
		return -EIO;
	}
	return 0;
}

static void rtl92fe_program_txagc_etsi(struct rtl92fe_priv *priv, u8 ch, u8 bw)
{
	const u8 tgpwr_cck = 44;  /* PHY_REG_PG 22 dBm * 2 */
	const u8 tgpwr_ofdm = 38; /* PHY_REG_PG 54M 19 dBm * 2 */
	const u8 tgpwr_ht1s = 36; /* PHY_REG_PG MCS7 18 dBm * 2 */
	const u8 tgpwr_ht2s = 36; /* PHY_REG_PG MCS15 18 dBm * 2 */
	static const int ofdm_offs[8] = { 6, 6, 6, 6, 0, 2, 4, 6 };
	static const int ht_offs[8]   = { 6, 6, 6, 6, 0, 2, 4, 6 };
	int ch_idx = clamp_t(int, ch, 1, 14) - 1;
	u8 cck_a, cck_b, ht40_a, ht40_b, diff_ofdm, diff_ht20, diff_2s, tx2;
	int base_a, base_b;
	int lmt_cck, lmt_ofdm, lmt_ht1s, lmt_ht2s;
	u32 cck_word;

	if (priv->cal_loaded) {
		cck_a = rtl92fe_clamp_pwr((int)priv->cal.cck_a[ch_idx] +
					  priv->ther_ofs_cck[0]);
		cck_b = rtl92fe_clamp_pwr((int)priv->cal.cck_b[ch_idx] +
					  priv->ther_ofs_cck[1]);
		ht40_a = rtl92fe_clamp_pwr((int)priv->cal.ht40_1s_a[ch_idx] +
					   priv->ther_ofs_ofdm[0]);
		ht40_b = rtl92fe_clamp_pwr((int)priv->cal.ht40_1s_b[ch_idx] +
					   priv->ther_ofs_ofdm[1]);
		diff_ofdm = priv->cal.diff_ofdm[ch_idx];
		diff_ht20 = priv->cal.diff_ht20[ch_idx];
		diff_2s = priv->cal.diff_ht40_2s[ch_idx];
		tx2 = priv->cal.tx2path ? 1 : 0;
	} else {
		/* Conservative fallback if calibration blob was absent */
		cck_a = cck_b = 26;
		ht40_a = ht40_b = 26;
		diff_ofdm = 0;
		diff_ht20 = 0;
		diff_2s = 0;
		tx2 = 1;
	}

	/* TXPWR_LMT_92FE_type3 ETSI (IN): 20M CCK=13dBm, OFDM/HT=15dBm; 40M HT=13dBm */
	lmt_cck = 26 - (tx2 ? 6 : 0);
	lmt_ofdm = 30 - (tx2 ? 6 : 0);
	if (bw) {
		lmt_ht1s = 26 - (tx2 ? 6 : 0);
		lmt_ht2s = 26;
	} else {
		lmt_ht1s = 30 - (tx2 ? 6 : 0);
		lmt_ht2s = 30;
	}

	/* Publish only capped entries, including during live thermal updates. */
	cck_a = min(cck_a, rtl92fe_txagc_cap(cck_a, lmt_cck - tgpwr_cck,
					    priv->tx_pwr_atten));
	cck_b = min(cck_b, rtl92fe_txagc_cap(cck_b, lmt_cck - tgpwr_cck,
					    priv->tx_pwr_atten));
	rtl92fe_set_bb_reg(priv, REG_BB_TXAGC_A_CCK1_N, 0x0000ff00u, cck_a);
	cck_word = ((u32)cck_b << 16) | ((u32)cck_b << 8) | cck_b;
	rtl92fe_set_bb_reg(priv, REG_BB_TXAGC_B_CCK5_1_N, 0xffffff00u, cck_word);
	cck_word = ((u32)cck_a << 24) | ((u32)cck_a << 16) |
		   ((u32)cck_a << 8) | cck_b;
	rtl_w32(priv, REG_BB_TXAGC_A_CCK11_2_B_CCK11_N, cck_word);

	base_a = rtl92fe_sign_offset(ht40_a, diff_ofdm & 0x0fu);
	base_b = rtl92fe_sign_offset(ht40_b, diff_ofdm >> 4);
	rtl92fe_write_txagc_rates(priv, REG_BB_TXAGC_A_RATE18_06_N,
				 REG_BB_TXAGC_A_RATE54_24_N, base_a, ofdm_offs,
				 lmt_ofdm - tgpwr_ofdm);
	rtl92fe_write_txagc_rates(priv, REG_BB_TXAGC_B_RATE18_06_N,
				 REG_BB_TXAGC_B_RATE54_24_N, base_b, ofdm_offs,
				 lmt_ofdm - tgpwr_ofdm);

	base_a = bw ? ht40_a : rtl92fe_sign_offset(ht40_a, diff_ht20 & 0x0fu);
	base_b = bw ? ht40_b : rtl92fe_sign_offset(ht40_b, diff_ht20 >> 4);
	rtl92fe_write_txagc_rates(priv, REG_BB_TXAGC_A_MCS03_MCS00_N,
				 REG_BB_TXAGC_A_MCS07_MCS04_N, base_a, ht_offs,
				 lmt_ht1s - tgpwr_ht1s);
	base_a = rtl92fe_sign_offset(rtl92fe_clamp_pwr(base_a), diff_2s & 0x0fu);
	rtl92fe_write_txagc_rates(priv, REG_BB_TXAGC_A_MCS11_MCS08_N,
				 REG_BB_TXAGC_A_MCS15_MCS12_N, base_a, ht_offs,
				 lmt_ht2s - tgpwr_ht2s);

	rtl92fe_write_txagc_rates(priv, REG_BB_TXAGC_B_MCS03_MCS00_N,
				 REG_BB_TXAGC_B_MCS07_MCS04_N, base_b, ht_offs,
				 lmt_ht1s - tgpwr_ht1s);
	base_b = rtl92fe_sign_offset(rtl92fe_clamp_pwr(base_b), diff_2s >> 4);
	rtl92fe_write_txagc_rates(priv, REG_BB_TXAGC_B_MCS11_MCS08_N,
				 REG_BB_TXAGC_B_MCS15_MCS12_N, base_b, ht_offs,
				 lmt_ht2s - tgpwr_ht2s);
}

static int rtl92fe_lck_calibrate(struct rtl92fe_priv *priv)
{
	u32 reg_ce4, lc_cal;
	u8 tmp_d03, saved_txpause = 0;
	int cnt;

	if (pci_channel_offline(priv->pdev)) {
		priv->lck_ok = false;
		return -ENODEV;
	}

	reg_ce4 = rtl92fe_get_bb_reg(priv, 0x0ce4, BIT(31) | BIT(30));
	rtl92fe_set_bb_reg(priv, 0x0ce4, BIT(31) | BIT(30), 0x0u);

	tmp_d03 = rtl_r8(priv, 0x0d03);
	if ((tmp_d03 & 0x70u) != 0) {
		rtl_w8(priv, 0x0d03, tmp_d03 & 0x8fu);
	} else {
		saved_txpause = rtl_r8(priv, REG_TXPAUSE);
		rtl_w8(priv, REG_TXPAUSE, 0xffu);
	}

	lc_cal = rtl92fe_get_rf_reg(priv, 0, 0x18, 0x000fffffu) & ~0x08000u;
	rtl92fe_set_rf_reg(priv, 0, 0x18, 0x000fffffu, lc_cal | 0x08000u);

	for (cnt = 0; cnt < 100; cnt++) {
		u32 r18;
		u16 rf_base_reg = 0x2800u + (0x18u << 2);

		if (pci_channel_offline(priv->pdev) ||
		    rtl92fe_reg32_invalid(rtl_r32(priv, rf_base_reg))) {
			priv->lck_ok = false;
			return -EIO;
		}
		r18 = rtl92fe_get_rf_reg(priv, 0, 0x18, 0x000fffffu);
		if (!((r18 >> 15) & 0x1u))
			break;
		usleep_range(10000, 11000);
	}
	rtl92fe_set_rf_reg(priv, 0, 0x18, 0x000fffffu, lc_cal);

	if ((tmp_d03 & 0x70u) != 0)
		rtl_w8(priv, 0x0d03, tmp_d03);
	else
		rtl_w8(priv, REG_TXPAUSE, saved_txpause);

	rtl92fe_set_bb_reg(priv, 0x0ce4, BIT(31) | BIT(30), reg_ce4);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_RFMOD, BIT(25), 0x0u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_RFMOD, BIT(25), 0x1u);

	if (cnt >= 100) {
		priv->lck_ok = false;
		pci_err(priv->pdev, "LCK calibration timeout\n");
		return -ETIMEDOUT;
	}
	priv->lck_ok = true;
	return 0;
}

static void rtl92fe_spur_csi_mask(struct rtl92fe_priv *priv, u8 ch, u8 bw)
{
	/* Match phydm_hal_api8192f.c for rfe_type == 3 */
	if (bw == 0 && ch == 13) {
		rtl_w32(priv, 0x0d40, 0x06000000u);
		rtl_w32(priv, 0x0d44, 0x00000000u);
		rtl_w32(priv, 0x0d48, 0x00000000u);
		rtl_w32(priv, 0x0d4c, 0x00000000u);
		rtl92fe_set_bb_reg(priv, REG_CSI_MASK_ENABLE, BIT(28), 0x1u);
	} else if (bw == 1 && ch == 11) {
		rtl_w32(priv, 0x0d40, 0x00000000u);
		rtl_w32(priv, 0x0d44, 0x04000000u);
		rtl_w32(priv, 0x0d48, 0x00000000u);
		rtl_w32(priv, 0x0d4c, 0x00000000u);
		rtl92fe_set_bb_reg(priv, REG_CSI_MASK_ENABLE, BIT(28), 0x1u);
	} else {
		rtl_w32(priv, 0x0d40, 0x00000000u);
		rtl_w32(priv, 0x0d44, 0x00000000u);
		rtl_w32(priv, 0x0d48, 0x00000000u);
		rtl_w32(priv, 0x0d4c, 0x00000000u);
		rtl92fe_set_bb_reg(priv, REG_CSI_MASK_ENABLE, BIT(28), 0x0u);
	}
}

static bool rtl92fe_bar_ready(struct rtl92fe_priv *priv)
{
	u32 val = rtl_r32(priv, 0x05f8);

	return val != 0xffffffffu && val != RTL92FE_PWR_GATED32 &&
	       !pci_channel_offline(priv->pdev);
}

static void rtl92fe_restore_txpause(struct rtl92fe_priv *priv, u8 txpause)
{
	u8 restore = txpause & (u8)~BIT(6);

	if (priv->scanning || (txpause & BIT(6)))
		restore |= BIT(6);
	rtl_w8(priv, REG_TXPAUSE, restore);
}

static int rtl92fe_pause_and_drain_tx(struct rtl92fe_priv *priv, u8 ch,
				      u8 *txpause_out)
{
	u8 txpause = rtl_r8(priv, REG_TXPAUSE);
	u32 pend = 0;
	int i;

	if (!rtl92fe_bar_ready(priv))
		return -EIO;
	rtl_w8(priv, REG_TXPAUSE, txpause | 0x5fu);
	for (i = 0; i < 100; i++) {
		pend = rtl_r32(priv, 0x05f8);
		if (!pend)
			break;
		if (pend == 0xffffffffu || pend == RTL92FE_PWR_GATED32 ||
		    pci_channel_offline(priv->pdev))
			return -EIO;
		udelay(20);
	}
	if (pend) {
		if (!rtl92fe_bar_ready(priv))
			return -EIO;
		rtl92fe_restore_txpause(priv, txpause);
		priv->tx_drain_timeout_cnt++;
		dev_warn_ratelimited(&priv->pdev->dev,
				     "channel %u switch drain timeout (0x05f8=0x%08x)\n",
				     ch, pend);
		return -ETIMEDOUT;
	}
	*txpause_out = txpause;
	return 0;
}

static void rtl92fe_program_rf_bw(struct rtl92fe_priv *priv, u8 ch,
				  bool bw_mode, u8 pri_ch)
{
	u32 rf18 = rtl92fe_get_rf_reg(priv, 0, 0x18, 0x000fffffu);
	u32 bw_bit = bw_mode ? 0x1u : 0x0u;

	rf18 = (rf18 & ~0x3ffu) | (ch & 0x0fu);
	rtl_w8(priv, REG_USTIME_TSF, 0x50);
	rtl_w8(priv, REG_USTIME_EDCA, 0x50);

	rtl92fe_set_bb_reg(priv, 0x0ce4, BIT(31) | BIT(30), 0x0u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_RFMOD, BIT(0), bw_bit);
	rtl92fe_set_bb_reg(priv, 0x0900, BIT(0), bw_bit);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_RFMOD, BIT(10) | BIT(9) | BIT(8), 0x4u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_RFMOD, BIT(13) | BIT(12), 0x2u);
	rtl92fe_set_bb_reg(priv, 0x0ca4, BIT(27) | BIT(26), 0x2u);
	if (bw_mode)
		rtl92fe_set_bb_reg(priv, 0x0a00, BIT(4), (pri_ch == 1) ? 0x1u : 0x0u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_RFMOD, BIT(24), 0x1u);

	/* DFIR stage 0 = 3, disable stage 1 for BW40 */
	rtl92fe_set_bb_reg(priv, 0x0e24, BIT(21) | BIT(20), 0x2u);
	rtl92fe_set_bb_reg(priv, 0x0c10, BIT(29) | BIT(28), 0x2u);
	if (bw_mode) {
		u8 sc_reg = rtl_r8(priv, REG_DATA_SC) & 0xf0u;

		rf18 &= ~(BIT(11) | BIT(10));
		rf18 |= BIT(11);
		rtl92fe_set_bb_reg(priv, 0x0948, BIT(8), 0x0u);
		rtl92fe_set_bb_reg(priv, 0x0948, 0xffu, 0x03u);
		rtl_w8(priv, REG_DATA_SC, sc_reg | (pri_ch & 0x0fu));
	} else {
		rf18 |= (BIT(11) | BIT(10));
		rtl92fe_set_bb_reg(priv, 0x0948, BIT(8), 0x1u);
		rtl92fe_set_bb_reg(priv, 0x0948, 0xffu, 0xa3u);
		rtl_w8(priv, REG_DATA_SC, rtl_r8(priv, REG_DATA_SC) & 0xf0u);
	}

	rtl92fe_set_rf_reg(priv, 0, 0x18, 0x000fffffu, rf18);
	rtl92fe_set_rf_reg(priv, 1, 0x18, 0x000fffffu, rf18);
}

static void rtl92fe_apply_rf_channel(struct rtl92fe_priv *priv, u8 ch,
				     bool bw_mode, u8 pri_ch)
{
	if (priv->hw_started && bw_mode == !!priv->cur_bw && pri_ch == priv->cur_primary_ch) {
		/* Match OEM SwChnl: update RF 0x18[7:0] only when BW/pri_ch unchanged. */
		rtl92fe_set_rf_reg(priv, 0, 0x18, 0xffu, ch);
		rtl92fe_set_rf_reg(priv, 1, 0x18, 0xffu, ch);
		return;
	}
	rtl92fe_program_rf_bw(priv, ch, bw_mode, pri_ch);
}

int rtl92fe_set_channel_bw(struct rtl92fe_priv *priv, u8 channel, u8 bw, u8 pri_ch, u8 pri_rx_ch)
{
	u8 ch = clamp_t(u8, channel, 1, 13);
	u8 rx_ch = clamp_t(u8, pri_rx_ch ? pri_rx_ch : ch, 1, 13);
	bool bw_mode = !!bw;
	bool pause = priv->hw_started;
	u8 txpause = 0;

	if (pci_channel_offline(priv->pdev))
		return -ENODEV;

	/* Verify BAR accessibility before reading/writing REG_TXPAUSE. */
	if (!rtl92fe_bar_ready(priv))
		return -EIO;

	if (pause) {
		int rc = rtl92fe_pause_and_drain_tx(priv, ch, &txpause);

		if (rc)
			return rc;
	}
	if (!rtl92fe_bar_ready(priv))
		return -EIO;

	rtl92fe_apply_rf_channel(priv, ch, bw_mode, pri_ch);

	priv->cur_channel = ch;
	priv->cur_bw = (u8)bw_mode;
	priv->cur_primary_ch = pri_ch;
	rtl92fe_spur_csi_mask(priv, ch, (u8)bw_mode);
	rtl92fe_program_txagc_etsi(priv, ch, (u8)bw_mode);
	/* Publish RX primary channel before releasing TXPAUSE / re-arming IRQs. */
	WRITE_ONCE(priv->cur_rx_ch, rx_ch);
	if (!rtl92fe_bar_ready(priv))
		return -EIO;
	if (pause)
		rtl92fe_restore_txpause(priv, txpause);
	return 0;
}

void rtl92fe_phy_update_txpower_state(struct rtl92fe_priv *priv, int dbm)
{
	int atten;

	if (dbm <= -10)
		atten = 60;
	else if (dbm >= 20)
		atten = 0;
	else
		atten = (20 - dbm) * 2;

	priv->txpower_dbm = (s16)clamp_t(int, dbm, -10, 20);
	priv->tx_pwr_atten = (u8)clamp_t(int, atten, 0, 63);
}

void rtl92fe_phy_set_txpower(struct rtl92fe_priv *priv, int dbm)
{
	rtl92fe_phy_update_txpower_state(priv, dbm);
	if (priv->hw_started && !pci_channel_offline(priv->pdev))
		rtl92fe_program_txagc_etsi(priv,
					   priv->cur_channel ? priv->cur_channel : 6,
					   priv->cur_bw);
}

/* RFE3 thermal delta-swing tables matching OEM halhwimg8192f_rf.c */
static const u8 rfe3_delta_2ga_p[30] = {
	0, 0, 0, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3,
	4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4
};
static const u8 rfe3_delta_2ga_n[30] = {
	0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5,
	5, 5, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7
};
static const u8 rfe3_delta_2gb_p[30] = {
	0, 0, 0, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3,
	4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4
};
static const u8 rfe3_delta_2gb_n[30] = {
	0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5,
	5, 5, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7
};
static const u8 rfe3_delta_ccka_p[30] = {
	0, 0, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 4, 4, 4, 5,
	5, 5, 6, 6, 7, 8, 8, 8, 8, 8, 8, 8, 8, 8
};
static const u8 rfe3_delta_ccka_n[30] = {
	0, 0, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 4, 4, 5, 5,
	6, 6, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8
};
static const u8 rfe3_delta_cckb_p[30] = {
	0, 0, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 4, 4, 4, 5,
	5, 5, 6, 6, 7, 8, 8, 8, 8, 8, 8, 8, 8, 8
};
static const u8 rfe3_delta_cckb_n[30] = {
	0, 0, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 4, 4, 5, 5,
	6, 6, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8
};

#define RTL92FE_RF_THER_REG		0x42u
#define RTL92FE_RF_THER_TRIG_MASK	(BIT(17) | BIT(16))
#define RTL92FE_RF_THER_TRIG_VAL	0x3u
#define RTL92FE_RF_THER_VAL_MASK	0xfc00u
#define RTL92FE_THER_AVG_WINDOW		4u
#define RTL92FE_THER_AVG_MASK		(RTL92FE_THER_AVG_WINDOW - 1u)
#define RTL92FE_THER_AVG_WEIGHT		4u
#define RTL92FE_THER_DELTA_MAX		29
#define RTL92FE_THER_DEFAULT_CH		6u

void rtl92fe_thermal_reset(struct rtl92fe_priv *priv)
{
	priv->ther_triggered = false;
	priv->ther_valid = false;
	memset(priv->ther_avg, 0, sizeof(priv->ther_avg));
	priv->ther_avg_idx = 0;
	priv->ther_last_raw = 0;
	priv->ther_cur = 0;
	priv->ther_delta = 0;
	priv->ther_last_jiffies = 0;
	priv->ther_ofs_cck[0] = 0;
	priv->ther_ofs_cck[1] = 0;
	priv->ther_ofs_ofdm[0] = 0;
	priv->ther_ofs_ofdm[1] = 0;
}

static u8 rtl92fe_thermal_avg(struct rtl92fe_priv *priv, u8 val)
{
	u32 avg_sum = 0, avg_cnt = 0;
	u8 avg;
	u32 i;

	priv->ther_avg[priv->ther_avg_idx] = val;
	priv->ther_avg_idx = (priv->ther_avg_idx + 1u) & RTL92FE_THER_AVG_MASK;
	for (i = 0; i < RTL92FE_THER_AVG_WINDOW; i++) {
		if (priv->ther_avg[i]) {
			avg_sum += priv->ther_avg[i];
			avg_cnt++;
		}
	}
	avg = (u8)((avg_sum + (u32)val * RTL92FE_THER_AVG_WEIGHT) /
		   (avg_cnt + RTL92FE_THER_AVG_WEIGHT));
	priv->ther_cur = avg;
	return avg;
}

static void rtl92fe_thermal_update_offsets(struct rtl92fe_priv *priv, u8 avg)
{
	int signed_delta = (int)avg - (int)priv->cal.ther;
	int delta = abs(signed_delta);
	int idx = min_t(int, delta, RTL92FE_THER_DELTA_MAX);
	s8 new_cck[2], new_ofdm[2];
	u8 ch;

	priv->ther_delta = (s16)signed_delta;
	if (avg >= priv->cal.ther) {
		new_ofdm[0] = (s8)rfe3_delta_2ga_p[idx];
		new_ofdm[1] = (s8)rfe3_delta_2gb_p[idx];
		new_cck[0] = (s8)rfe3_delta_ccka_p[idx];
		new_cck[1] = (s8)rfe3_delta_cckb_p[idx];
	} else {
		new_ofdm[0] = -(s8)rfe3_delta_2ga_n[idx];
		new_ofdm[1] = -(s8)rfe3_delta_2gb_n[idx];
		new_cck[0] = -(s8)rfe3_delta_ccka_n[idx];
		new_cck[1] = -(s8)rfe3_delta_cckb_n[idx];
	}

	if (memcmp(new_cck, priv->ther_ofs_cck, sizeof(new_cck)) == 0 &&
	    memcmp(new_ofdm, priv->ther_ofs_ofdm, sizeof(new_ofdm)) == 0)
		return;

	memcpy(priv->ther_ofs_cck, new_cck, sizeof(new_cck));
	memcpy(priv->ther_ofs_ofdm, new_ofdm, sizeof(new_ofdm));
	ch = priv->cur_channel ? clamp_t(u8, priv->cur_channel, 1, 13) :
				 RTL92FE_THER_DEFAULT_CH;
	rtl92fe_program_txagc_etsi(priv, ch, priv->cur_bw);
}

void rtl92fe_thermal_track(struct rtl92fe_priv *priv)
{
	u32 rf42;
	u8 val, avg;

	if (!priv->running || !priv->hw_started || priv->scanning ||
	    !priv->cal_loaded || !priv->cal.ther ||
	    pci_channel_offline(priv->pdev))
		return;

	rf42 = rtl_r32(priv, 0x2800u + (RTL92FE_RF_THER_REG << 2));
	if (rtl92fe_reg32_invalid(rf42))
		return;

	if (!priv->ther_triggered) {
		rtl92fe_set_rf_reg(priv, 0, RTL92FE_RF_THER_REG,
				   RTL92FE_RF_THER_TRIG_MASK,
				   RTL92FE_RF_THER_TRIG_VAL);
		priv->ther_triggered = true;
		return;
	}

	val = (u8)((rf42 & RTL92FE_RF_THER_VAL_MASK) >>
		   __ffs(RTL92FE_RF_THER_VAL_MASK));
	rtl92fe_set_rf_reg(priv, 0, RTL92FE_RF_THER_REG,
			   RTL92FE_RF_THER_TRIG_MASK, RTL92FE_RF_THER_TRIG_VAL);
	if (!val)
		return;

	priv->ther_last_raw = val;
	priv->ther_last_jiffies = jiffies;
	priv->ther_valid = true;
	avg = rtl92fe_thermal_avg(priv, val);
	rtl92fe_thermal_update_offsets(priv, avg);
}

static void rtl92fe_load_rf_table(struct rtl92fe_priv *priv, u8 path,
				  const struct r15_reg32_pair *tbl, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		u16 reg = tbl[i].reg;

		/* Vendor RF table uses 0x0ffe (50 ms) and 0x00fe (100 us) delay opcodes. */
		if (reg == 0x0ffeu)
			msleep(50);
		else if (reg == 0x00feu)
			usleep_range(100, 150);
		else
			rtl92fe_set_rf_reg(priv, path, (u8)(reg & 0xffu),
					   0x000fffffu, tbl[i].val);
	}
}

int rtl92fe_phy_init(struct rtl92fe_priv *priv, u8 ch)
{
	size_t i;
	int rc;

	if (pci_channel_offline(priv->pdev))
		return -ENODEV;

	/* Note: table applies vendor MAC defaults (incl. 0x04ca/cb = 0x3c3c max aggr). */
	for (i = 0; i < ARRAY_SIZE(r15_92fe_mac_reg_rfe3); i++)
		rtl_w8(priv, r15_92fe_mac_reg_rfe3[i].reg, r15_92fe_mac_reg_rfe3[i].val);

	rtl92fe_set_bb_reg(priv, 0x0024, BIT(24), 0x1u);
	rtl_w16(priv, REG_SYS_FUNC_EN,
		rtl_r16(priv, REG_SYS_FUNC_EN) | BIT_FEN_BB_GLB_RSTN | BIT_FEN_BBRSTB);
	rtl_w8(priv, REG_RF_CTRL, 0x07u);
	rtl_w8(priv, 0x007b, 0x07u);

	for (i = 0; i < ARRAY_SIZE(r15_92fe_phy_reg_rfe3); i++)
		rtl_w32(priv, r15_92fe_phy_reg_rfe3[i].reg, r15_92fe_phy_reg_rfe3[i].val);
	for (i = 0; i < ARRAY_SIZE(r15_92fe_agc_tab_rfe3); i++)
		rtl_w32(priv, r15_92fe_agc_tab_rfe3[i].reg, r15_92fe_agc_tab_rfe3[i].val);

	/* Enable 3-wire PI mode before RF table writes */
	rtl92fe_set_bb_reg(priv, REG_FPGA0_XA_HSSI_PARA2, BIT(9), 0x1u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_XB_HSSI_PARA2, BIT(9), 0x1u);

	rtl92fe_load_rf_table(priv, 0, r15_92fe_radioa_rfe3,
			      ARRAY_SIZE(r15_92fe_radioa_rfe3));
	rtl92fe_load_rf_table(priv, 1, r15_92fe_radiob_rfe3,
			      ARRAY_SIZE(r15_92fe_radiob_rfe3));

	/* Switch back to 2T2R TRX mode (BB_PATH_AB) */
	rtl92fe_set_bb_reg(priv, REG_FPGA0_RFMOD, BIT(13) | BIT(12), 0x2u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_XA_HSSI_PARA2, 0x0000000eu, 0x2u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_XB_HSSI_PARA2, 0x0000000eu, 0x2u);
	rtl92fe_set_bb_reg(priv, REG_FPGA0_TXINFO, 0x0000000fu, 0x3u);
	rtl92fe_set_bb_reg(priv, 0x080c, BIT(31), 0x0u);
	rtl92fe_set_bb_reg(priv, 0x0a04, 0xf0000000u, 0xcu);
	rtl92fe_set_bb_reg(priv, 0x090c, 0xffffffffu, 0x83321333u);

	if (priv->cal_loaded) {
		rc = rtl92fe_program_xcap(priv, priv->cal.xcap);
		if (rc)
			return rc;
	}

	/* Re-apply cached RCR and RRSR after r15_92fe_mac_reg_rfe3 low-byte init writes. */
	rtl92fe_set_rcr(priv, priv->rcr);
	rtl92fe_program_rrsr(priv);
	rtl_w8(priv, REG_RX_DRVINFO_SZ, 0x04);
	WRITE_ONCE(priv->cur_rx_ch, ch);
	rc = rtl92fe_set_channel_bw(priv, ch, 0, 0, ch);
	if (rc)
		return rc;
	rc = rtl92fe_lck_calibrate(priv);
	if (rc)
		return rc;
	rc = rtl92fe_iq_calibrate(priv);
	if (rc)
		return rc;

	pci_info(priv->pdev, "PHY init done ch=%u RF_A_18=0x%05x RF_B_18=0x%05x\n",
		 priv->cur_channel,
		 rtl92fe_get_rf_reg(priv, 0, 0x18, 0x000fffffu),
		 rtl92fe_get_rf_reg(priv, 1, 0x18, 0x000fffffu));
	return 0;
}
