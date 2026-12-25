// SPDX-License-Identifier: GPL-2.0-only
/* PCIe TXBD/RXBD DMA rings, NAPI RX/TX completion, and BCNQ handling for RTL8192FE. */
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/ieee80211.h>
#include <linux/prefetch.h>

#include "rtl8192fe.h"

#define RTL92FE_BCN_OWN BIT(31)

static bool dis_data_fb;
module_param(dis_data_fb, bool, 0644);
MODULE_PARM_DESC(dis_data_fb, "Disable HW TX data-rate fallback (force exact rate)");

/*
 * Without H2C MACID_CFG_RAID / MEDIA_STATUS_RPT and HW TX reports (c2h_rx=0),
 * minstrel_ht stays pinned at MCS 0 (6.5 MBit/s) because data reclaim never
 * fabricates IEEE80211_TX_STAT_ACK. Default USERATE=1 seeds bulk HT data at
 * a peer-supported 1SS MCS (capped by data_ht_seed_mcs) with HW fallback enabled
 * (DISDATAFB=0, DATA_RATE_FB_LMT=0x1f, RTS_RATE_FB_LMT=0x0f). Leave
 * data_use_hw_ra=0 unless testing 8051 FW RA on the bench.
 */
static int data_ht_seed_mcs = 7;
module_param(data_ht_seed_mcs, int, 0644);
MODULE_PARM_DESC(data_ht_seed_mcs,
		 "Initial HT MCS seed (0=off, 1..7 1SS, 8..15 2SS if tx2path) when r0 is MCS 0");

static bool data_use_hw_ra;
module_param(data_use_hw_ra, bool, 0644);
MODULE_PARM_DESC(data_use_hw_ra,
		 "Bench only: clear TXDESC USERATE on bulk data to test FW RA (needs H2C RAID)");

/*
 * Opt-in C2H TX-report probing: keeps default false until live silicon test.
 * On 88XX/8192F, REG_TXRPT_CTRL (0x047c) holds FIFO pointers (not enable bits);
 * per-queue reporting uses REG_FWHW_TXQ_CTRL+1 (0x0421) EN_QUEUE_RPT (0x1f),
 * HIMR0 BIT_C2HCMD_MSK, and TX_DW2_SPE_RPT + TX_DW6_SW_DEFINE tagging so FW can
 * emit EXTEND_C2H_88XX_CCX_RPT via RX_DW2_C2HPKT. C2H_88XX_TX_RATE (0x04) also
 * requires H2C 0x43 (AP_REQ_TXREP). Does not stall SKBs or fake ACKs.
 */
static bool enable_c2h_txrpt;
module_param(enable_c2h_txrpt, bool, 0644);
MODULE_PARM_DESC(enable_c2h_txrpt,
		 "Bench only: enable TXQ RPT (0x0421), HIMR0 C2HCMD, and SPE_RPT/SW_DEFINE tagging");

/*
 * TODO(WIFI): DMA completion does not prove an air ACK; keep this enabled for
 * successful Open System auth and association responses until hardware TX
 * report ACK feedback is wired. Never claim success on data, control-port,
 * action, or rejected frames.
 */
static bool bench_mgmt_ack_on_reclaim = true;
module_param(bench_mgmt_ack_on_reclaim, bool, 0644);
MODULE_PARM_DESC(bench_mgmt_ack_on_reclaim,
		 "Bench only: assume ACK for successful AP join responses on DMA reclaim");

static bool rtl92fe_is_join_ack_frame(const struct ieee80211_mgmt *mgmt,
				      unsigned int len)
{
	__le16 fc = mgmt->frame_control;

	if (ieee80211_is_auth(fc))
		return len >= offsetof(struct ieee80211_mgmt, u.auth.variable) &&
		       le16_to_cpu(mgmt->u.auth.auth_alg) == WLAN_AUTH_OPEN &&
		       le16_to_cpu(mgmt->u.auth.auth_transaction) == 2 &&
		       le16_to_cpu(mgmt->u.auth.status_code) == WLAN_STATUS_SUCCESS;
	if (ieee80211_is_assoc_resp(fc) || ieee80211_is_reassoc_resp(fc))
		return len >= offsetof(struct ieee80211_mgmt, u.assoc_resp.variable) &&
		       le16_to_cpu(mgmt->u.assoc_resp.status_code) == WLAN_STATUS_SUCCESS;
	return false;
}

static bool rtl92fe_bench_assume_join_ack(struct sk_buff *skb, u8 qid)
{
	const struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	const struct ieee80211_mgmt *mgmt = (const void *)skb->data;

	if (!READ_ONCE(bench_mgmt_ack_on_reclaim) || qid != RTL92FE_Q_MGNT ||
	    !(info->flags & IEEE80211_TX_CTL_REQ_TX_STATUS) ||
	    (info->flags & IEEE80211_TX_CTL_NO_ACK) ||
	    skb->len < offsetof(struct ieee80211_mgmt, u) ||
	    is_multicast_ether_addr(mgmt->da))
		return false;

	return rtl92fe_is_join_ack_frame(mgmt, skb->len);
}

static const u16 txq_desa_regs[RTL92FE_NUM_TXQ] = {
	REG_MGQ_TXBD_DESA, REG_VOQ_TXBD_DESA, REG_VIQ_TXBD_DESA,
	REG_BEQ_TXBD_DESA, REG_BKQ_TXBD_DESA, REG_HI0Q_TXBD_DESA,
};

static const u16 txq_num_regs[RTL92FE_NUM_TXQ] = {
	REG_MGQ_TXBD_NUM, REG_VOQ_TXBD_NUM, REG_VIQ_TXBD_NUM,
	REG_BEQ_TXBD_NUM, REG_BKQ_TXBD_NUM, REG_HI0Q_TXBD_NUM,
};

static const u16 txq_idx_regs[RTL92FE_NUM_TXQ] = {
	REG_MGQ_TXBD_IDX, REG_VOQ_TXBD_IDX, REG_VIQ_TXBD_IDX,
	REG_BEQ_TXBD_IDX, REG_BKQ_TXBD_IDX, REG_HI0Q_TXBD_IDX,
};

static u32 rtl92fe_himr0_mask(struct rtl92fe_priv *priv)
{
	u32 m = BIT_ROK_MSK | BIT_RDU_MSK |
		BIT_VODOK_MSK | BIT_VIDOK_MSK | BIT_BEDOK_MSK |
		BIT_BKDOK_MSK | BIT_MGTDOK_MSK | BIT_HIGHDOK_MSK;

	if (READ_ONCE(priv->bcn_enabled))
		m |= BIT_TXBCN0OK_MSK | BIT_TXBCN0ERR_MSK;
	if (READ_ONCE(priv->c2h_txrpt_active))
		m |= BIT_C2HCMD_MSK;
	return m;
}

static void rtl92fe_refresh_himr0(struct rtl92fe_priv *priv)
{
	unsigned long flags;

	spin_lock_irqsave(&priv->himr_lock, flags);
	priv->himr0 = rtl92fe_himr0_mask(priv);
	if (rtl92fe_io_active(priv) && !READ_ONCE(priv->retuning) && !priv->irq_masked)
		rtl_w32(priv, REG_HIMR0, priv->himr0);
	spin_unlock_irqrestore(&priv->himr_lock, flags);
}

static void rtl92fe_c2h_txrpt_apply(struct rtl92fe_priv *priv, bool enable)
{
	unsigned long flags;

	if (pci_channel_offline(priv->pdev) ||
	    rtl_r32(priv, REG_FWHW_TXQ_CTRL) == 0xffffffffu)
		return;
	spin_lock_irqsave(&priv->bcn_lock, flags);
	rtl_rmw8(priv, REG_FWHW_TXQ_CTRL + 1, FWHW_TXQ_CTRL_TXQ_RPT_EN,
		 enable ? FWHW_TXQ_CTRL_TXQ_RPT_EN : 0);
	WRITE_ONCE(priv->c2h_txrpt_active, enable);
	spin_unlock_irqrestore(&priv->bcn_lock, flags);
}

void rtl92fe_c2h_txrpt_sync(struct rtl92fe_priv *priv)
{
	bool want = READ_ONCE(enable_c2h_txrpt);

	if (want == READ_ONCE(priv->c2h_txrpt_active) ||
	    pci_channel_offline(priv->pdev))
		return;
	rtl92fe_c2h_txrpt_apply(priv, want);
	rtl92fe_refresh_himr0(priv);
}

void rtl92fe_c2h_txrpt_stop(struct rtl92fe_priv *priv)
{
	if (!READ_ONCE(priv->c2h_txrpt_active))
		return;
	rtl92fe_c2h_txrpt_apply(priv, false);
}

void rtl92fe_program_rrsr(struct rtl92fe_priv *priv)
{
	u32 rrsr = priv->rrsr_rates ? priv->rrsr_rates : RTL92FE_LEGACY_RATES;

	if (priv->short_preamble)
		rrsr |= BIT(23);
	rtl_w32(priv, REG_RRSR, rrsr);
}

void rtl92fe_sync_bw_mac_regs(struct rtl92fe_priv *priv, u8 bw)
{
	u32 ctl;

	if (pci_channel_offline(priv->pdev))
		return;
	ctl = rtl_r32(priv, REG_WMAC_TRXPTCL_CTL);
	if (ctl == 0xffffffffu)
		return;
	ctl &= ~WMAC_TRXPTCL_RFMOD_MASK;
	if (bw)
		ctl |= BIT_WMAC_TRXPTCL_RFMOD_40M;
	rtl_w32(priv, REG_WMAC_TRXPTCL_CTL, ctl);
}

static u8 rtl92fe_basic_tx_rate(u32 basic, bool no_cck)
{
	u32 allowed = RTL92FE_LEGACY_RATES;

	if (no_cck)
		allowed &= ~GENMASK(3, 0);
	basic &= allowed;
	if (!basic)
		return no_cck ? HW_RATE_6M : HW_RATE_1M;
	return __ffs(basic);
}

static u8 rtl92fe_hw_rate_from_txinfo(const struct ieee80211_tx_rate *r,
				      u8 fallback)
{
	if (r->idx < 0)
		return fallback;

	if (r->flags & IEEE80211_TX_RC_MCS) {
		u8 mcs = min_t(u8, (u8)r->idx, 15);

		return (u8)(HW_RATE_MCS0 + mcs);
	}

	/* 2.4 GHz band rate indices: 0..3 CCK, 4..11 OFDM (match HW_RATE_1M..54M) */
	if (r->idx <= 11)
		return (u8)r->idx;
	return fallback;
}

static u16 rtl92fe_txq_free_slots(const struct rtl92fe_tx_ring *ring)
{
	return (u16)((ring->hw_idx + RTL92FE_TX_RING_SIZE - ring->host_idx - 1u) %
		     RTL92FE_TX_RING_SIZE);
}

static int rtl92fe_dma_alloc_tx_rings(struct rtl92fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	int q;

	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		struct rtl92fe_tx_ring *ring = &priv->txq[q];

		ring->bd = dma_alloc_coherent(dev,
					      RTL92FE_TX_RING_SIZE * sizeof(*ring->bd),
					      &ring->bd_dma, GFP_KERNEL);
		ring->desc = dma_alloc_coherent(dev,
						RTL92FE_TX_RING_SIZE * sizeof(*ring->desc),
						&ring->desc_dma, GFP_KERNEL);
		if (!ring->bd || !ring->desc)
			return -ENOMEM;
	}
	return 0;
}

