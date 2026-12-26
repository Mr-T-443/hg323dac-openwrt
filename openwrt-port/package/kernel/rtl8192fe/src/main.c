// SPDX-License-Identifier: GPL-2.0-only
/* PCI probe, mac80211 callbacks, multi-VIF & STA management for RTL8192FE. */
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/of_net.h>

#include "rtl8192fe.h"

#define DRV_NAME	"rtl8192fe"
#define PCI_VENDOR_REALTEK	0x10ec
#define PCI_DEVICE_RTL8192FE	0x818c

static int clk_mhz = 25;
module_param(clk_mhz, int, 0644);
MODULE_PARM_DESC(clk_mhz, "XTAL clock in MHz (25 on R15, or 40)");

static char *fw_name = RTL92FE_FW_NAME;
module_param(fw_name, charp, 0644);
MODULE_PARM_DESC(fw_name, "Firmware image path under /lib/firmware");

static char *cal_name = RTL92FE_CAL_NAME;
module_param(cal_name, charp, 0644);
MODULE_PARM_DESC(cal_name, "Calibration image path under /lib/firmware");

/* India / ETSI legal 2.4 GHz channels 1..13 (CH 14 excluded by design) */
static const struct ieee80211_channel rtl92fe_2ghz_channels[] = {
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2412, .hw_value = 1, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2417, .hw_value = 2, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2422, .hw_value = 3, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2427, .hw_value = 4, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2432, .hw_value = 5, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2437, .hw_value = 6, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2442, .hw_value = 7, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2447, .hw_value = 8, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2452, .hw_value = 9, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2457, .hw_value = 10, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2462, .hw_value = 11, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2467, .hw_value = 12, .max_power = 20 },
	{ .band = NL80211_BAND_2GHZ, .center_freq = 2472, .hw_value = 13, .max_power = 20 },
};

/* Order intentionally matches HW_RATE_1M (0) .. HW_RATE_54M (11) */
static const struct ieee80211_rate rtl92fe_2ghz_rates[] = {
	{ .bitrate = 10,  .hw_value = 0x00, .flags = 0 },
	{ .bitrate = 20,  .hw_value = 0x01, .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 55,  .hw_value = 0x02, .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 110, .hw_value = 0x03, .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 60,  .hw_value = 0x04, .flags = 0 },
	{ .bitrate = 90,  .hw_value = 0x05, .flags = 0 },
	{ .bitrate = 120, .hw_value = 0x06, .flags = 0 },
	{ .bitrate = 180, .hw_value = 0x07, .flags = 0 },
	{ .bitrate = 240, .hw_value = 0x08, .flags = 0 },
	{ .bitrate = 360, .hw_value = 0x09, .flags = 0 },
	{ .bitrate = 480, .hw_value = 0x0a, .flags = 0 },
	{ .bitrate = 540, .hw_value = 0x0b, .flags = 0 },
};

static const struct ieee80211_iface_limit rtl92fe_if_limits[] = {
	{
		.max = 1,
		.types = BIT(NL80211_IFTYPE_STATION),
	},
	{
		.max = 1,
		.types = BIT(NL80211_IFTYPE_AP),
	},
};

static const struct ieee80211_iface_combination rtl92fe_if_combs[] = {
	{
		.limits = rtl92fe_if_limits,
		.n_limits = ARRAY_SIZE(rtl92fe_if_limits),
		.max_interfaces = 2,
		.num_different_channels = 1,
		.beacon_int_infra_match = true,
	},
};

static void rtl92fe_bcn_work(struct work_struct *work)
{
	struct rtl92fe_priv *priv = container_of(work, struct rtl92fe_priv, bcn_work);
	struct ieee80211_vif *vif = NULL;
	unsigned long flags;

	/* Do not retain a VIF reference past remove_interface(). */
	mutex_lock(&priv->conf_mutex);
	spin_lock_irqsave(&priv->bcn_lock, flags);
	if (rtl92fe_io_active(priv) && priv->bcn_enabled)
		vif = priv->bcn_vif;
	spin_unlock_irqrestore(&priv->bcn_lock, flags);

	if (vif)
		rtl92fe_update_beacon(priv, vif);
	mutex_unlock(&priv->conf_mutex);
}

static void rtl92fe_therm_work(struct work_struct *work)
{
	struct rtl92fe_priv *priv = container_of(work, struct rtl92fe_priv,
						 therm_work.work);

	mutex_lock(&priv->conf_mutex);
	if (priv->hw_started && rtl92fe_io_active(priv)) {
		rtl92fe_c2h_txrpt_sync(priv);
		rtl92fe_check_tx_stalls(priv);
		rtl92fe_thermal_track(priv);
		schedule_delayed_work(&priv->therm_work, msecs_to_jiffies(4000));
	}
	mutex_unlock(&priv->conf_mutex);
}

static void rtl92fe_write_mac_addr_reg(struct rtl92fe_priv *priv, u16 base, const u8 *addr)
{
	int i;

	for (i = 0; i < ETH_ALEN; i++)
		rtl_w8(priv, base + i, addr[i]);
}

static int rtl92fe_set_mbidcam(struct rtl92fe_priv *priv, u8 slot,
			       const u8 *addr, bool valid)
{
	u32 cam_lo = 0, cam_hi;
	int i;

	if (valid && addr)
		cam_lo = (u32)addr[0] | ((u32)addr[1] << 8) |
			 ((u32)addr[2] << 16) | ((u32)addr[3] << 24);
	cam_hi = BIT(31) | BIT(30) | (((u32)slot & 0x1fu) << 24) |
		 (valid && addr ? (BIT(23) | (u32)addr[4] | ((u32)addr[5] << 8)) : 0);

	rtl_w32(priv, REG_MBIDCAMCFG_1, cam_lo);
	rtl_w32(priv, REG_MBIDCAMCFG_2, cam_hi);
	for (i = 0; i < 100; i++) {
		u32 val = rtl_r32(priv, REG_MBIDCAMCFG_2);

		if (val == 0xffffffffu || pci_channel_offline(priv->pdev))
			return -EIO;
		if (!(val & BIT(31)))
			return 0;
		udelay(1);
	}
	dev_warn_ratelimited(&priv->pdev->dev,
			     "MBIDCAM slot %u write timeout\n", slot);
	return -ETIMEDOUT;
}

static void rtl92fe_set_port_msr(struct rtl92fe_priv *priv, u8 port, u32 msr)
{
	u32 cr = rtl_r32(priv, REG_CR);

	if (port == 0) {
		cr &= ~CR_MSR_P0_MASK;
		cr |= (msr & 0x3u) << CR_MSR_P0_SHIFT;
	} else {
		cr &= ~CR_MSR_P1_MASK;
		cr |= (msr & 0x3u) << CR_MSR_P1_SHIFT;
	}
	rtl_w32(priv, REG_CR, cr);
}

/* Stop new PCIe requests and wait for already issued transactions. */
static bool rtl92fe_dma_fenced(struct rtl92fe_priv *priv)
{
	u16 cmd;

	pci_clear_master(priv->pdev);
	return !pci_read_config_word(priv->pdev, PCI_COMMAND, &cmd) &&
	       !(cmd & PCI_COMMAND_MASTER) &&
	       pci_wait_for_pending_transaction(priv->pdev);
}

static int rtl92fe_arm_runtime(struct rtl92fe_priv *priv)
{
	unsigned long flags;
	u16 func_en;
	u32 himr_rb;
	int rc = -EIO;

	lockdep_assert_held(&priv->conf_mutex);
	spin_lock_irqsave(&priv->himr_lock, flags);
	func_en = rtl_r16(priv, REG_SYS_FUNC_EN);
	if (pci_channel_offline(priv->pdev) ||
	    func_en == 0xffffu || func_en == RTL92FE_PWR_GATED16)
		goto out;

	/* The registered handler must see completions latched during startup. */
	priv->irq_epoch++;
	priv->irq_masked = false;
	WRITE_ONCE(priv->running, true);
	rtl_w32(priv, REG_HIMR0, priv->himr0);
	himr_rb = rtl_r32(priv, REG_HIMR0);
	if (himr_rb == 0xffffffffu || himr_rb == RTL92FE_PWR_GATED32 ||
	    pci_channel_offline(priv->pdev)) {
		WRITE_ONCE(priv->running, false);
		priv->irq_masked = true;
		priv->irq_epoch++;
		goto out;
	}

	priv->hw_started = true;
	rc = 0;
out:
	spin_unlock_irqrestore(&priv->himr_lock, flags);
	return rc;
}

