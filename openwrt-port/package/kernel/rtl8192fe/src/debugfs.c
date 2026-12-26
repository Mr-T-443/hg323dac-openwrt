// SPDX-License-Identifier: GPL-2.0-only
/* Debugfs telemetry for RTL8192FE runtime counters, DMA state, IQK, and TXAGC. */
#include <linux/debugfs.h>
#include <linux/jiffies.h>
#include <linux/seq_file.h>

#include "rtl8192fe.h"

#ifdef CONFIG_DEBUG_FS

static void rtl92fe_dbg_stats_state(struct seq_file *s, struct rtl92fe_priv *priv)
{
	seq_printf(s, "hw_started: %u hw_failed: %u\n",
		   priv->hw_started ? 1 : 0, priv->hw_failed ? 1 : 0);
	seq_printf(s, "running: %u retuning: %u\n",
		   READ_ONCE(priv->running) ? 1 : 0,
		   READ_ONCE(priv->retuning) ? 1 : 0);
	seq_printf(s, "bcn_enabled: %u\n", priv->bcn_enabled ? 1 : 0);
	seq_printf(s, "channel: %u (rx_ch=%u bw=%u pri=%u bcn_int=%u) txpower: %d dBm (atten=%u)\n",
		   priv->cur_channel, priv->cur_rx_ch, priv->cur_bw ? 40 : 20,
		   priv->cur_primary_ch, priv->beacon_int,
		   priv->txpower_dbm, priv->tx_pwr_atten);
	seq_printf(s, "mac0: %pM mac1: %pM\n",
		   priv->mac_addrs[0], priv->mac_addrs[1]);
}

static void rtl92fe_dbg_stats_counters(struct seq_file *s, struct rtl92fe_priv *priv)
{
	/* DMA and interrupt observations, not air-ACK or retry metrics. */
	seq_printf(s, "irq: %llu rx_ok: %llu rx_rdu: %llu rx_drop: %llu\n",
		   READ_ONCE(priv->irq_cnt), READ_ONCE(priv->rx_ok_cnt),
		   READ_ONCE(priv->rx_rdu_cnt), READ_ONCE(priv->rx_drop_cnt));
	seq_printf(s, "tx_dma_reclaimed: %lld tx_dma_noack_requested: %lld tx_bd_err: %llu tx_stall: %llu cam_err: %llu bcn_ok: %llu bcn_err: %llu tag_err: %llu rx_err: %llu c2h_rx: %llu drain_tmo: %llu\n",
		   (s64)atomic64_read(&priv->tx_dma_reclaimed_cnt),
		   (s64)atomic64_read(&priv->tx_dma_noack_requested_cnt),
		   READ_ONCE(priv->tx_bd_err_cnt), READ_ONCE(priv->tx_stall_cnt),
		   READ_ONCE(priv->cam_err_cnt),
		   READ_ONCE(priv->tx_bcn_ok_cnt), READ_ONCE(priv->tx_bcn_err_cnt),
		   READ_ONCE(priv->rx_tag_mismatch), READ_ONCE(priv->rx_err_cnt),
		   READ_ONCE(priv->rx_c2h_cnt), READ_ONCE(priv->tx_drain_timeout_cnt));
	seq_printf(s, "tx_dma_status_requested: %lld tx_bench_assumed_ack: %lld\n",
		   (s64)atomic64_read(&priv->tx_dma_status_requested_cnt),
		   (s64)atomic64_read(&priv->tx_bench_assumed_ack_cnt));
	seq_printf(s, "bcn_desc_busy: %lld\n",
		   (s64)atomic64_read(&priv->bcn_desc_busy_cnt));
	seq_printf(s, "last_data_tx_rate: 0x%02x last_data_tx_bw: %u last_data_tx_mcs: %d last_data_tx_sc: %u\n",
		   READ_ONCE(priv->last_data_tx_rate),
		   READ_ONCE(priv->last_data_tx_bw),
		   READ_ONCE(priv->last_data_tx_mcs),
		   READ_ONCE(priv->last_data_tx_sc));
	seq_printf(s, "last_data_tx_dw: dw3=0x%08x dw4=0x%08x dw5=0x%08x\n",
		   READ_ONCE(priv->last_data_tx_dw3),
		   READ_ONCE(priv->last_data_tx_dw4),
		   READ_ONCE(priv->last_data_tx_dw5));
	seq_printf(s, "tx_data_seeded_cnt: %lld tx_data_hw_ra_cnt: %lld\n",
		   (s64)atomic64_read(&priv->tx_data_seeded_cnt),
		   (s64)atomic64_read(&priv->tx_data_hw_ra_cnt));
	seq_printf(s, "c2h_rx_cnt: %llu c2h_last_cmd: 0x%02x c2h_last_seq: %u c2h_malformed_cnt: %llu c2h_irq_cnt: %llu\n",
		   READ_ONCE(priv->rx_c2h_cnt), READ_ONCE(priv->c2h_last_cmd),
		   READ_ONCE(priv->c2h_last_seq), READ_ONCE(priv->c2h_malformed_cnt),
		   READ_ONCE(priv->c2h_irq_cnt));
	seq_printf(s, "c2h_ccx_ok_cnt: %llu c2h_ccx_fail_cnt: %llu c2h_ccx_last_macid: %u c2h_ccx_last_swdef: %u c2h_ccx_last_state: %u\n",
		   READ_ONCE(priv->c2h_ccx_ok_cnt), READ_ONCE(priv->c2h_ccx_fail_cnt),
		   READ_ONCE(priv->c2h_ccx_last_macid), READ_ONCE(priv->c2h_ccx_last_swdef),
		   READ_ONCE(priv->c2h_ccx_last_state));
	seq_printf(s, "c2h_txrpt_cnt: %llu c2h_txrpt_ok_cnt: %llu c2h_txrpt_fail_cnt: %llu c2h_txrpt_last_macid: %u c2h_txrpt_last_rate: 0x%02x c2h_txretry_cnt: %llu\n",
		   READ_ONCE(priv->c2h_txrpt_cnt), READ_ONCE(priv->c2h_txrpt_ok_cnt),
		   READ_ONCE(priv->c2h_txrpt_fail_cnt), READ_ONCE(priv->c2h_txrpt_last_macid),
		   READ_ONCE(priv->c2h_txrpt_last_rate), READ_ONCE(priv->c2h_txretry_cnt));
	seq_printf(s, "rx_host_idx: %u rx_tag: 0x%04x lck_ok: %u iqk_ok: %u\n",
		   priv->rxq.host_idx, priv->rxq.rx_tag,
		   priv->lck_ok ? 1 : 0, priv->iqk_ok ? 1 : 0);
}