static int rtl92fe_dma_alloc_rx_bufs(struct rtl92fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	int i;

	for (i = 0; i < RTL92FE_RX_RING_SIZE; i++) {
		struct sk_buff *skb = dev_alloc_skb(RTL92FE_RX_BUF_SIZE);
		dma_addr_t dma;

		if (!skb)
			return -ENOMEM;
		dma = dma_map_single(dev, skb->data, RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
		if (dma_mapping_error(dev, dma)) {
			dev_kfree_skb_any(skb);
			return -ENOMEM;
		}
		priv->rxq.skb[i] = skb;
		priv->rxq.skb_dma[i] = dma;
		/* 0xffff cannot be a completed 13-bit RXTAG. */
		priv->rxq.bd[i].dword0 = cpu_to_le32((RTL92FE_RX_BUF_SIZE & 0x3fffu) |
						  (RTL92FE_RXTAG_INVALID << 16));
		priv->rxq.bd[i].dword1 = cpu_to_le32((u32)dma);
	}
	/* Ensure all RX buffer descriptors are visible before enabling RX DMA. */
	wmb();
	return 0;
}

int rtl92fe_dma_alloc(struct rtl92fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	int q;

	spin_lock_init(&priv->bcn_lock);
	spin_lock_init(&priv->himr_lock);
	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		spin_lock_init(&priv->txq[q].lock);
		priv->txq[q].reg_rwptr = txq_idx_regs[q];
	}

	priv->napi_dev = alloc_netdev_dummy(0);
	if (!priv->napi_dev)
		return -ENOMEM;
	netif_napi_add(priv->napi_dev, &priv->napi, rtl92fe_napi_poll);

	if (rtl92fe_dma_alloc_tx_rings(priv))
		goto err_free;

	priv->bcn_bd = dma_alloc_coherent(dev, sizeof(*priv->bcn_bd),
					  &priv->bcn_bd_dma, GFP_KERNEL);
	priv->bcn_desc = dma_alloc_coherent(dev, 64, &priv->bcn_desc_dma, GFP_KERNEL);
	priv->bcn_buf = dma_alloc_coherent(dev, RTL92FE_MAX_BCN_LEN,
					   &priv->bcn_buf_dma, GFP_KERNEL);
	if (!priv->bcn_bd || !priv->bcn_desc || !priv->bcn_buf)
		goto err_free;

	priv->rxq.bd = dma_alloc_coherent(dev,
					  RTL92FE_RX_RING_SIZE * sizeof(*priv->rxq.bd),
					  &priv->rxq.bd_dma, GFP_KERNEL);
	if (!priv->rxq.bd)
		goto err_free;

	if (rtl92fe_dma_alloc_rx_bufs(priv))
		goto err_free;
	return 0;

err_free:
	rtl92fe_dma_free(priv);
	return -ENOMEM;
}

void rtl92fe_dma_free_tx_skbs(struct rtl92fe_priv *priv)
{
	int q, i;

	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		struct rtl92fe_tx_ring *ring = &priv->txq[q];
		unsigned long flags;

		spin_lock_irqsave(&ring->lock, flags);
		for (i = 0; i < RTL92FE_TX_RING_SIZE; i++) {
			if (ring->skb[i]) {
				dma_unmap_single(&priv->pdev->dev, ring->skb_dma[i],
						 ring->skb[i]->len, DMA_TO_DEVICE);
				ieee80211_free_txskb(priv->hw, ring->skb[i]);
				ring->skb[i] = NULL;
				ring->skb_dma[i] = 0;
			}
		}
		ring->host_idx = 0;
		ring->hw_idx = 0;
		spin_unlock_irqrestore(&ring->lock, flags);
	}
}

static void rtl92fe_dma_free_rx_ring(struct rtl92fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	int i;

	for (i = 0; i < RTL92FE_RX_RING_SIZE; i++) {
		if (priv->rxq.skb[i]) {
			dma_unmap_single(dev, priv->rxq.skb_dma[i],
					 RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
			dev_kfree_skb_any(priv->rxq.skb[i]);
			priv->rxq.skb[i] = NULL;
		}
	}
	if (priv->rxq.frag_skb) {
		dev_kfree_skb_any(priv->rxq.frag_skb);
		priv->rxq.frag_skb = NULL;
	}
	if (priv->rxq.bd) {
		dma_free_coherent(dev, RTL92FE_RX_RING_SIZE * sizeof(*priv->rxq.bd),
				  priv->rxq.bd, priv->rxq.bd_dma);
		priv->rxq.bd = NULL;
	}
}

void rtl92fe_dma_free(struct rtl92fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	int q;

	rtl92fe_dma_free_rx_ring(priv);

	if (priv->bcn_buf) {
		dma_free_coherent(dev, RTL92FE_MAX_BCN_LEN,
				  priv->bcn_buf, priv->bcn_buf_dma);
		priv->bcn_buf = NULL;
	}
	if (priv->bcn_desc) {
		dma_free_coherent(dev, 64, priv->bcn_desc, priv->bcn_desc_dma);
		priv->bcn_desc = NULL;
	}
	if (priv->bcn_bd) {
		dma_free_coherent(dev, sizeof(*priv->bcn_bd),
				  priv->bcn_bd, priv->bcn_bd_dma);
		priv->bcn_bd = NULL;
	}

	rtl92fe_dma_free_tx_skbs(priv);
	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		struct rtl92fe_tx_ring *ring = &priv->txq[q];

		if (ring->desc) {
			dma_free_coherent(dev,
					  RTL92FE_TX_RING_SIZE * sizeof(*ring->desc),
					  ring->desc, ring->desc_dma);
			ring->desc = NULL;
		}
		if (ring->bd) {
			dma_free_coherent(dev,
					  RTL92FE_TX_RING_SIZE * sizeof(*ring->bd),
					  ring->bd, ring->bd_dma);
			ring->bd = NULL;
		}
	}

	if (priv->napi_dev) {
		netif_napi_del(&priv->napi);
		free_netdev(priv->napi_dev);
		priv->napi_dev = NULL;
	}
}

static int rtl92fe_init_llt(struct rtl92fe_priv *priv)
{
	const u32 llt_cnt = 0xf6;
	int i;

	rtl_w8(priv, REG_RQPN_NPQ, 0x29);
	rtl_w8(priv, REG_RQPN_NPQ + 2, 0x04);
	rtl_w32(priv, REG_RQPN_CTRL_HLPQ, BIT(31) | (0x9au << 16) | (0x20u << 8) | 0x0eu);

	rtl_w8(priv, REG_BCNQ_BDNY, llt_cnt);
	rtl_w8(priv, REG_MGQ_BDNY, llt_cnt);
	rtl_w8(priv, REG_DWBCN0_CTRL + 1, llt_cnt);
	rtl_w8(priv, REG_BCNQ1_BDNY, llt_cnt);
	rtl_w8(priv, REG_DWBCN1_CTRL + 1, llt_cnt);

	rtl_w32(priv, REG_AUTO_LLT, rtl_r32(priv, REG_AUTO_LLT) | BIT(16));
	for (i = 0; i < 1000; i++) {
		if (!(rtl_r32(priv, REG_AUTO_LLT) & BIT(16)))
			return 0;
		udelay(10);
	}
	pci_err(priv->pdev, "Auto-LLT timeout\n");
	return -ETIMEDOUT;
}

void rtl92fe_set_rcr(struct rtl92fe_priv *priv, u32 rcr)
{
	priv->rcr = rcr;
	rtl_w32(priv, REG_RCR, rcr);
}

static int rtl92fe_clear_mbidcam(struct rtl92fe_priv *priv)
{
	int i;

	for (i = 0; i < 8; i++) {
		int p;

		rtl_w32(priv, REG_MBIDCAMCFG_1, 0);
		rtl_w32(priv, REG_MBIDCAMCFG_2,
			BIT(31) | BIT(30) | (((u32)i & 0x1fu) << 24));
		for (p = 0; p < 100; p++) {
			u32 cam = rtl_r32(priv, REG_MBIDCAMCFG_2);

			if (cam == 0xffffffffu || pci_channel_offline(priv->pdev))
				return -EIO;
			if (!(cam & BIT(31)))
				break;
			udelay(1);
		}
		if (p >= 100) {
			pci_err(priv->pdev, "MBIDCAM clear slot %d timeout\n", i);
			return -ETIMEDOUT;
		}
	}
	return 0;
}

static void rtl92fe_init_tx_ring(struct rtl92fe_priv *priv, int q)
{
	struct rtl92fe_tx_ring *ring = &priv->txq[q];
	int i;

	ring->host_idx = 0;
	ring->hw_idx = 0;
	ring->last_progress_jiffies = jiffies;
	for (i = 0; i < RTL92FE_TX_RING_SIZE; i++) {
		if (!ring->skb[i])
			continue;
		dma_unmap_single(&priv->pdev->dev, ring->skb_dma[i],
				 ring->skb[i]->len, DMA_TO_DEVICE);
		ieee80211_free_txskb(priv->hw, ring->skb[i]);
		ring->skb[i] = NULL;
	}
	memset(ring->bd, 0, RTL92FE_TX_RING_SIZE * sizeof(*ring->bd));
	rtl_w32(priv, txq_desa_regs[q], (u32)ring->bd_dma);
	rtl_w32(priv, txq_desa_regs[q] + 4, 0);
	rtl_w16(priv, txq_num_regs[q], (1u << 12) | RTL92FE_TX_RING_SIZE);
	rtl_w32(priv, txq_idx_regs[q], 0);
	ring->hw_idx = (rtl_r32(priv, txq_idx_regs[q]) >> 16) & 0xfffu;
	if (ring->hw_idx >= RTL92FE_TX_RING_SIZE) {
		pci_warn(priv->pdev,
			 "TX q%d init HW idx %u >= %u, resetting to 0\n",
			 q, ring->hw_idx, RTL92FE_TX_RING_SIZE);
		ring->hw_idx = 0;
	}
	ring->host_idx = ring->hw_idx;
	rtl_w16(priv, txq_idx_regs[q], ring->host_idx);
}