static int rtl92fe_start_hw(struct rtl92fe_priv *priv)
{
	int rc;

	rc = rtl92fe_init_pon(priv, clk_mhz);
	if (rc)
		return rc;
	rc = rtl92fe_load_fw(priv, fw_name);
	if (rc)
		return rc;
	clear_bit(0, &priv->rx_recovery);
	rc = rtl92fe_mac_dma_init(priv);
	if (rc)
		return rc;
	pci_set_master(priv->pdev);
	rc = rtl92fe_phy_init(priv, priv->cur_channel ? priv->cur_channel : 6);
	if (rc)
		return rc;
	/* tables.h writes 0x0420=0x00 during phy_init, clearing AMPDU_RETRY set in mac_dma_init. */
	rtl_rmw8(priv, REG_FWHW_TXQ_CTRL, FWHW_TXQ_CTRL_AMPDU_RETRY,
		 FWHW_TXQ_CTRL_AMPDU_RETRY);
	rtl92fe_c2h_txrpt_sync(priv);
	rtl92fe_sync_bw_mac_regs(priv, 0);
	return 0;
}

static int rtl92fe_start_irq_and_arm(struct rtl92fe_priv *priv)
{
	int rc;

	napi_enable(&priv->napi);
	rc = request_irq(priv->pdev->irq, rtl92fe_irq_handler, IRQF_SHARED,
			 DRV_NAME, priv);
	if (rc) {
		pci_err(priv->pdev, "request_irq(%d) failed: %d\n", priv->pdev->irq, rc);
		napi_disable(&priv->napi);
		return rc;
	}
	rc = rtl92fe_arm_runtime(priv);
	if (rc) {
		pci_err(priv->pdev, "BAR lost while arming interrupts\n");
		rtl92fe_sync_submitters(priv);
		free_irq(priv->pdev->irq, priv);
		napi_disable(&priv->napi);
	}
	return rc;
}

static int rtl92fe_start(struct ieee80211_hw *hw)
{
	struct rtl92fe_priv *priv = hw->priv;
	int rc;

	mutex_lock(&priv->conf_mutex);
	if (priv->hw_started) {
		rc = rtl92fe_io_active(priv) ? 0 : -EIO;
		goto out_unlock;
	}
	if (!priv->cal_loaded) {
		rc = rtl92fe_load_cal(priv, cal_name);
		if (rc)
			goto out_unlock;
	}
	rc = rtl92fe_dma_fenced(priv) ? rtl92fe_reset_dirty_hw(priv) : -EIO;
	if (rc)
		goto out_unlock;
	rc = rtl92fe_start_hw(priv);
	if (!rc)
		rc = rtl92fe_start_irq_and_arm(priv);
	if (rc) {
		rtl92fe_dma_quiesce(priv);
		(void)rtl92fe_power_off(priv);
		if (rtl92fe_dma_fenced(priv))
			rtl92fe_dma_free_tx_skbs(priv);
		goto out_unlock;
	}
	rtl92fe_thermal_reset(priv);
	rtl92fe_thermal_track(priv);
	schedule_delayed_work(&priv->therm_work, msecs_to_jiffies(1000));
	pci_info(priv->pdev, "hardware started (irq=%d ch=%u)\n",
		 priv->pdev->irq, priv->cur_channel);
out_unlock:
	mutex_unlock(&priv->conf_mutex);
	return rc;
}

static void rtl92fe_stop(struct ieee80211_hw *hw, bool suspend)
{
	struct rtl92fe_priv *priv = hw->priv;
	int rc;

	mutex_lock(&priv->conf_mutex);
	if (!priv->hw_started) {
		mutex_unlock(&priv->conf_mutex);
		return;
	}

	WRITE_ONCE(priv->running, false);
	rtl92fe_sync_submitters(priv);
	if (!priv->hw_failed && !pci_channel_offline(priv->pdev))
		rtl92fe_dma_stop(priv);
	else
		rtl92fe_dma_quiesce(priv);
	free_irq(priv->pdev->irq, priv);
	napi_disable(&priv->napi);
	rc = rtl92fe_power_off(priv);
	if (rc)
		pci_warn(priv->pdev, "power_off incomplete during stop: %d\n", rc);
	if (rtl92fe_dma_fenced(priv))
		rtl92fe_dma_free_tx_skbs(priv);
	else
		pci_err(priv->pdev, "DMA fence failed; retaining rings and mappings\n");
	rtl92fe_thermal_reset(priv);
	priv->hw_started = false;
	priv->scanning = false;
	smp_store_release(&priv->retuning, false);

	pci_info(priv->pdev,
		 "stopped irq=%llu rx_ok=%llu tx_dma_reclaimed=%lld bcn_ok=%llu tag_err=%llu\n",
		 priv->irq_cnt, priv->rx_ok_cnt, (s64)atomic64_read(&priv->tx_dma_reclaimed_cnt),
		 priv->tx_bcn_ok_cnt, priv->rx_tag_mismatch);
	mutex_unlock(&priv->conf_mutex);

	cancel_delayed_work_sync(&priv->therm_work);
	cancel_work_sync(&priv->bcn_work);
}

static void rtl92fe_clear_vif_hw_regs(struct rtl92fe_priv *priv, u8 port)
{
	static const u8 zero_mac[ETH_ALEN] = { 0 };

	rtl92fe_set_port_msr(priv, port, MSR_NOLINK);
	rtl92fe_write_mac_addr_reg(priv, port == 0 ? REG_MACID : REG_MACID1, zero_mac);
	rtl92fe_write_mac_addr_reg(priv, port == 0 ? REG_BSSID : REG_BSSID1, zero_mac);
}

static bool rtl92fe_cam_handle_error(struct rtl92fe_priv *priv, u8 slot, int rc)
{
	lockdep_assert_held(&priv->conf_mutex);
	priv->cam_err_cnt++;
	if (rc == -EIO || pci_channel_offline(priv->pdev)) {
		unsigned long flags;

		/* Fence software rearm without writing a possibly dead BAR. */
		spin_lock_irqsave(&priv->himr_lock, flags);
		WRITE_ONCE(priv->hw_failed, true);
		priv->irq_masked = true;
		priv->irq_epoch++;
		spin_unlock_irqrestore(&priv->himr_lock, flags);

		/* No descriptor can be submitted or queue woken past this fence. */
		rtl92fe_sync_submitters(priv);
		ieee80211_stop_queues(priv->hw);
		if (priv->hw_started) {
			synchronize_irq(priv->pdev->irq);
			napi_disable(&priv->napi);
			/* Leave stop/AER with an enabled but gated NAPI context. */
			napi_enable(&priv->napi);
		}
		rtl92fe_request_rx_recovery(priv);
		return false;
	}
	dev_warn_ratelimited(&priv->pdev->dev,
			     "CAM slot %u failure (rc=%d), requesting recovery\n",
			     slot, rc);
	rtl92fe_request_rx_recovery(priv);
	return true;
}

/* The MAC has one RRSR/slot/EDCA bank for both ports. */
static struct rtl92fe_vif *rtl92fe_policy_owner(struct rtl92fe_priv *priv)
{
	struct rtl92fe_vif *ap = priv->vifs[0];
	struct rtl92fe_vif *sta = priv->vifs[1];

	if (ap && READ_ONCE(ap->vif->bss_conf.enable_beacon))
		return ap;
	if (sta && READ_ONCE(sta->vif->cfg.assoc))
		return sta;
	return ap ? ap : sta;
}

