// SPDX-License-Identifier: GPL-2.0-only
/* PCIe TXBD/RXBD DMA rings, NAPI RX/TX completion, and BCNQ handling for RTL8192FE. */
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/ieee80211.h>

#include "rtl8192fe.h"

#define RTL92FE_BCN_OWN BIT(31)

static bool dis_data_fb;
module_param(dis_data_fb, bool, 0644);
MODULE_PARM_DESC(dis_data_fb, "Disable HW TX data-rate fallback (force exact rate)");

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

static bool rtl92fe_bench_assume_join_ack(struct sk_buff *skb, u8 qid)
{
	const struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	const struct ieee80211_mgmt *mgmt = (const void *)skb->data;
	__le16 fc;

	if (!READ_ONCE(bench_mgmt_ack_on_reclaim) || qid != RTL92FE_Q_MGNT ||
	    !(info->flags & IEEE80211_TX_CTL_REQ_TX_STATUS) ||
	    (info->flags & IEEE80211_TX_CTL_NO_ACK) ||
	    skb->len < offsetof(struct ieee80211_mgmt, u) ||
	    is_multicast_ether_addr(mgmt->da))
		return false;

	fc = mgmt->frame_control;
	if (ieee80211_is_auth(fc))
		return skb->len >= offsetof(struct ieee80211_mgmt, u.auth.variable) &&
		       le16_to_cpu(mgmt->u.auth.auth_alg) == WLAN_AUTH_OPEN &&
		       le16_to_cpu(mgmt->u.auth.auth_transaction) == 2 &&
		       le16_to_cpu(mgmt->u.auth.status_code) == WLAN_STATUS_SUCCESS;
	if (ieee80211_is_assoc_resp(fc) || ieee80211_is_reassoc_resp(fc))
		return skb->len >= offsetof(struct ieee80211_mgmt, u.assoc_resp.variable) &&
		       le16_to_cpu(mgmt->u.assoc_resp.status_code) == WLAN_STATUS_SUCCESS;
	return false;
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

void rtl92fe_program_rrsr(struct rtl92fe_priv *priv)
{
	u32 rrsr = priv->rrsr_rates ? priv->rrsr_rates : RTL92FE_LEGACY_RATES;

	if (priv->short_preamble)
		rrsr |= BIT(23);
	rtl_w32(priv, REG_RRSR, rrsr);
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

int rtl92fe_dma_alloc(struct rtl92fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	int q, i;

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

	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		struct rtl92fe_tx_ring *ring = &priv->txq[q];

		ring->bd = dma_alloc_coherent(dev,
					      RTL92FE_TX_RING_SIZE * sizeof(*ring->bd),
					      &ring->bd_dma, GFP_KERNEL);
		ring->desc = dma_alloc_coherent(dev,
						RTL92FE_TX_RING_SIZE * sizeof(*ring->desc),
						&ring->desc_dma, GFP_KERNEL);
		if (!ring->bd || !ring->desc)
			goto err_free;
	}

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

	for (i = 0; i < RTL92FE_RX_RING_SIZE; i++) {
		struct sk_buff *skb = dev_alloc_skb(RTL92FE_RX_BUF_SIZE);
		dma_addr_t dma;

		if (!skb)
			goto err_free;
		dma = dma_map_single(dev, skb->data, RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
		if (dma_mapping_error(dev, dma)) {
			dev_kfree_skb_any(skb);
			goto err_free;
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

void rtl92fe_dma_free(struct rtl92fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	int q, i;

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

int rtl92fe_mac_dma_init(struct rtl92fe_priv *priv)
{
	u32 pq_map, pcie_ctrl, rcr;
	unsigned long flags;
	int q, i, rc;

	rtl_w32(priv, REG_CR, rtl_r32(priv, REG_CR) | CR_TRX_ENABLE_BITS);

	rc = rtl92fe_init_llt(priv);
	if (rc)
		return rc;

	rtl_w32(priv, REG_HISR0, 0xffffffffu);
	rtl_w32(priv, REG_HISR1, 0xffffffffu);
	rtl_w32(priv, REG_INT_MIG, 0x00160000u);
	rtl_w8(priv, REG_PCIE_MULTI_TAG, rtl_r8(priv, REG_PCIE_MULTI_TAG) & ~BIT(6));
	rtl_w32(priv, REG_TXDMA_STOP_HIMR_92F, 0x3fffffffu);

	/* RXFF boundary 0x3e7f */
	rtl_w32(priv, REG_TRXFF_BNDY,
		(rtl_r32(priv, REG_TRXFF_BNDY) & 0x0000ffffu) | (0x3e7fu << 16));

	/* TRXDMA queue mapping */
	pq_map = (2u << 4) | (1u << 7) | (2u << 10) | (1u << 13) |
		 (0u << 16) | (3u << 19) | BIT(0);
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
	/* BCNQ DESA */
	rtl_w32(priv, REG_BCNQ_TXBD_DESA, (u32)priv->bcn_bd_dma);
	rtl_w32(priv, REG_BCNQ_TXBD_DESA + 4, 0);

	/* Reset & program all normal TXBD rings */
	for (q = 0; q < RTL92FE_NUM_TXQ; q++) {
		struct rtl92fe_tx_ring *ring = &priv->txq[q];

		ring->host_idx = 0;
		ring->hw_idx = 0;
		ring->last_progress_jiffies = jiffies;
		for (i = 0; i < RTL92FE_TX_RING_SIZE; i++) {
			if (ring->skb[i]) {
				dma_unmap_single(&priv->pdev->dev, ring->skb_dma[i],
						 ring->skb[i]->len, DMA_TO_DEVICE);
				ieee80211_free_txskb(priv->hw, ring->skb[i]);
				ring->skb[i] = NULL;
			}
		}
		memset(ring->bd, 0, RTL92FE_TX_RING_SIZE * sizeof(*ring->bd));
		rtl_w32(priv, txq_desa_regs[q], (u32)ring->bd_dma);
		rtl_w32(priv, txq_desa_regs[q] + 4, 0);
		rtl_w16(priv, txq_num_regs[q], (1u << 12) | RTL92FE_TX_RING_SIZE);
		{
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
	}

	/* Reset RXBD ring */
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

	/* Unpause TX/RX queues; keep BIT_STOP_BCNQ until AP beacon is configured */
	rtl_w32(priv, REG_PCIE_CTRL, rtl_r32(priv, REG_PCIE_CTRL) & ~0x3fffu);

	WRITE_ONCE(priv->bcn_enabled, false);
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

void rtl92fe_update_beacon(struct rtl92fe_priv *priv, struct ieee80211_vif *vif)
{
	struct rtl92fe_vif *rvif;
	struct ieee80211_hdr *bhdr;
	struct sk_buff *skb;
	__le32 *txd;
	u16 frlen, tim_offset = 0, bcn_seq;
	u32 total_len, psb_len, dw5 = 0, dw9 = 0;
	unsigned long flags;

	lockdep_assert_held(&priv->conf_mutex);
	if (!rtl92fe_io_active(priv))
		return;

	rvif = (struct rtl92fe_vif *)vif->drv_priv;
	if (!rvif->beacon_enabled)
		return;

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
	bhdr = (struct ieee80211_hdr *)skb->data;
	bcn_seq = (le16_to_cpu(bhdr->seq_ctrl) >> 4) & 0xfffu;

	spin_lock_irqsave(&priv->bcn_lock, flags);
	/* Pairs with smp_store_release(&priv->retuning) in rtl92fe_config(). */
	if (!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning) ||
	    !rvif->beacon_enabled ||
	    (priv->bcn_vif && priv->bcn_vif != vif)) {
		spin_unlock_irqrestore(&priv->bcn_lock, flags);
		dev_kfree_skb_any(skb);
		return;
	}

	/*
	 * A beacon interrupt is not proof that the buffer is free to edit.
	 * Never clear OWN in software to make room for a newer template.
	 */
	if (le32_to_cpu(READ_ONCE(priv->bcn_bd->ele[0].dword0)) & RTL92FE_BCN_OWN) {
		atomic64_inc(&priv->bcn_desc_busy_cnt);
		spin_unlock_irqrestore(&priv->bcn_lock, flags);
		dev_kfree_skb_any(skb);
		return;
	}
	dma_rmb();
	memcpy(priv->bcn_buf, skb->data, frlen);

	txd = (__le32 *)priv->bcn_desc;
	memset(txd, 0, RTL92FE_TXDESC_SIZE);
	txd[0] = cpu_to_le32((frlen & 0xffffu) | ((u32)RTL92FE_TXDESC_SIZE << 16) | BIT(24));
	txd[1] = cpu_to_le32((u32)TXDESC_QSEL_BCN << 8);
	txd[3] = cpu_to_le32(BIT(8) | BIT(10)); /* USERATE | DISDATAFB */
	txd[4] = cpu_to_le32(rtl92fe_basic_tx_rate(
		READ_ONCE(vif->bss_conf.basic_rates),
		IEEE80211_SKB_CB(skb)->flags & IEEE80211_TX_CTL_NO_CCK_RATE));
	dev_kfree_skb_any(skb);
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

	if (!priv->bcn_enabled) {
		u16 bi = clamp_t(u16, vif->bss_conf.beacon_int ? vif->bss_conf.beacon_int : 100,
				 20, 1000);

		priv->beacon_int = bi;
		rtl_w16(priv, REG_MBSSID_BCN_SPACE, bi);
		rtl_w32(priv, REG_TBTT_PROHIBIT, 0x00040004u);
		rtl_w8(priv, REG_DRVERLYINT, 5);
		rtl_w8(priv, REG_BCNDMATIM, 1);
		rtl_w16(priv, REG_ATIMWND, 0x003cu);
		rtl_w8(priv, REG_BCN_MAX_ERR, 0xffu);
		rtl_w16(priv, REG_BCNTCFG, 0x3213u);
		/* Scan/config own REG_TXPAUSE; do not clobber queues here. */
		rtl_w16(priv, REG_FWHW_TXQ_CTRL, rtl_r16(priv, REG_FWHW_TXQ_CTRL) | BIT(15));
		rtl_w8(priv, REG_TCR, rtl_r8(priv, REG_TCR) | BIT(2) | BIT(3));
		rtl_w8(priv, REG_BCN_CTRL, BIT_DIS_TSF_UDT);
		rtl_w8(priv, REG_DUAL_TSF_RST, 0x01u);
		rtl_w8(priv, REG_BCN_CTRL,
		       BIT_EN_BCN_FUNCTION | BIT_EN_TXBCN_RPT | BIT_DIS_RX_BSSID_FIT);

		WRITE_ONCE(priv->bcn_enabled, true);
		priv->bcn_vif = vif;
		rtl_w16(priv, REG_PCIE_CTRL, rtl_r16(priv, REG_PCIE_CTRL) & ~BIT_STOP_BCNQ);
		rtl_w16(priv, REG_RX_RXBD_NUM, rtl_r16(priv, REG_RX_RXBD_NUM) | BIT(12));
		spin_unlock_irqrestore(&priv->bcn_lock, flags);
		rtl92fe_refresh_himr0(priv);
		return;
	}

	{
		u16 bi = clamp_t(u16, vif->bss_conf.beacon_int ? vif->bss_conf.beacon_int : 100,
				 20, 1000);

		if (bi != priv->beacon_int) {
			priv->beacon_int = bi;
			rtl_w16(priv, REG_MBSSID_BCN_SPACE, bi);
		}
	}

	rtl_w16(priv, REG_PCIE_CTRL, rtl_r16(priv, REG_PCIE_CTRL) & ~BIT_STOP_BCNQ);
	rtl_w16(priv, REG_RX_RXBD_NUM, rtl_r16(priv, REG_RX_RXBD_NUM) | BIT(12));
	spin_unlock_irqrestore(&priv->bcn_lock, flags);
}

void rtl92fe_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *control,
		struct sk_buff *skb)
{
	struct rtl92fe_priv *priv = hw->priv;
	struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	struct ieee80211_vif *vif = info->control.vif;
	struct ieee80211_hdr *hdr;
	__le16 fc;
	struct ieee80211_sta *sta = control ? control->sta : NULL;
	struct rtl92fe_tx_ring *ring;
	struct rtl92fe_tx_desc *txd;
	dma_addr_t dma;
	unsigned long flags;
	u16 idx, seq;
	u32 total_len, psb_len, dw2, dw3, dw4, dw5;
	u8 qid, qsel, macid = 0, ampdu_density = 0, hw_rate, max_agg = 16;
	bool is_mgmt, is_mcast, no_ack, sgi = false, bw40 = false, agg = false;
	bool short_pre = false, use_rts = false, stbc = false;
	bool no_cck = info->flags & IEEE80211_TX_CTL_NO_CCK_RATE;
	bool fixed_basic;
	u32 basic = vif ? READ_ONCE(vif->bss_conf.basic_rates) : 0;
	u8 ac = skb_get_queue_mapping(skb);

	if (unlikely(!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning) ||
		     skb->len < 10 || skb->len > 4096 || skb_linearize(skb))) {
		ieee80211_free_txskb(hw, skb);
		return;
	}

	hdr = (struct ieee80211_hdr *)skb->data;
	fc = hdr->frame_control;
	if (unlikely(skb->len < ieee80211_hdrlen(fc))) {
		ieee80211_free_txskb(hw, skb);
		return;
	}
	/* Short control headers have no seq_ctrl; read before DMA mapping. */
	seq = (ieee80211_is_data(fc) || ieee80211_is_mgmt(fc)) ?
	      (le16_to_cpu(hdr->seq_ctrl) >> 4) & 0xfffu : 0;
	is_mgmt = ieee80211_is_mgmt(fc);
	is_mcast = is_multicast_ether_addr(hdr->addr1);
	no_ack = !!(info->flags & IEEE80211_TX_CTL_NO_ACK);

	if (is_mgmt) {
		qid = RTL92FE_Q_MGNT;
		qsel = TXDESC_QSEL_MGT;
	} else {
		ac = min_t(u8, ac, 3);
		qid = (u8)(RTL92FE_Q_VO + ac);
		qsel = ieee80211_is_data_qos(fc) ?
		       (skb->priority & 0x07u) : TXDESC_QSEL_TID0;
	}

	if (sta) {
		struct rtl92fe_sta *rsta = (struct rtl92fe_sta *)sta->drv_priv;
		u8 tid = qsel & 0x07u;

		if (rsta->valid)
			macid = rsta->macid;
		ampdu_density = sta->deflink.ht_cap.ampdu_density & 0x07u;
		if ((info->flags & IEEE80211_TX_CTL_AMPDU) && !is_mcast &&
		    (READ_ONCE(rsta->ampdu_tid_mask) & BIT(tid))) {
			agg = true;
			max_agg = clamp_t(u8, rsta->ampdu_max_agg[tid], 1, 31);
		}
	}

	fixed_basic = !ieee80211_is_data(fc) || is_mcast ||
		      (info->flags & IEEE80211_TX_CTL_USE_MINRATE);
	if (fixed_basic) {
		hw_rate = rtl92fe_basic_tx_rate(basic, no_cck);
		short_pre = vif && READ_ONCE(vif->bss_conf.use_short_preamble);
	} else {
		const struct ieee80211_tx_rate *r0 = &info->control.rates[0];

		hw_rate = rtl92fe_hw_rate_from_txinfo(r0,
						      rtl92fe_basic_tx_rate(basic, no_cck));
		sgi = !!(r0->flags & IEEE80211_TX_RC_SHORT_GI);
		bw40 = !!(r0->flags & IEEE80211_TX_RC_40_MHZ_WIDTH);
		short_pre = !!(r0->flags & IEEE80211_TX_RC_USE_SHORT_PREAMBLE);
		use_rts = !!(r0->flags & IEEE80211_TX_RC_USE_RTS_CTS) ||
			  READ_ONCE(priv->cts_prot);
		stbc = !!(info->flags & IEEE80211_TX_CTL_STBC);
	}
	if (no_cck && hw_rate < HW_RATE_6M) {
		hw_rate = rtl92fe_basic_tx_rate(basic, true);
		sgi = false;
		bw40 = false;
		stbc = false;
	}
	short_pre = short_pre && hw_rate > HW_RATE_1M && hw_rate < HW_RATE_6M;

	dma = dma_map_single(&priv->pdev->dev, skb->data, skb->len, DMA_TO_DEVICE);
	if (dma_mapping_error(&priv->pdev->dev, dma)) {
		ieee80211_free_txskb(hw, skb);
		return;
	}

	ring = &priv->txq[qid];
	spin_lock_irqsave(&ring->lock, flags);

	/* Pairs with smp_store_release(&priv->retuning) in rtl92fe_config(). */
	if (unlikely(!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning))) {
		spin_unlock_irqrestore(&ring->lock, flags);
		dma_unmap_single(&priv->pdev->dev, dma, skb->len, DMA_TO_DEVICE);
		ieee80211_free_txskb(hw, skb);
		return;
	}

	if (rtl92fe_txq_free_slots(ring) == 0) {
		if (!is_mgmt)
			ieee80211_stop_queue(hw, ac);
		spin_unlock_irqrestore(&ring->lock, flags);
		dma_unmap_single(&priv->pdev->dev, dma, skb->len, DMA_TO_DEVICE);
		ieee80211_free_txskb(hw, skb);
		return;
	}

	bw40 = bw40 && priv->cur_bw;
	idx = ring->host_idx;
	txd = &ring->desc[idx];
	memset(txd, 0, sizeof(*txd));

	dw2 = 0;
	if (agg)
		dw2 |= BIT(12) | ((u32)ampdu_density << 20);
	if (ieee80211_has_morefrags(fc))
		dw2 |= BIT(17);

	dw3 = BIT(8); /* USERATE */
	if (fixed_basic || no_ack || no_cck || dis_data_fb)
		dw3 |= BIT(10) | BIT(9); /* DISDATAFB | DISRTSFB */
	if (use_rts && !is_mcast)
		dw3 |= BIT(12); /* TX_DW3_RTSEN */
	if (agg)
		dw3 |= ((u32)max_agg << 17); /* MAX_AGG_NUM */
	/* OEM 8192FE FillTxDesc88XX never sets TX_DW3_PORT_ID (BIT(14)). */

	dw4 = ((u32)hw_rate & 0x7fu) | ((u32)HW_RATE_6M << 24);
	if (no_ack) {
		dw4 |= BIT(17);
	} else if (is_mgmt) {
		dw4 |= BIT(17) | (16u << 18);
	} else {
		/* Use REG_RETRY_LIMIT (0x30 = 48 retries) with full 8192F rate fallback. */
		if (!fixed_basic && !no_cck && !dis_data_fb)
			dw4 |= (0x1fu << 8) | (0x0fu << 13);
	}
	dw5 = ((sgi || short_pre) ? BIT(4) : 0) | (bw40 ? (1u << 5) : 0) |
	      (stbc ? (1u << 8) : 0);
	if (priv->cur_bw && !bw40 && priv->cur_primary_ch)
		dw5 |= (priv->cur_primary_ch & 0x0fu);
	if (priv->cal_loaded && priv->cal.tx2path)
		dw5 |= (3u << 24);
	else
		dw5 |= (1u << 24);

	txd->dw[0] = cpu_to_le32((skb->len & 0xffffu) |
				 ((u32)RTL92FE_TXDESC_SIZE << 16) |
				 (is_mcast ? BIT(24) : 0));
	txd->dw[1] = cpu_to_le32((macid & 0x7fu) | (((u32)qsel & 0x1fu) << 8));
	txd->dw[2] = cpu_to_le32(dw2);
	txd->dw[3] = cpu_to_le32(dw3);
	txd->dw[4] = cpu_to_le32(dw4);
	txd->dw[5] = cpu_to_le32(dw5);
	txd->dw[9] = cpu_to_le32(((u32)seq & 0xfffu) << 12); /* TX_DW9_SEQ_SH */

	total_len = RTL92FE_TXDESC_SIZE + skb->len;
	psb_len = DIV_ROUND_UP(total_len, RTL92FE_PSTX_PAGE_SIZE);

	ring->bd[idx].ele[1].dword0 = cpu_to_le32(skb->len & 0xffffu);
	ring->bd[idx].ele[1].dword1 = cpu_to_le32((u32)dma);
	ring->bd[idx].ele[2].dword0 = 0;
	ring->bd[idx].ele[2].dword1 = 0;
	ring->bd[idx].ele[3].dword0 = 0;
	ring->bd[idx].ele[3].dword1 = 0;
	ring->bd[idx].ele[0].dword1 = cpu_to_le32((u32)(ring->desc_dma + idx * sizeof(*ring->desc)));
	/* Commit payload segments and TXDESC pointer before writing PSB length. */
	wmb();
	ring->bd[idx].ele[0].dword0 = cpu_to_le32(RTL92FE_TXDESC_SIZE | ((psb_len & 0xffffu) << 16));
	/* Order TXBD dword0 write before uncached verification readback. */
	wmb();

	/*
	 * On non-coherent MIPS (RTL9607C), coherent KSEG1 DRAM writes and PCIe
	 * MMIO doorbell writes cross different bus paths; read back TXDESC/TXBD
	 * (like GPL TxPktFinalIO88XX_CHECK) so DRAM commits before HW fetches.
	 */
	if (unlikely(!((le32_to_cpu(READ_ONCE(txd->dw[0])) & 0xffffu) &&
		       ((le32_to_cpu(READ_ONCE(ring->bd[idx].ele[0].dword0)) >> 16) & 0xffffu) &&
		       le32_to_cpu(READ_ONCE(ring->bd[idx].ele[1].dword1)) == (u32)dma))) {
		priv->tx_bd_err_cnt++;
		txd->dw[0] = 0;
		ring->bd[idx].ele[0].dword0 = 0;
		ring->bd[idx].ele[1].dword1 = 0;
		/* Ensure aborted descriptor zeroing is visible before unmap. */
		wmb();
		spin_unlock_irqrestore(&ring->lock, flags);
		dma_unmap_single(&priv->pdev->dev, dma, skb->len, DMA_TO_DEVICE);
		dev_err_ratelimited(&priv->pdev->dev,
				    "TXBD readback mismatch q%u idx=%u, dropping frame\n",
				    qid, idx);
		ieee80211_free_txskb(hw, skb);
		return;
	}

	if (ring->host_idx == ring->hw_idx)
		ring->last_progress_jiffies = jiffies;
	ring->skb[idx] = skb;
	ring->skb_dma[idx] = dma;
	ring->host_idx = (idx + 1u) % RTL92FE_TX_RING_SIZE;

	if (!is_mgmt && rtl92fe_txq_free_slots(ring) <= 2)
		ieee80211_stop_queue(hw, ac);

	/* Flush all descriptor/metadata updates before ringing PCIe TXBD doorbell. */
	wmb();
	rtl_w16(priv, ring->reg_rwptr, ring->host_idx);
	spin_unlock_irqrestore(&ring->lock, flags);
}

void rtl92fe_request_rx_recovery(struct rtl92fe_priv *priv)
{
	if (READ_ONCE(priv->running) && !pci_channel_offline(priv->pdev) &&
	    !test_and_set_bit(0, &priv->rx_recovery))
		ieee80211_restart_hw(priv->hw);
}

static void rtl92fe_tx_reclaim_ring(struct rtl92fe_priv *priv, u8 qid)
{
	struct rtl92fe_tx_ring *ring = &priv->txq[qid];
	struct {
		struct sk_buff *skb;
		dma_addr_t dma;
	} batch[16];
	unsigned long flags;
	bool wake = false;
	int round;

	if (unlikely(!rtl92fe_io_active(priv)))
		return;

	for (round = 0; round < DIV_ROUND_UP(RTL92FE_TX_RING_SIZE, 16); round++) {
		u32 raw_rwptr;
		u16 hw_idx, pending, adv;
		int count = 0, i;

		spin_lock_irqsave(&ring->lock, flags);
		if (!rtl92fe_io_active(priv)) {
			spin_unlock_irqrestore(&ring->lock, flags);
			return;
		}
		raw_rwptr = rtl_r32(priv, ring->reg_rwptr);
		if (raw_rwptr == 0xffffffffu) {
			spin_unlock_irqrestore(&ring->lock, flags);
			return;
		}
		hw_idx = (raw_rwptr >> 16) & 0xfffu;
		if (hw_idx >= RTL92FE_TX_RING_SIZE) {
			priv->tx_bd_err_cnt++;
			spin_unlock_irqrestore(&ring->lock, flags);
			dev_warn_ratelimited(&priv->pdev->dev,
					     "TX q%u invalid HW idx %u (raw=0x%08x)\n",
					     qid, hw_idx, raw_rwptr);
			rtl92fe_request_rx_recovery(priv);
			return;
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
			return;
		}

		/*
		 * Detach up to 16 completions and advance ring->hw_idx atomically
		 * under ring->lock, then re-sample raw_rwptr next round so no
		 * stale snapshot survives across lock release.
		 */
		while (ring->hw_idx != hw_idx && count < ARRAY_SIZE(batch)) {
			u16 idx = ring->hw_idx;

			batch[count].skb = ring->skb[idx];
			batch[count].dma = ring->skb_dma[idx];
			ring->skb[idx] = NULL;
			ring->skb_dma[idx] = 0;
			ring->hw_idx = (idx + 1u) % RTL92FE_TX_RING_SIZE;
			count++;
			wake = true;
		}
		if (count)
			ring->last_progress_jiffies = jiffies;
		spin_unlock_irqrestore(&ring->lock, flags);

		if (!count)
			break;

		for (i = 0; i < count; i++) {
			struct sk_buff *skb = batch[i].skb;

			if (!skb)
				continue;

			dma_unmap_single(&priv->pdev->dev, batch[i].dma,
					 skb->len, DMA_TO_DEVICE);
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

		if (count < ARRAY_SIZE(batch))
			break;
	}

	if (wake && qid >= RTL92FE_Q_VO && qid <= RTL92FE_Q_BK) {
		spin_lock_irqsave(&ring->lock, flags);
		if (rtl92fe_io_active(priv) && rtl92fe_txq_free_slots(ring) >= 8)
			ieee80211_wake_queue(priv->hw, qid - RTL92FE_Q_VO);
		spin_unlock_irqrestore(&ring->lock, flags);
	}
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

	if (phy_len >= 8 && phy_info) {
		u8 page = phy_info[0] & 0x0fu;

		if (page == 0) {
			rxs->signal = (s8)(phy_info[1] & 0x7fu) - 110;
		} else if (page == 1) {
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
		} else {
			rxs->flag |= RX_FLAG_NO_SIGNAL_VAL;
		}
	} else {
		rxs->flag |= RX_FLAG_NO_SIGNAL_VAL;
	}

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

static void rtl92fe_rx_slot_first(struct rtl92fe_priv *priv,
				  struct rtl92fe_rx_ring *rxq, u16 cur,
				  struct sk_buff *skb, bool ls)
{
	struct device *dev = &priv->pdev->dev;
	const __le32 *rxd = (const __le32 *)skb->data;
	u32 d0 = le32_to_cpu(rxd[0]);
	u32 d2 = le32_to_cpu(rxd[2]);
	u32 d3 = le32_to_cpu(rxd[3]);
	u16 pkt_len = d0 & 0x3fffu;
	u16 drv_info_sz = (u16)(((d0 >> 16) & 0xfu) * 8u);
	u16 shift = (u16)((d0 >> 24) & 0x3u);
	u32 hdr_off = RTL92FE_RXDESC_SIZE + drv_info_sz + shift;
	u8 crc32 = !!(d0 & BIT(14));
	u8 physt = !!(d0 & BIT(26));
	bool c2h_pkt = !!(d2 & BIT(28));
	u8 rx_rate = d3 & 0x7fu;
	u8 rx_ch = READ_ONCE(priv->cur_rx_ch);
	u8 phy_info[16] = { 0 };
	u8 phy_len = (physt && drv_info_sz >= 8) ?
		     (u8)min_t(u16, drv_info_sz, sizeof(phy_info)) : 0;

	if (rxq->frag_skb) {
		dev_kfree_skb_any(rxq->frag_skb);
		rxq->frag_skb = NULL;
		priv->rx_drop_cnt++;
	}

	if (c2h_pkt) {
		priv->rx_c2h_cnt++;
		rxq->frag_c2h = !ls;
		goto resync;
	}

	if ((crc32 && !(READ_ONCE(priv->filter_flags) & FIF_FCSFAIL)) ||
	    rx_rate > HW_RATE_MCS15 ||
	    pkt_len < 14 || pkt_len > 8192 || hdr_off >= RTL92FE_RX_BUF_SIZE) {
		priv->rx_drop_cnt++;
		rxq->frag_c2h = false;
		goto resync;
	}

	if (phy_len)
		memcpy(phy_info, skb->data + RTL92FE_RXDESC_SIZE, phy_len);

	if (ls && hdr_off + pkt_len <= RTL92FE_RX_BUF_SIZE) {
		struct sk_buff *new_skb = dev_alloc_skb(RTL92FE_RX_BUF_SIZE);
		dma_addr_t new_dma = 0;

		if (new_skb) {
			new_dma = dma_map_single(dev, new_skb->data,
						 RTL92FE_RX_BUF_SIZE,
						 DMA_FROM_DEVICE);
			if (dma_mapping_error(dev, new_dma)) {
				dev_kfree_skb_any(new_skb);
				new_skb = NULL;
			}
		}
		if (!new_skb) {
			priv->rx_drop_cnt++;
			goto resync;
		}
		dma_unmap_single(dev, rxq->skb_dma[cur],
				 RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
		rxq->skb[cur] = new_skb;
		rxq->skb_dma[cur] = new_dma;
		rxq->bd[cur].dword1 = cpu_to_le32((u32)new_dma);

		skb_reserve(skb, hdr_off);
		skb_put(skb, pkt_len);
		rtl92fe_deliver_rx_skb(priv, skb, rx_rate, crc32, phy_len, phy_info, rx_ch);
		return;
	}

	if (!ls) {
		u32 seg_len = min_t(u32, pkt_len, RTL92FE_RX_BUF_SIZE - hdr_off);
		struct sk_buff *fskb = dev_alloc_skb(pkt_len);

		rxq->frag_c2h = false;
		if (fskb) {
			skb_put_data(fskb, skb->data + hdr_off, seg_len);
			rxq->frag_skb = fskb;
			rxq->frag_target_len = pkt_len;
			rxq->frag_rx_rate = rx_rate;
			rxq->frag_ch = rx_ch ? rx_ch : 6;
			rxq->frag_crc32 = !!crc32;
			rxq->frag_phy_len = phy_len;
			if (phy_len)
				memcpy(rxq->frag_phy_info, phy_info, phy_len);
		} else {
			priv->rx_drop_cnt++;
		}
		goto resync;
	}

	priv->rx_drop_cnt++;
resync:
	dma_sync_single_for_device(dev, rxq->skb_dma[cur],
				   RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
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

static int rtl92fe_rx_process(struct rtl92fe_priv *priv, int budget,
			      bool discard)
{
	struct rtl92fe_rx_ring *rxq = &priv->rxq;
	struct device *dev = &priv->pdev->dev;
	int done = 0;
	u16 raw_hw, hw_idx;

	if (!rtl92fe_io_active(priv))
		return 0;

	raw_hw = rtl_r16(priv, REG_RXQ_RXBD_IDX + 2);
	if (raw_hw == 0xffffu) {
		priv->rx_err_cnt++;
		rtl92fe_request_rx_recovery(priv);
		return 0;
	}
	hw_idx = raw_hw & 0xfffu;
	if (hw_idx >= RTL92FE_RX_RING_SIZE) {
		priv->rx_err_cnt++;
		rtl92fe_request_rx_recovery(priv);
		dev_warn_ratelimited(dev, "invalid RX HW index %u (raw=0x%04x)\n",
				     hw_idx, raw_hw);
		return 0;
	}

	while (rxq->host_idx != hw_idx && done < budget) {
		u16 cur = rxq->host_idx;
		u32 dw0 = 0;
		u16 tag = 0;
		int poll;
		struct sk_buff *skb;
		bool fs, ls;

		if (unlikely(!rtl92fe_io_active(priv)))
			break;

		for (poll = 0; poll < 100; poll++) {
			dw0 = le32_to_cpu(READ_ONCE(rxq->bd[cur].dword0));
			tag = (u16)((dw0 >> 16) & 0xffffu);
			if (tag == rxq->rx_tag)
				break;
			udelay(1);
		}
		if (poll >= 100) {
			priv->rx_tag_mismatch++;
			priv->rx_err_cnt++;
			rtl92fe_request_rx_recovery(priv);
			dev_warn_ratelimited(dev,
					     "RX tag mismatch at slot=%u exp=0x%04x got=0x%04x\n",
					     cur, rxq->rx_tag, tag);
			break;
		}
		/* DMA writes the packet before publishing the matching tag. */
		dma_rmb();
		rxq->rx_tag = (rxq->rx_tag + 1u) & RTL92FE_RXTAG_MASK;

		skb = rxq->skb[cur];
		fs = !!(dw0 & BIT(15));
		ls = !!(dw0 & BIT(14));

		if (discard) {
			/* The CPU did not touch the RX buffer; just recycle its slot. */
			if (fs)
				priv->rx_drop_cnt++;
		} else if (skb && (unsigned long)skb->data >= PAGE_OFFSET &&
			   skb_tailroom(skb) >= RTL92FE_RX_BUF_SIZE) {
			dma_sync_single_for_cpu(dev, rxq->skb_dma[cur],
						RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
			if (fs)
				rtl92fe_rx_slot_first(priv, rxq, cur, skb, ls);
			else
				rtl92fe_rx_slot_cont(priv, rxq, cur, skb, ls);
		} else {
			if (rxq->frag_skb) {
				dev_kfree_skb_any(rxq->frag_skb);
				rxq->frag_skb = NULL;
			}
			rxq->frag_c2h = false;
			priv->rx_drop_cnt++;
			if (skb && (unsigned long)skb->data >= PAGE_OFFSET)
				dma_sync_single_for_device(dev, rxq->skb_dma[cur],
							   RTL92FE_RX_BUF_SIZE, DMA_FROM_DEVICE);
		}

		rxq->bd[cur].dword0 = cpu_to_le32((RTL92FE_RX_BUF_SIZE & 0x3fffu) |
						  (dw0 & 0xffff0000u));
		/* Publish recycled RXBD before advancing RXQ_RXBD_IDX. */
		wmb();

		rxq->host_idx = (cur + 1u) % RTL92FE_RX_RING_SIZE;
		rtl_w16(priv, REG_RXQ_RXBD_IDX, rxq->host_idx & 0xfffu);
		done++;
		if (rxq->host_idx == hw_idx) {
			raw_hw = rtl_r16(priv, REG_RXQ_RXBD_IDX + 2);
			if (raw_hw == 0xffffu) {
				priv->rx_err_cnt++;
				rtl92fe_request_rx_recovery(priv);
				break;
			}
			hw_idx = raw_hw & 0xfffu;
			if (hw_idx >= RTL92FE_RX_RING_SIZE) {
				priv->rx_err_cnt++;
				rtl92fe_request_rx_recovery(priv);
				dev_warn_ratelimited(dev, "invalid RX HW index %u (raw=0x%04x)\n",
						     hw_idx, raw_hw);
				break;
			}
		}
	}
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

int rtl92fe_napi_poll(struct napi_struct *napi, int budget)
{
	struct rtl92fe_priv *priv = container_of(napi, struct rtl92fe_priv, napi);
	int q, work_done;
	u32 epoch;

	if (unlikely(!rtl92fe_io_active(priv) || smp_load_acquire(&priv->retuning))) {
		if (budget)
			napi_complete_done(napi, 0);
		return 0;
	}

	epoch = READ_ONCE(priv->irq_epoch);
	for (q = 0; q < RTL92FE_NUM_TXQ; q++)
		rtl92fe_tx_reclaim_ring(priv, q);

	if (!budget)
		return 0;

	work_done = rtl92fe_rx_process(priv, budget, false);
	if (work_done < budget && napi_complete_done(napi, work_done)) {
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
	return work_done;
}

irqreturn_t rtl92fe_irq_handler(int irq, void *dev_id)
{
	struct rtl92fe_priv *priv = dev_id;
	unsigned long flags;
	u32 hisr0, mask;
	bool sched_napi = false;

	if (unlikely(!rtl92fe_io_active(priv)))
		return IRQ_NONE;

	spin_lock_irqsave(&priv->himr_lock, flags);
	if (priv->irq_masked || READ_ONCE(priv->retuning) ||
	    !rtl92fe_io_active(priv)) {
		spin_unlock_irqrestore(&priv->himr_lock, flags);
		return IRQ_NONE;
	}
	mask = priv->himr0;
	hisr0 = rtl_r32(priv, REG_HISR0);
	if (!hisr0 || hisr0 == 0xffffffffu || !(hisr0 & mask)) {
		spin_unlock_irqrestore(&priv->himr_lock, flags);
		return IRQ_NONE;
	}

	priv->irq_cnt++;
	if (hisr0 & BIT_ROK_MSK)
		priv->rx_ok_cnt++;
	if (hisr0 & BIT_RDU_MSK)
		priv->rx_rdu_cnt++;
	if (hisr0 & BIT_TXBCN0OK_MSK)
		priv->tx_bcn_ok_cnt++;
	if (hisr0 & BIT_TXBCN0ERR_MSK)
		priv->tx_bcn_err_cnt++;

	rtl_w32(priv, REG_HISR0, hisr0 & mask);

	if (hisr0 & (BIT_ROK_MSK | BIT_RDU_MSK |
		     BIT_VODOK_MSK | BIT_VIDOK_MSK | BIT_BEDOK_MSK |
		     BIT_BKDOK_MSK | BIT_MGTDOK_MSK | BIT_HIGHDOK_MSK)) {
		priv->irq_masked = true;
		priv->irq_epoch++;
		rtl_w32(priv, REG_HIMR0, 0);
		sched_napi = true;
	}
	spin_unlock_irqrestore(&priv->himr_lock, flags);

	if (sched_napi)
		napi_schedule(&priv->napi);
	if ((hisr0 & mask) & (BIT_TXBCN0OK_MSK | BIT_TXBCN0ERR_MSK)) {
		spin_lock(&priv->bcn_lock);
		if (rtl92fe_io_active(priv) && priv->bcn_enabled && priv->bcn_vif)
			schedule_work(&priv->bcn_work);
		spin_unlock(&priv->bcn_lock);
	}

	return IRQ_HANDLED;
}