static void rtl92fe_init_rx_ring(struct rtl92fe_priv *priv)
{
	int i;

	if (priv->rxq.frag_skb) {
		dev_kfree_skb_any(priv->rxq.frag_skb);
		priv->rxq.frag_skb = NULL;
	}
	for (i = 0; i < RTL92FE_RX_RING_SIZE; i++) {
		/* 0xffff cannot be a completed 13-bit RXTAG. */
		priv->rxq.bd[i].dword0 = cpu_to_le32((RTL92FE_RX_BUF_SIZE & 0x3fffu) |
						  (RTL92FE_RXTAG_INVALID << 16));
		priv->rxq.bd[i].dword1 = cpu_to_le32((u32)priv->rxq.skb_dma[i]);
		dma_sync_single_for_device(&priv->pdev->dev, priv->rxq.skb_dma[i],
					   RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
	}
	/* Ensure RXBD reset writes settle before programming RXBD_DESA. */
	wmb();

	rtl_w32(priv, REG_RXQ_RXBD_DESA, (u32)priv->rxq.bd_dma);
	rtl_w32(priv, REG_RXQ_RXBD_DESA + 4, 0);
	rtl_w32(priv, REG_RXQ_RXBD_IDX, 0);
	rtl_w16(priv, REG_RX_RXBD_NUM, (1u << 13) | RTL92FE_RX_RING_SIZE);

	priv->rxq.host_idx = rtl_r16(priv, REG_RXQ_RXBD_IDX + 2) & 0xfffu;
	if (priv->rxq.host_idx >= RTL92FE_RX_RING_SIZE) {
		pci_warn(priv->pdev, "RX init HW idx %u >= %u, resetting to 0\n",
			 priv->rxq.host_idx, RTL92FE_RX_RING_SIZE);
		priv->rxq.host_idx = 0;
	}
	priv->rxq.rx_tag = 0;
	rtl_w16(priv, REG_RXQ_RXBD_IDX, priv->rxq.host_idx);
}

static void rtl92fe_init_mac_timing(struct rtl92fe_priv *priv)
{
	u32 pq_map, rcr;

	/* RXFF boundary 0x3e7f */
	rtl_w32(priv, REG_TRXFF_BNDY,
		(rtl_r32(priv, REG_TRXFF_BNDY) & 0x0000ffffu) | (0x3e7fu << 16));

	/* TRXDMA queue mapping (HI=3, BE=1, BK=0, VI=2, VO=1, MGNT=2) */
	pq_map = (2u << 4) | (1u << 7) | (2u << 10) | (1u << 13) |
		 (3u << 19) | BIT(0);
	rtl_w32(priv, REG_TXDMA_PQ_MAP, pq_map);

	/* Ensure HW SEC is OFF (mac80211 SW crypto for WPA2/WPA3-SAE/MFP/11r) */
	rtl_w32(priv, REG_CR, rtl_r32(priv, REG_CR) &
		~(BIT_MAC_SEC_EN | CR_MSR_P0_MASK | CR_MSR_P1_MASK));
	rtl_w16(priv, REG_SECCFG, BIT(5)); /* BIT_NOSKMC, RXDEC=0, TXENC=0 */

	rtl_w8(priv, REG_SLOT, 0x09);
	rtl_w8(priv, REG_RX_DRVINFO_SZ, 0x04);
	rtl_w32(priv, REG_TCR, rtl_r32(priv, REG_TCR) |
		BIT(15) | BIT(14) | BIT(13) | BIT(12) | BIT(9) | BIT(5) | BIT(4));

	rtl_w16(priv, REG_RRSR, 0xffffu);
	rtl_w8(priv, REG_RRSR + 2, 0xffu);
	rtl_w16(priv, REG_SPEC_SIFS, 0x100au);
	rtl_w32(priv, REG_SIFS, 0x100a100au);
	rtl_w16(priv, REG_EIFS, 0x0040u);
	rtl_w16(priv, REG_RETRY_LIMIT, 0x3030u);
	/* Enable HW AMPDU retry (matches upstream rtl8xxxu for RTL8192F). */
	rtl_rmw8(priv, REG_FWHW_TXQ_CTRL, FWHW_TXQ_CTRL_AMPDU_RETRY,
		 FWHW_TXQ_CTRL_AMPDU_RETRY);
	rtl_w8(priv, REG_AMPDU_MAX_TIME, 0x70u);
	rtl_w32(priv, REG_AMPDU_MAX_LENGTH, 0xb972a841u);
	rtl_w16(priv, REG_MAX_AGGR_NUM, 0x2020u);

	/* Accept Mgmt/Data/Broadcast/Multicast/MyUnicast, append FCS+PHYSTS, drop CRC errs */
	rcr = BIT_APP_FCS | BIT_APP_MIC | BIT_APP_ICV | BIT_APP_PHYSTS |
	      BIT_HTC_LOC_CTRL | BIT_AMF | BIT_ADF | BIT_AB | BIT_AM | BIT_APM;
	rtl92fe_set_rcr(priv, rcr);
	rtl_w16(priv, REG_RXFLTMAP0, 0xffffu);
	rtl_w16(priv, REG_RXFLTMAP1, 0xffffu);
	rtl_w16(priv, REG_RXFLTMAP, 0xffffu);
}

static void rtl92fe_reset_pcie_dma(struct rtl92fe_priv *priv)
{
	u32 pcie_ctrl;

	/* Reset PCIe TRXDMA pointers, RXTAG mode, burst=7, pause BCNQ initially */
	pcie_ctrl = rtl_r32(priv, REG_PCIE_CTRL);
	rtl_w32(priv, REG_PCIE_CTRL, pcie_ctrl | BIT(20));
	udelay(10);
	pcie_ctrl &= ~((0x7u << PCIE_MAX_RXDMA_SHIFT) | (0x7u << PCIE_MAX_TXDMA_SHIFT) | BIT(20));
	pcie_ctrl |= BIT_RXTAG_MODE | (0x7u << PCIE_MAX_RXDMA_SHIFT) |
		     (0x7u << PCIE_MAX_TXDMA_SHIFT) | BIT_STOP_BCNQ;
	rtl_w32(priv, REG_PCIE_CTRL, pcie_ctrl);

	rtl_w8(priv, REG_PCIE_CTRL2,
	       rtl_r8(priv, REG_PCIE_CTRL2) | BIT_DIS_RXDMA_PRE | BIT_DIS_TXDMA_PRE);

	/* Start reaches this point only after fencing the previous DMA epoch. */
	memset(priv->bcn_bd, 0, sizeof(*priv->bcn_bd));
	dma_wmb();
	rtl_w32(priv, REG_BCNQ_TXBD_DESA, (u32)priv->bcn_bd_dma);
	rtl_w32(priv, REG_BCNQ_TXBD_DESA + 4, 0);
}

int rtl92fe_mac_dma_init(struct rtl92fe_priv *priv)
{
	unsigned long flags;
	int q, rc;

	rtl_w32(priv, REG_CR, rtl_r32(priv, REG_CR) | CR_TRX_ENABLE_BITS);

	rc = rtl92fe_init_llt(priv);
	if (rc)
		return rc;

	rtl_w32(priv, REG_HISR0, 0xffffffffu);
	rtl_w32(priv, REG_HISR1, 0xffffffffu);
	rtl_w32(priv, REG_INT_MIG, 0x00160000u);
	rtl_w8(priv, REG_PCIE_MULTI_TAG, rtl_r8(priv, REG_PCIE_MULTI_TAG) & ~BIT(6));
	rtl_w32(priv, REG_TXDMA_STOP_HIMR_92F, 0x3fffffffu);

	rtl92fe_init_mac_timing(priv);
	rc = rtl92fe_clear_mbidcam(priv);
	if (rc)
		return rc;

	rtl92fe_reset_pcie_dma(priv);
	for (q = 0; q < RTL92FE_NUM_TXQ; q++)
		rtl92fe_init_tx_ring(priv, q);
	rtl92fe_init_rx_ring(priv);

	/* Unpause TX/RX queues; keep BIT_STOP_BCNQ until AP beacon is configured */
	rtl_w32(priv, REG_PCIE_CTRL, rtl_r32(priv, REG_PCIE_CTRL) & ~0x3fffu);

	WRITE_ONCE(priv->bcn_enabled, false);
	WRITE_ONCE(priv->c2h_txrpt_active, false);
	smp_store_release(&priv->retuning, false);
	WRITE_ONCE(priv->hw_failed, false);
	spin_lock_irqsave(&priv->himr_lock, flags);
	/* Keep masked in software and hardware until rtl92fe_start() arms IRQ after request_irq(). */
	priv->irq_masked = true;
	priv->irq_epoch++;
	priv->himr0 = rtl92fe_himr0_mask(priv);
	rtl_w32(priv, REG_HIMR1, 0);
	rtl_w32(priv, REG_HIMR0, 0);
	rtl_w32(priv, REG_HISR0, 0xffffffffu);
	spin_unlock_irqrestore(&priv->himr_lock, flags);
	return 0;
}

/* Software-only quiesce safe when PCIe BAR MMIO is frozen/inaccessible. */
void rtl92fe_dma_quiesce(struct rtl92fe_priv *priv)
{
	unsigned long flags;

	spin_lock_irqsave(&priv->bcn_lock, flags);
	WRITE_ONCE(priv->bcn_enabled, false);
	priv->bcn_vif = NULL;
	spin_unlock_irqrestore(&priv->bcn_lock, flags);

	spin_lock_irqsave(&priv->himr_lock, flags);
	priv->himr0 = 0;
	priv->irq_masked = true;
	WRITE_ONCE(priv->c2h_txrpt_active, false);
	priv->irq_epoch++;
	spin_unlock_irqrestore(&priv->himr_lock, flags);
}

void rtl92fe_dma_stop(struct rtl92fe_priv *priv)
{
	unsigned long flags;

	rtl_w8(priv, REG_BCN_CTRL, 0x00);
	spin_lock_irqsave(&priv->himr_lock, flags);
	priv->himr0 = 0;
	priv->irq_masked = true;
	priv->irq_epoch++;
	rtl_w32(priv, REG_HIMR0, 0);
	rtl_w32(priv, REG_HIMR1, 0);
	spin_unlock_irqrestore(&priv->himr_lock, flags);
	rtl_w32(priv, REG_PCIE_CTRL, rtl_r32(priv, REG_PCIE_CTRL) | 0x7fffu);
	rtl92fe_c2h_txrpt_stop(priv);
	rtl92fe_dma_quiesce(priv);
}

void rtl92fe_stop_beacon(struct rtl92fe_priv *priv, struct ieee80211_vif *vif)
{
	struct rtl92fe_vif *rvif = (struct rtl92fe_vif *)vif->drv_priv;
	unsigned long flags;
	bool detached = false;

	lockdep_assert_held(&priv->conf_mutex);
	spin_lock_irqsave(&priv->bcn_lock, flags);
	rvif->beacon_enabled = false;
	if (priv->bcn_vif == vif) {
		WRITE_ONCE(priv->bcn_enabled, false);
		priv->bcn_vif = NULL;
		detached = true;
		if (rtl92fe_io_active(priv)) {
			rtl_w8(priv, REG_BCN_CTRL, 0x00);
			rtl_w16(priv, REG_PCIE_CTRL,
				rtl_r16(priv, REG_PCIE_CTRL) | BIT_STOP_BCNQ);
		}
	}
	spin_unlock_irqrestore(&priv->bcn_lock, flags);

	if (detached)
		rtl92fe_refresh_himr0(priv);
}

static bool rtl92fe_bcn_desc_is_busy(const struct rtl92fe_priv *priv)
{
	return priv->bcn_bd &&
	       !!(le32_to_cpu(READ_ONCE(priv->bcn_bd->ele[0].dword0)) & RTL92FE_BCN_OWN);
}

/* Called with priv->bcn_lock held. */
static bool rtl92fe_bcn_can_update(struct rtl92fe_priv *priv,
				   const struct ieee80211_vif *vif,
				   const struct rtl92fe_vif *rvif)
{
	/* Pairs with smp_store_release(&priv->retuning) in rtl92fe_config(). */
	if (!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning) ||
	    !rvif->beacon_enabled ||
	    (priv->bcn_vif && priv->bcn_vif != vif))
		return false;

	/*
	 * A beacon interrupt is not proof that the buffer is free to edit.
	 * Never clear OWN in software to make room for a newer template.
	 */
	if (rtl92fe_bcn_desc_is_busy(priv)) {
		atomic64_inc(&priv->bcn_desc_busy_cnt);
		return false;
	}
	return true;
}

/* Called with priv->bcn_lock held. */
static void rtl92fe_fill_bcn_desc(struct rtl92fe_priv *priv, u32 basic_rates,
				  bool no_cck, u16 frlen, u16 tim_offset,
				  u16 bcn_seq)
{
	__le32 *txd = (__le32 *)priv->bcn_desc;
	u32 total_len, psb_len, dw5 = 0, dw9;

	memset(txd, 0, RTL92FE_TXDESC_SIZE);
	txd[0] = cpu_to_le32((frlen & 0xffffu) | ((u32)RTL92FE_TXDESC_SIZE << 16) | BIT(24));
	txd[1] = cpu_to_le32((u32)TXDESC_QSEL_BCN << 8);
	txd[3] = cpu_to_le32(BIT(8) | BIT(10)); /* USERATE | DISDATAFB */
	txd[4] = cpu_to_le32(rtl92fe_basic_tx_rate(basic_rates, no_cck));
	if (priv->cur_bw && priv->cur_primary_ch)
		dw5 |= (priv->cur_primary_ch & 0x0fu);
	if (priv->cal_loaded && priv->cal.tx2path)
		dw5 |= (3u << 24);
	txd[5] = cpu_to_le32(dw5);
	dw9 = ((u32)bcn_seq << 12);
	if (tim_offset >= 24 && tim_offset - 24 < 0x80u)
		dw9 |= ((u32)(tim_offset - 24) & 0x7fu) | BIT(7);
	txd[9] = cpu_to_le32(dw9);

	total_len = RTL92FE_TXDESC_SIZE + frlen;
	psb_len = DIV_ROUND_UP(total_len, RTL92FE_PSTX_PAGE_SIZE);

	memset(priv->bcn_bd, 0, sizeof(*priv->bcn_bd));
	priv->bcn_bd->ele[0].dword0 = cpu_to_le32(RTL92FE_TXDESC_SIZE | ((psb_len & 0x7fffu) << 16));
	priv->bcn_bd->ele[0].dword1 = cpu_to_le32((u32)priv->bcn_desc_dma);
	priv->bcn_bd->ele[1].dword0 = cpu_to_le32(frlen);
	priv->bcn_bd->ele[1].dword1 = cpu_to_le32((u32)priv->bcn_buf_dma);
	/* Publish beacon payload and TX desc before setting BCN_OWN. */
	dma_wmb();
	WRITE_ONCE(priv->bcn_bd->ele[0].dword0,
		   cpu_to_le32(RTL92FE_TXDESC_SIZE | ((psb_len & 0x7fffu) << 16) |
			       RTL92FE_BCN_OWN));
	/* Order BCN_OWN descriptor handoff before beacon register writes. */
	wmb();
}

/* Called with priv->bcn_lock held; returns true if HIMR0 needs refresh. */
static bool rtl92fe_arm_beacon_regs(struct rtl92fe_priv *priv,
				    struct ieee80211_vif *vif)
{
	u16 bi = clamp_t(u16, vif->bss_conf.beacon_int ? vif->bss_conf.beacon_int : 100,
			 20, 1000);

	if (!priv->bcn_enabled) {
		priv->beacon_int = bi;
		rtl_w16(priv, REG_MBSSID_BCN_SPACE, bi);
		rtl_w32(priv, REG_TBTT_PROHIBIT, 0x00040004u);
		rtl_w8(priv, REG_DRVERLYINT, 5);
		rtl_w8(priv, REG_BCNDMATIM, 1);
		rtl_w16(priv, REG_ATIMWND, 0x003cu);
		rtl_w8(priv, REG_BCN_MAX_ERR, 0xffu);
		rtl_w16(priv, REG_BCNTCFG, 0x3213u);
		/* Scan/config own REG_TXPAUSE; do not clobber queues here. */
		rtl_w16(priv, REG_FWHW_TXQ_CTRL,
			rtl_r16(priv, REG_FWHW_TXQ_CTRL) | FWHW_TXQ_CTRL_BCN_RPT_BIT);
		rtl_w8(priv, REG_TCR, rtl_r8(priv, REG_TCR) | BIT(2) | BIT(3));
		rtl_w8(priv, REG_BCN_CTRL, BIT_DIS_TSF_UDT);
		rtl_w8(priv, REG_DUAL_TSF_RST, 0x01u);
		rtl_w8(priv, REG_BCN_CTRL,
		       BIT_EN_BCN_FUNCTION | BIT_EN_TXBCN_RPT | BIT_DIS_RX_BSSID_FIT);

		WRITE_ONCE(priv->bcn_enabled, true);
		priv->bcn_vif = vif;
		rtl_w16(priv, REG_PCIE_CTRL, rtl_r16(priv, REG_PCIE_CTRL) & ~BIT_STOP_BCNQ);
		rtl_w16(priv, REG_RX_RXBD_NUM, rtl_r16(priv, REG_RX_RXBD_NUM) | BIT(12));
		return true;
	}