static u32 rtl92fe_edca_word(const struct ieee80211_tx_queue_params *p, u8 slot)
{
	u8 aifs = min_t(u32, 10u + p->aifs * slot, 255u);
	u8 ecw_min = min_t(u8, ilog2((u32)p->cw_min + 1), 15);
	u8 ecw_max = min_t(u8, ilog2((u32)p->cw_max + 1), 15);

	return ((u32)p->txop << 16) | ((u32)ecw_max << 12) |
	       ((u32)ecw_min << 8) | aifs;
}

static void rtl92fe_program_edca(struct rtl92fe_priv *priv,
				 const struct rtl92fe_vif *owner, u8 slot)
{
	/* The defaults below match the RFE3 table entries at 0x500..0x50f. */
	static const u32 default_edca[4] = { 0x002fa226, 0x005ea328, 0x005ea42b, 0x0000a44f };
	unsigned int ac;

	for (ac = 0; ac < ARRAY_SIZE(default_edca); ac++) {
		u32 word = default_edca[ac];

		if (owner && (owner->edca_valid & BIT(ac)))
			word = rtl92fe_edca_word(&owner->edca[ac], slot);
		rtl_w32(priv, 0x0500 + ac * 4, word);
	}
}

static void rtl92fe_apply_mac_policy(struct rtl92fe_priv *priv)
{
	struct rtl92fe_vif *owner = rtl92fe_policy_owner(priv);
	struct ieee80211_bss_conf *bss = owner ? &owner->vif->bss_conf : NULL;
	u8 slot = bss && READ_ONCE(bss->use_short_slot) ? 9 : 20;

	lockdep_assert_held(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv))
		return;

	priv->rrsr_rates = bss ? READ_ONCE(bss->basic_rates) & RTL92FE_LEGACY_RATES : 0;
	WRITE_ONCE(priv->short_preamble, bss && READ_ONCE(bss->use_short_preamble));
	WRITE_ONCE(priv->cts_prot, bss && READ_ONCE(bss->use_cts_prot));
	rtl_w8(priv, REG_SLOT, slot);
	rtl92fe_program_rrsr(priv);
	rtl92fe_program_edca(priv, owner, slot);
}

static int rtl92fe_alloc_vif_port(const struct rtl92fe_priv *priv,
				  enum nl80211_iftype type)
{
	if (type == NL80211_IFTYPE_AP)
		return priv->vifs[0] ? -1 : 0;
	return priv->vifs[1] ? -1 : 1;
}

static int rtl92fe_program_vif_hw(struct rtl92fe_priv *priv,
				  const struct ieee80211_vif *vif,
				  struct rtl92fe_vif *rvif, u8 port)
{
	u32 msr = (vif->type == NL80211_IFTYPE_AP) ? MSR_AP : MSR_NOLINK;
	int rc;

	rtl92fe_write_mac_addr_reg(priv, port == 0 ? REG_MACID : REG_MACID1, vif->addr);
	if (vif->type == NL80211_IFTYPE_AP)
		rtl92fe_write_mac_addr_reg(priv, port == 0 ? REG_BSSID : REG_BSSID1,
					   vif->addr);
	rtl92fe_set_port_msr(priv, port, msr);
	rc = rtl92fe_set_mbidcam(priv, port, vif->addr, true);
	if (rc) {
		priv->vifs[port] = NULL;
		rvif->active = false;
		if (rtl92fe_cam_handle_error(priv, port, rc))
			rtl92fe_clear_vif_hw_regs(priv, port);
		return rc;
	}
	if (priv->vifs[1])
		rtl92fe_set_rcr(priv, priv->rcr | BIT_ENMBID);
	rtl92fe_apply_mac_policy(priv);
	return 0;
}

static int rtl92fe_add_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct rtl92fe_vif *rvif = (struct rtl92fe_vif *)vif->drv_priv;
	int port, rc;

	if (vif->type == NL80211_IFTYPE_AP_VLAN)
		return 0;

	mutex_lock(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv)) {
		mutex_unlock(&priv->conf_mutex);
		return -ENODEV;
	}
	port = rtl92fe_alloc_vif_port(priv, vif->type);
	if (port < 0) {
		mutex_unlock(&priv->conf_mutex);
		return -ENOSPC;
	}

	memset(rvif, 0, sizeof(*rvif));
	rvif->vif = vif;
	rvif->port = (u8)port;
	rvif->active = true;
	priv->vifs[port] = rvif;

	rc = rtl92fe_program_vif_hw(priv, vif, rvif, (u8)port);
	mutex_unlock(&priv->conf_mutex);
	return rc;
}

static void rtl92fe_remove_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct rtl92fe_vif *rvif = (struct rtl92fe_vif *)vif->drv_priv;
	u8 port;

	if (vif->type == NL80211_IFTYPE_AP_VLAN)
		return;

	mutex_lock(&priv->conf_mutex);
	port = rvif->port;
	if (vif->type == NL80211_IFTYPE_AP)
		rtl92fe_stop_beacon(priv, vif);

	if (port < RTL92FE_MAX_VIFS && priv->vifs[port] == rvif) {
		priv->vifs[port] = NULL;
		if (rtl92fe_io_active(priv)) {
			int cam_rc;

			rtl92fe_set_port_msr(priv, port, MSR_NOLINK);
			cam_rc = rtl92fe_set_mbidcam(priv, port, NULL, false);
			if (!cam_rc || rtl92fe_cam_handle_error(priv, port, cam_rc)) {
				rtl92fe_clear_vif_hw_regs(priv, port);
				if (!priv->vifs[1])
					rtl92fe_set_rcr(priv, priv->rcr & ~BIT_ENMBID);
			}
		}
	}
	rvif->active = false;
	rtl92fe_apply_mac_policy(priv);
	mutex_unlock(&priv->conf_mutex);
}

static int rtl92fe_ht40_pri_idx(int pri_freq, int cen_freq, int pri_ch, u8 *pri_idx_out)
{
	if (cen_freq == pri_freq + 10 && pri_ch <= 9) {
		*pri_idx_out = 2; /* HT40+: primary lower (8192cd txsc_20=2) */
		return 0;
	}
	if (cen_freq == pri_freq - 10 && pri_ch >= 5) {
		*pri_idx_out = 1; /* HT40-: primary upper (8192cd txsc_20=1) */
		return 0;
	}
	return -EINVAL;
}

static bool rtl92fe_ch_valid_2g(int ch)
{
	return ch >= 1 && ch <= 13;
}

static int rtl92fe_parse_chandef(const struct cfg80211_chan_def *cd,
				 u8 *pri_ch_out, u8 *cen_ch_out,
				 u8 *bw_out, u8 *pri_idx_out)
{
	int pri_ch, cen_ch;

	if (!cd || !cd->chan)
		return -EINVAL;
	pri_ch = ieee80211_frequency_to_channel(cd->chan->center_freq);
	cen_ch = ieee80211_frequency_to_channel(cd->center_freq1);
	if (!rtl92fe_ch_valid_2g(pri_ch) || !rtl92fe_ch_valid_2g(cen_ch))
		return -EINVAL;
	if (cd->width == NL80211_CHAN_WIDTH_20_NOHT ||
	    cd->width == NL80211_CHAN_WIDTH_20) {
		*bw_out = 0;
		*pri_idx_out = 0;
	} else if (cd->width == NL80211_CHAN_WIDTH_40 &&
		   !rtl92fe_ht40_pri_idx(cd->chan->center_freq, cd->center_freq1,
					 pri_ch, pri_idx_out)) {
		*bw_out = 1;
	} else {
		return -EINVAL;
	}
	*pri_ch_out = (u8)pri_ch;
	*cen_ch_out = (u8)cen_ch;
	return 0;
}