static void rtl92fe_dbg_stats_mgq(struct seq_file *s, const struct rtl92fe_priv *priv)
{
	u16 hw;

	if (!priv->txq[RTL92FE_Q_MGNT].bd)
		return;
	hw = READ_ONCE(priv->txq[RTL92FE_Q_MGNT].hw_idx) % RTL92FE_TX_RING_SIZE;
	seq_printf(s, "mgq_bd0: %08x %08x bcn_bd0: %08x %08x\n",
		   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].bd[0].ele[0].dword0),
		   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].bd[0].ele[0].dword1),
		   priv->bcn_bd ? le32_to_cpu(priv->bcn_bd->ele[0].dword0) : 0,
		   priv->bcn_bd ? le32_to_cpu(priv->bcn_bd->ele[0].dword1) : 0);
	seq_printf(s, "mgq_hw%u_bd: %08x %08x %08x %08x\n", hw,
		   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].bd[hw].ele[0].dword0),
		   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].bd[hw].ele[0].dword1),
		   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].bd[hw].ele[1].dword0),
		   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].bd[hw].ele[1].dword1));
	if (priv->txq[RTL92FE_Q_MGNT].desc)
		seq_printf(s, "mgq_hw%u_txd: %08x %08x %08x %08x\n", hw,
			   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].desc[hw].dw[0]),
			   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].desc[hw].dw[1]),
			   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].desc[hw].dw[2]),
			   le32_to_cpu(priv->txq[RTL92FE_Q_MGNT].desc[hw].dw[3]));
}