	if (bi != priv->beacon_int) {
		priv->beacon_int = bi;
		rtl_w16(priv, REG_MBSSID_BCN_SPACE, bi);
	}
	rtl_w16(priv, REG_PCIE_CTRL, rtl_r16(priv, REG_PCIE_CTRL) & ~BIT_STOP_BCNQ);
	rtl_w16(priv, REG_RX_RXBD_NUM, rtl_r16(priv, REG_RX_RXBD_NUM) | BIT(12));
	return false;
}

void rtl92fe_update_beacon(struct rtl92fe_priv *priv, struct ieee80211_vif *vif)
{
	const struct rtl92fe_vif *rvif;
	const struct ieee80211_hdr *bhdr;
	struct sk_buff *skb;
	u16 frlen, tim_offset = 0, bcn_seq;
	bool no_cck, refresh;
	unsigned long flags;

	lockdep_assert_held(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv))
		return;

	rvif = (const struct rtl92fe_vif *)vif->drv_priv;
	if (!rvif->beacon_enabled)
		return;
	/* Avoid allocating/building a beacon SKB when BCN_OWN is still held by HW. */
	if (rtl92fe_bcn_desc_is_busy(priv)) {
		atomic64_inc(&priv->bcn_desc_busy_cnt);
		return;
	}

	skb = ieee80211_beacon_get_tim(priv->hw, vif, &tim_offset, NULL, 0);
	if (!skb)
		return;

	if (skb->len > RTL92FE_MAX_BCN_LEN) {
		dev_warn_ratelimited(&priv->pdev->dev, "beacon too long (%u > %u), dropping\n",
				     skb->len, RTL92FE_MAX_BCN_LEN);
		dev_kfree_skb_any(skb);
		return;
	}
	frlen = (u16)skb->len;
	bhdr = (const struct ieee80211_hdr *)skb->data;
	bcn_seq = (le16_to_cpu(bhdr->seq_ctrl) >> 4) & 0xfffu;
	no_cck = !!(IEEE80211_SKB_CB(skb)->flags & IEEE80211_TX_CTL_NO_CCK_RATE);

	spin_lock_irqsave(&priv->bcn_lock, flags);
	if (!rtl92fe_bcn_can_update(priv, vif, rvif)) {
		spin_unlock_irqrestore(&priv->bcn_lock, flags);
		dev_kfree_skb_any(skb);
		return;
	}
	dma_rmb();
	memcpy(priv->bcn_buf, skb->data, frlen);
	dev_kfree_skb_any(skb);
	rtl92fe_fill_bcn_desc(priv, READ_ONCE(vif->bss_conf.basic_rates),
			      no_cck, frlen, tim_offset, bcn_seq);
	refresh = rtl92fe_arm_beacon_regs(priv, vif);
	spin_unlock_irqrestore(&priv->bcn_lock, flags);

	if (refresh)
		rtl92fe_refresh_himr0(priv);
}

struct rtl92fe_tx_params {
	u16 seq;
	u8 ac;
	u8 qid;
	u8 qsel;
	u8 macid;
	u8 ampdu_density;
	u8 hw_rate;
	u8 max_agg;
	bool is_data;
	bool is_mgmt;
	bool is_mcast;
	bool more_frags;
	bool no_ack;
	bool no_cck;
	bool fixed_basic;
	bool allow_fb;
	bool use_hw_ra;
	bool seeded;
	bool spe_rpt;
	u8 sw_define;
	u8 data_sc;
	bool sgi;
	bool bw40;
	bool agg;
	bool short_pre;
	bool use_rts;
	bool stbc;
};

static u8 rtl92fe_seed_ht_data_rate(const struct rtl92fe_priv *priv,
				    const struct ieee80211_sta *sta,
				    u8 fallback_rate)
{
	int seed = clamp(READ_ONCE(data_ht_seed_mcs), 0, 15);
	u8 m0 = sta->deflink.ht_cap.mcs.rx_mask[0];
	u8 m1 = sta->deflink.ht_cap.mcs.rx_mask[1];

	if (!seed || !sta->deflink.ht_cap.ht_supported || !m0)
		return fallback_rate;
	if (seed >= 8 && m1 && priv->cal_loaded && priv->cal.tx2path)
		return (u8)(HW_RATE_MCS0 + 8u + min_t(u8, seed - 8, fls(m1) - 1));
	return (u8)(HW_RATE_MCS0 + min_t(u8, seed, fls(m0) - 1));
}

static bool rtl92fe_tx_can_seed(const struct ieee80211_tx_info *info,
				const struct ieee80211_sta *sta,
				const struct rtl92fe_tx_params *p)
{
	const struct ieee80211_tx_rate *r0 = &info->control.rates[0];

	if (!p->allow_fb || p->use_hw_ra || !sta)
		return false;
	if ((info->control.flags & IEEE80211_TX_CTRL_PORT_CTRL_PROTO) ||
	    (info->flags & (IEEE80211_TX_CTL_REQ_TX_STATUS |
			    IEEE80211_TX_CTL_RATE_CTRL_PROBE)))
		return false;
	return (r0->flags & IEEE80211_TX_RC_MCS) && r0->idx == 0;
}

static bool rtl92fe_tx2path(const struct rtl92fe_priv *priv)
{
	return priv->cal_loaded && priv->cal.tx2path;
}

static void rtl92fe_tx_clamp_ht_caps(const struct rtl92fe_priv *priv,
				     struct rtl92fe_tx_params *p)
{
	if (p->hw_rate >= HW_RATE_MCS8 && !rtl92fe_tx2path(priv))
		p->hw_rate = HW_RATE_MCS7;
	/* 2T2R RTL8192FE supports 1-stream STBC (MCS0..7) only, not 2SS (MCS8..15). */
	if (p->hw_rate < HW_RATE_MCS0 || p->hw_rate >= HW_RATE_MCS8)
		p->stbc = false;
}

static void rtl92fe_tx_finalize_rate(const struct rtl92fe_priv *priv,
				     u32 basic, struct rtl92fe_tx_params *p)
{
	if (p->no_cck && p->hw_rate < HW_RATE_6M) {
		p->hw_rate = rtl92fe_basic_tx_rate(basic, true);
		p->sgi = false;
		p->bw40 = false;
		p->stbc = false;
	}
	rtl92fe_tx_clamp_ht_caps(priv, p);
	p->bw40 = p->bw40 && p->hw_rate >= HW_RATE_MCS0 && READ_ONCE(priv->cur_bw);
	p->short_pre = p->short_pre && p->hw_rate > HW_RATE_1M &&
		       p->hw_rate < HW_RATE_6M;
}

static void rtl92fe_tx_select_rate(const struct rtl92fe_priv *priv,
				   const struct ieee80211_tx_info *info,
				   const struct ieee80211_sta *sta,
				   struct rtl92fe_tx_params *p)
{
	struct ieee80211_vif *vif = info->control.vif;
	const struct ieee80211_tx_rate *r0 = &info->control.rates[0];
	u32 basic = vif ? READ_ONCE(vif->bss_conf.basic_rates) : 0;

	if (p->fixed_basic) {
		p->hw_rate = rtl92fe_basic_tx_rate(basic, p->no_cck);
		p->short_pre = vif && READ_ONCE(vif->bss_conf.use_short_preamble);
		rtl92fe_tx_finalize_rate(priv, basic, p);
		return;
	}
	p->hw_rate = rtl92fe_hw_rate_from_txinfo(
		r0, rtl92fe_basic_tx_rate(basic, p->no_cck));
	p->sgi = !!(r0->flags & IEEE80211_TX_RC_SHORT_GI);
	p->bw40 = !!(r0->flags & IEEE80211_TX_RC_40_MHZ_WIDTH);
	p->short_pre = !!(r0->flags & IEEE80211_TX_RC_USE_SHORT_PREAMBLE);
	p->use_rts = !!(r0->flags & IEEE80211_TX_RC_USE_RTS_CTS) ||
		     READ_ONCE(priv->cts_prot);
	p->stbc = !!(info->flags & IEEE80211_TX_CTL_STBC);
	if (rtl92fe_tx_can_seed(info, sta, p)) {
		u8 seeded = rtl92fe_seed_ht_data_rate(priv, sta, p->hw_rate);

		if (seeded != p->hw_rate) {
			p->hw_rate = seeded;
			p->sgi = false;
			p->seeded = true;
		}
	}
	rtl92fe_tx_finalize_rate(priv, basic, p);
}

static void rtl92fe_tx_fill_sta(const struct ieee80211_tx_info *info,
				const struct ieee80211_sta *sta,
				struct rtl92fe_tx_params *p)
{
	const struct rtl92fe_sta *rsta;
	u8 tid = p->qsel & 0x07u;

	if (!sta)
		return;
	rsta = (const struct rtl92fe_sta *)sta->drv_priv;
	if (rsta->valid)
		p->macid = rsta->macid;
	p->ampdu_density = sta->deflink.ht_cap.ampdu_density & 0x07u;
	if ((info->flags & IEEE80211_TX_CTL_AMPDU) && !p->is_mcast &&
	    (smp_load_acquire(&rsta->ampdu_tid_mask) & BIT(tid))) {
		p->agg = true;
		p->max_agg = clamp_t(u8, rsta->ampdu_max_agg[tid], 1, 31);
	}
}

static void rtl92fe_tx_assign_queue(const struct sk_buff *skb, __le16 fc,
				    struct rtl92fe_tx_params *p)
{
	if (p->is_mgmt) {
		p->qid = RTL92FE_Q_MGNT;
		p->qsel = TXDESC_QSEL_MGT;
		return;
	}
	p->ac = min_t(u8, skb_get_queue_mapping(skb), 3);
	p->qid = (u8)(RTL92FE_Q_VO + p->ac);
	p->qsel = ieee80211_is_data_qos(fc) ?
		  (skb->priority & 0x07u) : TXDESC_QSEL_TID0;
}

static void rtl92fe_tx_parse_flags(const struct ieee80211_tx_info *info,
				   struct rtl92fe_tx_params *p)
{
	bool ctrl_port = !!(info->control.flags & IEEE80211_TX_CTRL_PORT_CTRL_PROTO);
	bool req_status = !!(info->flags & IEEE80211_TX_CTL_REQ_TX_STATUS);

	p->allow_fb = !p->fixed_basic && !p->no_ack && !p->no_cck &&
		      !READ_ONCE(dis_data_fb);
	p->use_hw_ra = p->allow_fb && READ_ONCE(data_use_hw_ra) &&
		       !ctrl_port && !req_status;
}

static void rtl92fe_tx_parse_meta(const struct rtl92fe_priv *priv,
				  const struct sk_buff *skb,
				  const struct ieee80211_tx_info *info,
				  const struct ieee80211_sta *sta,
				  struct rtl92fe_tx_params *p)
{
	const struct ieee80211_hdr *hdr = (const struct ieee80211_hdr *)skb->data;
	__le16 fc = hdr->frame_control;
	bool is_data = ieee80211_is_data(fc);

	memset(p, 0, sizeof(*p));
	p->max_agg = 16;
	p->is_data = is_data;
	p->is_mgmt = ieee80211_is_mgmt(fc);
	p->is_mcast = is_multicast_ether_addr(hdr->addr1);
	p->more_frags = ieee80211_has_morefrags(fc);
	p->no_ack = !!(info->flags & IEEE80211_TX_CTL_NO_ACK);
	p->no_cck = !!(info->flags & IEEE80211_TX_CTL_NO_CCK_RATE);
	/* Short control headers have no seq_ctrl; read before DMA mapping. */
	p->seq = (is_data || p->is_mgmt) ?
		 (le16_to_cpu(hdr->seq_ctrl) >> 4) & 0xfffu : 0;
	rtl92fe_tx_assign_queue(skb, fc, p);
	rtl92fe_tx_fill_sta(info, sta, p);
	p->fixed_basic = !is_data || p->is_mcast ||
			 !!(info->flags & IEEE80211_TX_CTL_USE_MINRATE);
	rtl92fe_tx_parse_flags(info, p);
	rtl92fe_tx_select_rate(priv, info, sta, p);
	p->spe_rpt = READ_ONCE(priv->c2h_txrpt_active) && !p->no_ack && !p->is_mcast;
}