static int rtl92fe_finish_retune(struct rtl92fe_priv *priv,
				 struct ieee80211_hw *hw, int rc,
				 s16 old_dbm, u8 old_atten)
{
	unsigned long flags;

	/* Keep stop/AER's enable/disable pairing intact even on fatal error. */
	napi_enable(&priv->napi);
	spin_lock_irqsave(&priv->himr_lock, flags);
	if (pci_channel_offline(priv->pdev))
		rc = -EIO;
	if (rc) {
		priv->txpower_dbm = old_dbm;
		priv->tx_pwr_atten = old_atten;
	}
	if (!rc || rc == -ETIMEDOUT) {
		/* A live drain timeout restored the previous channel's TXPAUSE. */
		priv->irq_epoch++;
		priv->irq_masked = false;
		smp_store_release(&priv->retuning, false);
		rtl_w32(priv, REG_HIMR0, priv->himr0);
	} else {
		/* Failed BAR: leave datapath admission and interrupts closed. */
		WRITE_ONCE(priv->hw_failed, true);
	}
	spin_unlock_irqrestore(&priv->himr_lock, flags);

	if (priv->hw_failed) {
		ieee80211_stop_queues(hw);
		rtl92fe_request_rx_recovery(priv);
	}
	return rc;
}

static int rtl92fe_retune_channel(struct rtl92fe_priv *priv,
				  struct ieee80211_hw *hw, u32 changed)
{
	u8 pri_ch, cen_ch, bw, pri_idx, old_atten = priv->tx_pwr_atten;
	s16 old_dbm = priv->txpower_dbm;
	unsigned long flags;
	int rc;

	rc = rtl92fe_parse_chandef(&hw->conf.chandef, &pri_ch, &cen_ch, &bw, &pri_idx);
	if (rc)
		return rc;
	/* Stage attenuation before channel TXAGC programming so joint changes take effect atomically. */
	if (changed & IEEE80211_CONF_CHANGE_POWER)
		rtl92fe_phy_update_txpower_state(priv, hw->conf.power_level);
	/* Close both admission and IRQ rearm before taking ownership of RX. */
	spin_lock_irqsave(&priv->himr_lock, flags);
	WRITE_ONCE(priv->retuning, true);
	priv->irq_masked = true;
	priv->irq_epoch++;
	if (!pci_channel_offline(priv->pdev))
		rtl_w32(priv, REG_HIMR0, 0);
	spin_unlock_irqrestore(&priv->himr_lock, flags);
	rtl92fe_sync_submitters(priv);
	synchronize_irq(priv->pdev->irq);
	napi_disable(&priv->napi);
	rtl92fe_rx_drain_pre_retune(priv);

	if (pci_channel_offline(priv->pdev)) {
		rc = -EIO;
	} else {
		rc = rtl92fe_set_channel_bw(priv, cen_ch, bw, pri_idx, pri_ch);
		if (!rc)
			rtl92fe_sync_bw_mac_regs(priv, bw);
	}

	/* Keep stop/AER's enable/disable pairing intact even on fatal error. */
	return rtl92fe_finish_retune(priv, hw, rc, old_dbm, old_atten);
}

static int rtl92fe_config(struct ieee80211_hw *hw, int radio_idx, u32 changed)
{
	struct rtl92fe_priv *priv = hw->priv;
	int rc = 0;

	mutex_lock(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv)) {
		mutex_unlock(&priv->conf_mutex);
		return -ENODEV;
	}
	if (changed & IEEE80211_CONF_CHANGE_CHANNEL)
		rc = rtl92fe_retune_channel(priv, hw, changed);
	else if (changed & IEEE80211_CONF_CHANGE_POWER)
		rtl92fe_phy_set_txpower(priv, hw->conf.power_level);
	mutex_unlock(&priv->conf_mutex);
	return rc;
}

static bool rtl92fe_bss_update_bssid(struct rtl92fe_priv *priv,
				     const struct ieee80211_vif *vif,
				     struct rtl92fe_vif *rvif,
				     const struct ieee80211_bss_conf *info)
{
	u16 bssid_reg = (rvif->port == 0) ? REG_BSSID : REG_BSSID1;
	u16 macid_reg = (rvif->port == 0) ? REG_MACID : REG_MACID1;
	int cam_rc;

	ether_addr_copy(rvif->bssid, info->bssid);
	rtl92fe_write_mac_addr_reg(priv, bssid_reg, info->bssid);
	rtl92fe_write_mac_addr_reg(priv, macid_reg, vif->addr);
	cam_rc = rtl92fe_set_mbidcam(priv, rvif->port, vif->addr, true);
	if (cam_rc && !rtl92fe_cam_handle_error(priv, rvif->port, cam_rc))
		return false;
	return true;
}

static void rtl92fe_bss_update_sta_assoc(struct rtl92fe_priv *priv,
					 const struct ieee80211_vif *vif,
					 const struct rtl92fe_vif *rvif)
{
	if (vif->type != NL80211_IFTYPE_STATION)
		return;
	if (vif->cfg.assoc) {
		rtl92fe_set_port_msr(priv, rvif->port, MSR_INFRA);
		if (rvif->port == 0 && !priv->bcn_enabled)
			rtl_w8(priv, REG_BCN_CTRL,
			       BIT_EN_BCN_FUNCTION | BIT_DIS_TSF_UDT);
		else if (rvif->port == 1)
			rtl_w8(priv, REG_BCN_CTRL_1, BIT_EN_BCN_FUNCTION);
		return;
	}
	rtl92fe_set_port_msr(priv, rvif->port, MSR_NOLINK);
	if (rvif->port == 1)
		rtl_w8(priv, REG_BCN_CTRL_1, 0);
}

static void rtl92fe_bss_update_ap_beacon(struct rtl92fe_priv *priv,
					 struct ieee80211_vif *vif,
					 struct rtl92fe_vif *rvif,
					 const struct ieee80211_bss_conf *info)
{
	if (vif->type != NL80211_IFTYPE_AP)
		return;
	if (info->enable_beacon) {
		rvif->beacon_enabled = true;
		rtl92fe_set_port_msr(priv, rvif->port, MSR_AP);
		rtl92fe_update_beacon(priv, vif);
	} else {
		rtl92fe_stop_beacon(priv, vif);
	}
}

static void rtl92fe_bss_info_changed(struct ieee80211_hw *hw,
				     struct ieee80211_vif *vif,
				     struct ieee80211_bss_conf *info,
				     u64 changed)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct rtl92fe_vif *rvif = (struct rtl92fe_vif *)vif->drv_priv;

	if (vif->type == NL80211_IFTYPE_AP_VLAN)
		return;

	mutex_lock(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv)) {
		mutex_unlock(&priv->conf_mutex);
		return;
	}
	if ((changed & BSS_CHANGED_BSSID) &&
	    !rtl92fe_bss_update_bssid(priv, vif, rvif, info)) {
		mutex_unlock(&priv->conf_mutex);
		return;
	}
	if (changed & BSS_CHANGED_ASSOC)
		rtl92fe_bss_update_sta_assoc(priv, vif, rvif);
	if (changed & (BSS_CHANGED_ERP_SLOT | BSS_CHANGED_ERP_PREAMBLE |
		       BSS_CHANGED_BASIC_RATES | BSS_CHANGED_ERP_CTS_PROT |
		       BSS_CHANGED_ASSOC | BSS_CHANGED_BEACON_ENABLED))
		rtl92fe_apply_mac_policy(priv);
	if (changed & (BSS_CHANGED_BEACON_ENABLED | BSS_CHANGED_BEACON | BSS_CHANGED_BEACON_INT))
		rtl92fe_bss_update_ap_beacon(priv, vif, rvif, info);
	mutex_unlock(&priv->conf_mutex);
}