static void rtl92fe_dbg_stats_live(struct seq_file *s, struct rtl92fe_priv *priv)
{
	u32 fwhw = rtl_r32(priv, REG_FWHW_TXQ_CTRL);

	seq_printf(s, "rcr: 0x%08x himr0: 0x%08x hisr0: 0x%08x\n",
		   rtl_r32(priv, REG_RCR),
		   rtl_r32(priv, REG_HIMR0),
		   rtl_r32(priv, REG_HISR0));
	seq_printf(s, "pcie_ctrl: 0x%08x bcn_ctrl: 0x%02x bcn_ctrl1: 0x%02x cr: 0x%08x txpause: 0x%02x\n",
		   rtl_r32(priv, REG_PCIE_CTRL),
		   rtl_r8(priv, REG_BCN_CTRL),
		   rtl_r8(priv, REG_BCN_CTRL_1),
		   rtl_r32(priv, REG_CR),
		   rtl_r8(priv, REG_TXPAUSE));
	seq_printf(s, "rxbd_idx: 0x%08x mgq_idx: 0x%08x (sw=%u/%u) beq_idx: 0x%08x (sw=%u/%u)\n",
		   rtl_r32(priv, REG_RXQ_RXBD_IDX),
		   rtl_r32(priv, REG_MGQ_TXBD_IDX),
		   priv->txq[RTL92FE_Q_MGNT].hw_idx,
		   priv->txq[RTL92FE_Q_MGNT].host_idx,
		   rtl_r32(priv, REG_BEQ_TXBD_IDX),
		   priv->txq[RTL92FE_Q_BE].hw_idx,
		   priv->txq[RTL92FE_Q_BE].host_idx);
	seq_printf(s, "voq_idx: 0x%08x (sw=%u/%u) viq_idx: 0x%08x (sw=%u/%u) bkq_idx: 0x%08x (sw=%u/%u) hi0_idx: 0x%08x\n",
		   rtl_r32(priv, REG_VOQ_TXBD_IDX),
		   priv->txq[RTL92FE_Q_VO].hw_idx,
		   priv->txq[RTL92FE_Q_VO].host_idx,
		   rtl_r32(priv, REG_VIQ_TXBD_IDX),
		   priv->txq[RTL92FE_Q_VI].hw_idx,
		   priv->txq[RTL92FE_Q_VI].host_idx,
		   rtl_r32(priv, REG_BKQ_TXBD_IDX),
		   priv->txq[RTL92FE_Q_BK].hw_idx,
		   priv->txq[RTL92FE_Q_BK].host_idx,
		   rtl_r32(priv, REG_HI0Q_TXBD_IDX));
	seq_printf(s, "sys00: 0x%08x aps04: 0x%08x fw80: 0x%08x fwhw420: 0x%08x tcr604: 0x%08x\n",
		   rtl_r32(priv, REG_SYS_ISO_CTRL),
		   rtl_r32(priv, REG_SYS_PW_CTRL),
		   rtl_r32(priv, REG_8051FW_CTRL),
		   fwhw,
		   rtl_r32(priv, REG_TCR));
	seq_printf(s, "retry_limit: 0x%04x ampdu_retry: %u\n",
		   rtl_r16(priv, REG_RETRY_LIMIT),
		   (unsigned int)!!(fwhw & FWHW_TXQ_CTRL_AMPDU_RETRY));
	{
		u32 trxptcl = rtl_r32(priv, REG_WMAC_TRXPTCL_CTL);

		seq_printf(s, "data_sc: 0x%02x wmac_trxptcl: 0x%08x rfmod40: %u himr1: 0x%08x\n",
			   rtl_r8(priv, REG_DATA_SC), trxptcl,
			   (unsigned int)!!(trxptcl & BIT_WMAC_TRXPTCL_RFMOD_40M),
			   rtl_r32(priv, REG_HIMR1));
	}
	seq_printf(s, "dwbcn208: 0x%08x bcntcfg510: 0x%08x tbtt540: 0x%08x bcnsp554: 0x%08x\n",
		   rtl_r32(priv, REG_DWBCN0_CTRL),
		   rtl_r32(priv, REG_BCNTCFG),
		   rtl_r32(priv, REG_TBTT_PROHIBIT),
		   rtl_r32(priv, REG_MBSSID_BCN_SPACE));
	seq_printf(s, "mgq_desa: 0x%08x bcn_desa: 0x%08x mgq_num: 0x%04x rx_num: 0x%04x\n",
		   rtl_r32(priv, REG_MGQ_TXBD_DESA),
		   rtl_r32(priv, REG_BCNQ_TXBD_DESA),
		   rtl_r16(priv, REG_MGQ_TXBD_NUM),
		   rtl_r16(priv, REG_RX_RXBD_NUM));
	rtl92fe_dbg_stats_mgq(s, priv);
	seq_printf(s, "hisr1: 0x%08x txempty41a: 0x%04x mgqinfo410: 0x%08x bcninfo418: 0x%08x cpumgq41c: 0x%08x\n",
		   rtl_r32(priv, REG_HISR1),
		   rtl_r16(priv, 0x041a),
		   rtl_r32(priv, 0x0410),
		   rtl_r32(priv, 0x0418),
		   rtl_r32(priv, 0x041c));
	seq_printf(s, "rqpn200: 0x%08x trxff210: 0x%08x stop268: 0x%08x clr39c: 0x%08x bdny424: 0x%08x\n",
		   rtl_r32(priv, 0x0200),
		   rtl_r32(priv, 0x0210),
		   rtl_r32(priv, 0x0268),
		   rtl_r32(priv, 0x039c),
		   rtl_r32(priv, 0x0424));
	seq_printf(s, "txrpt47c: 0x%08x c2h1a0: 0x%08x c2h_txrpt_active: %u\n",
		   rtl_r32(priv, REG_TXRPT_CTRL),
		   rtl_r32(priv, REG_C2HEVT),
		   READ_ONCE(priv->c2h_txrpt_active) ? 1u : 0u);
}