static u32 rtl92fe_tx_dw3(const struct rtl92fe_tx_params *p)
{
	u32 dw3 = 0;

	/* Keep USERATE=1 unless opt-in FW RA testing (no H2C RAID table wired). */
	if (!p->use_hw_ra)
		dw3 |= TX_DW3_USERATE;
	if (!p->allow_fb)
		dw3 |= TX_DW3_DISDATAFB | TX_DW3_DISRTSFB;
	if (p->use_rts && !p->is_mcast)
		dw3 |= TX_DW3_RTSEN;
	if (p->agg)
		dw3 |= ((u32)p->max_agg << TX_DW3_MAX_AGG_SHIFT);
	/* OEM 8192FE FillTxDesc88XX never sets TX_DW3_PORT_ID (BIT(14)). */
	return dw3;
}

static u32 rtl92fe_tx_dw4(const struct rtl92fe_tx_params *p)
{
	u32 dw4 = ((u32)p->hw_rate & TX_DW4_RATE_MASK) |
		  ((u32)HW_RATE_6M << TX_DW4_RTS_RATE_SHIFT);

	if (p->no_ack)
		return dw4 | TX_DW4_RETRY_LIMIT_EN;
	if (p->is_mgmt)
		return dw4 | TX_DW4_RETRY_LIMIT_EN |
		       (16u << TX_DW4_RETRY_LIMIT_SHIFT);
	if (p->allow_fb)
		/* Use REG_RETRY_LIMIT (0x30 = 48 retries) with full 8192F rate fallback. */
		dw4 |= (TX_DW4_DATA_RATE_FB_MAX << TX_DW4_DATA_RATE_FB_SHIFT) |
		       (TX_DW4_RTS_RATE_FB_MAX << TX_DW4_RTS_RATE_FB_SHIFT);
	return dw4;
}

static u32 rtl92fe_tx_dw5(const struct rtl92fe_priv *priv,
			  struct rtl92fe_tx_params *p)
{
	bool bw40 = p->bw40 && READ_ONCE(priv->cur_bw);
	bool tx2p = rtl92fe_tx2path(priv);
	u32 dw5 = tx2p ? (3u << TX_DW5_TX_ANT_SHIFT) : (1u << TX_DW5_TX_ANT_SHIFT);
	u8 pri = READ_ONCE(priv->cur_primary_ch);

	p->data_sc = TX_DATASC_DONT_CARE;
	if (p->sgi || p->short_pre)
		dw5 |= TX_DW5_DATA_SHORT;
	if (bw40) {
		dw5 |= TX_DW5_DATA_BW_40M;
	} else if (READ_ONCE(priv->cur_bw) && pri) {
		p->data_sc = pri & TX_DW5_DATA_SC_MASK;
		dw5 |= p->data_sc;
	}
	if (p->stbc)
		dw5 |= (1u << TX_DW5_DATA_STBC_SHIFT);
	return dw5;
}

static u8 rtl92fe_next_sw_define(struct rtl92fe_priv *priv)
{
	u8 cur = READ_ONCE(priv->c2h_swdef_seq);
	u8 next = (cur == 0xffu) ? 1u : (u8)(cur + 1u);

	WRITE_ONCE(priv->c2h_swdef_seq, next);
	return next;
}

static void rtl92fe_tx_record_stats(struct rtl92fe_priv *priv,
				    const struct ieee80211_sta *sta,
				    const struct rtl92fe_tx_params *p,
				    u32 dw3, u32 dw4, u32 dw5)
{
	u8 bw = p->bw40 ? 40u : 20u;
	s8 mcs = (p->hw_rate >= HW_RATE_MCS0 && p->hw_rate <= HW_RATE_MCS15) ?
		 (s8)(p->hw_rate - HW_RATE_MCS0) : -1;

	if (!p->is_data || p->is_mcast)
		return;
	if (p->seeded)
		atomic64_inc(&priv->tx_data_seeded_cnt);
	if (p->use_hw_ra)
		atomic64_inc(&priv->tx_data_hw_ra_cnt);
	WRITE_ONCE(priv->last_data_tx_rate, p->hw_rate);
	WRITE_ONCE(priv->last_data_tx_bw, bw);
	WRITE_ONCE(priv->last_data_tx_mcs, mcs);
	WRITE_ONCE(priv->last_data_tx_sc, p->data_sc);
	WRITE_ONCE(priv->last_data_tx_dw3, dw3);
	WRITE_ONCE(priv->last_data_tx_dw4, dw4);
	WRITE_ONCE(priv->last_data_tx_dw5, dw5);
	if (sta) {
		struct rtl92fe_sta *rsta = (struct rtl92fe_sta *)sta->drv_priv;

		WRITE_ONCE(rsta->last_tx_rate, p->hw_rate);
		WRITE_ONCE(rsta->last_tx_bw, bw);
		WRITE_ONCE(rsta->last_tx_mcs, mcs);
	}
}

static void rtl92fe_tx_fill_desc(struct rtl92fe_priv *priv,
				 const struct ieee80211_sta *sta,
				 struct rtl92fe_tx_desc *txd,
				 struct rtl92fe_tx_params *p,
				 u32 pkt_len)
{
	u32 dw2 = 0, dw3, dw4, dw5;

	memset(txd, 0, sizeof(*txd));
	if (p->agg)
		dw2 |= BIT(12) | ((u32)p->ampdu_density << 20);
	if (p->more_frags)
		dw2 |= BIT(17);
	if (p->spe_rpt) {
		p->sw_define = rtl92fe_next_sw_define(priv);
		dw2 |= TX_DW2_SPE_RPT;
		txd->dw[6] = cpu_to_le32(((u32)p->sw_define & TX_DW6_SW_DEFINE_CCX_MASK) <<
					 TX_DW6_SW_DEFINE_SHIFT);
	}
	dw3 = rtl92fe_tx_dw3(p);
	dw4 = rtl92fe_tx_dw4(p);
	dw5 = rtl92fe_tx_dw5(priv, p);

	txd->dw[0] = cpu_to_le32((pkt_len & 0xffffu) |
				 ((u32)RTL92FE_TXDESC_SIZE << 16) |
				 (p->is_mcast ? BIT(24) : 0));
	txd->dw[1] = cpu_to_le32((p->macid & 0x7fu) | (((u32)p->qsel & 0x1fu) << 8));
	txd->dw[2] = cpu_to_le32(dw2);
	txd->dw[3] = cpu_to_le32(dw3);
	txd->dw[4] = cpu_to_le32(dw4);
	txd->dw[5] = cpu_to_le32(dw5);
	txd->dw[9] = cpu_to_le32(((u32)p->seq & 0xfffu) << 12); /* TX_DW9_SEQ_SH */
	rtl92fe_tx_record_stats(priv, sta, p, dw3, dw4, dw5);
}

static bool rtl92fe_tx_commit_bd(struct rtl92fe_tx_ring *ring, u16 idx,
				 dma_addr_t dma, u32 pkt_len)
{
	struct rtl92fe_tx_desc *txd = &ring->desc[idx];
	u32 psb_len = DIV_ROUND_UP(RTL92FE_TXDESC_SIZE + pkt_len,
				   RTL92FE_PSTX_PAGE_SIZE);

	ring->bd[idx].ele[1].dword0 = cpu_to_le32(pkt_len & 0xffffu);
	ring->bd[idx].ele[1].dword1 = cpu_to_le32((u32)dma);
	ring->bd[idx].ele[2].dword0 = 0;
	ring->bd[idx].ele[2].dword1 = 0;
	ring->bd[idx].ele[3].dword0 = 0;
	ring->bd[idx].ele[3].dword1 = 0;
	ring->bd[idx].ele[0].dword1 =
		cpu_to_le32((u32)(ring->desc_dma + idx * sizeof(*ring->desc)));
	/* Commit payload segments and TXDESC pointer before writing PSB length. */
	wmb();
	ring->bd[idx].ele[0].dword0 =
		cpu_to_le32(RTL92FE_TXDESC_SIZE | ((psb_len & 0xffffu) << 16));
	/* Order TXBD dword0 write before uncached verification readback. */
	wmb();

	/*
	 * On non-coherent MIPS (RTL9607C), coherent KSEG1 DRAM writes and PCIe
	 * MMIO doorbell writes cross different bus paths; read back TXDESC/TXBD
	 * (like GPL TxPktFinalIO88XX_CHECK) so DRAM commits before HW fetches.
	 */
	return (le32_to_cpu(READ_ONCE(txd->dw[0])) & 0xffffu) &&
	       ((le32_to_cpu(READ_ONCE(ring->bd[idx].ele[0].dword0)) >> 16) & 0xffffu) &&
	       le32_to_cpu(READ_ONCE(ring->bd[idx].ele[1].dword1)) == (u32)dma;
}

static bool rtl92fe_tx_skb_ready(struct rtl92fe_priv *priv, struct sk_buff *skb)
{
	const struct ieee80211_hdr *hdr;

	if (unlikely(!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning)))
		return false;
	if (unlikely(skb->len < 10 || skb->len > 4096 || skb_linearize(skb)))
		return false;
	hdr = (const struct ieee80211_hdr *)skb->data;
	return skb->len >= ieee80211_hdrlen(hdr->frame_control);
}

static bool rtl92fe_tx_slot_ready(struct rtl92fe_priv *priv,
				  const struct rtl92fe_tx_ring *ring,
				  const struct rtl92fe_tx_params *p)
{
	bool active = rtl92fe_io_active(priv) && !smp_load_acquire(&priv->retuning);
	bool full = rtl92fe_txq_free_slots(ring) == 0;

	if (active && !full)
		return true;
	if (active && full && !p->is_mgmt)
		ieee80211_stop_queue(priv->hw, p->ac);
	return false;
}

static void rtl92fe_tx_abort_bd(struct rtl92fe_priv *priv,
				struct rtl92fe_tx_ring *ring, u16 idx, u8 qid)
{
	priv->tx_bd_err_cnt++;
	ring->desc[idx].dw[0] = 0;
	ring->bd[idx].ele[0].dword0 = 0;
	ring->bd[idx].ele[1].dword1 = 0;
	/* Ensure aborted descriptor zeroing is visible before unmap. */
	wmb();
	dev_err_ratelimited(&priv->pdev->dev,
			    "TXBD readback mismatch q%u idx=%u, dropping frame\n",
			    qid, idx);
}

void rtl92fe_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *control,
		struct sk_buff *skb)
{
	struct rtl92fe_priv *priv = hw->priv;
	const struct ieee80211_sta *sta = control ? control->sta : NULL;
	struct rtl92fe_tx_params p;
	struct rtl92fe_tx_ring *ring;
	dma_addr_t dma;
	unsigned long flags;
	u16 idx;

	if (unlikely(!rtl92fe_tx_skb_ready(priv, skb))) {
		ieee80211_free_txskb(hw, skb);
		return;
	}
	rtl92fe_tx_parse_meta(priv, skb, IEEE80211_SKB_CB(skb), sta, &p);
	dma = dma_map_single(&priv->pdev->dev, skb->data, skb->len, DMA_TO_DEVICE);
	if (dma_mapping_error(&priv->pdev->dev, dma)) {
		ieee80211_free_txskb(hw, skb);
		return;
	}

	ring = &priv->txq[p.qid];
	spin_lock_irqsave(&ring->lock, flags);
	if (unlikely(!rtl92fe_tx_slot_ready(priv, ring, &p)))
		goto err_unmap;

	idx = ring->host_idx;
	rtl92fe_tx_fill_desc(priv, sta, &ring->desc[idx], &p, skb->len);
	if (unlikely(!rtl92fe_tx_commit_bd(ring, idx, dma, skb->len))) {
		rtl92fe_tx_abort_bd(priv, ring, idx, p.qid);
		goto err_unmap;
	}

	if (ring->host_idx == ring->hw_idx)
		ring->last_progress_jiffies = jiffies;
	ring->skb[idx] = skb;
	ring->skb_dma[idx] = dma;
	ring->host_idx = (idx + 1u) % RTL92FE_TX_RING_SIZE;
	if (!p.is_mgmt && rtl92fe_txq_free_slots(ring) <= 2)
		ieee80211_stop_queue(hw, p.ac);

	/* Flush all descriptor/metadata updates before ringing PCIe TXBD doorbell. */
	wmb();
	rtl_w16(priv, ring->reg_rwptr, ring->host_idx);
	spin_unlock_irqrestore(&ring->lock, flags);
	return;

err_unmap:
	spin_unlock_irqrestore(&ring->lock, flags);
	dma_unmap_single(&priv->pdev->dev, dma, skb->len, DMA_TO_DEVICE);
	ieee80211_free_txskb(hw, skb);
}