static void rtl92fe_configure_filter(struct ieee80211_hw *hw,
				     unsigned int changed_flags,
				     unsigned int *total_flags,
				     u64 multicast)
{
	struct rtl92fe_priv *priv = hw->priv;
	u32 rcr;

	*total_flags &= (FIF_ALLMULTI | FIF_FCSFAIL | FIF_CONTROL |
			 FIF_OTHER_BSS | FIF_BCN_PRBRESP_PROMISC | FIF_PROBE_REQ);
	mutex_lock(&priv->conf_mutex);
	WRITE_ONCE(priv->filter_flags, *total_flags);
	if (!rtl92fe_io_active(priv)) {
		mutex_unlock(&priv->conf_mutex);
		return;
	}

	rcr = BIT_APP_FCS | BIT_APP_MIC | BIT_APP_ICV | BIT_APP_PHYSTS |
	      BIT_HTC_LOC_CTRL | BIT_AMF | BIT_ADF | BIT_AB | BIT_APM;

	if ((*total_flags & FIF_ALLMULTI) || multicast)
		rcr |= BIT_AM;
	if (*total_flags & FIF_FCSFAIL)
		rcr |= BIT_ACRC32 | BIT_AICV;
	if (*total_flags & FIF_CONTROL)
		rcr |= BIT_ACF;
	if (*total_flags & FIF_OTHER_BSS)
		rcr |= BIT_AAP;
	if (priv->vifs[1])
		rcr |= BIT_ENMBID;

	rtl92fe_set_rcr(priv, rcr);
	mutex_unlock(&priv->conf_mutex);
}

static int rtl92fe_sta_add(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			   struct ieee80211_sta *sta)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct rtl92fe_sta *rsta = (struct rtl92fe_sta *)sta->drv_priv;
	int bit;

	mutex_lock(&priv->conf_mutex);
	bit = find_next_zero_bit(&priv->macid_map, RTL92FE_MAX_MACIDS, 1);
	if (bit >= RTL92FE_MAX_MACIDS) {
		mutex_unlock(&priv->conf_mutex);
		return -ENOSPC;
	}
	set_bit(bit, &priv->macid_map);
	memset(rsta, 0, sizeof(*rsta));
	rsta->macid = (u8)bit;
	WRITE_ONCE(rsta->valid, true);
	ether_addr_copy(rsta->addr, sta->addr);
	rsta->ht_supported = sta->deflink.ht_cap.ht_supported;
	rsta->bw40 = !!(sta->deflink.ht_cap.cap & IEEE80211_HT_CAP_SUP_WIDTH_20_40);
	rsta->mcs_mask[0] = sta->deflink.ht_cap.mcs.rx_mask[0];
	rsta->mcs_mask[1] = sta->deflink.ht_cap.mcs.rx_mask[1];
	rsta->last_tx_rate = 0xffu;
	rsta->last_tx_mcs = -1;
	priv->stas[bit] = rsta;
	mutex_unlock(&priv->conf_mutex);
	return 0;
}

static int rtl92fe_sta_remove(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			      struct ieee80211_sta *sta)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct rtl92fe_sta *rsta = (struct rtl92fe_sta *)sta->drv_priv;

	mutex_lock(&priv->conf_mutex);
	if (READ_ONCE(rsta->valid) && rsta->macid > 0 && rsta->macid < RTL92FE_MAX_MACIDS) {
		if (priv->stas[rsta->macid] == rsta)
			priv->stas[rsta->macid] = NULL;
		clear_bit(rsta->macid, &priv->macid_map);
	}
	smp_store_release(&rsta->ampdu_tid_mask, 0);
	WRITE_ONCE(rsta->valid, false);
	mutex_unlock(&priv->conf_mutex);
	return 0;
}

static int rtl92fe_conf_tx(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			  unsigned int link_id, u16 ac,
			  const struct ieee80211_tx_queue_params *params)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct rtl92fe_vif *rvif = (struct rtl92fe_vif *)vif->drv_priv;
	int ret = 0;

	if (vif->type == NL80211_IFTYPE_AP_VLAN)
		return 0;
	if (link_id || ac >= ARRAY_SIZE(rvif->edca) || params->cw_max < params->cw_min)
		return -EINVAL;

	mutex_lock(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv) || !rvif->active ||
	    rvif->port >= RTL92FE_MAX_VIFS || priv->vifs[rvif->port] != rvif) {
		ret = -ENODEV;
		goto out;
	}
	rvif->edca[ac] = *params;
	rvif->edca_valid |= BIT(ac);
	rtl92fe_apply_mac_policy(priv);
out:
	mutex_unlock(&priv->conf_mutex);
	return ret;
}

static int rtl92fe_ampdu_tx_start(struct rtl92fe_priv *priv,
				  const struct ieee80211_ampdu_params *params,
				  const struct rtl92fe_sta *rsta)
{
	if (params->tid >= IEEE80211_FIRST_TSPEC_TSID || !rsta ||
	    !READ_ONCE(rsta->valid) || !params->sta->deflink.ht_cap.ht_supported)
		return -EINVAL;
	if (!rtl92fe_io_active(priv))
		return -ENODEV;
	/* Immediate start marks DRV_READY in mac80211; never call start_tx_ba_cb. */
	return IEEE80211_AMPDU_TX_START_IMMEDIATE;
}

static int rtl92fe_ampdu_tx_operational(struct rtl92fe_priv *priv,
					const struct ieee80211_ampdu_params *params,
					struct rtl92fe_sta *rsta)
{
	u16 tid = params->tid;
	u8 factor, max_agg;

	if (tid >= IEEE80211_FIRST_TSPEC_TSID || !rsta || !READ_ONCE(rsta->valid))
		return -EINVAL;
	factor = min_t(u8, params->sta->deflink.ht_cap.ampdu_factor, 3);
	max_agg = (u8)min_t(u32, (1u << (3u + factor)) - 1u, 31u);
	if (params->buf_size)
		max_agg = min_t(u8, max_agg, min_t(u16, params->buf_size, 31));
	WRITE_ONCE(rsta->ampdu_max_agg[tid], max_t(u8, max_agg, 1));
	/* Publish per-TID max_agg before enabling A-MPDU for lockless TX. */
	smp_store_release(&rsta->ampdu_tid_mask,
			  READ_ONCE(rsta->ampdu_tid_mask) | BIT(tid));

	mutex_lock(&priv->conf_mutex);
	if (rtl92fe_io_active(priv)) {
		rtl_w8(priv, REG_AMPDU_MAX_TIME, 0x70u);
		rtl_w32(priv, REG_AMPDU_MAX_LENGTH, 0xb972a841u);
	}
	mutex_unlock(&priv->conf_mutex);
	return 0;
}

static int rtl92fe_ampdu_tx_stop_flush(struct rtl92fe_priv *priv,
				       struct rtl92fe_sta *rsta, u16 tid)
{
	int flush_rc;

	if (tid < IEEE80211_FIRST_TSPEC_TSID && rsta)
		smp_store_release(&rsta->ampdu_tid_mask,
				  READ_ONCE(rsta->ampdu_tid_mask) & ~BIT(tid));
	mutex_lock(&priv->conf_mutex);
	flush_rc = rtl92fe_tx_flush_rings(priv);
	mutex_unlock(&priv->conf_mutex);
	/* A failed flush cannot confirm old BA traffic was drained. */
	if (flush_rc == -EIO || flush_rc == -ETIMEDOUT)
		rtl92fe_request_rx_recovery(priv);
	return 0;
}

static int rtl92fe_ampdu_tx_stop_cont(struct ieee80211_vif *vif,
				      const struct ieee80211_ampdu_params *params,
				      struct rtl92fe_sta *rsta)
{
	u16 tid = params->tid;

	if (tid < IEEE80211_FIRST_TSPEC_TSID && rsta)
		smp_store_release(&rsta->ampdu_tid_mask,
				  READ_ONCE(rsta->ampdu_tid_mask) & ~BIT(tid));
	if (tid < IEEE80211_FIRST_TSPEC_TSID && params->sta)
		ieee80211_stop_tx_ba_cb_irqsafe(vif, params->sta->addr, tid);
	return 0;
}