static void rtl92fe_dbg_print_therm(struct seq_file *s,
				    const struct rtl92fe_priv *priv)
{
	unsigned int age_ms = priv->ther_valid ?
		jiffies_to_msecs(jiffies - priv->ther_last_jiffies) : 0U;

	seq_printf(s,
		   "therm: units=raw_meter valid=%u raw=%u avg=%u base=%u delta=%d age_ms=%u cck_ofs=%d,%d ofdm_ofs=%d,%d\n",
		   priv->ther_valid ? 1U : 0U,
		   priv->ther_last_raw, priv->ther_cur,
		   priv->cal_loaded ? priv->cal.ther : 0U,
		   (int)priv->ther_delta, age_ms,
		   (int)priv->ther_ofs_cck[0], (int)priv->ther_ofs_cck[1],
		   (int)priv->ther_ofs_ofdm[0], (int)priv->ther_ofs_ofdm[1]);
}

static bool rtl92fe_dbg_is_live(struct rtl92fe_priv *priv)
{
	u16 func_en;

	if (!priv->hw_started || !rtl92fe_io_active(priv))
		return false;
	func_en = rtl_r16(priv, REG_SYS_FUNC_EN);
	return func_en != 0xffffu && func_en != RTL92FE_PWR_GATED16;
}

static int rtl92fe_dbg_stats_show(struct seq_file *s, void *unused)
{
	struct rtl92fe_priv *priv = s->private;

	mutex_lock(&priv->conf_mutex);
	rtl92fe_dbg_stats_state(s, priv);
	rtl92fe_dbg_stats_counters(s, priv);
	rtl92fe_dbg_print_therm(s, priv);

	if (rtl92fe_dbg_is_live(priv))
		rtl92fe_dbg_stats_live(s, priv);
	mutex_unlock(&priv->conf_mutex);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl92fe_dbg_stats);

static int rtl92fe_dbg_thermal_show(struct seq_file *s, void *unused)
{
	struct rtl92fe_priv *priv = s->private;

	(void)unused;
	mutex_lock(&priv->conf_mutex);
	seq_puts(s, "# RF 0x42 thermal meter: raw uncalibrated meter units (not degC)\n");
	rtl92fe_dbg_print_therm(s, priv);
	mutex_unlock(&priv->conf_mutex);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl92fe_dbg_thermal);

static int rtl92fe_dbg_cal_show(struct seq_file *s, void *unused)
{
	struct rtl92fe_priv *priv = s->private;

	mutex_lock(&priv->conf_mutex);
	seq_printf(s, "cal_loaded: %u lck_ok: %u iqk_ok: %u txpower: %d dBm (atten=%u)\n",
		   priv->cal_loaded ? 1 : 0, priv->lck_ok ? 1 : 0,
		   priv->iqk_ok ? 1 : 0, priv->txpower_dbm,
		   priv->tx_pwr_atten);
	if (priv->cal_loaded) {
		seq_printf(s, "rfe: %u ther: %u xcap: %u tx2path: %u regd_etsi: %u\n",
			   le16_to_cpu(priv->cal.rfe_type),
			   priv->cal.ther, priv->cal.xcap,
			   priv->cal.tx2path, priv->cal.regd_etsi);
	}

	if (rtl92fe_dbg_is_live(priv)) {
		seq_printf(s, "ther_cur: %u ther_ofs_ofdm: %d/%d ther_ofs_cck: %d/%d\n",
			   priv->ther_cur,
			   priv->ther_ofs_ofdm[0], priv->ther_ofs_ofdm[1],
			   priv->ther_ofs_cck[0], priv->ther_ofs_cck[1]);
		seq_printf(s, "xcap_afe: 0x%02x / 0x%02x\n",
			   rtl92fe_get_bb_reg(priv, REG_AFE_CTRL1, 0x7e000000u),
			   rtl92fe_get_bb_reg(priv, REG_AFE_CTRL2, 0x0000007eu));
		seq_printf(s, "rf18: A=0x%05x B=0x%05x\n",
			   rtl92fe_get_rf_reg(priv, 0, 0x18, 0x000fffffu),
			   rtl92fe_get_rf_reg(priv, 1, 0x18, 0x000fffffu));
		seq_printf(s, "iqk_tx: 0xc80=0x%08x 0xc88=0x%08x\n",
			   rtl_r32(priv, 0x0c80), rtl_r32(priv, 0x0c88));
		seq_printf(s, "iqk_rx: 0xc14=0x%08x 0xc1c=0x%08x\n",
			   rtl_r32(priv, 0x0c14), rtl_r32(priv, 0x0c1c));
		seq_printf(s, "txagc_a: cck_086c=0x%08x ofdm54=0x%08x ht1s=0x%08x ht2s=0x%08x\n",
			   rtl_r32(priv, REG_BB_TXAGC_A_CCK11_2_B_CCK11_N),
			   rtl_r32(priv, REG_BB_TXAGC_A_RATE54_24_N),
			   rtl_r32(priv, REG_BB_TXAGC_A_MCS07_MCS04_N),
			   rtl_r32(priv, REG_BB_TXAGC_A_MCS15_MCS12_N));
		seq_printf(s, "txagc_b: ofdm54=0x%08x ht1s=0x%08x ht2s=0x%08x\n",
			   rtl_r32(priv, REG_BB_TXAGC_B_RATE54_24_N),
			   rtl_r32(priv, REG_BB_TXAGC_B_MCS07_MCS04_N),
			   rtl_r32(priv, REG_BB_TXAGC_B_MCS15_MCS12_N));
	}
	mutex_unlock(&priv->conf_mutex);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl92fe_dbg_cal);