void rtl92fe_request_rx_recovery(struct rtl92fe_priv *priv)
{
	if (READ_ONCE(priv->running) && !pci_channel_offline(priv->pdev) &&
	    !test_and_set_bit(0, &priv->rx_recovery))
		ieee80211_restart_hw(priv->hw);
}

struct rtl92fe_tx_done {
	struct sk_buff *skb;
	dma_addr_t dma;
};

/*
 * Detach up to max_batch completions and advance ring->hw_idx atomically under
 * ring->lock so callers re-sample raw_rwptr each round without stale snapshots.
 */
static int rtl92fe_tx_detach_batch(struct rtl92fe_priv *priv,
				   struct rtl92fe_tx_ring *ring, u8 qid,
				   struct rtl92fe_tx_done *batch, int max_batch)
{
	unsigned long flags;
	u32 raw_rwptr;
	u16 hw_idx, pending, adv;
	int count = 0;

	spin_lock_irqsave(&ring->lock, flags);
	if (!rtl92fe_io_active(priv)) {
		spin_unlock_irqrestore(&ring->lock, flags);
		return -1;
	}
	raw_rwptr = rtl_r32(priv, ring->reg_rwptr);
	if (raw_rwptr == 0xffffffffu) {
		spin_unlock_irqrestore(&ring->lock, flags);
		return -1;
	}
	hw_idx = (raw_rwptr >> 16) & 0xfffu;
	if (hw_idx >= RTL92FE_TX_RING_SIZE) {
		priv->tx_bd_err_cnt++;
		spin_unlock_irqrestore(&ring->lock, flags);
		dev_warn_ratelimited(&priv->pdev->dev,
				     "TX q%u invalid HW idx %u (raw=0x%08x)\n",
				     qid, hw_idx, raw_rwptr);
		rtl92fe_request_rx_recovery(priv);
		return -1;
	}

	pending = (ring->host_idx - ring->hw_idx) & (RTL92FE_TX_RING_SIZE - 1u);
	adv = (hw_idx - ring->hw_idx) & (RTL92FE_TX_RING_SIZE - 1u);
	if (adv > pending) {
		priv->tx_bd_err_cnt++;
		spin_unlock_irqrestore(&ring->lock, flags);
		dev_warn_ratelimited(&priv->pdev->dev,
				     "TX q%u HW idx %u ahead of host (hw=%u host=%u)\n",
				     qid, hw_idx, ring->hw_idx, ring->host_idx);
		rtl92fe_request_rx_recovery(priv);
		return -1;
	}

	while (ring->hw_idx != hw_idx && count < max_batch) {
		u16 idx = ring->hw_idx;

		batch[count].skb = ring->skb[idx];
		batch[count].dma = ring->skb_dma[idx];
		ring->skb[idx] = NULL;
		ring->skb_dma[idx] = 0;
		ring->hw_idx = (idx + 1u) % RTL92FE_TX_RING_SIZE;
		count++;
	}
	if (count)
		ring->last_progress_jiffies = jiffies;
	spin_unlock_irqrestore(&ring->lock, flags);
	return count;
}

static void rtl92fe_tx_complete_skb(struct rtl92fe_priv *priv,
				    const struct rtl92fe_tx_done *done, u8 qid)
{
	struct sk_buff *skb = done->skb;

	if (!skb)
		return;

	dma_unmap_single(&priv->pdev->dev, done->dma, skb->len, DMA_TO_DEVICE);
	atomic64_inc(&priv->tx_dma_reclaimed_cnt);
	if (IEEE80211_SKB_CB(skb)->flags & IEEE80211_TX_CTL_NO_ACK)
		atomic64_inc(&priv->tx_dma_noack_requested_cnt);
	if (IEEE80211_SKB_CB(skb)->flags & IEEE80211_TX_CTL_REQ_TX_STATUS)
		atomic64_inc(&priv->tx_dma_status_requested_cnt);

	/* FIFO DMA reclaim proves neither air TX nor peer ACK. */
	if (rtl92fe_bench_assume_join_ack(skb, qid)) {
		struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);

		ieee80211_tx_info_clear_status(info);
		info->status.rates[0].idx = -1; /* No measured rate or retries. */
		info->flags |= IEEE80211_TX_STAT_ACK;
		atomic64_inc(&priv->tx_bench_assumed_ack_cnt);
		ieee80211_tx_status_irqsafe(priv->hw, skb);
	} else {
		ieee80211_free_txskb(priv->hw, skb);
	}
}

static void rtl92fe_tx_maybe_wake_queue(struct rtl92fe_priv *priv,
					struct rtl92fe_tx_ring *ring, u8 qid)
{
	unsigned long flags;

	if (qid < RTL92FE_Q_VO || qid > RTL92FE_Q_BK)
		return;
	spin_lock_irqsave(&ring->lock, flags);
	if (rtl92fe_io_active(priv) && rtl92fe_txq_free_slots(ring) >= 8)
		ieee80211_wake_queue(priv->hw, qid - RTL92FE_Q_VO);
	spin_unlock_irqrestore(&ring->lock, flags);
}

static void rtl92fe_tx_complete_batch(struct rtl92fe_priv *priv,
				      const struct rtl92fe_tx_done *batch,
				      int count, u8 qid)
{
	int i;

	for (i = 0; i < count; i++) {
		if (i + 1 < count && batch[i + 1].skb)
			prefetch(batch[i + 1].skb->data);
		rtl92fe_tx_complete_skb(priv, &batch[i], qid);
	}
}

static void rtl92fe_tx_reclaim_ring(struct rtl92fe_priv *priv, u8 qid)
{
	struct rtl92fe_tx_ring *ring = &priv->txq[qid];
	struct rtl92fe_tx_done batch[16];
	bool wake = false;
	int round;

	if (unlikely(!rtl92fe_io_active(priv)) ||
	    READ_ONCE(ring->host_idx) == READ_ONCE(ring->hw_idx))
		return;

	for (round = 0; round < DIV_ROUND_UP(RTL92FE_TX_RING_SIZE, 16); round++) {
		int count = rtl92fe_tx_detach_batch(priv, ring, qid, batch,
						    ARRAY_SIZE(batch));

		if (count < 0)
			return;
		if (!count)
			break;
		wake = true;
		rtl92fe_tx_complete_batch(priv, batch, count, qid);
		if (count < (int)ARRAY_SIZE(batch))
			break;
	}

	if (wake)
		rtl92fe_tx_maybe_wake_queue(priv, ring, qid);
}

static void rtl92fe_fill_rx_phystats_p1(struct ieee80211_rx_status *rxs,
					u8 rx_rate, u8 phy_len,
					const u8 *phy_info)
{
	u8 pwdb = max_t(u8, phy_info[1] & 0x7fu, phy_info[2] & 0x7fu);

	rxs->signal = (s8)pwdb - 110;
	if (phy_info[7] & BIT(5))
		rxs->enc_flags |= RX_ENC_FLAG_LDPC;
	if (phy_info[7] & BIT(6))
		rxs->enc_flags |= (1u << RX_ENC_FLAG_STBC_SHIFT) &
				  RX_ENC_FLAG_STBC_MASK;
	if (phy_len >= 16) {
		u8 rf_mode = (phy_info[15] >> 4) & 0x03u;
		u8 rxsc = (rx_rate >= HW_RATE_MCS0) ?
			  ((phy_info[5] >> 4) & 0x0fu) :
			  (phy_info[5] & 0x0fu);

		if (rf_mode != 0 && rxsc != 1 && rxsc != 2)
			rxs->bw = RATE_INFO_BW_40;
	}
}

static void rtl92fe_fill_rx_phystats(struct ieee80211_rx_status *rxs,
				     u8 rx_rate, u8 phy_len,
				     const u8 *phy_info)
{
	u8 page;

	if (phy_len < 8 || !phy_info) {
		rxs->flag |= RX_FLAG_NO_SIGNAL_VAL;
		return;
	}
	page = phy_info[0] & 0x0fu;
	if (page == 0)
		rxs->signal = (s8)(phy_info[1] & 0x7fu) - 110;
	else if (page == 1)
		rtl92fe_fill_rx_phystats_p1(rxs, rx_rate, phy_len, phy_info);
	else
		rxs->flag |= RX_FLAG_NO_SIGNAL_VAL;
}

static void rtl92fe_fill_rx_status(struct rtl92fe_priv *priv,
				   struct ieee80211_rx_status *rxs,
				   u8 rx_rate, u8 crc32, u8 phy_len,
				   const u8 *phy_info, u8 rx_ch)
{
	u8 ch = rx_ch ? rx_ch : READ_ONCE(priv->cur_rx_ch);

	memset(rxs, 0, sizeof(*rxs));
	rxs->band = NL80211_BAND_2GHZ;
	rxs->freq = ieee80211_channel_to_frequency(ch ? ch : 6, NL80211_BAND_2GHZ);
	if (crc32)
		rxs->flag |= RX_FLAG_FAILED_FCS_CRC;

	rtl92fe_fill_rx_phystats(rxs, rx_rate, phy_len, phy_info);

	if (rx_rate >= HW_RATE_MCS0 && rx_rate <= HW_RATE_MCS15) {
		rxs->encoding = RX_ENC_HT;
		rxs->rate_idx = rx_rate - HW_RATE_MCS0;
	} else if (rx_rate <= HW_RATE_54M) {
		rxs->encoding = RX_ENC_LEGACY;
		rxs->rate_idx = rx_rate;
	}
}

static void rtl92fe_deliver_rx_skb(struct rtl92fe_priv *priv, struct sk_buff *skb,
				   u8 rx_rate, u8 crc32, u8 phy_len,
				   const u8 *phy_info, u8 rx_ch)
{
	if ((priv->rcr & BIT_APP_FCS) && skb->len > 4)
		skb_trim(skb, skb->len - 4);
	rtl92fe_fill_rx_status(priv, IEEE80211_SKB_RXCB(skb),
			       rx_rate, crc32, phy_len, phy_info, rx_ch);
	ieee80211_rx_napi(priv->hw, NULL, skb, &priv->napi);
}

struct rtl92fe_rx_meta {
	u16 pkt_len;
	u16 drv_info_sz;
	u32 hdr_off;
	u8 crc32;
	u8 rx_rate;
	u8 rx_ch;
	u8 phy_len;
	bool c2h_pkt;
	u8 phy_info[16];
};