static int rtl92fe_ampdu_action(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
				struct ieee80211_ampdu_params *params)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct rtl92fe_sta *rsta;

	if (!params)
		return -EINVAL;
	if (params->action == IEEE80211_AMPDU_RX_START ||
	    params->action == IEEE80211_AMPDU_RX_STOP)
		return 0;
	rsta = params->sta ? (struct rtl92fe_sta *)params->sta->drv_priv : NULL;

	switch (params->action) {
	case IEEE80211_AMPDU_TX_START:
		return rtl92fe_ampdu_tx_start(priv, params, rsta);
	case IEEE80211_AMPDU_TX_OPERATIONAL:
		return rtl92fe_ampdu_tx_operational(priv, params, rsta);
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		return rtl92fe_ampdu_tx_stop_flush(priv, rsta, params->tid);
	case IEEE80211_AMPDU_TX_STOP_CONT:
		return rtl92fe_ampdu_tx_stop_cont(vif, params, rsta);
	default:
		return -EOPNOTSUPP;
	}
}

static u16 rtl92fe_tsf_reg(const struct ieee80211_vif *vif)
{
	if (vif && vif->type != NL80211_IFTYPE_AP_VLAN) {
		const struct rtl92fe_vif *rvif = (const struct rtl92fe_vif *)vif->drv_priv;

		if (rvif->port == 1)
			return REG_TSFTR1;
	}
	return REG_TSFTR;
}

static u64 rtl92fe_get_tsf(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct rtl92fe_priv *priv = hw->priv;
	u16 reg = rtl92fe_tsf_reg(vif);
	u32 lo, hi;

	if (!rtl92fe_io_active(priv))
		return 0;
	hi = rtl_r32(priv, reg + 4);
	lo = rtl_r32(priv, reg);
	if (hi != rtl_r32(priv, reg + 4)) {
		hi = rtl_r32(priv, reg + 4);
		lo = rtl_r32(priv, reg);
	}
	return ((u64)hi << 32) | lo;
}

static void rtl92fe_set_tsf(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u64 tsf)
{
	struct rtl92fe_priv *priv = hw->priv;
	u16 reg = rtl92fe_tsf_reg(vif);

	if (!rtl92fe_io_active(priv))
		return;
	rtl_w32(priv, reg, (u32)tsf);
	rtl_w32(priv, reg + 4, (u32)(tsf >> 32));
}

static void rtl92fe_reset_tsf(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct rtl92fe_priv *priv = hw->priv;
	u8 mask = 0x03u;

	if (vif && vif->type != NL80211_IFTYPE_AP_VLAN) {
		const struct rtl92fe_vif *rvif = (const struct rtl92fe_vif *)vif->drv_priv;

		mask = (rvif->port == 1) ? BIT(1) : BIT(0);
	}
	if (!rtl92fe_io_active(priv))
		return;
	rtl_w8(priv, REG_DUAL_TSF_RST, mask);
}

static void rtl92fe_sw_scan_start(struct ieee80211_hw *hw,
				  struct ieee80211_vif *vif,
				  const u8 *mac_addr)
{
	struct rtl92fe_priv *priv = hw->priv;

	mutex_lock(&priv->conf_mutex);
	priv->scanning = true;
	if (rtl92fe_io_active(priv))
		rtl_rmw8(priv, REG_TXPAUSE, BIT(6), BIT(6));
	mutex_unlock(&priv->conf_mutex);
}

static void rtl92fe_sw_scan_complete(struct ieee80211_hw *hw,
				     struct ieee80211_vif *vif)
{
	struct rtl92fe_priv *priv = hw->priv;

	mutex_lock(&priv->conf_mutex);
	priv->scanning = false;
	if (rtl92fe_io_active(priv)) {
		rtl_rmw8(priv, REG_TXPAUSE, BIT(6), 0x00);
		/* Refill without depending on a beacon IRQ that may not resume. */
		if (READ_ONCE(priv->bcn_enabled))
			schedule_work(&priv->bcn_work);
	}
	mutex_unlock(&priv->conf_mutex);
}

static const struct ieee80211_ops rtl92fe_ops = {
	.tx = rtl92fe_tx,
	.wake_tx_queue = ieee80211_handle_wake_tx_queue,
	.start = rtl92fe_start,
	.stop = rtl92fe_stop,
	.add_interface = rtl92fe_add_interface,
	.remove_interface = rtl92fe_remove_interface,
	.config = rtl92fe_config,
	.bss_info_changed = rtl92fe_bss_info_changed,
	.configure_filter = rtl92fe_configure_filter,
	.sw_scan_start = rtl92fe_sw_scan_start,
	.sw_scan_complete = rtl92fe_sw_scan_complete,
	.sta_add = rtl92fe_sta_add,
	.sta_remove = rtl92fe_sta_remove,
	.conf_tx = rtl92fe_conf_tx,
	.ampdu_action = rtl92fe_ampdu_action,
	.add_chanctx = ieee80211_emulate_add_chanctx,
	.remove_chanctx = ieee80211_emulate_remove_chanctx,
	.change_chanctx = ieee80211_emulate_change_chanctx,
	.switch_vif_chanctx = ieee80211_emulate_switch_vif_chanctx,
	.get_tsf = rtl92fe_get_tsf,
	.set_tsf = rtl92fe_set_tsf,
	.reset_tsf = rtl92fe_reset_tsf,
};

static const struct ieee80211_supported_band rtl92fe_band_2ghz_tmpl = {
	.n_channels = ARRAY_SIZE(rtl92fe_2ghz_channels),
	.n_bitrates = ARRAY_SIZE(rtl92fe_2ghz_rates),
	.ht_cap = {
		.ht_supported = true,
		.cap = IEEE80211_HT_CAP_SUP_WIDTH_20_40 |
		       IEEE80211_HT_CAP_SGI_20 |
		       IEEE80211_HT_CAP_SGI_40 |
		       IEEE80211_HT_CAP_TX_STBC |
		       (1 << IEEE80211_HT_CAP_RX_STBC_SHIFT),
		.ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K,
		.ampdu_density = IEEE80211_HT_MPDU_DENSITY_8,
		.mcs = {
			.rx_mask = { 0xff, 0xff, 0x00, 0x00 },
			.tx_params = IEEE80211_HT_MCS_TX_DEFINED,
		},
	},
};

static int rtl92fe_r15_read_mac_cell(struct device_node *node, const char *name, u8 *addr)
{
	struct nvmem_cell *cell;
	size_t len;
	u8 *data;
	int ret = 0;

	cell = of_nvmem_cell_get(node, name);
	if (IS_ERR(cell))
		return PTR_ERR(cell);
	data = nvmem_cell_read(cell, &len);
	nvmem_cell_put(cell);
	if (IS_ERR(data))
		return PTR_ERR(data);

	if (len != ETH_ALEN || !is_valid_ether_addr(data))
		ret = -EINVAL;
	else
		memcpy(addr, data, ETH_ALEN);
	kfree(data);
	return ret;
}

static int rtl92fe_r15_match_wifi_node(struct pci_dev *pdev)
{
	struct device_node *node, *host;
	int ret = -ENODEV;

	node = of_find_node_by_path("r15-wifi2g");
	if (!node)
		return -EINVAL;
	host = of_get_parent(node);
	if (host && node == pci_device_to_OF_node(pdev) &&
	    host == pci_bus_to_OF_node(pdev->bus) && pci_is_root_bus(pdev->bus) &&
	    pdev->devfn == PCI_DEVFN(1, 0) &&
	    of_device_is_available(node) &&
	    of_device_is_compatible(node, "pci10ec,818c"))
		ret = 0;
	of_node_put(host);
	of_node_put(node);
	return ret;
}