static const char *rtl92fe_ht40_label(const struct rtl92fe_priv *priv)
{
	if (!priv->cur_bw)
		return "HT20";
	if (priv->cur_primary_ch == 2)
		return "HT40+";
	if (priv->cur_primary_ch == 1)
		return "HT40-";
	return "HT40?";
}

static int rtl92fe_dbg_sta_info_show(struct seq_file *s, void *unused)
{
	struct rtl92fe_priv *priv = s->private;
	u8 i;

	mutex_lock(&priv->conf_mutex);
	seq_printf(s, "mode: %s ch=%u pri_ch=%u bw=%u pri_idx=%u\n",
		   rtl92fe_ht40_label(priv), priv->cur_channel, priv->cur_rx_ch,
		   priv->cur_bw ? 40u : 20u, priv->cur_primary_ch);
	for (i = 1; i < RTL92FE_MAX_MACIDS; i++) {
		const struct rtl92fe_sta *rsta = priv->stas[i];

		if (!rsta || !rsta->valid)
			continue;
		seq_printf(s, "macid=%u addr=%pM ht=%u bw=%u mcs_mask=%02x,%02x ampdu_tid=0x%04x last_tx_rate=0x%02x last_tx_bw=%u last_tx_mcs=%d\n",
			   rsta->macid, rsta->addr,
			   rsta->ht_supported ? 1u : 0u,
			   rsta->bw40 ? 40u : 20u,
			   rsta->mcs_mask[0], rsta->mcs_mask[1],
			   READ_ONCE(rsta->ampdu_tid_mask),
			   READ_ONCE(rsta->last_tx_rate),
			   READ_ONCE(rsta->last_tx_bw),
			   READ_ONCE(rsta->last_tx_mcs));
	}
	mutex_unlock(&priv->conf_mutex);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl92fe_dbg_sta_info);

void rtl92fe_debugfs_init(struct rtl92fe_priv *priv)
{
	if (!priv->hw->wiphy->debugfsdir)
		return;
	priv->dbgfs_dir = debugfs_create_dir("rtl8192fe",
					     priv->hw->wiphy->debugfsdir);
	if (IS_ERR_OR_NULL(priv->dbgfs_dir)) {
		priv->dbgfs_dir = NULL;
		return;
	}
	debugfs_create_file("stats", 0444, priv->dbgfs_dir, priv,
			    &rtl92fe_dbg_stats_fops);
	debugfs_create_file("cal", 0444, priv->dbgfs_dir, priv,
			    &rtl92fe_dbg_cal_fops);
	debugfs_create_file("sta_info", 0444, priv->dbgfs_dir, priv,
			    &rtl92fe_dbg_sta_info_fops);
	debugfs_create_file("thermal", 0444, priv->dbgfs_dir, priv,
			    &rtl92fe_dbg_thermal_fops);
}

void rtl92fe_debugfs_exit(struct rtl92fe_priv *priv)
{
	debugfs_remove_recursive(priv->dbgfs_dir);
	priv->dbgfs_dir = NULL;
}

#else

void rtl92fe_debugfs_init(struct rtl92fe_priv *priv) {}
void rtl92fe_debugfs_exit(struct rtl92fe_priv *priv) {}

#endif