static u16 rtl92fe_le16_unaligned(const u8 *p)
{
	return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static u32 rtl92fe_le32_unaligned(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void rtl92fe_parse_c2h_tx_rate(struct rtl92fe_priv *priv,
				      const u8 *buf, u32 len)
{
	u32 i;

	if (len < C2H_TX_RATE_PKT_MIN_LEN) {
		priv->c2h_malformed_cnt++;
		return;
	}
	for (i = 0; i < 2; i++) {
		const u8 *e = buf + 2 + i * 6;
		u8 macid = e[0];
		u16 txok = rtl92fe_le16_unaligned(e + 1);
		u16 txfail = rtl92fe_le16_unaligned(e + 3);
		u8 init_rate = e[5];

		if (macid == 0 || macid == 0xffu)
			continue;
		if (macid >= RTL92FE_MAX_MACIDS || init_rate > HW_RATE_MCS15) {
			priv->c2h_malformed_cnt++;
			continue;
		}
		priv->c2h_txrpt_cnt++;
		priv->c2h_txrpt_ok_cnt += txok;
		priv->c2h_txrpt_fail_cnt += txfail;
		priv->c2h_txrpt_last_macid = macid;
		priv->c2h_txrpt_last_rate = init_rate;
	}
}

static void rtl92fe_parse_c2h_ccx_rpt(struct rtl92fe_priv *priv,
				      const u8 *buf, u32 len)
{
	u32 dw0, dw1;
	u8 macid, swdef, tx_state;

	if (len != C2H_CCX_RPT_PKT_LEN) {
		priv->c2h_malformed_cnt++;
		return;
	}
	/* Verified layout from vendor C2HCCXRptHandler88XX (0xff, seq, 0x0f, pad, 16-byte body). */
	dw0 = rtl92fe_le32_unaligned(buf + 4);
	dw1 = rtl92fe_le32_unaligned(buf + 8);
	macid = (u8)((dw0 >> 16) & 0x7fu);
	swdef = (u8)((dw1 >> 16) & 0xffu);
	tx_state = (u8)((dw1 >> 30) & 0x03u);
	if (macid >= RTL92FE_MAX_MACIDS) {
		priv->c2h_malformed_cnt++;
		return;
	}
	priv->c2h_ccx_last_macid = macid;
	priv->c2h_ccx_last_swdef = swdef;
	priv->c2h_ccx_last_state = tx_state;
	if (tx_state == 0)
		priv->c2h_ccx_ok_cnt++;
	else
		priv->c2h_ccx_fail_cnt++;
}

static void rtl92fe_parse_c2h_pkt(struct rtl92fe_priv *priv,
				  const u8 *buf, u32 len)
{
	u8 cmd_id;

	if (!buf || len < 2 || len > RTL92FE_C2H_MAX_LEN) {
		priv->c2h_malformed_cnt++;
		return;
	}
	cmd_id = buf[0];
	priv->c2h_last_cmd = cmd_id;
	priv->c2h_last_seq = buf[1];

	if (cmd_id == C2H_88XX_TX_RATE) {
		rtl92fe_parse_c2h_tx_rate(priv, buf, len);
	} else if (cmd_id == C2H_88XX_TX_RETRY) {
		if (len < C2H_TX_RETRY_PKT_MIN_LEN)
			priv->c2h_malformed_cnt++;
		else
			priv->c2h_txretry_cnt++;
	} else if (cmd_id == C2H_88XX_EXTEND_IND) {
		if (len < 3)
			priv->c2h_malformed_cnt++;
		else if (buf[2] == EXTEND_C2H_88XX_CCX_RPT)
			rtl92fe_parse_c2h_ccx_rpt(priv, buf, len);
	}
}

static void rtl92fe_rx_parse_meta(const struct rtl92fe_priv *priv,
				  const u8 *data, struct rtl92fe_rx_meta *m)
{
	const __le32 *rxd = (const __le32 *)data;
	u32 d0 = le32_to_cpu(rxd[0]);
	u32 d2 = le32_to_cpu(rxd[2]);
	u32 d3 = le32_to_cpu(rxd[3]);
	u16 shift = (u16)((d0 >> 24) & 0x3u);
	u8 physt = !!(d0 & BIT(26));

	m->pkt_len = (u16)(d0 & 0x3fffu);
	m->drv_info_sz = (u16)(((d0 >> 16) & 0xfu) * 8u);
	m->hdr_off = RTL92FE_RXDESC_SIZE + m->drv_info_sz + shift;
	m->crc32 = !!(d0 & BIT(14));
	m->c2h_pkt = !!(d2 & RX_DW2_C2HPKT);
	m->rx_rate = (u8)(d3 & 0x7fu);
	m->rx_ch = READ_ONCE(priv->cur_rx_ch);
	m->phy_len = (physt && m->drv_info_sz >= 8) ?
		     (u8)min_t(u16, m->drv_info_sz, sizeof(m->phy_info)) : 0;
	memset(m->phy_info, 0, sizeof(m->phy_info));
	if (m->phy_len && m->hdr_off <= RTL92FE_RX_BUF_SIZE)
		memcpy(m->phy_info, data + RTL92FE_RXDESC_SIZE, m->phy_len);
}

static bool rtl92fe_rx_frame_valid(const struct rtl92fe_priv *priv,
				   const struct rtl92fe_rx_meta *m)
{
	if (m->crc32 && !(READ_ONCE(priv->filter_flags) & FIF_FCSFAIL))
		return false;
	if (m->rx_rate > HW_RATE_MCS15)
		return false;
	if (m->pkt_len < 14 || m->pkt_len > 8192)
		return false;
	return m->hdr_off < RTL92FE_RX_BUF_SIZE;
}

#define RTL92FE_RX_COPYBREAK		256u

static u32 rtl92fe_rx_sync_len(u32 dw0)
{
	u32 bytes = dw0 & 0x3fffu;

	if (bytes < RTL92FE_RXDESC_SIZE || bytes > RTL92FE_RX_BUF_SIZE)
		return RTL92FE_RX_BUF_SIZE;
	return bytes;
}

static bool rtl92fe_rx_copybreak(struct rtl92fe_priv *priv,
				 const struct rtl92fe_rx_ring *rxq, u16 cur,
				 const struct sk_buff *skb,
				 const struct rtl92fe_rx_meta *m, u32 sync_len)
{
	struct sk_buff *cskb;

	if (m->pkt_len > RTL92FE_RX_COPYBREAK ||
	    m->hdr_off + m->pkt_len > sync_len)
		return false;
	cskb = napi_alloc_skb(&priv->napi, m->pkt_len);
	if (!cskb)
		return false;
	skb_put_data(cskb, skb->data + m->hdr_off, m->pkt_len);
	rtl92fe_deliver_rx_skb(priv, cskb, m->rx_rate, m->crc32,
			       m->phy_len, m->phy_info, m->rx_ch);
	dma_sync_single_for_device(&priv->pdev->dev, rxq->skb_dma[cur],
				   sync_len, DMA_FROM_DEVICE);
	return true;
}

static bool rtl92fe_rx_swap_and_deliver(struct rtl92fe_priv *priv,
					struct rtl92fe_rx_ring *rxq, u16 cur,
					struct sk_buff *skb,
					const struct rtl92fe_rx_meta *m,
					u32 sync_len)
{
	struct device *dev = &priv->pdev->dev;
	struct sk_buff *new_skb;
	dma_addr_t new_dma = 0;

	if (rtl92fe_rx_copybreak(priv, rxq, cur, skb, m, sync_len))
		return true;
	new_skb = napi_alloc_skb(&priv->napi, RTL92FE_RX_BUF_SIZE);
	if (new_skb) {
		new_dma = dma_map_single(dev, new_skb->data,
					 RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
		if (dma_mapping_error(dev, new_dma)) {
			dev_kfree_skb_any(new_skb);
			new_skb = NULL;
		}
	}
	if (!new_skb) {
		priv->rx_drop_cnt++;
		return false;
	}
	/* CPU cache was already invalidated by dma_sync_single_for_cpu(). */
	dma_unmap_single_attrs(dev, rxq->skb_dma[cur], RTL92FE_RX_BUF_SIZE,
			       DMA_FROM_DEVICE, DMA_ATTR_SKIP_CPU_SYNC);
	rxq->skb[cur] = new_skb;
	rxq->skb_dma[cur] = new_dma;
	rxq->bd[cur].dword1 = cpu_to_le32((u32)new_dma);

	skb_reserve(skb, m->hdr_off);
	skb_put(skb, m->pkt_len);
	rtl92fe_deliver_rx_skb(priv, skb, m->rx_rate, m->crc32,
			       m->phy_len, m->phy_info, m->rx_ch);
	return true;
}

static void rtl92fe_rx_start_frag(struct rtl92fe_priv *priv,
				  struct rtl92fe_rx_ring *rxq,
				  const struct sk_buff *skb,
				  const struct rtl92fe_rx_meta *m)
{
	u32 seg_len = min_t(u32, m->pkt_len, RTL92FE_RX_BUF_SIZE - m->hdr_off);
	struct sk_buff *fskb = dev_alloc_skb(m->pkt_len);

	rxq->frag_c2h = false;
	if (!fskb) {
		priv->rx_drop_cnt++;
		return;
	}
	skb_put_data(fskb, skb->data + m->hdr_off, seg_len);
	rxq->frag_skb = fskb;
	rxq->frag_target_len = m->pkt_len;
	rxq->frag_rx_rate = m->rx_rate;
	rxq->frag_ch = m->rx_ch ? m->rx_ch : 6;
	rxq->frag_crc32 = !!m->crc32;
	rxq->frag_phy_len = m->phy_len;
	if (m->phy_len)
		memcpy(rxq->frag_phy_info, m->phy_info, m->phy_len);
}

static void rtl92fe_rx_handle_c2h(struct rtl92fe_priv *priv, const u8 *data,
				  const struct rtl92fe_rx_meta *m, bool ls)
{
	if (ls && m->hdr_off <= RTL92FE_RX_BUF_SIZE &&
	    m->pkt_len <= RTL92FE_RX_BUF_SIZE - m->hdr_off)
		rtl92fe_parse_c2h_pkt(priv, data + m->hdr_off, m->pkt_len);
	else
		priv->c2h_malformed_cnt++;
}

static void rtl92fe_rx_slot_first(struct rtl92fe_priv *priv,
				  struct rtl92fe_rx_ring *rxq, u16 cur,
				  struct sk_buff *skb, bool ls, u32 sync_len)
{
	struct device *dev = &priv->pdev->dev;
	struct rtl92fe_rx_meta m;

	rtl92fe_rx_parse_meta(priv, skb->data, &m);
	if (rxq->frag_skb) {
		dev_kfree_skb_any(rxq->frag_skb);
		rxq->frag_skb = NULL;
		priv->rx_drop_cnt++;
	}
	if (m.c2h_pkt) {
		priv->rx_c2h_cnt++;
		rtl92fe_rx_handle_c2h(priv, skb->data, &m, ls);
		rxq->frag_c2h = !ls;
		goto resync;
	}
	if (!rtl92fe_rx_frame_valid(priv, &m)) {
		priv->rx_drop_cnt++;
		rxq->frag_c2h = false;
		goto resync;
	}
	if (ls && m.pkt_len <= RTL92FE_RX_BUF_SIZE - m.hdr_off) {
		if (rtl92fe_rx_swap_and_deliver(priv, rxq, cur, skb, &m,
						sync_len))
			return;
		goto resync;
	}
	if (!ls)
		rtl92fe_rx_start_frag(priv, rxq, skb, &m);
	else
		priv->rx_drop_cnt++;
resync:
	dma_sync_single_for_device(dev, rxq->skb_dma[cur],
				   sync_len, DMA_FROM_DEVICE);
}

static void rtl92fe_rx_slot_cont(struct rtl92fe_priv *priv,
				 struct rtl92fe_rx_ring *rxq, u16 cur,
				 struct sk_buff *skb, bool ls)
{
	struct device *dev = &priv->pdev->dev;

	if (rxq->frag_c2h) {
		if (ls)
			rxq->frag_c2h = false;
		goto resync;
	}

	if (!rxq->frag_skb) {
		priv->rx_drop_cnt++;
		goto resync;
	}

	{
		u32 rem = (rxq->frag_target_len > rxq->frag_skb->len) ?
			  (rxq->frag_target_len - rxq->frag_skb->len) : 0;
		u32 seg_len = min_t(u32, rem, RTL92FE_RX_BUF_SIZE);

		if (seg_len)
			skb_put_data(rxq->frag_skb, skb->data, seg_len);
	}

	if (ls) {
		struct sk_buff *fskb = rxq->frag_skb;

		rxq->frag_skb = NULL;
		if (fskb->len == rxq->frag_target_len && fskb->len >= 14) {
			rtl92fe_deliver_rx_skb(priv, fskb,
					       rxq->frag_rx_rate,
					       rxq->frag_crc32,
					       rxq->frag_phy_len,
					       rxq->frag_phy_info,
					       rxq->frag_ch);
		} else {
			dev_kfree_skb_any(fskb);
			priv->rx_drop_cnt++;
		}
	}

resync:
	dma_sync_single_for_device(dev, rxq->skb_dma[cur],
				   RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
}

static bool rtl92fe_rx_read_hw_idx(struct rtl92fe_priv *priv, u16 *hw_idx_out)
{
	u16 raw_hw = rtl_r16(priv, REG_RXQ_RXBD_IDX + 2);
	u16 hw_idx;

	if (raw_hw == 0xffffu) {
		priv->rx_err_cnt++;
		rtl92fe_request_rx_recovery(priv);
		return false;
	}
	hw_idx = raw_hw & 0xfffu;
	if (hw_idx >= RTL92FE_RX_RING_SIZE) {
		priv->rx_err_cnt++;
		rtl92fe_request_rx_recovery(priv);
		dev_warn_ratelimited(&priv->pdev->dev,
				     "invalid RX HW index %u (raw=0x%04x)\n",
				     hw_idx, raw_hw);
		return false;
	}
	*hw_idx_out = hw_idx;
	return true;
}

static bool rtl92fe_rx_wait_tag(struct rtl92fe_priv *priv,
				struct rtl92fe_rx_ring *rxq,
				u16 cur, u32 *dw0_out)
{
	u32 dw0 = 0;
	u16 tag = 0;
	int poll;

	for (poll = 0; poll < 100; poll++) {
		dw0 = le32_to_cpu(READ_ONCE(rxq->bd[cur].dword0));
		tag = (u16)((dw0 >> 16) & 0xffffu);
		if (tag == rxq->rx_tag)
			break;
		if (poll < 8)
			cpu_relax();
		else
			udelay(1);
	}
	if (poll >= 100) {
		priv->rx_tag_mismatch++;
		priv->rx_err_cnt++;
		rtl92fe_request_rx_recovery(priv);
		dev_warn_ratelimited(&priv->pdev->dev,
				     "RX tag mismatch at slot=%u exp=0x%04x got=0x%04x\n",
				     cur, rxq->rx_tag, tag);
		return false;
	}
	/* DMA writes the packet before publishing the matching tag. */
	dma_rmb();
	rxq->rx_tag = (rxq->rx_tag + 1u) & RTL92FE_RXTAG_MASK;
	*dw0_out = dw0;
	return true;
}

static void rtl92fe_rx_drop_bad_slot(struct rtl92fe_priv *priv,
				     struct rtl92fe_rx_ring *rxq, u16 cur,
				     const struct sk_buff *skb)
{
	if (rxq->frag_skb) {
		dev_kfree_skb_any(rxq->frag_skb);
		rxq->frag_skb = NULL;
	}
	rxq->frag_c2h = false;
	priv->rx_drop_cnt++;
	if (skb && (unsigned long)skb->data >= PAGE_OFFSET)
		dma_sync_single_for_device(&priv->pdev->dev, rxq->skb_dma[cur],
					   RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
}

static void rtl92fe_rx_handle_slot(struct rtl92fe_priv *priv,
				   struct rtl92fe_rx_ring *rxq, u16 cur,
				   u32 dw0, bool discard)
{
	struct sk_buff *skb = rxq->skb[cur];
	bool fs = !!(dw0 & BIT(15));
	bool ls = !!(dw0 & BIT(14));

	if (discard) {
		/* The CPU did not touch the RX buffer; just recycle its slot. */
		if (fs)
			priv->rx_drop_cnt++;
		return;
	}
	if (!skb || (unsigned long)skb->data < PAGE_OFFSET ||
	    skb_tailroom(skb) < RTL92FE_RX_BUF_SIZE) {
		rtl92fe_rx_drop_bad_slot(priv, rxq, cur, skb);
		return;
	}
	u32 sync_len = rtl92fe_rx_sync_len(dw0);

	dma_sync_single_for_cpu(&priv->pdev->dev, rxq->skb_dma[cur],
				sync_len, DMA_FROM_DEVICE);
	if (fs)
		rtl92fe_rx_slot_first(priv, rxq, cur, skb, ls, sync_len);
	else
		rtl92fe_rx_slot_cont(priv, rxq, cur, skb, ls);
}

static void rtl92fe_rx_flush_doorbell(struct rtl92fe_priv *priv,
				      const struct rtl92fe_rx_ring *rxq,
				      u16 *pending, bool force)
{
	if (!*pending || (!force && *pending < RTL92FE_RX_REPLENISH_BATCH))
		return;
	if (!rtl92fe_io_active(priv)) {
		*pending = 0;
		return;
	}
	/* Publish recycled RXBDs before advancing RXQ_RXBD_IDX. */
	wmb();
	rtl_w16(priv, REG_RXQ_RXBD_IDX, rxq->host_idx & 0xfffu);
	*pending = 0;
}

static void rtl92fe_rx_prefetch_next(const struct rtl92fe_rx_ring *rxq,
				     u16 next, u16 hw_idx)
{
	if (next != hw_idx && rxq->skb[next]) {
		prefetch(&rxq->bd[next]);
		prefetch(rxq->skb[next]->data);
	}
}

static int rtl92fe_rx_process(struct rtl92fe_priv *priv, int budget,
			      bool discard)
{
	struct rtl92fe_rx_ring *rxq = &priv->rxq;
	int done = 0;
	u16 hw_idx, pending = 0;

	if (!rtl92fe_io_active(priv) || !rtl92fe_rx_read_hw_idx(priv, &hw_idx))
		return 0;

	while (rxq->host_idx != hw_idx && done < budget) {
		u16 cur = rxq->host_idx;
		u16 next = (cur + 1u) % RTL92FE_RX_RING_SIZE;
		u32 dw0;

		if (unlikely(!rtl92fe_io_active(priv)) ||
		    !rtl92fe_rx_wait_tag(priv, rxq, cur, &dw0))
			break;
		rtl92fe_rx_prefetch_next(rxq, next, hw_idx);
		rtl92fe_rx_handle_slot(priv, rxq, cur, dw0, discard);
		rxq->bd[cur].dword0 = cpu_to_le32((RTL92FE_RX_BUF_SIZE & 0x3fffu) |
						  (dw0 & 0xffff0000u));
		rxq->host_idx = next;
		done++;
		pending++;
		rtl92fe_rx_flush_doorbell(priv, rxq, &pending, false);
		if (rxq->host_idx == hw_idx &&
		    !rtl92fe_rx_read_hw_idx(priv, &hw_idx))
			break;
	}
	rtl92fe_rx_flush_doorbell(priv, rxq, &pending, true);
	return done;
}

/* Caller closed admission first; wait for any in-flight TX/beacon doorbell writer. */
void rtl92fe_sync_submitters(struct rtl92fe_priv *priv)
{
	unsigned long flags;
	int q;

	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		spin_lock_irqsave(&priv->txq[q].lock, flags);
		spin_unlock_irqrestore(&priv->txq[q].lock, flags);
	}
	spin_lock_irqsave(&priv->bcn_lock, flags);
	spin_unlock_irqrestore(&priv->bcn_lock, flags);
}

int rtl92fe_tx_flush_rings(struct rtl92fe_priv *priv)
{
	int t, q;
	u32 pend = 0;

	lockdep_assert_held(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv))
		return -ENODEV;

	for (t = 0; t < 200; t++) {
		pend = rtl_r32(priv, 0x05f8);

		for (q = 0; q < RTL92FE_NUM_TXQ; q++)
			rtl92fe_tx_reclaim_ring(priv, q);

		if (pend == 0xffffffffu || pci_channel_offline(priv->pdev))
			return -EIO;
		if (!READ_ONCE(priv->running))
			return -ENODEV;
		if (pend == 0)
			return 0;
		usleep_range(50, 100);
	}

	priv->tx_drain_timeout_cnt++;
	dev_warn_ratelimited(&priv->pdev->dev,
			     "TX flush timeout (0x05f8=0x%08x)\n", pend);
	return -ETIMEDOUT;
}

/*
 * Caller owns the RX ring with IRQ masked and NAPI disabled. Recycle old
 * completions without delivering frames from process context on the NAPI path.
 */
void rtl92fe_rx_drain_pre_retune(struct rtl92fe_priv *priv)
{
	if (rtl92fe_io_active(priv))
		rtl92fe_rx_process(priv, RTL92FE_RX_RING_SIZE, true);

	if (priv->rxq.frag_skb) {
		dev_kfree_skb_any(priv->rxq.frag_skb);
		priv->rxq.frag_skb = NULL;
		priv->rx_drop_cnt++;
	}
	priv->rxq.frag_c2h = false;
}

void rtl92fe_check_tx_stalls(struct rtl92fe_priv *priv)
{
	int q;

	if (!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning) ||
	    READ_ONCE(priv->scanning))
		return;

	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		struct rtl92fe_tx_ring *ring = &priv->txq[q];
		unsigned long flags;
		u16 pending;
		bool stalled;

		spin_lock_irqsave(&ring->lock, flags);
		pending = (ring->host_idx - ring->hw_idx) & (RTL92FE_TX_RING_SIZE - 1u);
		stalled = pending > 0 &&
			  time_after(jiffies, ring->last_progress_jiffies + msecs_to_jiffies(2000));
		spin_unlock_irqrestore(&ring->lock, flags);

		if (!stalled)
			continue;

		rtl92fe_tx_reclaim_ring(priv, q);
		spin_lock_irqsave(&ring->lock, flags);
		pending = (ring->host_idx - ring->hw_idx) & (RTL92FE_TX_RING_SIZE - 1u);
		stalled = pending > 0 &&
			  time_after(jiffies, ring->last_progress_jiffies + msecs_to_jiffies(2000));
		spin_unlock_irqrestore(&ring->lock, flags);

		if (stalled) {
			priv->tx_stall_cnt++;
			dev_warn_ratelimited(&priv->pdev->dev,
					     "TX q%d stall detected (pending=%u hw=%u host=%u)\n",
					     q, pending, ring->hw_idx, ring->host_idx);
			rtl92fe_request_rx_recovery(priv);
			return;
		}
	}
}

static void rtl92fe_napi_rearm(struct rtl92fe_priv *priv, u32 epoch)
{
	unsigned long flags;

	spin_lock_irqsave(&priv->himr_lock, flags);
	/* Poll completion can release NAPI before this rearm is reached. */
	if (priv->irq_epoch == epoch && !READ_ONCE(priv->retuning) &&
	    rtl92fe_io_active(priv)) {
		priv->irq_masked = false;
		rtl_w32(priv, REG_HIMR0, priv->himr0);
	}
	spin_unlock_irqrestore(&priv->himr_lock, flags);
}

int rtl92fe_napi_poll(struct napi_struct *napi, int budget)
{
	struct rtl92fe_priv *priv = container_of(napi, struct rtl92fe_priv, napi);
	int q, work_done = 0;
	u32 epoch;

	if (unlikely(!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning))) {
		if (budget)
			napi_complete_done(napi, 0);
		return 0;
	}

	epoch = READ_ONCE(priv->irq_epoch);
	/* Replenish RX descriptors before freeing completed TX rings under load. */
	if (budget)
		work_done = rtl92fe_rx_process(priv, budget, false);
	for (q = 0; q < RTL92FE_NUM_TXQ; q++)
		rtl92fe_tx_reclaim_ring(priv, q);
	if (!budget)
		return 0;

	if (work_done < budget && napi_complete_done(napi, work_done))
		rtl92fe_napi_rearm(priv, epoch);
	return work_done;
}