static int rtl92fe_r15_factory_mac(struct pci_dev *pdev, u8 *addr)
{
	struct device_node *node;
	u8 base[ETH_ALEN], derived[ETH_ALEN];
	int ret;

	ret = rtl92fe_r15_match_wifi_node(pdev);
	if (ret)
		return ret;

	node = pci_device_to_OF_node(pdev);
	/* Check the raw ODM base before an index can turn blank data into a MAC. */
	ret = rtl92fe_r15_read_mac_cell(node, "r15-mac-base", base);
	if (ret)
		return ret;
	ret = rtl92fe_r15_read_mac_cell(node, "mac-address", derived);
	if (ret)
		return ret;

	eth_addr_add(base, 2);
	if (memcmp(base, derived, ETH_ALEN))
		return -EINVAL;
	memcpy(addr, derived, ETH_ALEN);
	return 0;
}

static int rtl92fe_assign_macs(struct pci_dev *pdev, u8 (*addr)[ETH_ALEN])
{
	bool r15 = of_machine_is_compatible("dlink,r15-a1");
	int ret;

	if (r15) {
		ret = rtl92fe_r15_factory_mac(pdev, addr[0]);
		if (ret)
			return dev_err_probe(&pdev->dev, ret,
					     "R15 2.4 GHz factory MAC unavailable or invalid\n");
	} else {
		ret = of_get_mac_address(pdev->dev.of_node, addr[0]);
		if (ret == -EPROBE_DEFER)
			return ret;
		if (ret || !is_valid_ether_addr(addr[0])) {
			eth_random_addr(addr[0]);
			pci_warn(pdev, "no valid DT MAC, using a local address\n");
		}
	}

	memcpy(addr[1], addr[0], ETH_ALEN);
	addr[1][0] |= 0x02;
	/*
	 * On the R15 the other factory interfaces are adjacent 48-bit
	 * increments. Flip a high bit, not an address suffix shared with
	 * those interfaces, when deriving the locally administered second VIF.
	 */
	if (r15)
		addr[1][0] ^= 0x80;
	else
		addr[1][5] ^= 0x01;

	return 0;
}

static int rtl92fe_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct ieee80211_hw *hw;
	struct rtl92fe_priv *priv;
	int rc;

	rc = pci_enable_device(pdev);
	if (rc)
		return rc;

	pci_clear_master(pdev);
	rc = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (rc) {
		pci_err(pdev, "32-bit DMA mask failed: %d\n", rc);
		goto err_disable_pci;
	}

	if (!(pci_resource_flags(pdev, 2) & IORESOURCE_MEM) ||
	    pci_resource_len(pdev, 2) < FW_START_ADDR_92F + FW_PAGE_SIZE) {
		pci_err(pdev, "BAR2 does not cover the firmware window: %pR\n",
			&pdev->resource[2]);
		rc = -ENODEV;
		goto err_disable_pci;
	}

	rc = pcim_iomap_regions(pdev, BIT(2), DRV_NAME);
	if (rc) {
		pci_err(pdev, "BAR2 iomap failed: %d\n", rc);
		goto err_disable_pci;
	}

	hw = ieee80211_alloc_hw(sizeof(*priv), &rtl92fe_ops);
	if (!hw) {
		rc = -ENOMEM;
		goto err_disable_pci;
	}

	SET_IEEE80211_DEV(hw, &pdev->dev);
	priv = hw->priv;
	priv->pdev = pdev;
	priv->hw = hw;
	priv->io = pcim_iomap_table(pdev)[2];
	priv->pci_enabled = true;
	priv->cur_channel = 6;
	priv->cur_rx_ch = 6;
	priv->txpower_dbm = 20;
	priv->rrsr_rates = RTL92FE_LEGACY_RATES;
	atomic64_set(&priv->tx_dma_reclaimed_cnt, 0);
	atomic64_set(&priv->tx_dma_noack_requested_cnt, 0);
	atomic64_set(&priv->tx_dma_status_requested_cnt, 0);
	atomic64_set(&priv->tx_bench_assumed_ack_cnt, 0);
	atomic64_set(&priv->tx_data_seeded_cnt, 0);
	atomic64_set(&priv->tx_data_hw_ra_cnt, 0);
	atomic64_set(&priv->bcn_desc_busy_cnt, 0);
	priv->last_data_tx_rate = 0xffu;
	priv->last_data_tx_mcs = -1;
	priv->c2h_txrpt_last_rate = 0xffu;
	mutex_init(&priv->conf_mutex);
	INIT_WORK(&priv->bcn_work, rtl92fe_bcn_work);
	INIT_DELAYED_WORK(&priv->therm_work, rtl92fe_therm_work);
	set_bit(0, &priv->macid_map);

	pci_set_drvdata(pdev, hw);

	rc = rtl92fe_assign_macs(pdev, priv->mac_addrs);
	if (rc)
		goto err_free_hw;
	SET_IEEE80211_PERM_ADDR(hw, priv->mac_addrs[0]);

	memcpy(priv->channels, rtl92fe_2ghz_channels, sizeof(priv->channels));
	memcpy(priv->rates, rtl92fe_2ghz_rates, sizeof(priv->rates));
	priv->band_2ghz = rtl92fe_band_2ghz_tmpl;
	priv->band_2ghz.channels = priv->channels;
	priv->band_2ghz.bitrates = priv->rates;

	hw->wiphy->n_addresses = RTL92FE_MAX_VIFS;
	hw->wiphy->addresses = (struct mac_address *)priv->mac_addrs;
	hw->wiphy->bands[NL80211_BAND_2GHZ] = &priv->band_2ghz;
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION) |
				     BIT(NL80211_IFTYPE_AP) |
				     BIT(NL80211_IFTYPE_AP_VLAN);
	hw->wiphy->flags |= WIPHY_FLAG_4ADDR_AP | WIPHY_FLAG_4ADDR_STATION;
	hw->wiphy->iface_combinations = rtl92fe_if_combs;
	hw->wiphy->n_iface_combinations = ARRAY_SIZE(rtl92fe_if_combs);
	hw->wiphy->max_scan_ssids = 4;

	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, AMPDU_AGGREGATION);
	ieee80211_hw_set(hw, SUPPORTS_HT_CCK_RATES);
	ieee80211_hw_set(hw, SPECTRUM_MGMT);
	ieee80211_hw_set(hw, MFP_CAPABLE);

	hw->queues = 4;
	hw->max_rates = 2;
	hw->max_rate_tries = 7;
	hw->sta_data_size = sizeof(struct rtl92fe_sta);
	hw->vif_data_size = sizeof(struct rtl92fe_vif);

	rc = rtl92fe_dma_alloc(priv);
	if (rc)
		goto err_free_hw;

	rc = ieee80211_register_hw(hw);
	if (rc) {
		pci_err(pdev, "ieee80211_register_hw failed: %d\n", rc);
		goto err_free_dma;
	}
	rtl92fe_debugfs_init(priv);

	pci_info(pdev, "registered rtl8192fe mac80211 radio (mac=%pM)\n",
		 priv->mac_addrs[0]);
	return 0;

err_free_dma:
	rtl92fe_dma_free(priv);
err_free_hw:
	pci_set_drvdata(pdev, NULL);
	ieee80211_free_hw(hw);
err_disable_pci:
	pci_disable_device(pdev);
	return rc;
}

static void rtl92fe_remove(struct pci_dev *pdev)
{
	struct ieee80211_hw *hw = pci_get_drvdata(pdev);
	struct rtl92fe_priv *priv;

	if (!hw)
		return;
	priv = hw->priv;
	rtl92fe_debugfs_exit(priv);
	ieee80211_unregister_hw(hw);
	cancel_delayed_work_sync(&priv->therm_work);
	cancel_work_sync(&priv->bcn_work);
	/* If config space is inaccessible, do not recycle possible DMA targets. */
	if (!rtl92fe_dma_fenced(priv)) {
		pci_err(pdev, "unconfirmed DMA stop; quarantining allocations\n");
		if (priv->pci_enabled)
			pci_disable_device(pdev);
		pci_set_drvdata(pdev, NULL);
		netif_napi_del(&priv->napi);
		free_netdev(priv->napi_dev);
		ieee80211_free_hw(hw);
		return;
	}
	rtl92fe_dma_free(priv);
	if (priv->pci_enabled) {
		pci_disable_device(pdev);
		priv->pci_enabled = false;
	}
	pci_set_drvdata(pdev, NULL);
	ieee80211_free_hw(hw);
}