#define RTL92FE_HISR0_NAPI_MASK \
	(BIT_ROK_MSK | BIT_RDU_MSK | BIT_C2HCMD_MSK | \
	 BIT_VODOK_MSK | BIT_VIDOK_MSK | BIT_BEDOK_MSK | \
	 BIT_BKDOK_MSK | BIT_MGTDOK_MSK | BIT_HIGHDOK_MSK)

static void rtl92fe_irq_account(struct rtl92fe_priv *priv, u32 hisr0)
{
	priv->irq_cnt++;
	if (hisr0 & BIT_ROK_MSK)
		priv->rx_ok_cnt++;
	if (hisr0 & BIT_RDU_MSK)
		priv->rx_rdu_cnt++;
	if (hisr0 & BIT_C2HCMD_MSK)
		priv->c2h_irq_cnt++;
	if (hisr0 & BIT_TXBCN0OK_MSK)
		priv->tx_bcn_ok_cnt++;
	if (hisr0 & BIT_TXBCN0ERR_MSK)
		priv->tx_bcn_err_cnt++;
}

static u32 rtl92fe_irq_read_active(struct rtl92fe_priv *priv, bool *sched_napi)
{
	u32 mask, hisr0, active;

	if (priv->irq_masked || READ_ONCE(priv->retuning) || !rtl92fe_io_active(priv))
		return 0;
	mask = priv->himr0;
	hisr0 = rtl_r32(priv, REG_HISR0);
	if (!hisr0 || hisr0 == 0xffffffffu)
		return 0;
	active = hisr0 & mask;
	if (!active)
		return 0;
	rtl92fe_irq_account(priv, active);
	rtl_w32(priv, REG_HISR0, active);
	if (active & RTL92FE_HISR0_NAPI_MASK) {
		priv->irq_masked = true;
		priv->irq_epoch++;
		rtl_w32(priv, REG_HIMR0, 0);
		*sched_napi = true;
	}
	return active;
}

irqreturn_t rtl92fe_irq_handler(int irq, void *dev_id)
{
	struct rtl92fe_priv *priv = dev_id;
	unsigned long flags;
	bool sched_napi = false;
	u32 active;

	if (unlikely(!rtl92fe_io_active(priv)))
		return IRQ_NONE;

	spin_lock_irqsave(&priv->himr_lock, flags);
	active = rtl92fe_irq_read_active(priv, &sched_napi);
	spin_unlock_irqrestore(&priv->himr_lock, flags);
	if (!active)
		return IRQ_NONE;

	if (sched_napi)
		napi_schedule(&priv->napi);
	if (active & (BIT_TXBCN0OK_MSK | BIT_TXBCN0ERR_MSK)) {
		spin_lock(&priv->bcn_lock);
		if (rtl92fe_io_active(priv) && priv->bcn_enabled && priv->bcn_vif) {
			if (rtl92fe_bcn_desc_is_busy(priv))
				atomic64_inc(&priv->bcn_desc_busy_cnt);
			else
				schedule_work(&priv->bcn_work);
		}
		spin_unlock(&priv->bcn_lock);
	}
	return IRQ_HANDLED;
}