static pci_ers_result_t rtl92fe_pci_error_detected(struct pci_dev *pdev,
						   pci_channel_state_t state)
{
	struct ieee80211_hw *hw = pci_get_drvdata(pdev);
	struct rtl92fe_priv *priv;
	bool was_started;

	if (!hw)
		return PCI_ERS_RESULT_DISCONNECT;

	priv = hw->priv;
	mutex_lock(&priv->conf_mutex);
	was_started = priv->hw_started;
	WRITE_ONCE(priv->running, false);
	rtl92fe_sync_submitters(priv);
	if (was_started) {
		/*
		 * Per Linux PCI error recovery contract, do not access BAR
		 * MMIO registers in error_detected() when the link may be
		 * frozen; quiesce IRQs, NAPI, and software state only, and
		 * defer hardware reset and TX DMA unmap/free until slot_reset().
		 */
		free_irq(pdev->irq, priv);
		napi_disable(&priv->napi);
		rtl92fe_dma_quiesce(priv);
		rtl92fe_thermal_reset(priv);
		priv->hw_started = false;
		priv->scanning = false;
	} else {
		rtl92fe_dma_quiesce(priv);
	}
	mutex_unlock(&priv->conf_mutex);

	if (was_started) {
		cancel_delayed_work_sync(&priv->therm_work);
		cancel_work_sync(&priv->bcn_work);
	}
	if (priv->pci_enabled) {
		pci_disable_device(pdev);
		priv->pci_enabled = false;
	}

	if (state == pci_channel_io_perm_failure)
		return PCI_ERS_RESULT_DISCONNECT;

	return PCI_ERS_RESULT_NEED_RESET;
}

static pci_ers_result_t rtl92fe_pci_slot_reset(struct pci_dev *pdev)
{
	struct ieee80211_hw *hw = pci_get_drvdata(pdev);
	struct rtl92fe_priv *priv;
	int rc;

	if (!hw)
		return PCI_ERS_RESULT_DISCONNECT;

	priv = hw->priv;
	rc = pci_enable_device(pdev);
	if (rc) {
		pci_err(pdev, "pci_enable_device failed during AER reset: %d\n", rc);
		return PCI_ERS_RESULT_DISCONNECT;
	}
	priv->pci_enabled = true;
	rc = rtl92fe_dma_fenced(priv) ? rtl92fe_reset_dirty_hw(priv) : -EIO;
	if (rc) {
		pci_err(pdev, "HW reset failed during AER slot_reset: %d\n", rc);
		pci_disable_device(pdev);
		priv->pci_enabled = false;
		return PCI_ERS_RESULT_DISCONNECT;
	}

	rtl92fe_dma_free_tx_skbs(priv);
	return PCI_ERS_RESULT_RECOVERED;
}

static void rtl92fe_pci_resume(struct pci_dev *pdev)
{
	struct ieee80211_hw *hw = pci_get_drvdata(pdev);

	if (hw)
		ieee80211_restart_hw(hw);
}

static const struct pci_error_handlers rtl92fe_pci_err_handlers = {
	.error_detected = rtl92fe_pci_error_detected,
	.slot_reset = rtl92fe_pci_slot_reset,
	.resume = rtl92fe_pci_resume,
};

static void __maybe_unused rtl92fe_pm_rollback_d3(struct pci_dev *pdev,
						  struct ieee80211_hw *hw,
						  bool was_started,
						  bool was_pci_enabled)
{
	struct rtl92fe_priv *priv = hw->priv;
	int rc_d0 = pci_set_power_state(pdev, PCI_D0);

	if (rc_d0) {
		pci_err(pdev, "PM rollback D0 restore failed: %d\n", rc_d0);
		WRITE_ONCE(priv->hw_failed, true);
		return;
	}
	if (was_pci_enabled) {
		int rc_en;

		pci_restore_state(pdev);
		rc_en = pci_enable_device(pdev);
		if (rc_en) {
			pci_err(pdev, "PM rollback pci_enable_device failed: %d\n", rc_en);
			WRITE_ONCE(priv->hw_failed, true);
			return;
		}
		priv->pci_enabled = true;
	}
	if (was_started && priv->pci_enabled) {
		WRITE_ONCE(priv->hw_failed, false);
		ieee80211_restart_hw(hw);
	}
}

static int __maybe_unused rtl92fe_pm_suspend(struct device *dev)
{
	struct pci_dev *pdev = to_pci_dev(dev);
	struct ieee80211_hw *hw = pci_get_drvdata(pdev);
	struct rtl92fe_priv *priv;
	bool was_started, was_pci_enabled;
	int rc;

	if (!hw)
		return 0;

	priv = hw->priv;
	was_started = READ_ONCE(priv->hw_started);
	was_pci_enabled = priv->pci_enabled;
	rtl92fe_stop(hw, true);
	if (priv->pci_enabled) {
		rc = pci_save_state(pdev);
		if (rc) {
			pci_err(pdev, "pci_save_state failed on suspend: %d\n", rc);
			if (was_started)
				ieee80211_restart_hw(hw);
			return rc;
		}
		pci_disable_device(pdev);
		priv->pci_enabled = false;
	}
	rc = pci_set_power_state(pdev, PCI_D3hot);
	if (rc) {
		pci_err(pdev, "pci_set_power_state(D3hot) failed: %d\n", rc);
		rtl92fe_pm_rollback_d3(pdev, hw, was_started, was_pci_enabled);
		return rc;
	}
	priv->suspended = true;
	return 0;
}

static int __maybe_unused rtl92fe_pm_resume(struct device *dev)
{
	struct pci_dev *pdev = to_pci_dev(dev);
	struct ieee80211_hw *hw = pci_get_drvdata(pdev);
	struct rtl92fe_priv *priv;
	int rc;

	if (!hw)
		return 0;

	priv = hw->priv;
	rc = pci_set_power_state(pdev, PCI_D0);
	if (rc) {
		pci_err(pdev, "pci_set_power_state(D0) failed on resume: %d\n", rc);
		return rc;
	}
	pci_restore_state(pdev);
	rc = pci_enable_device(pdev);
	if (rc) {
		pci_err(pdev, "pci_enable_device failed on PM resume: %d\n", rc);
		return rc;
	}
	priv->pci_enabled = true;
	if (!rtl92fe_dma_fenced(priv)) {
		pci_disable_device(pdev);
		priv->pci_enabled = false;
		return -EIO;
	}
	rc = rtl92fe_reset_dirty_hw(priv);
	if (rc) {
		pci_disable_device(pdev);
		priv->pci_enabled = false;
		return rc;
	}
	priv->suspended = false;
	WRITE_ONCE(priv->hw_failed, false);
	ieee80211_restart_hw(hw);
	return 0;
}

static SIMPLE_DEV_PM_OPS(rtl92fe_pm_ops, rtl92fe_pm_suspend, rtl92fe_pm_resume);

static const struct pci_device_id rtl92fe_pci_ids[] = {
	{ PCI_DEVICE(PCI_VENDOR_REALTEK, PCI_DEVICE_RTL8192FE) },
	{ }
};
MODULE_DEVICE_TABLE(pci, rtl92fe_pci_ids);

static struct pci_driver rtl92fe_pci_driver = {
	.name = DRV_NAME,
	.id_table = rtl92fe_pci_ids,
	.probe = rtl92fe_probe,
	.remove = rtl92fe_remove,
	.err_handler = &rtl92fe_pci_err_handlers,
	.driver.pm = pm_sleep_ptr(&rtl92fe_pm_ops),
};

module_pci_driver(rtl92fe_pci_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("tinyredphoenix");
MODULE_DESCRIPTION("mac80211 PCIe driver for Realtek RTL8192FE");
MODULE_FIRMWARE(RTL92FE_FW_NAME);
MODULE_FIRMWARE(RTL92FE_CAL_NAME);
