// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native mac80211 PCIe driver for Realtek RTL8812FR (10ec:f812, 5 GHz 2T2R).
 * Hardware sequences derived from Realtek GP3000 GPLv2 HALMAC/PHYDM sources
 * and verified on HG323DAC v4.1 silicon (M2 FW load, M3.4 RX, M4h MGQ TX).
 */
#include <linux/atomic.h>
#include <linux/bitmap.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/etherdevice.h>
#include <linux/firmware.h>
#include <linux/ieee80211.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/of_net.h>
#include <linux/pci.h>
#include <linux/prefetch.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>
#include <net/mac80211.h>

#include "rtl8812fe_debugfs.h"
#include "rtl8812fe_h2c.h"
#include "rtl8812fe_hw.h"
#include "rtl8812fe_proto.h"
#include "rtl8812fe_rx.h"
#include "rtl8812fe_tables.h"
#include "rtl8812fe_txpage.h"

#define DRV_NAME			"rtl8812fe"
#define RTL8812FE_FW_NAME		"rtlwifi/rtl8812Ffw.bin"
#define RTL8812FE_CAL_NAME		"rtlwifi/hg323-8812fe-cal.bin"

/* Core SYS / Power / IRQ / MAC registers */
#define R_SYS_FUNC_EN			0x0002U
#define R_RF_CTRL			0x001fU
#define R_MCUFW_CTRL			0x0080U
#define R_HIMR0				0x00b0U
#define R_HISR0				0x00b4U
#define R_HIMR1				0x00b8U
#define R_HISR1				0x00bcU
#define R_SYS_CFG1			0x00f0U
#define R_CR				0x0100U
#define R_MSR				0x0102U
#define R_TXDMA_PQ_MAP			0x010cU
#define R_RXFF_BNDY			0x011cU
#define R_FIFO_HEAD			0x0204U
#define R_AUTO_LLT_V1			0x0208U
#define R_RQPN_CTRL_2			0x022cU
#define R_FIFOPAGE_INFO_1		0x0230U
#define R_FIFOPAGE_INFO_2		0x0234U
#define R_FIFOPAGE_INFO_3		0x0238U
#define R_FIFOPAGE_INFO_4		0x023cU
#define R_FIFOPAGE_INFO_5		0x0240U
#define R_PCIE_CTRL			0x0300U
#define R_INT_MIG			0x0304U
#define R_BCNQ_TXBD_DESA		0x0308U
#define R_MGQ_TXBD_DESA			0x0310U
#define R_VOQ_TXBD_DESA			0x0318U
#define R_VIQ_TXBD_DESA			0x0320U
#define R_BEQ_TXBD_DESA			0x0328U
#define R_BKQ_TXBD_DESA			0x0330U
#define R_RXQ_RXBD_DESA			0x0338U
#define R_HI0Q_TXBD_DESA		0x0340U
#define R_MGQ_TXBD_NUM			0x0380U
#define R_RX_RXBD_NUM			0x0382U
#define R_BCNQ_DB			0x0383U
#define R_VOQ_TXBD_NUM			0x0384U
#define R_VIQ_TXBD_NUM			0x0386U
#define R_BEQ_TXBD_NUM			0x0388U
#define R_BKQ_TXBD_NUM			0x038aU
#define R_HI0Q_TXBD_NUM			0x038cU
#define R_VOQ_TXBD_IDX			0x03a0U
#define R_VIQ_TXBD_IDX			0x03a4U
#define R_BEQ_TXBD_IDX			0x03a8U
#define R_BKQ_TXBD_IDX			0x03acU
#define R_MGQ_TXBD_IDX			0x03b0U
#define R_RXQ_RXBD_IDX			0x03b4U
#define R_HI0Q_TXBD_IDX			0x03b8U
#define R_PCIE_CTRL2			0x03dbU
#define R_FWHW_TXQ_CTRL			0x0420U
#define R_BCNQ_BDNY_V1			0x0424U
#define R_SPEC_SIFS			0x0428U
#define R_RETRY_LIMIT			0x042aU
#define R_RRSR				0x0440U
#define R_CCK_CHECK			0x0454U
#define R_BCNQ1_BDNY_V1			0x0456U
#define R_AMPDU_MAX_LENGTH		0x0458U
#define R_MAX_AGGR_NUM			0x04caU
#define R_DATA_SC			0x0483U
#define R_EDCA_VO			0x0500U
#define R_EDCA_VI			0x0504U
#define R_EDCA_BE			0x0508U
#define R_EDCA_BK			0x050cU
#define R_BCNTCFG			0x0510U
#define R_PIFS				0x0512U
#define R_SIFS				0x0514U
#define R_NAV_CFG			0x0518U
#define R_SLOT				0x051bU
#define R_EIFS				0x051cU
#define R_RXTSF_OFFSET			0x051eU
#define R_TXPAUSE			0x0522U
#define R_TBTT_PROHIBIT			0x0540U
#define R_BCN_CTRL			0x0550U
#define R_BCN_CTRL_CLINT0		0x0551U
#define R_DUAL_TSF_RST			0x0553U
#define R_MBSSID_BCN_SPACE		0x0554U
#define R_DRVERLYINT			0x0558U
#define R_BCNDMATIM			0x0559U
#define R_ATIMWND			0x055aU
#define R_BCN_MAX_ERR			0x055dU
#define R_TSFTR				0x0560U
#define R_HIQ_NO_LMT_EN			0x05a7U
#define R_TIMER0_SRC_SEL		0x05b4U
#define R_TCR				0x0604U
#define R_RCR				0x0608U
#define R_MACID				0x0610U
#define R_BSSID				0x0618U
#define R_MAR				0x0620U
#define R_RESP_SIFS_CCK			0x063cU
#define R_RESP_SIFS_OFDM		0x063eU
#define R_ACKTO				0x0640U
#define R_RX_DRVINFO_SZ			0x060fU
#define R_WMAC_TRXPTCL_CTL		0x0668U
#define R_BBPSF_CTRL_2			0x066aU
#define R_SECCFG			0x0680U
#define R_RXFLTMAP0			0x06a0U
#define R_RXFLTMAP1			0x06a2U
#define R_RXFLTMAP2			0x06a4U
#define R_MACID1			0x0700U
#define R_BSSID1			0x0708U
#define R_RF_PI_A			0x1808U
#define R_RF_PI_B			0x4108U
#define R_RF_DIR_A			0x3c00U
#define R_RF_DIR_B			0x4c00U

/* Bits */
#define B_ROK				BIT(0)
#define B_RDU				BIT(1)
#define B_VODOK				BIT(2)
#define B_VIDOK				BIT(3)
#define B_BEDOK				BIT(4)
#define B_BKDOK				BIT(5)
#define B_MGTDOK			BIT(6)
#define B_HIGHDOK			BIT(7)
#define B_BCNDMAINT0			BIT(20)
#define B_TXBCN0OK			BIT(25)
#define B_TXBCN0ERR			BIT(26)
#define B_ENSWBCN			BIT(0) /* byte 0x0101 */
#define B_STOP_BCNQ			BIT(14)
#define B_RXTAG_MODE			BIT(15)
#define B_PCIE_RST_PTR			BIT(20)
#define B_PCIE_MAX_TXDMA_SH		24U
#define B_PCIE_MAX_RXDMA_SH		28U
#define B_BCNQ_DB			0x10U
#define B_BCNQ_4SEG_SHIFT		13U
#define B_TXQ_WR_FREE_TAIL		0x10U /* byte 0x0422 */
#define B_TXQ_REAL_BCN			0x40U /* byte 0x0422 */
#define B_EN_TXBCN_RPT_P0		BIT(5)
#define B_EN_BCN_FUNC			BIT(3)
#define B_DIS_TSF_UDT			BIT(4)
#define B_DIS_RX_BSSID_FIT		BIT(6)
#define B_EN_BCN_PKT_REL		BIT(6) /* R_CCK_CHECK (0x0454) */
#define B_RCR_ACCEPT_BASE		(BIT(28) | BIT(14) | BIT(13) | BIT(11) | BIT(3) | BIT(2) | BIT(1))

/* HALMAC 8812F FIFO layout (256 KiB TX / 24 KiB RX) */
#define R8812F_RSVD_BNDY		0x07b0U
#define R8812F_PG_HQ			16U
#define R8812F_PG_LQ			64U
#define R8812F_PG_NQ			16U
#define R8812F_PG_EXQ			16U
#define R8812F_PG_GAP			1U
#define R8812F_PG_PUBQ			(R8812F_RSVD_BNDY - (R8812F_PG_HQ + \
					 R8812F_PG_LQ + R8812F_PG_NQ + R8812F_PG_EXQ + R8812F_PG_GAP))
#define R8812F_RXFF_BNDY		(24576U - 256U - 1U)

/* Rings & buffers */
#define R8812F_NUM_TXQ			6U
#define R8812F_TX_RING_SZ		128U
#define R8812F_TX_STOP_THRESH		4U
#define R8812F_TX_WAKE_THRESH		16U
#define R8812F_NAPI_BUDGET		64
#define R8812F_RX_REPLENISH_BATCH	8U
#define R8812F_TX_RECLAIM_BATCH		8
#define R8812F_RX_BUF_SZ		3072U
#define R8812F_TXDESC_SZ		48U
#define R8812F_MAX_BCN_LEN		512U
#define R8812F_MAX_VIFS			2U
#define R8812F_QSEL_BCN			0x10U
#define R8812F_QSEL_HIGH		0x11U
#define R8812F_QSEL_MGT			0x12U
#define R8812F_DW2_AGG_EN		BIT(12)
#define R8812F_DW2_AMPDU_DENSITY_SH	20U
#define R8812F_DW3_MAX_AGG_SH		17U
#define R8812F_DW4_DATA_FB_MASK		(0x1fU << 8)
#define R8812F_DW4_RTS_FB_MASK		(0x0fU << 13)
#define R8812F_DW4_DATA_FB_MAX		(0x1fU << 8)
#define R8812F_DW4_RTS_FB_MAX		(0x0fU << 13)
#define R8812F_H2C_POLL_MAX		50U
#define R8812F_H2C_POLL_US		10U
#define R8812F_RSSI_PERIOD_MS		2000U
#define R8812F_TX_STALL_TIMEOUT_MS	2000U
#define R8812F_TX_WD_PERIOD_MS		1000U
#define R8812F_TX_STALL_MAX_RECOVERIES	5U
#define R8812F_PWR_GATED16		0xeaeaU
#define R8812F_PWR_GATED32		0xeaeaeaeaU
/* Proven Jaguar3 IGI register (phydm_igi_toggle_8812f / rtl8812fe_tables.h). */
#define R_IGI_JAGUAR3			0x1d70U
#define M_IGI_PATH_A			0x7fU
#define M_IGI_PATH_B			0x7f00U
#define R8812F_IGI_MIN			0x1cU
#define R8812F_IGI_MAX			0x5eU

static int vht_max_mcs = -1;
module_param(vht_max_mcs, int, 0644);
MODULE_PARM_DESC(vht_max_mcs, "Cap TX VHT MCS index (-1=unchanged, 0..9=max MCS)");

static bool h2c_ra_enable;
module_param(h2c_ra_enable, bool, 0644);
MODULE_PARM_DESC(h2c_ra_enable,
		 "Send H2C MACID_CFG/RSSI on STA assoc (default 0, bench only)");

static bool data_use_hw_ra;
module_param(data_use_hw_ra, bool, 0644);
MODULE_PARM_DESC(data_use_hw_ra,
		 "Bench only: clear TXDESC USERATE on unicast data (needs h2c_ra_enable=1)");

static int data_vht_seed_mcs;
module_param(data_vht_seed_mcs, int, 0644);
MODULE_PARM_DESC(data_vht_seed_mcs,
		 "Initial VHT MCS seed (0=off, 1..9=max MCS) when mac80211 submits VHT MCS 0");

static int igi = -1;
module_param(igi, int, 0644);
MODULE_PARM_DESC(igi,
		 "Jaguar3 BB 0x1d70 IGI override (-1=table 0x20, 0x1c..0x5e clamped)");

static unsigned int int_mig = 0x00160000U;
module_param(int_mig, uint, 0644);
MODULE_PARM_DESC(int_mig,
		 "REG_INT_MIG (0x0304) interrupt moderation value applied on start");

enum r8812f_qid {
	Q_MGNT = 0,
	Q_VO = 1,
	Q_VI = 2,
	Q_BE = 3,
	Q_BK = 4,
	Q_HI0 = 5,
};

struct r8812f_tx_ring {
	struct rtl8812fe_txbd *bd;
	dma_addr_t bd_dma;
	struct rtl8812fe_txdesc *desc;
	dma_addr_t desc_dma;
	struct sk_buff *skb[R8812F_TX_RING_SZ];
	dma_addr_t skb_dma[R8812F_TX_RING_SZ];
	u16 reg_idx;
	u16 host_idx;
	u16 hw_idx;
	u16 last_raw_hw_idx;
	bool last_hw_idx_invalid;
	unsigned long last_progress_jiffies;
	unsigned long invalid_hw_idx_cnt;
	spinlock_t lock;
};

struct r8812f_rx_ring {
	struct rtl8812fe_rxbd *bd;
	dma_addr_t bd_dma;
	struct sk_buff *skb[RTL8812FE_RX_RING_SIZE];
	dma_addr_t skb_dma[RTL8812FE_RX_RING_SIZE];
	u16 host_idx;
};

struct r8812f_vif {
	struct ieee80211_vif *vif;
	u8 port;
	bool active;
	bool bcn_en;
	u8 bssid[ETH_ALEN];
};

struct r8812f_sta {
	u8 macid;
	bool valid;
	bool ra_cfg_sent;
	u16 ampdu_tid_mask;
	u8 ampdu_max_agg[8];
};

struct r8812f_priv {
	struct pci_dev *pdev;
	struct ieee80211_hw *hw;
	void __iomem *mmio;
	struct rtl8812fe_hal hal;
	struct rtl8812fe_hw hw_sm;
	struct rtl8812fe_txpage txpage;
	struct rtl8812fe_cal cal;
	bool cal_loaded;
	bool fw_ready;
	bool started;
	bool stopping;
	bool napi_enabled;
	bool dma_quarantined;
	bool irq_registered;
	bool master_set;
	u8 mac_addr[ETH_ALEN];
	u8 cur_ch;
	u8 cur_pri_ch;
	enum nl80211_chan_width cur_bw;
	u8 cur_pri;
	u8 cur_pri40;
	u32 himr0;
	u32 rcr;
	struct mutex conf_lock;
	spinlock_t himr_lock;
	spinlock_t bcn_lock;
	spinlock_t h2c_lock;
	u8 h2c_box_idx;
	DECLARE_BITMAP(macid_map, RTL8812FE_H2C_MAX_MACID + 1U);
	DECLARE_BITMAP(assoc_map, RTL8812FE_H2C_MAX_MACID + 1U);
	struct net_device *napi_dev;
	struct napi_struct napi;
	struct work_struct bcn_work;
	struct delayed_work rssi_work;
	struct delayed_work tx_wd_work;
	struct r8812f_vif *vifs[R8812F_MAX_VIFS];
	struct ieee80211_vif *bcn_vif;
	bool bcn_enabled;
	bool bcn_hw_init;
	u16 bcn_int;
	u16 bcn_space_hw;
	u16 bcn_seq;
	struct rtl8812fe_txbd *bcn_bd;
	dma_addr_t bcn_bd_dma;
	u8 *bcn_buf;
	dma_addr_t bcn_buf_dma;
	struct r8812f_tx_ring txq[R8812F_NUM_TXQ];
	struct r8812f_rx_ring rx;
	unsigned long rx_ok_cnt;
	unsigned long rx_err_cnt;
	unsigned long rx_rdu_cnt;
	atomic_long_t tx_ok_cnt;
	unsigned long tx_drop_full_cnt;
	unsigned long tx_q_stop_cnt;
	unsigned long tx_stall_cnt;
	unsigned long tx_recovery_cnt;
	unsigned int tx_stall_consec;
	unsigned long napi_polls_cnt;
	unsigned long ampdu_tx_ok_cnt;
	unsigned long ampdu_active_cnt;
	unsigned long bcn_ok_cnt;
	unsigned long bcn_err_cnt;
	unsigned long h2c_tx_ok_cnt;
	unsigned long h2c_tx_err_cnt;
	unsigned long h2c_rssi_ok_cnt;
	atomic_long_t data_hw_ra_cnt;
	atomic_long_t data_seeded_cnt;
	u32 last_bcn_dw4;
	u32 last_bcn_dw5;
	u32 last_mgmt_dw4;
	u32 last_mgmt_dw5;
	u32 last_data_dw4;
	u32 last_data_dw5;
	s8 last_rx_rssi;
	u8 last_rx_rate;
	u8 last_rx_bw;
	struct ieee80211_channel channels[9];
	struct ieee80211_rate rates[8];
	struct ieee80211_supported_band band_5ghz;
	struct rtl8812fe_debugfs dbg;
};

static const u16 txq_desa[R8812F_NUM_TXQ] = {
	R_MGQ_TXBD_DESA, R_VOQ_TXBD_DESA, R_VIQ_TXBD_DESA,
	R_BEQ_TXBD_DESA, R_BKQ_TXBD_DESA, R_HI0Q_TXBD_DESA,
};
static const u16 txq_num[R8812F_NUM_TXQ] = {
	R_MGQ_TXBD_NUM, R_VOQ_TXBD_NUM, R_VIQ_TXBD_NUM,
	R_BEQ_TXBD_NUM, R_BKQ_TXBD_NUM, R_HI0Q_TXBD_NUM,
};
static const u16 txq_idx[R8812F_NUM_TXQ] = {
	R_MGQ_TXBD_IDX, R_VOQ_TXBD_IDX, R_VIQ_TXBD_IDX,
	R_BEQ_TXBD_IDX, R_BKQ_TXBD_IDX, R_HI0Q_TXBD_IDX,
};

#define CH5G(_freq, _ch) { \
	.band = NL80211_BAND_5GHZ, \
	.center_freq = (_freq), \
	.hw_value = (_ch), \
	.max_power = 20, \
}

static const struct ieee80211_channel r8812f_5g_channels[] = {
	CH5G(5180, 36), CH5G(5200, 40), CH5G(5220, 44), CH5G(5240, 48),
	CH5G(5745, 149), CH5G(5765, 153), CH5G(5785, 157),
	CH5G(5805, 161), CH5G(5825, 165),
};

static const struct ieee80211_rate r8812f_5g_rates[] = {
	{ .bitrate = 60,  .hw_value = 4 },
	{ .bitrate = 90,  .hw_value = 5 },
	{ .bitrate = 120, .hw_value = 6 },
	{ .bitrate = 180, .hw_value = 7 },
	{ .bitrate = 240, .hw_value = 8 },
	{ .bitrate = 360, .hw_value = 9 },
	{ .bitrate = 480, .hw_value = 10 },
	{ .bitrate = 540, .hw_value = 11 },
};

static const struct ieee80211_iface_limit r8812f_limits[] = {
	{ .max = 1, .types = BIT(NL80211_IFTYPE_STATION) },
	{ .max = 1, .types = BIT(NL80211_IFTYPE_AP) },
};

static const struct ieee80211_iface_combination r8812f_combs[] = {
	{ .limits = r8812f_limits, .n_limits = ARRAY_SIZE(r8812f_limits),
	  .max_interfaces = 2, .num_different_channels = 1,
	  .beacon_int_infra_match = true },
};

static bool reg_ok(u16 reg, u32 width)
{
	return reg <= RTL8812FE_BAR_SIZE - width;
}

static u8 hal_r8(void *ctx, u16 r)
{
	struct r8812f_priv *p = ctx;

	return reg_ok(r, 1) ? ioread8(p->mmio + r) : 0xffU;
}

static void hal_w8(void *ctx, u16 r, u8 v)
{
	struct r8812f_priv *p = ctx;

	if (reg_ok(r, 1))
		iowrite8(v, p->mmio + r);
}

static u16 hal_r16(void *ctx, u16 r)
{
	struct r8812f_priv *p = ctx;

	return reg_ok(r, 2) ? ioread16(p->mmio + r) : 0xffffU;
}

static void hal_w16(void *ctx, u16 r, u16 v)
{
	struct r8812f_priv *p = ctx;

	if (reg_ok(r, 2))
		iowrite16(v, p->mmio + r);
}

static u32 hal_r32(void *ctx, u16 r)
{
	struct r8812f_priv *p = ctx;

	return reg_ok(r, 4) ? ioread32(p->mmio + r) : 0xffffffffU;
}

static void hal_w32(void *ctx, u16 r, u32 v)
{
	struct r8812f_priv *p = ctx;

	if (reg_ok(r, 4))
		iowrite32(v, p->mmio + r);
}

static void hal_ud(void *ctx, u32 us)
{
	(void)ctx;
	if (us >= 1000U)
		mdelay(us / 1000U);
	if (us % 1000U)
		udelay(us % 1000U);
}

static void bb_mask(struct r8812f_priv *p, u16 reg, u32 mask, u32 val)
{
	u32 orig = ioread32(p->mmio + reg);
	unsigned long sh = __ffs(mask);

	iowrite32((orig & ~mask) | ((val << sh) & mask), p->mmio + reg);
}

static void rf_write(struct r8812f_priv *p, int path, u32 addr, u32 val)
{
	u32 base = path == 0 ? R_RF_DIR_A : R_RF_DIR_B;
	u32 pi = path == 0 ? R_RF_PI_A : R_RF_PI_B;

	if (addr >= 0x100U) {
		udelay(50);
		return;
	}
	if (addr == 0x00U) {
		iowrite32(val & 0xfffffU, p->mmio + pi);
		udelay(1);
		return;
	}
	if (addr == 0x18U) {
		bb_mask(p, 0x1cU, 0xc0000000U, 3U);
		bb_mask(p, 0xecU, 0xc0000000U, 3U);
	}
	iowrite32(val & 0xfffffU, p->mmio + base + (addr << 2));
	udelay(1);
	if (addr == 0x18U) {
		bb_mask(p, 0x1cU, 0xc0000000U, 2U);
		bb_mask(p, 0xecU, 0xc0000000U, 2U);
	}
}

static u32 rf_read(struct r8812f_priv *p, int path, u32 addr)
{
	u32 base = path == 0 ? R_RF_DIR_A : R_RF_DIR_B;

	return ioread32(p->mmio + base + ((addr & 0xffU) << 2)) & 0xfffffU;
}

static void rf_write_both_mask(struct r8812f_priv *p, u32 reg, u32 mask, u32 val)
{
	int path;

	for (path = 0; path < 2; path++) {
		u32 cur = rf_read(p, path, reg);
		unsigned long sh = __ffs(mask);

		rf_write(p, path, reg, (cur & ~mask) | ((val << sh) & mask));
	}
}

static void bb_reset(struct r8812f_priv *p)
{
	u16 reg = (ioread32(p->mmio + 0x1d08U) & 1U) ? 0x1d0cU : 0x0000U;

	bb_mask(p, reg, BIT(16), 1U);
	bb_mask(p, reg, BIT(16), 0U);
	bb_mask(p, reg, BIT(16), 1U);
}

static void write_igi(struct r8812f_priv *p, u32 igi_val)
{
	u32 val = clamp_t(u32, igi_val, R8812F_IGI_MIN, R8812F_IGI_MAX);

	bb_mask(p, R_IGI_JAGUAR3, M_IGI_PATH_A, val);
	bb_mask(p, R_IGI_JAGUAR3, M_IGI_PATH_B, val);
}

static void igi_toggle(struct r8812f_priv *p)
{
	u32 cur = ioread32(p->mmio + R_IGI_JAGUAR3) & M_IGI_PATH_A;
	u32 alt = cur >= 2U ? cur - 2U : cur + 2U;

	/* phydm_igi_toggle_8812f(): toggle both paths A [6:0] and B [14:8]. */
	bb_mask(p, R_IGI_JAGUAR3, M_IGI_PATH_A, alt);
	bb_mask(p, R_IGI_JAGUAR3, M_IGI_PATH_B, alt);
	bb_mask(p, R_IGI_JAGUAR3, M_IGI_PATH_A, cur);
	bb_mask(p, R_IGI_JAGUAR3, M_IGI_PATH_B, cur);
}

static void apply_rf_bw_rxbb(struct r8812f_priv *p, u32 val_3f)
{
	int path;

	for (path = 0; path < 2; path++) {
		rf_write_both_mask(p, 0xeeU, 0x4U, 1U);
		rf_write(p, path, 0x33U, (rf_read(p, path, 0x33U) & ~0x1fU) | 0x12U);
		rf_write(p, path, 0x3fU, val_3f);
		rf_write_both_mask(p, 0xeeU, 0x4U, 0U);
	}
}

static void set_txagc_for_ch(struct r8812f_priv *p, u8 center_ch, u8 pri_ch)
{
	u8 pa = 0x20U, pb = 0x20U;

	if (p->cal_loaded) {
		if (!rtl8812fe_cal_power(&p->cal, 0, center_ch, &pa))
			(void)rtl8812fe_cal_power(&p->cal, 0, pri_ch, &pa);
		if (!rtl8812fe_cal_power(&p->cal, 1, center_ch, &pb))
			(void)rtl8812fe_cal_power(&p->cal, 1, pri_ch, &pb);
	}
	bb_mask(p, 0x1c90U, BIT(15), 0U);
	bb_mask(p, 0x18e8U, 0x0001fc00U, pa & 0x7fU);
	bb_mask(p, 0x41e8U, 0x0001fc00U, pb & 0x7fU);
}

static void set_agc_and_sco(struct r8812f_priv *p, u8 center_ch)
{
	u32 agc_idx, sco_fc;

	/* phydm_agc_tab_sel_8812f(): 1=UNII-1/2A, 2=UNII-2C, 3=UNII-3. */
	if (center_ch <= 64U)
		agc_idx = 1U;
	else if (center_ch <= 144U)
		agc_idx = 2U;
	else
		agc_idx = 3U;
	bb_mask(p, 0x18acU, 0x1f0U, agc_idx);
	bb_mask(p, 0x41acU, 0x1f0U, agc_idx);

	/* phydm_sco_trk_fc_setting_8812f() for 5 GHz center channels. */
	if (center_ch <= 51U)
		sco_fc = 0x494U;
	else if (center_ch <= 55U)
		sco_fc = 0x493U;
	else if (center_ch <= 111U)
		sco_fc = 0x453U;
	else if (center_ch <= 119U)
		sco_fc = 0x452U;
	else if (center_ch <= 172U)
		sco_fc = 0x412U;
	else
		sco_fc = 0x411U;
	bb_mask(p, 0x0c30U, 0xfffU, sco_fc);
}

static void set_mac_bw_sc(const struct r8812f_priv *p, u8 pri20, u8 pri40,
			  enum nl80211_chan_width bw)
{
	u32 trxctl = ioread32(p->mmio + R_WMAC_TRXPTCL_CTL) & ~(BIT(7) | BIT(8));

	/* SwBWMode88XX_AC(): REG_WMAC_TRXPTCL_CTL[8:7] RFMOD + REG_DATA_SC (0x0483). */
	if (bw == NL80211_CHAN_WIDTH_80)
		trxctl |= BIT(8);
	else if (bw == NL80211_CHAN_WIDTH_40)
		trxctl |= BIT(7);
	iowrite32(trxctl, p->mmio + R_WMAC_TRXPTCL_CTL);
	iowrite8(rtl8812fe_tx_data_sc_byte(pri20, pri40), p->mmio + R_DATA_SC);
}

static void set_bw_bb_regs(struct r8812f_priv *p, u8 pri20,
			   enum nl80211_chan_width bw, u32 *rf18)
{
	/* config_phydm_switch_bandwidth_8812f(): 0x09b0[15:8] TX/RX pri ch. */
	if (bw == NL80211_CHAN_WIDTH_80) {
		bb_mask(p, 0x09b0U, 0x0fU, 0x0aU);
		bb_mask(p, 0x09b0U, 0xc0U, 0x00U);
		bb_mask(p, 0x09b0U, 0xff00U, (u32)pri20 | ((u32)pri20 << 4));
		*rf18 |= BIT(12);
		apply_rf_bw_rxbb(p, 0x08U);
		bb_mask(p, 0x0cbcU, BIT(21), 1U);
		bb_mask(p, 0x088cU, 0xf000U, 6U);
	} else if (bw == NL80211_CHAN_WIDTH_40) {
		bb_mask(p, 0x1a00U, BIT(4), pri20 == 1U ? 1U : 0U);
		bb_mask(p, 0x09b0U, 0x0fU, 0x05U);
		bb_mask(p, 0x09b0U, 0xc0U, 0x00U);
		bb_mask(p, 0x09b0U, 0xff00U, (u32)pri20 | ((u32)pri20 << 4));
		*rf18 |= BIT(13);
		apply_rf_bw_rxbb(p, 0x10U);
		bb_mask(p, 0x0cbcU, BIT(21), 1U);
		bb_mask(p, 0x088cU, 0xf000U, 1U);
	} else {
		bb_mask(p, 0x0810U, 0x3ff0U, 0x19bU);
		bb_mask(p, 0x09b0U, 0xffc0U, 0x00U);
		bb_mask(p, 0x09b4U, 0x00000700U, 6U);
		bb_mask(p, 0x09b4U, 0x00700000U, 6U);
		bb_mask(p, 0x09b0U, 0x0fU, 0x00U);
		*rf18 |= BIT(13) | BIT(12);
		apply_rf_bw_rxbb(p, 0x18U);
		bb_mask(p, 0x0cbcU, BIT(21), 0U);
		bb_mask(p, 0x088cU, 0xf000U, 1U);
	}
}

static void set_ch_bw(struct r8812f_priv *p, u8 center_ch, u8 pri_ch,
		      u8 pri20, u8 pri40, enum nl80211_chan_width bw)
{
	u32 rf18;

	set_agc_and_sco(p, center_ch);
	bb_mask(p, R_CCK_CHECK, BIT(7), 1U);
	bb_mask(p, 0x1c80U, 0x3f000000U, 0x22U);
	bb_mask(p, 0x0808U, 0x70U, 3U);

	rf18 = rf_read(p, 0, 0x18U);
	rf18 &= ~(0x703ffU | BIT(13) | BIT(12));
	rf18 |= (u32)center_ch | BIT(16) | BIT(8);
	if (center_ch > 144U)
		rf18 |= BIT(18);
	else if (center_ch >= 80U)
		rf18 |= BIT(17);

	set_mac_bw_sc(p, pri20, pri40, bw);
	set_bw_bb_regs(p, pri20, bw, &rf18);
	rf_write(p, 0, 0x18U, rf18);
	rf_write(p, 1, 0x18U, rf18);
	int igi_ovr = READ_ONCE(igi);

	set_txagc_for_ch(p, center_ch, pri_ch);
	if (igi_ovr >= 0)
		write_igi(p, (u32)igi_ovr);
	/* Match config_phydm_switch_bandwidth_8812f(): toggle IGI before BB reset. */
	igi_toggle(p);
	bb_reset(p);
	WRITE_ONCE(p->cur_pri_ch, pri_ch);
	WRITE_ONCE(p->cur_ch, center_ch);
	WRITE_ONCE(p->cur_bw, bw);
	WRITE_ONCE(p->cur_pri, pri20);
	WRITE_ONCE(p->cur_pri40, pri40);
}

static void load_bb_rf_tables(struct r8812f_priv *p)
{
	size_t i;
	u8 xcap = p->cal_loaded ? (p->cal.xcap[0] & 0x7fU) : 0x20U;

	iowrite8(ioread8(p->mmio + R_SYS_FUNC_EN) | 0x03U, p->mmio + R_SYS_FUNC_EN);
	iowrite8(ioread8(p->mmio + R_RF_CTRL) | 0x07U, p->mmio + R_RF_CTRL);
	iowrite32(ioread32(p->mmio + 0xecU) | 0x07000000U, p->mmio + 0xecU);
	udelay(100);
	for (i = 0; i < ARRAY_SIZE(m3_agc_tab); i++)
		iowrite32(m3_agc_tab[i].val, p->mmio + m3_agc_tab[i].reg);
	for (i = 0; i < ARRAY_SIZE(m3_phy_reg); i++)
		iowrite32(m3_phy_reg[i].val, p->mmio + m3_phy_reg[i].reg);
	for (i = 0; i < ARRAY_SIZE(m3_radioa); i++)
		rf_write(p, 0, m3_radioa[i].reg, m3_radioa[i].val);
	for (i = 0; i < ARRAY_SIZE(m3_radiob); i++)
		rf_write(p, 1, m3_radiob[i].reg, m3_radiob[i].val);

	bb_mask(p, 0x1040U, 0x00fffc00U, (u32)xcap | ((u32)xcap << 7));
	iowrite32(0x33312U, p->mmio + 0x1800U);
	iowrite32(0x33312U, p->mmio + 0x4100U);
	bb_mask(p, 0xcc0U, 0x7ffU, 0x400U);
	bb_mask(p, 0xcc0U, BIT(22), 0U);
	bb_mask(p, 0xcc8U, 0x7ffU, 0x400U);
	bb_mask(p, 0xcc8U, BIT(22), 0U);
	bb_mask(p, 0x0824U, 0x000f0000U, 3U);
	bb_mask(p, 0x0824U, 0x0f000000U, 3U);
	bb_mask(p, 0x18acU, 0x1f0U, 1U);
	bb_mask(p, 0x41acU, 0x1f0U, 1U);
	bb_mask(p, 0x0c30U, 0xfffU, 0x494U);
	/* ODM_POST_SETTING: 3-wire + OFDM/CCK BB blocks + 2T2R TX path */
	iowrite32(ioread32(p->mmio + 0x180cU) | BIT(28) | 0x03U, p->mmio + 0x180cU);
	iowrite32(ioread32(p->mmio + 0x410cU) | BIT(28) | 0x03U, p->mmio + 0x410cU);
	bb_mask(p, 0x1c3cU, 0x03U, 0x03U);
	bb_mask(p, 0x0820U, 0xffU, 0x33U);
	bb_mask(p, 0x1e2cU, 0xffffU, 0x0404U);
	bb_reset(p);
}

static bool tp_submit(void *ctx, const struct rtl8812fe_txbd *bd, u32 dma, u32 len)
{
	struct r8812f_priv *p = ctx;
	u16 rn;

	(void)dma;
	(void)len;
	memcpy(p->bcn_bd, bd, sizeof(*bd));
	dma_wmb();
	rn = (u16)((ioread16(p->mmio + R_RX_RXBD_NUM) & ~(0x6000U | BIT(15))) |
		   (1U << B_BCNQ_4SEG_SHIFT));
	iowrite16(rn, p->mmio + R_RX_RXBD_NUM);
	iowrite32((u32)p->bcn_bd_dma, p->mmio + R_BCNQ_TXBD_DESA);
	iowrite32(0U, p->mmio + R_BCNQ_TXBD_DESA + 4U);
	dma_wmb();
	iowrite8(ioread8(p->mmio + R_BCNQ_DB) | B_BCNQ_DB, p->mmio + R_BCNQ_DB);
	dma_wmb();
	return true;
}

static enum rtl8812fe_txpage_status tp_wait(void *ctx, u32 dma, u32 len, u32 to)
{
	struct r8812f_priv *p = ctx;
	u32 i, polls = to / 10U ? to / 10U : 1U;

	(void)dma;
	(void)len;
	for (i = 0; i < polls; i++) {
		if (!(ioread8(p->mmio + R_BCNQ_DB) & B_BCNQ_DB))
			return RTL8812FE_TXPAGE_OK;
		udelay(10);
	}
	return RTL8812FE_TXPAGE_PENDING;
}

static bool tp_fence(void *ctx)
{
	struct r8812f_priv *p = ctx;

	iowrite8(ioread8(p->mmio + R_FWHW_TXQ_CTRL + 2U) | B_TXQ_REAL_BCN,
		 p->mmio + R_FWHW_TXQ_CTRL + 2U);
	iowrite32(0U, p->mmio + R_BCNQ_TXBD_DESA);
	iowrite32(0U, p->mmio + R_BCNQ_TXBD_DESA + 4U);
	(void)ioread32(p->mmio + R_BCNQ_TXBD_DESA);
	return true;
}

static const struct rtl8812fe_txpage_ops r8812f_tp_ops = {
	.submit = tp_submit,
	.wait_done = tp_wait,
	.reset_fence = tp_fence,
};

static bool r8812f_send_page(void *ctx, const u8 *data, u32 len)
{
	struct r8812f_priv *p = ctx;

	return rtl8812fe_txpage_send_page(&p->txpage, data, len);
}

static void init_mac_clk_and_ptcl(struct r8812f_priv *p)
{
	/* halmac_init_8812f: BB macro, PHY_REQ_DELAY, MAC 80M clk, PTCL/EOF */
	iowrite8(ioread8(p->mmio + 0x1002U) | 0x03U, p->mmio + 0x1002U);
	iowrite8((ioread8(p->mmio + 0x1103U) & 0xf0U) | 0x0cU, p->mmio + 0x1103U);
	iowrite32(ioread32(p->mmio + 0x0024U) & ~(BIT(20) | BIT(21)), p->mmio + 0x0024U);
	iowrite8(80U, p->mmio + 0x055cU);
	iowrite8(80U, p->mmio + 0x0638U);
	iowrite8(ioread8(p->mmio + 0x0577U) | 0x0bU, p->mmio + 0x0577U);
	iowrite8(ioread8(p->mmio + 0x0525U) | 0x07U, p->mmio + 0x0525U);
	iowrite8(ioread8(p->mmio + 0x045eU) | BIT(2), p->mmio + 0x045eU);
	iowrite8(ioread8(p->mmio + 0x05f1U) | BIT(0), p->mmio + 0x05f1U);
	iowrite32((ioread32(p->mmio + 0x0c98U) & 0x80ffffffU) |
		  BIT(31) | (0x20U << 24), p->mmio + 0x0c98U);
	iowrite8(0x00U, p->mmio + 0x0574U);
	iowrite32(0U, p->mmio + 0x0484U);
	iowrite32(0U, p->mmio + 0x0488U);
	iowrite32(0U, p->mmio + 0x04d0U);
	iowrite32(0U, p->mmio + 0x04d4U);
	iowrite32(0U, p->mmio + 0x1450U);
	iowrite32(0U, p->mmio + 0x1454U);
	iowrite32(0U, p->mmio + 0x1458U);
	iowrite32(0U, p->mmio + 0x145cU);
	iowrite16(0xffffU, p->mmio + 0x04e2U);
}

static void init_llt_and_mac(struct r8812f_priv *p)
{
	u32 i, pc;

	init_mac_clk_and_ptcl(p);
	iowrite8(0xffU, p->mmio + R_CR);
	iowrite16(R8812F_PG_HQ, p->mmio + R_FIFOPAGE_INFO_1);
	iowrite16(R8812F_PG_LQ, p->mmio + R_FIFOPAGE_INFO_2);
	iowrite16(R8812F_PG_NQ, p->mmio + R_FIFOPAGE_INFO_3);
	iowrite16(R8812F_PG_EXQ, p->mmio + R_FIFOPAGE_INFO_4);
	iowrite16(R8812F_PG_PUBQ, p->mmio + R_FIFOPAGE_INFO_5);
	iowrite32(ioread32(p->mmio + R_RQPN_CTRL_2) | BIT(31), p->mmio + R_RQPN_CTRL_2);

	iowrite16(R8812F_RSVD_BNDY, p->mmio + R_FIFO_HEAD);
	iowrite8(ioread8(p->mmio + R_FWHW_TXQ_CTRL + 2U) | B_TXQ_WR_FREE_TAIL,
		 p->mmio + R_FWHW_TXQ_CTRL + 2U);
	iowrite16(R8812F_RSVD_BNDY, p->mmio + R_BCNQ_BDNY_V1);
	iowrite8(ioread8(p->mmio + R_FWHW_TXQ_CTRL + 2U) & ~B_TXQ_WR_FREE_TAIL,
		 p->mmio + R_FWHW_TXQ_CTRL + 2U);
	iowrite16(R8812F_RSVD_BNDY, p->mmio + R_FIFO_HEAD + 2U);
	iowrite16(R8812F_RSVD_BNDY, p->mmio + R_BCNQ1_BDNY_V1);
	iowrite32(R8812F_RXFF_BNDY, p->mmio + R_RXFF_BNDY);

	iowrite8(ioread8(p->mmio + R_AUTO_LLT_V1) | BIT(0), p->mmio + R_AUTO_LLT_V1);
	for (i = 0; i < 1000U; i++) {
		if (!(ioread8(p->mmio + R_AUTO_LLT_V1) & BIT(0)))
			break;
		udelay(10);
	}

	/* HALMAC_RQPN_PCIE_8812F 2-bit fields + BIT_RXDMA_ARBBW_EN */
	iowrite32(0x0000c5a1U, p->mmio + R_TXDMA_PQ_MAP);
	iowrite16(BIT(5), p->mmio + R_SECCFG); /* SW crypto only */
	iowrite8(0x04U, p->mmio + R_RX_DRVINFO_SZ);
	iowrite8(0x09U, p->mmio + R_SLOT);
	iowrite8(0x1cU, p->mmio + R_PIFS);
	iowrite32(0x01b00005U, p->mmio + R_NAV_CFG);
	iowrite16(0x3030U, p->mmio + R_RXTSF_OFFSET);
	iowrite32(0x000a0e0aU, p->mmio + R_SIFS);
	iowrite16(0x100aU, p->mmio + R_SPEC_SIFS);
	iowrite16(0x0a0aU, p->mmio + R_RESP_SIFS_CCK);
	iowrite16(0x0e0eU, p->mmio + R_RESP_SIFS_OFDM);
	iowrite16(0x0040U, p->mmio + R_EIFS);
	iowrite16(0x3030U, p->mmio + R_RETRY_LIMIT);
	iowrite32(0x00000fffU, p->mmio + R_RRSR);
	iowrite8(0x21U, p->mmio + R_ACKTO);
	iowrite8(0x84U, p->mmio + R_BBPSF_CTRL_2);
	iowrite32(0x002fa226U, p->mmio + R_EDCA_VO);
	iowrite32(0x005ea328U, p->mmio + R_EDCA_VI);
	iowrite32(0x005ea42bU, p->mmio + R_EDCA_BE);
	iowrite32(0x0000a44fU, p->mmio + R_EDCA_BK);
	iowrite32(ioread32(p->mmio + R_TCR) | 0x0000f23cU, p->mmio + R_TCR);
	iowrite8(ioread8(p->mmio + R_TIMER0_SRC_SEL) & ~0x70U, p->mmio + R_TIMER0_SRC_SEL);
	iowrite8(0xffU, p->mmio + R_HIQ_NO_LMT_EN);
	iowrite32(0xffffffffU, p->mmio + R_MAR);
	iowrite32(0xffffffffU, p->mmio + R_MAR + 4U);
	iowrite8(ioread8(p->mmio + R_FWHW_TXQ_CTRL) | 0x80U, p->mmio + R_FWHW_TXQ_CTRL);
	iowrite8(0x1fU, p->mmio + R_FWHW_TXQ_CTRL + 1U);
	iowrite8(ioread8(p->mmio + R_FWHW_TXQ_CTRL + 2U) | B_TXQ_REAL_BCN,
		 p->mmio + R_FWHW_TXQ_CTRL + 2U);
	iowrite32(0xb972a841U, p->mmio + R_AMPDU_MAX_LENGTH);
	iowrite16(0x2020U, p->mmio + R_MAX_AGGR_NUM);
	iowrite32(ioread32(p->mmio + R_CCK_CHECK) | B_EN_BCN_PKT_REL,
		  p->mmio + R_CCK_CHECK);
	iowrite32(READ_ONCE(int_mig), p->mmio + R_INT_MIG);
	iowrite8(ioread8(p->mmio + R_PCIE_CTRL2) | BIT(6) | BIT(7), p->mmio + R_PCIE_CTRL2);

	pc = ioread32(p->mmio + R_PCIE_CTRL);
	iowrite32(pc | B_PCIE_RST_PTR, p->mmio + R_PCIE_CTRL);
	udelay(10);
	pc &= ~((7U << B_PCIE_MAX_TXDMA_SH) | (7U << B_PCIE_MAX_RXDMA_SH) | B_PCIE_RST_PTR);
	pc |= B_RXTAG_MODE | (7U << B_PCIE_MAX_TXDMA_SH) |
	      (7U << B_PCIE_MAX_RXDMA_SH) | B_STOP_BCNQ;
	iowrite32(pc, p->mmio + R_PCIE_CTRL);
	iowrite16(0x0000U, p->mmio + R_TXPAUSE);
	iowrite32(0xffffffffU, p->mmio + 0x0210U);
	iowrite32(0xffffffffU, p->mmio + R_HISR0);
	iowrite32(0xffffffffU, p->mmio + R_HISR1);
	p->rcr = B_RCR_ACCEPT_BASE;
	iowrite32(p->rcr, p->mmio + R_RCR);
	iowrite16(0xffffU, p->mmio + R_RXFLTMAP0);
	iowrite16(0xffffU, p->mmio + R_RXFLTMAP1);
	iowrite16(0xffffU, p->mmio + R_RXFLTMAP2);
}

static void init_tx_rings_hw(struct r8812f_priv *p)
{
	unsigned long flags;
	u32 q;

	for (q = 0; q < R8812F_NUM_TXQ; q++) {
		struct r8812f_tx_ring *ring = &p->txq[q];
		u16 tx_hw;

		spin_lock_irqsave(&ring->lock, flags);
		iowrite32((u32)ring->bd_dma, p->mmio + txq_desa[q]);
		iowrite32(0U, p->mmio + txq_desa[q] + 4U);
		iowrite16((u16)(R8812F_TX_RING_SZ | BIT(12)), p->mmio + txq_num[q]);
		iowrite16(0U, p->mmio + txq_idx[q]);
		tx_hw = ioread16(p->mmio + txq_idx[q] + 2U) & 0xfffU;
		ring->hw_idx = tx_hw < R8812F_TX_RING_SZ ? tx_hw : 0U;
		ring->host_idx = ring->hw_idx;
		ring->last_raw_hw_idx = tx_hw;
		ring->last_hw_idx_invalid = false;
		ring->last_progress_jiffies = jiffies;
		iowrite16(ring->host_idx, p->mmio + txq_idx[q]);
		spin_unlock_irqrestore(&ring->lock, flags);
	}
}

static void init_rx_ring_hw(struct r8812f_priv *p)
{
	u32 i;
	u16 rx_hw;

	for (i = 0; i < RTL8812FE_RX_RING_SIZE; i++) {
		if (!p->rx.skb[i])
			continue;
		(void)rtl8812fe_rxbd_init(&p->rx.bd[i], (u32)p->rx.skb_dma[i],
					  R8812F_RX_BUF_SZ);
		dma_sync_single_for_device(&p->pdev->dev, p->rx.skb_dma[i],
					   R8812F_RX_BUF_SZ, DMA_FROM_DEVICE);
	}
	/* Publish reset RXBDs before programming RXBD_DESA on warm restart. */
	wmb();
	iowrite32((u32)p->rx.bd_dma, p->mmio + R_RXQ_RXBD_DESA);
	iowrite32(0U, p->mmio + R_RXQ_RXBD_DESA + 4U);
	iowrite16((u16)(RTL8812FE_RX_RING_SIZE | (1U << B_BCNQ_4SEG_SHIFT)),
		  p->mmio + R_RX_RXBD_NUM);
	/* Align host_idx with hardware HW_IDX on warm restart (matches rtl8192fe). */
	rx_hw = ioread16(p->mmio + R_RXQ_RXBD_IDX + 2U) & 0xfffU;
	p->rx.host_idx = rx_hw < RTL8812FE_RX_RING_SIZE ? rx_hw : 0U;
	iowrite16(p->rx.host_idx, p->mmio + R_RXQ_RXBD_IDX);
}

static void program_rings_hw(struct r8812f_priv *p)
{
	init_tx_rings_hw(p);
	init_rx_ring_hw(p);
	iowrite32((u32)p->bcn_bd_dma, p->mmio + R_BCNQ_TXBD_DESA);
	iowrite32(0U, p->mmio + R_BCNQ_TXBD_DESA + 4U);
}

static void write_mac_addr(struct r8812f_priv *p, u16 reg, const u8 *addr)
{
	iowrite32(addr[0] | ((u32)addr[1] << 8) | ((u32)addr[2] << 16) |
		  ((u32)addr[3] << 24), p->mmio + reg);
	iowrite16(addr[4] | ((u16)addr[5] << 8), p->mmio + reg + 4U);
}

static void set_port_msr(struct r8812f_priv *p, u8 port, u8 mode)
{
	u8 shift = port ? 2U : 0U;
	u8 mask = (u8)(0x03U << shift);
	u8 cur = ioread8(p->mmio + R_MSR) & ~mask;

	iowrite8(cur | (u8)((mode & 0x03U) << shift), p->mmio + R_MSR);
}

static void sync_tx_submitters(struct r8812f_priv *p)
{
	unsigned long flags;
	u32 q;

	for (q = 0; q < R8812F_NUM_TXQ; q++) {
		spin_lock_irqsave(&p->txq[q].lock, flags);
		spin_unlock_irqrestore(&p->txq[q].lock, flags);
	}
	spin_lock_irqsave(&p->bcn_lock, flags);
	spin_unlock_irqrestore(&p->bcn_lock, flags);
}

static u32 calc_himr0(struct r8812f_priv *p)
{
	u32 m = B_ROK | B_RDU | B_VODOK | B_VIDOK | B_BEDOK |
		B_BKDOK | B_MGTDOK | B_HIGHDOK;

	if (READ_ONCE(p->bcn_enabled))
		m |= B_BCNDMAINT0 | B_TXBCN0OK | B_TXBCN0ERR;
	return m;
}

static void refresh_himr0(struct r8812f_priv *p)
{
	unsigned long flags;

	spin_lock_irqsave(&p->himr_lock, flags);
	p->himr0 = calc_himr0(p);
	if (READ_ONCE(p->started))
		iowrite32(p->himr0, p->mmio + R_HIMR0);
	spin_unlock_irqrestore(&p->himr_lock, flags);
}

static bool tx_hw_idx_valid(const struct r8812f_tx_ring *ring, u16 raw_hw,
			    u16 *out_idx)
{
	u16 hw_idx, pending, adv;

	if (raw_hw == 0xffffU || raw_hw == R8812F_PWR_GATED16)
		return false;
	hw_idx = raw_hw & 0xfffU;
	if (hw_idx >= R8812F_TX_RING_SZ)
		return false;
	pending = (u16)((ring->host_idx - ring->hw_idx) & (R8812F_TX_RING_SZ - 1U));
	adv = (u16)((hw_idx - ring->hw_idx) & (R8812F_TX_RING_SZ - 1U));
	if (adv > pending)
		return false;
	*out_idx = hw_idx;
	return true;
}

static u16 txq_pending_slots(const struct r8812f_tx_ring *ring)
{
	return (u16)((ring->host_idx - ring->hw_idx) & (R8812F_TX_RING_SZ - 1U));
}

static bool tx_ring_stalled(u16 pending, unsigned long now,
			    unsigned long last_progress,
			    unsigned long timeout_jiffies)
{
	if (!pending)
		return false;
	/* Guard wraparound near ULONG_MAX and ignore minor clock skew. */
	return time_after_eq(now, last_progress) &&
	       (unsigned long)(now - last_progress) >= timeout_jiffies;
}

static bool tx_bar_accessible(const struct r8812f_priv *p)
{
	u16 func_en;
	u32 cr;

	if (pci_channel_offline(p->pdev))
		return false;
	func_en = ioread16(p->mmio + R_SYS_FUNC_EN);
	if (func_en == 0xffffU || func_en == R8812F_PWR_GATED16)
		return false;
	cr = ioread32(p->mmio + R_CR);
	return cr != 0xffffffffU && cr != R8812F_PWR_GATED32;
}

static bool tx_sample_hw_idx(struct r8812f_priv *p, struct r8812f_tx_ring *ring,
			     u16 *out_idx)
{
	u16 raw_hw = ioread16(p->mmio + ring->reg_idx + 2U);

	ring->last_raw_hw_idx = raw_hw;
	if (!tx_hw_idx_valid(ring, raw_hw, out_idx)) {
		ring->invalid_hw_idx_cnt++;
		ring->last_hw_idx_invalid = true;
		return false;
	}
	ring->last_hw_idx_invalid = false;
	return true;
}

static void fill_tx_status_rate(const struct sk_buff *skb,
				struct ieee80211_tx_info *info)
{
	struct ieee80211_tx_rate tx_rate = info->control.rates[0];
	const struct ieee80211_hdr *hdr = (const struct ieee80211_hdr *)skb->data;
	bool force_6m = skb->len < 10U || !ieee80211_is_data(hdr->frame_control) ||
			is_multicast_ether_addr(hdr->addr1);

	ieee80211_tx_info_clear_status(info);
	if (force_6m || tx_rate.idx < 0) {
		info->status.rates[0].idx = 0;
		info->status.rates[0].flags = 0;
	} else {
		info->status.rates[0] = tx_rate;
	}
	info->status.rates[0].count = 1;
	info->status.rates[1].idx = -1;
	info->status.rates[1].count = 0;
	info->flags |= IEEE80211_TX_STAT_ACK;
}

static u16 txq_free_slots(const struct r8812f_tx_ring *ring)
{
	return (u16)((ring->hw_idx + R8812F_TX_RING_SZ - ring->host_idx - 1U) &
		     (R8812F_TX_RING_SZ - 1U));
}

struct r8812f_tx_done {
	struct sk_buff *skb;
	dma_addr_t dma;
};

static void tx_maybe_wake_queue_locked(struct r8812f_priv *p, u32 qid,
				       const struct r8812f_tx_ring *ring)
{
	if (qid >= Q_VO && qid <= Q_BK &&
	    txq_free_slots(ring) >= R8812F_TX_WAKE_THRESH)
		ieee80211_wake_queue(p->hw, qid - Q_VO);
}

static int tx_detach_batch(struct r8812f_priv *p, u32 qid,
			   struct r8812f_tx_done *batch, int max_batch)
{
	struct r8812f_tx_ring *ring = &p->txq[qid];
	unsigned long flags;
	u16 hw_idx;
	int count = 0;

	spin_lock_irqsave(&ring->lock, flags);
	if (!READ_ONCE(p->started) || !tx_sample_hw_idx(p, ring, &hw_idx)) {
		spin_unlock_irqrestore(&ring->lock, flags);
		return -1;
	}
	while (ring->hw_idx != hw_idx && count < max_batch) {
		u16 idx = ring->hw_idx;

		batch[count].skb = ring->skb[idx];
		batch[count].dma = ring->skb_dma[idx];
		ring->skb[idx] = NULL;
		ring->skb_dma[idx] = 0;
		ring->hw_idx = (idx + 1U) & (R8812F_TX_RING_SZ - 1U);
		count++;
	}
	if (count) {
		ring->last_progress_jiffies = jiffies;
		WRITE_ONCE(p->tx_stall_consec, 0U);
		tx_maybe_wake_queue_locked(p, qid, ring);
	}
	spin_unlock_irqrestore(&ring->lock, flags);
	return count;
}

static void reclaim_tx_ring(struct r8812f_priv *p, u32 qid)
{
	struct r8812f_tx_ring *ring = &p->txq[qid];
	struct r8812f_tx_done batch[R8812F_TX_RECLAIM_BATCH];
	int round;

	if (READ_ONCE(ring->host_idx) == READ_ONCE(ring->hw_idx))
		return;
	for (round = 0; round < DIV_ROUND_UP(R8812F_TX_RING_SZ, R8812F_TX_RECLAIM_BATCH); round++) {
		int i, count = tx_detach_batch(p, qid, batch, R8812F_TX_RECLAIM_BATCH);

		if (count <= 0)
			break;
		for (i = 0; i < count; i++) {
			struct sk_buff *skb = batch[i].skb;

			if (i + 1 < count && batch[i + 1].skb)
				prefetch(batch[i + 1].skb->data);
			if (!skb)
				continue;
			dma_unmap_single_attrs(&p->pdev->dev, batch[i].dma,
					       skb->len, DMA_TO_DEVICE,
					       DMA_ATTR_SKIP_CPU_SYNC);
			fill_tx_status_rate(skb, IEEE80211_SKB_CB(skb));
			ieee80211_tx_status_ni(p->hw, skb);
			atomic_long_inc(&p->tx_ok_cnt);
		}
		if (count < R8812F_TX_RECLAIM_BATCH)
			break;
	}
}

static bool rx_hw_idx_valid(u16 raw_hw, u16 *out_idx)
{
	u16 hw_idx = raw_hw & 0xfffU;

	if (raw_hw == 0xffffU || hw_idx >= RTL8812FE_RX_RING_SIZE)
		return false;
	*out_idx = hw_idx;
	return true;
}

static enum rate_info_bw decode_rx_bw(u8 bw_mhz, enum mac80211_rx_encoding enc)
{
	if (enc == RX_ENC_LEGACY)
		return RATE_INFO_BW_20;
	if (bw_mhz == RTL8812FE_RX_BW_80MHZ && enc == RX_ENC_VHT)
		return RATE_INFO_BW_80;
	if (bw_mhz == RTL8812FE_RX_BW_40MHZ)
		return RATE_INFO_BW_40;
	return RATE_INFO_BW_20;
}

static void apply_rx_vht_rate(u8 rate, struct ieee80211_rx_status *rxs)
{
	rxs->encoding = RX_ENC_VHT;
	if (rate >= RTL8812FE_RATE_VHT2SS_MCS0) {
		rxs->nss = 2U;
		rxs->rate_idx = (u8)(rate - RTL8812FE_RATE_VHT2SS_MCS0);
	} else {
		rxs->nss = 1U;
		rxs->rate_idx = (u8)(rate - RTL8812FE_RATE_VHT1SS_MCS0);
	}
}

static void apply_rx_rate(const struct rtl8812fe_rx_metadata *meta,
			  struct ieee80211_rx_status *rxs)
{
	u8 rate = meta->rx_rate;

	if (rate >= RTL8812FE_RATE_VHT1SS_MCS0 &&
	    rate <= RTL8812FE_RATE_VHT2SS_MCS9) {
		apply_rx_vht_rate(rate, rxs);
	} else if (rate >= RTL8812FE_RATE_MCS0 &&
		   rate <= RTL8812FE_RATE_MCS15) {
		rxs->encoding = RX_ENC_HT;
		rxs->rate_idx = (u8)(rate - RTL8812FE_RATE_MCS0);
	} else if (rate >= RTL8812FE_RATE_6M &&
		   rate <= RTL8812FE_RATE_54M) {
		rxs->encoding = RX_ENC_LEGACY;
		rxs->rate_idx = (u8)(rate - RTL8812FE_RATE_6M);
	} else {
		rxs->encoding = RX_ENC_LEGACY;
		rxs->rate_idx = 0U;
	}
	rxs->bw = decode_rx_bw(meta->bw_mhz, rxs->encoding);
}

static void fill_rx_status(struct r8812f_priv *p,
			   const struct rtl8812fe_rxbd *bd,
			   const u8 *raw_data,
			   struct ieee80211_rx_status *rxs)
{
	struct rtl8812fe_rx_metadata meta;
	u8 ch = READ_ONCE(p->cur_pri_ch);

	memset(rxs, 0, sizeof(*rxs));
	if (!ch)
		ch = READ_ONCE(p->cur_ch);
	rxs->band = NL80211_BAND_5GHZ;
	rxs->freq = ieee80211_channel_to_frequency(ch ? ch : 36U, NL80211_BAND_5GHZ);
	if (rtl8812fe_rx_meta((const u8 *)bd, sizeof(*bd), raw_data,
			      R8812F_RX_BUF_SZ, &meta)) {
		apply_rx_rate(&meta, rxs);
		rxs->signal = meta.has_rssi ? meta.rssi_dbm : -60;
		WRITE_ONCE(p->last_rx_rssi, meta.has_rssi ? meta.rssi_dbm : 0);
		WRITE_ONCE(p->last_rx_rate, meta.rx_rate);
		WRITE_ONCE(p->last_rx_bw, meta.bw_mhz);
	} else {
		rxs->encoding = RX_ENC_LEGACY;
		rxs->bw = RATE_INFO_BW_20;
		rxs->rate_idx = 0;
		rxs->signal = -60;
	}
}

static bool swap_and_deliver_rx(struct r8812f_priv *p, struct r8812f_rx_ring *rx,
				u16 idx, struct sk_buff *skb,
				const struct rtl8812fe_rx_completion *comp)
{
	struct device *dev = &p->pdev->dev;
	struct sk_buff *nskb = dev_alloc_skb(R8812F_RX_BUF_SZ);
	dma_addr_t ndma = 0;
	struct ieee80211_rx_status *rxs;

	if (nskb) {
		ndma = dma_map_single(dev, nskb->data, R8812F_RX_BUF_SZ,
				      DMA_FROM_DEVICE);
		if (dma_mapping_error(dev, ndma)) {
			dev_kfree_skb_any(nskb);
			nskb = NULL;
		}
	}
	if (!nskb) {
		p->rx_err_cnt++;
		return false;
	}
	rxs = IEEE80211_SKB_RXCB(skb);
	fill_rx_status(p, &rx->bd[idx], skb->data, rxs);
	dma_unmap_single_attrs(dev, rx->skb_dma[idx], R8812F_RX_BUF_SZ,
			       DMA_FROM_DEVICE, DMA_ATTR_SKIP_CPU_SYNC);
	rx->skb[idx] = nskb;
	rx->skb_dma[idx] = ndma;
	(void)rtl8812fe_rxbd_init(&rx->bd[idx], (u32)ndma, R8812F_RX_BUF_SZ);
	skb_reserve(skb, comp->offset);
	skb_put(skb, comp->length);
	ieee80211_rx_napi(p->hw, NULL, skb, &p->napi);
	p->rx_ok_cnt++;
	return true;
}

static void rx_flush_doorbell(const struct r8812f_priv *p,
			      const struct r8812f_rx_ring *rx,
			      u16 *pending, bool force)
{
	if (!*pending || (!force && *pending < R8812F_RX_REPLENISH_BATCH))
		return;
	if (!READ_ONCE(p->started)) {
		*pending = 0;
		return;
	}
	wmb();
	iowrite16(rx->host_idx & 0xfffU, p->mmio + R_RXQ_RXBD_IDX);
	*pending = 0;
}

static void process_one_rx_slot(struct r8812f_priv *p, struct r8812f_rx_ring *rx,
				u16 idx, struct sk_buff *skb)
{
	struct rtl8812fe_rx_completion comp = { 0 };

	dma_sync_single_for_cpu(&p->pdev->dev, rx->skb_dma[idx],
				R8812F_RX_BUF_SZ, DMA_FROM_DEVICE);
	if (!rtl8812fe_rx_parse((const u8 *)&rx->bd[idx], sizeof(rx->bd[idx]),
				skb->data, R8812F_RX_BUF_SZ, &comp) ||
	    comp.crc_error || comp.icv_error || comp.length < 10U) {
		p->rx_err_cnt++;
	} else if (swap_and_deliver_rx(p, rx, idx, skb, &comp)) {
		return;
	}
	dma_sync_single_for_device(&p->pdev->dev, rx->skb_dma[idx],
				   R8812F_RX_BUF_SZ, DMA_FROM_DEVICE);
	(void)rtl8812fe_rxbd_init(&rx->bd[idx], (u32)rx->skb_dma[idx],
				  R8812F_RX_BUF_SZ);
}

static void rx_prefetch_next(const struct r8812f_rx_ring *rx, u16 next, u16 hw_idx)
{
	/* Never prefetch rx->skb[next]->data before dma_sync_single_for_cpu(). */
	if (next != hw_idx && rx->skb[next])
		prefetch(&rx->bd[next]);
}

static int drain_rx_ring(struct r8812f_priv *p, int budget)
{
	struct r8812f_rx_ring *rx = &p->rx;
	u16 hw_idx, pending = 0;
	int done = 0;

	if (!budget || !READ_ONCE(p->started) ||
	    !rx_hw_idx_valid(ioread16(p->mmio + R_RXQ_RXBD_IDX + 2U), &hw_idx))
		return 0;
	while (done < budget && rx->host_idx != hw_idx && READ_ONCE(p->started)) {
		u16 idx = rx->host_idx;
		u16 next = (idx + 1U) & (RTL8812FE_RX_RING_SIZE - 1U);
		struct sk_buff *skb = rx->skb[idx];

		if (!skb)
			break;
		rx_prefetch_next(rx, next, hw_idx);
		process_one_rx_slot(p, rx, idx, skb);
		rx->host_idx = next;
		done++;
		pending++;
		rx_flush_doorbell(p, rx, &pending, false);
		if (rx->host_idx == hw_idx &&
		    !rx_hw_idx_valid(ioread16(p->mmio + R_RXQ_RXBD_IDX + 2U), &hw_idx))
			break;
	}
	rx_flush_doorbell(p, rx, &pending, true);
	return done;
}

static int r8812f_napi_poll(struct napi_struct *napi, int budget)
{
	struct r8812f_priv *p = container_of(napi, struct r8812f_priv, napi);
	u32 q;
	int work_done;

	p->napi_polls_cnt++;
	if (!READ_ONCE(p->started)) {
		if (budget)
			napi_complete_done(napi, 0);
		return 0;
	}
	/* Service RX before TX reclaim to reduce RDU risk under load. */
	work_done = drain_rx_ring(p, budget);
	for (q = 0; q < R8812F_NUM_TXQ; q++)
		reclaim_tx_ring(p, q);
	if (work_done < budget && napi_complete_done(napi, work_done))
		refresh_himr0(p);
	return work_done;
}

static bool isr_account(struct r8812f_priv *p, u32 hisr0)
{
	if (hisr0 & B_RDU)
		p->rx_rdu_cnt++;
	if (hisr0 & B_TXBCN0OK)
		p->bcn_ok_cnt++;
	if (hisr0 & B_TXBCN0ERR)
		p->bcn_err_cnt++;
	return !!(hisr0 & B_BCNDMAINT0) && READ_ONCE(p->bcn_enabled);
}

static irqreturn_t r8812f_isr(int irq, void *dev_id)
{
	struct r8812f_priv *p = dev_id;
	unsigned long flags;
	u32 hisr0, mask;
	bool sched_bcn;

	(void)irq;
	spin_lock_irqsave(&p->himr_lock, flags);
	mask = p->himr0;
	if (!READ_ONCE(p->started) || !mask) {
		spin_unlock_irqrestore(&p->himr_lock, flags);
		return IRQ_NONE;
	}
	hisr0 = ioread32(p->mmio + R_HISR0);
	if (!hisr0 || hisr0 == 0xffffffffU || !(hisr0 & mask)) {
		spin_unlock_irqrestore(&p->himr_lock, flags);
		return IRQ_NONE;
	}

	hisr0 &= mask;
	iowrite32(0U, p->mmio + R_HIMR0);
	iowrite32(hisr0, p->mmio + R_HISR0);
	sched_bcn = isr_account(p, hisr0);
	spin_unlock_irqrestore(&p->himr_lock, flags);

	if (sched_bcn)
		queue_work(system_highpri_wq, &p->bcn_work);
	napi_schedule_irqoff(&p->napi);
	return IRQ_HANDLED;
}

static struct rtl8812fe_tx_rate_spec tx_rate_spec(const struct ieee80211_tx_rate *r)
{
	struct rtl8812fe_tx_rate_spec spec = { .idx = r->idx };

	if (r->flags & IEEE80211_TX_RC_VHT_MCS) {
		int cap = READ_ONCE(vht_max_mcs);

		spec.flags |= RTL8812FE_TX_RC_VHT_MCS;
		spec.vht_mcs = ieee80211_rate_get_vht_mcs(r);
		if (cap >= 0 && cap <= 9 && spec.vht_mcs > cap)
			spec.vht_mcs = (u8)cap;
		spec.vht_nss = ieee80211_rate_get_vht_nss(r);
	} else if (r->flags & IEEE80211_TX_RC_MCS) {
		spec.flags |= RTL8812FE_TX_RC_MCS;
	}
	if (r->flags & IEEE80211_TX_RC_SHORT_GI)
		spec.flags |= RTL8812FE_TX_RC_SHORT_GI;
	if (r->flags & IEEE80211_TX_RC_80_MHZ_WIDTH)
		spec.flags |= RTL8812FE_TX_RC_BW_80;
	else if (r->flags & IEEE80211_TX_RC_40_MHZ_WIDTH)
		spec.flags |= RTL8812FE_TX_RC_BW_40;
	if (r->flags & IEEE80211_TX_RC_USE_RTS_CTS)
		spec.flags |= RTL8812FE_TX_RC_USE_RTS;
	return spec;
}

static void tx_select_queue(const struct sk_buff *skb, __le16 fc,
			    u8 *qid, u8 *qsel)
{
	static const u8 ac_to_q[4] = { Q_VO, Q_VI, Q_BE, Q_BK };
	static const u8 ac_to_qsel[4] = { 6U, 4U, 0U, 1U };
	u8 ac;

	if (ieee80211_is_mgmt(fc)) {
		*qid = Q_MGNT;
		*qsel = R8812F_QSEL_MGT;
		return;
	}
	ac = min_t(u8, skb_get_queue_mapping(skb), 3);
	*qid = ac_to_q[ac];
	*qsel = ac_to_qsel[ac];
}

static bool tx_frame_valid(const struct r8812f_priv *p, struct sk_buff *skb)
{
	const struct ieee80211_hdr *hdr;

	if (!READ_ONCE(p->started) || skb->len < 10U || skb->len > 4096U ||
	    skb_linearize(skb))
		return false;
	hdr = (const struct ieee80211_hdr *)skb->data;
	return skb->len >= ieee80211_hdrlen(hdr->frame_control);
}

static bool tx_build_bd(const struct r8812f_tx_ring *ring, u16 idx,
			dma_addr_t dma, u32 len, struct rtl8812fe_txbd *bd)
{
	struct rtl8812fe_buffer bufs[2];
	u32 psb;

	bufs[0].address = (u32)(ring->desc_dma + (idx * sizeof(*ring->desc)));
	bufs[0].length = R8812F_TXDESC_SZ;
	bufs[1].address = (u32)dma;
	bufs[1].length = len;
	if (!rtl8812fe_txbd_pack(bd, bufs, 2))
		return false;
	psb = (u32)rtl8812fe_tx_pages(R8812F_TXDESC_SZ + len);
	rtl8812fe_put32(bd->slot[0].control, R8812F_TXDESC_SZ | (psb << 16));
	return true;
}

static u8 hw_bw_from_chan_width(enum nl80211_chan_width bw)
{
	if (bw == NL80211_CHAN_WIDTH_80)
		return RTL8812FE_BW_80MHZ;
	if (bw == NL80211_CHAN_WIDTH_40)
		return RTL8812FE_BW_40MHZ;
	return RTL8812FE_BW_20MHZ;
}

static u32 tx_sta_macid(const struct ieee80211_sta *sta)
{
	const struct r8812f_sta *rsta;
	u8 macid;

	if (!sta)
		return 0U;
	rsta = (const struct r8812f_sta *)sta->drv_priv;
	macid = READ_ONCE(rsta->macid);
	return (READ_ONCE(rsta->valid) && macid <= RTL8812FE_H2C_MAX_MACID) ?
		macid : 0U;
}

static u32 tx_fill_ampdu(struct r8812f_priv *p,
			 const struct ieee80211_tx_info *info,
			 const struct ieee80211_sta *sta,
			 u8 qsel, struct rtl8812fe_tx_dw345 *dw)
{
	const struct r8812f_sta *rsta;
	u8 tid = qsel & 0x07U;
	u8 density, max_agg;

	if (!(info->flags & IEEE80211_TX_CTL_AMPDU) || !sta)
		return 0U;
	rsta = (const struct r8812f_sta *)sta->drv_priv;
	if (!(smp_load_acquire(&rsta->ampdu_tid_mask) & BIT(tid)))
		return 0U;
	density = sta->deflink.ht_cap.ampdu_density & 0x07U;
	max_agg = clamp_t(u8, READ_ONCE(rsta->ampdu_max_agg[tid]), 1, 31);
	dw->dw3 |= ((u32)max_agg << R8812F_DW3_MAX_AGG_SH);
	p->ampdu_tx_ok_cnt++;
	return R8812F_DW2_AGG_EN | ((u32)density << R8812F_DW2_AMPDU_DENSITY_SH);
}

static u8 vht_mcs_from_code(u16 code);

static u8 vht_mcs_cap_from_map(u16 map, u8 nss)
{
	u16 code = (u16)((map >> ((nss - 1U) * 2U)) & 0x03U);

	if (code == 3U)
		return 0xffU;
	return vht_mcs_from_code(code);
}

static void fill_vht_peer_cap(const struct r8812f_priv *p,
			      const struct ieee80211_sta *sta,
			      struct rtl8812fe_vht_peer_cap *out)
{
	u16 map;

	*out = (struct rtl8812fe_vht_peer_cap){
		.max_mcs_1ss = 0xffU,
		.max_mcs_2ss = 0xffU,
	};
	if (!sta || !sta->deflink.vht_cap.vht_supported)
		return;
	map = le16_to_cpu(sta->deflink.vht_cap.vht_mcs.rx_mcs_map);
	out->max_nss = clamp_t(u8, sta->deflink.rx_nss ? sta->deflink.rx_nss : 1U, 1U, 2U);
	out->max_mcs_1ss = vht_mcs_cap_from_map(map, 1U);
	out->max_mcs_2ss = vht_mcs_cap_from_map(map, 2U);
	out->allow_2ss = READ_ONCE(p->cal_loaded) && out->max_nss >= 2U;
}

static u32 tx_info_special_flags(const struct ieee80211_tx_info *info)
{
	static const struct {
		u32 mac_flag;
		u32 ctx_flag;
	} map[] = {
		{ IEEE80211_TX_CTL_REQ_TX_STATUS, RTL8812FE_TX_CTX_REQ_STATUS },
		{ IEEE80211_TX_CTL_RATE_CTRL_PROBE, RTL8812FE_TX_CTX_PROBE },
		{ IEEE80211_TX_CTL_USE_MINRATE, RTL8812FE_TX_CTX_MINRATE },
		{ IEEE80211_TX_CTL_NO_ACK, RTL8812FE_TX_CTX_NO_ACK },
		{ IEEE80211_TX_CTL_NO_CCK_RATE, RTL8812FE_TX_CTX_NO_CCK },
	};
	u32 f = 0U;
	size_t i;

	if (info->control.flags & IEEE80211_TX_CTRL_PORT_CTRL_PROTO)
		f |= RTL8812FE_TX_CTX_CTRL_PORT;
	for (i = 0; i < ARRAY_SIZE(map); i++) {
		if (info->flags & map[i].mac_flag)
			f |= map[i].ctx_flag;
	}
	return f;
}

static u32 tx_ctx_flags(const struct ieee80211_tx_info *info,
			const struct ieee80211_sta *sta)
{
	u32 f = RTL8812FE_TX_CTX_DATA | tx_info_special_flags(info);

	if (sta) {
		const struct r8812f_sta *rsta = (const struct r8812f_sta *)sta->drv_priv;

		f |= RTL8812FE_TX_CTX_HAS_STA;
		if (READ_ONCE(rsta->ra_cfg_sent) && READ_ONCE(h2c_ra_enable))
			f |= RTL8812FE_TX_CTX_RA_READY;
	}
	return f;
}

static void tx_prepare_data_desc(struct r8812f_priv *p,
				 const struct ieee80211_hdr *hdr,
				 const struct ieee80211_tx_info *info,
				 const struct ieee80211_sta *sta,
				 u8 ch_bw, u8 pri20,
				 u32 *dw1, struct rtl8812fe_tx_dw345 *dw)
{
	struct rtl8812fe_tx_rate_spec spec = tx_rate_spec(&info->control.rates[0]);
	u8 macid = (u8)tx_sta_macid(sta);
	u32 ctx = tx_ctx_flags(info, sta);
	int seed = READ_ONCE(data_vht_seed_mcs);

	if (!ieee80211_is_data_present(hdr->frame_control))
		ctx |= RTL8812FE_TX_CTX_MINRATE;
	if (rtl8812fe_tx_can_hw_ra(READ_ONCE(data_use_hw_ra), macid, ctx) &&
	    spec.idx >= 0) {
		spec.flags |= RTL8812FE_TX_RC_HW_RA;
		atomic_long_inc(&p->data_hw_ra_cnt);
	} else if (rtl8812fe_tx_can_seed_vht(false, seed, ctx, &spec)) {
		struct rtl8812fe_vht_peer_cap cap;

		fill_vht_peer_cap(p, sta, &cap);
		if (rtl8812fe_tx_apply_vht_seed(ch_bw, seed,
						READ_ONCE(vht_max_mcs), &cap, &spec))
			atomic_long_inc(&p->data_seeded_cnt);
	}
	*dw1 |= macid;
	rtl8812fe_tx_data_dw345(ch_bw, pri20, READ_ONCE(p->cur_pri40), &spec, dw);
	/* Use full HW rate fallback (0x1f/0x0f) instead of jumping to 6M. */
	dw->dw4 = (dw->dw4 & ~(R8812F_DW4_DATA_FB_MASK | R8812F_DW4_RTS_FB_MASK)) |
		  R8812F_DW4_DATA_FB_MAX | R8812F_DW4_RTS_FB_MAX;
}

static void tx_fill_desc(struct r8812f_priv *p,
			 const struct ieee80211_hdr *hdr,
			 const struct ieee80211_tx_info *info,
			 const struct ieee80211_sta *sta,
			 u32 len, u8 qsel, struct rtl8812fe_txdesc *desc)
{
	bool is_mcast = is_multicast_ether_addr(hdr->addr1);
	bool is_data = ieee80211_is_data(hdr->frame_control);
	u8 ch_bw = hw_bw_from_chan_width(READ_ONCE(p->cur_bw));
	u8 pri20 = READ_ONCE(p->cur_pri);
	struct rtl8812fe_tx_dw345 dw;
	u32 dw1 = (u32)qsel << 8;
	u32 dw2 = 0;

	memset(desc, 0, sizeof(*desc));
	rtl8812fe_put32(desc->dw[0], len | (R8812F_TXDESC_SZ << 16) |
			(is_mcast ? BIT(24) : 0U));
	if (!is_data || is_mcast) {
		rtl8812fe_tx_mgmt_dw345(ch_bw, pri20, is_data, &dw);
		WRITE_ONCE(p->last_mgmt_dw4, dw.dw4);
		WRITE_ONCE(p->last_mgmt_dw5, dw.dw5);
	} else {
		tx_prepare_data_desc(p, hdr, info, sta, ch_bw, pri20, &dw1, &dw);
		dw2 = tx_fill_ampdu(p, info, sta, qsel, &dw);
		WRITE_ONCE(p->last_data_dw4, dw.dw4);
		WRITE_ONCE(p->last_data_dw5, dw.dw5);
	}
	rtl8812fe_put32(desc->dw[1], dw1);
	rtl8812fe_put32(desc->dw[2], dw2);
	rtl8812fe_put32(desc->dw[3], dw.dw3);
	rtl8812fe_put32(desc->dw[4], dw.dw4);
	rtl8812fe_put32(desc->dw[5], dw.dw5);
	rtl8812fe_put32(desc->dw[9],
			(u32)((le16_to_cpu(hdr->seq_ctrl) >> 4) & 0xfffU) << 12);
}

static void tx_stop_ac_queue(struct r8812f_priv *p, u8 qid)
{
	if (qid >= Q_VO && qid <= Q_BK) {
		ieee80211_stop_queue(p->hw, qid - Q_VO);
		p->tx_q_stop_cnt++;
	}
}

static void tx_mark_submit_progress(struct r8812f_tx_ring *ring)
{
	if (ring->host_idx == ring->hw_idx)
		ring->last_progress_jiffies = jiffies;
}

static void r8812f_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *ctrl,
		      struct sk_buff *skb)
{
	struct r8812f_priv *p = hw->priv;
	struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	const struct ieee80211_sta *sta = ctrl ? ctrl->sta : NULL;
	struct ieee80211_hdr *hdr;
	struct r8812f_tx_ring *ring;
	struct rtl8812fe_txbd bd = { 0 };
	struct rtl8812fe_txdesc *desc;
	dma_addr_t dma;
	unsigned long flags;
	u8 qid, qsel;
	u16 idx, next_idx;

	if (!tx_frame_valid(p, skb))
		goto drop;
	hdr = (struct ieee80211_hdr *)skb->data;
	tx_select_queue(skb, hdr->frame_control, &qid, &qsel);
	dma = dma_map_single(&p->pdev->dev, skb->data, skb->len, DMA_TO_DEVICE);
	if (dma_mapping_error(&p->pdev->dev, dma))
		goto drop;
	ring = &p->txq[qid];

	spin_lock_irqsave(&ring->lock, flags);
	idx = ring->host_idx;
	next_idx = (idx + 1U) & (R8812F_TX_RING_SZ - 1U);
	if (!READ_ONCE(p->started))
		goto unlock_unmap;
	if (next_idx == ring->hw_idx || ring->skb[idx]) {
		p->tx_drop_full_cnt++;
		tx_stop_ac_queue(p, qid);
		goto unlock_unmap;
	}
	if (!tx_build_bd(ring, idx, dma, skb->len, &bd))
		goto unlock_unmap;
	desc = &ring->desc[idx];
	tx_fill_desc(p, hdr, info, sta, (u32)skb->len, qsel, desc);
	ring->bd[idx] = bd;
	ring->skb[idx] = skb;
	ring->skb_dma[idx] = dma;
	wmb();
	(void)READ_ONCE(desc->dw[0][0]);
	(void)READ_ONCE(ring->bd[idx].slot[0].control[0]);
	tx_mark_submit_progress(ring);
	ring->host_idx = next_idx;
	if (txq_free_slots(ring) < R8812F_TX_STOP_THRESH)
		tx_stop_ac_queue(p, qid);
	iowrite16(next_idx, p->mmio + ring->reg_idx);
	spin_unlock_irqrestore(&ring->lock, flags);
	return;

unlock_unmap:
	spin_unlock_irqrestore(&ring->lock, flags);
	dma_unmap_single(&p->pdev->dev, dma, skb->len, DMA_TO_DEVICE);
drop:
	ieee80211_free_txskb(hw, skb);
}

static void bcn_program_hw(struct r8812f_priv *p)
{
	u32 cck = ioread32(p->mmio + R_CCK_CHECK);
	u16 bi = p->bcn_int ? p->bcn_int : 100U;

	if (!(cck & B_EN_BCN_PKT_REL))
		iowrite32(cck | B_EN_BCN_PKT_REL, p->mmio + R_CCK_CHECK);
	if (p->bcn_hw_init) {
		if (bi != p->bcn_space_hw) {
			iowrite16(bi, p->mmio + R_MBSSID_BCN_SPACE);
			p->bcn_space_hw = bi;
		}
		return;
	}
	iowrite16(bi, p->mmio + R_MBSSID_BCN_SPACE);
	p->bcn_space_hw = bi;
	iowrite32(0x00006404U, p->mmio + R_TBTT_PROHIBIT);
	/* Match Hal88XXGen.c BEACON_ERALY_INIT_TIME=10 (6 for short BI) & BCNDMATIM=1. */
	iowrite8(bi < 30U ? 0x06U : 0x0aU, p->mmio + R_DRVERLYINT);
	iowrite8(0x01U, p->mmio + R_BCNDMATIM);
	iowrite16(0x003cU, p->mmio + R_ATIMWND);
	iowrite8(0xffU, p->mmio + R_BCN_MAX_ERR);
	iowrite16(0x3213U, p->mmio + R_BCNTCFG);
	iowrite8(0x10U, p->mmio + R_BCN_CTRL_CLINT0);
	iowrite8(0x01U, p->mmio + R_DUAL_TSF_RST);
	iowrite8(B_EN_BCN_FUNC | B_EN_TXBCN_RPT_P0 | B_DIS_RX_BSSID_FIT,
		 p->mmio + R_BCN_CTRL);
	p->bcn_hw_init = true;
}

static bool bcn_download_pkt(struct r8812f_priv *p, const u8 *data, u32 flen)
{
	struct rtl8812fe_txbd bd = { 0 };
	struct rtl8812fe_buffer bufs[2];
	struct rtl8812fe_tx_dw345 dw;
	u8 ch_bw = hw_bw_from_chan_width(READ_ONCE(p->cur_bw));
	u32 psb, wc;
	u16 rn;

	bufs[0].address = (u32)p->bcn_buf_dma;
	bufs[0].length = R8812F_TXDESC_SZ;
	bufs[1].address = (u32)(p->bcn_buf_dma + R8812F_TXDESC_SZ);
	bufs[1].length = flen;
	if (!rtl8812fe_txbd_pack(&bd, bufs, 2))
		return false;
	rtl8812fe_tx_bcn_dw345(ch_bw, READ_ONCE(p->cur_pri), &dw);
	memset(p->bcn_buf, 0, R8812F_TXDESC_SZ);
	rtl8812fe_put32(p->bcn_buf + 0, flen | (R8812F_TXDESC_SZ << 16) | BIT(24));
	rtl8812fe_put32(p->bcn_buf + 4, R8812F_QSEL_BCN << 8);
	rtl8812fe_put32(p->bcn_buf + 12, dw.dw3);
	rtl8812fe_put32(p->bcn_buf + 16, dw.dw4);
	rtl8812fe_put32(p->bcn_buf + 20, dw.dw5);
	rtl8812fe_put32(p->bcn_buf + 36, (u32)(p->bcn_seq++ & 0xfffU) << 12);
	WRITE_ONCE(p->last_bcn_dw4, dw.dw4);
	WRITE_ONCE(p->last_bcn_dw5, dw.dw5);
	memcpy(p->bcn_buf + R8812F_TXDESC_SZ, data, flen);
	dma_wmb();

	psb = (u32)rtl8812fe_tx_pages(R8812F_TXDESC_SZ + flen);
	rtl8812fe_put32(bd.slot[0].control, R8812F_TXDESC_SZ | (psb << 16) | RTL8812FE_BCN_OWN);
	*p->bcn_bd = bd;
	/* Order coherent descriptor writeback before MMIO doorbell on non-coherent MIPS. */
	wmb();
	(void)READ_ONCE(p->bcn_bd->slot[0].control[0]);

	iowrite16(R8812F_RSVD_BNDY, p->mmio + R_FIFO_HEAD);
	iowrite8(ioread8(p->mmio + R_CR + 1U) | B_ENSWBCN, p->mmio + R_CR + 1U);
	rn = (u16)((ioread16(p->mmio + R_RX_RXBD_NUM) & ~(0x6000U | BIT(15))) |
		   (1U << B_BCNQ_4SEG_SHIFT));
	iowrite16(rn, p->mmio + R_RX_RXBD_NUM);
	iowrite32((u32)p->bcn_bd_dma, p->mmio + R_BCNQ_TXBD_DESA);
	iowrite32(0U, p->mmio + R_BCNQ_TXBD_DESA + 4U);
	iowrite32(ioread32(p->mmio + R_PCIE_CTRL) & ~B_STOP_BCNQ, p->mmio + R_PCIE_CTRL);
	iowrite8(ioread8(p->mmio + R_BCNQ_DB) | B_BCNQ_DB, p->mmio + R_BCNQ_DB);
	for (wc = 0; wc < 200U; wc++) {
		if (!(ioread8(p->mmio + R_BCNQ_DB) & B_BCNQ_DB))
			break;
		udelay(10);
	}
	iowrite8(ioread8(p->mmio + R_CR + 1U) & ~B_ENSWBCN, p->mmio + R_CR + 1U);
	if (wc >= 200U) {
		unsigned long flags;

		spin_lock_irqsave(&p->himr_lock, flags);
		p->bcn_err_cnt++;
		spin_unlock_irqrestore(&p->himr_lock, flags);
		dev_warn_ratelimited(&p->pdev->dev, "BCNQ doorbell timeout\n");
		return false;
	}
	return true;
}

static bool bcn_ready(const struct r8812f_priv *p, const struct ieee80211_vif *vif)
{
	return READ_ONCE(p->started) && READ_ONCE(p->bcn_enabled) &&
	       vif && p->bcn_vif == vif;
}

static bool bcn_skb_valid(struct sk_buff *skb)
{
	return skb->len >= 24U &&
	       skb->len <= R8812F_MAX_BCN_LEN - R8812F_TXDESC_SZ &&
	       !skb_linearize(skb);
}

static void r8812f_bcn_work_fn(struct work_struct *work)
{
	struct r8812f_priv *p = container_of(work, struct r8812f_priv, bcn_work);
	struct ieee80211_vif *vif;
	struct sk_buff *skb;
	unsigned long flags;

	/* Serialize with remove_interface(); stop() unlocks conf_lock before cancel. */
	mutex_lock(&p->conf_lock);
	vif = p->bcn_vif;
	if (!bcn_ready(p, vif))
		goto out_unlock;
	skb = ieee80211_beacon_get(p->hw, vif, 0);
	if (!skb)
		goto out_unlock;
	if (!bcn_skb_valid(skb)) {
		dev_kfree_skb_any(skb);
		goto out_unlock;
	}

	bool ready;

	spin_lock_irqsave(&p->bcn_lock, flags);
	ready = bcn_ready(p, vif);
	spin_unlock_irqrestore(&p->bcn_lock, flags);
	/* conf_lock serializes beacon download with stop/remove; poll outside bcn_lock. */
	if (ready && !(ioread8(p->mmio + R_BCNQ_DB) & B_BCNQ_DB) &&
	    bcn_download_pkt(p, skb->data, skb->len))
		bcn_program_hw(p);
	dev_kfree_skb_any(skb);
out_unlock:
	mutex_unlock(&p->conf_lock);
}

static void ensure_mac_powered_on(struct r8812f_priv *p)
{
	/* Match Hal8812F activate() + SYS_FUNC_EN when R_CR is power-gated. */
	iowrite32(ioread32(p->mmio + 0x1080U) | BIT(16) | BIT(8),
		  p->mmio + 0x1080U);
	iowrite8(ioread8(p->mmio + 0x002eU) & ~BIT(3), p->mmio + 0x002eU);
	iowrite8(ioread8(p->mmio + 0x0006U) | BIT(0), p->mmio + 0x0006U);
	iowrite8(ioread8(p->mmio + 0x0005U) & ~0x98U, p->mmio + 0x0005U);
	iowrite8(ioread8(p->mmio + 0x1018U) | BIT(2), p->mmio + 0x1018U);
	iowrite8(ioread8(p->mmio + 0x0005U) | BIT(0), p->mmio + 0x0005U);
	mdelay(2);
	iowrite8(ioread8(p->mmio + 0x0074U) | 0x20U, p->mmio + 0x0074U);
	iowrite8(ioread8(p->mmio + 0x0071U) & ~0x10U, p->mmio + 0x0071U);
	iowrite8(ioread8(p->mmio + 0x0062U) | 0xe0U, p->mmio + 0x0062U);
	iowrite8(ioread8(p->mmio + 0x0061U) & ~0xe0U, p->mmio + 0x0061U);
	iowrite8(ioread8(p->mmio + R_SYS_FUNC_EN) | 0x03U, p->mmio + R_SYS_FUNC_EN);
	iowrite8(ioread8(p->mmio + 0x0003U) | 0xd8U, p->mmio + 0x0003U);
	iowrite8(ioread8(p->mmio + 0x0008U) & ~BIT(4), p->mmio + 0x0008U);
	iowrite8(0xffU, p->mmio + R_CR);
	mdelay(1);
}

static void load_cal_once(struct r8812f_priv *p)
{
	const struct firmware *cal_fw = NULL;

	if (p->cal_loaded ||
	    request_firmware(&cal_fw, RTL8812FE_CAL_NAME, &p->pdev->dev))
		return;
	if (cal_fw->size == sizeof(p->cal) &&
	    rtl8812fe_cal_valid((const struct rtl8812fe_cal *)cal_fw->data,
				cal_fw->size)) {
		memcpy(&p->cal, cal_fw->data, sizeof(p->cal));
		p->cal_loaded = true;
	}
	release_firmware(cal_fw);
}

static int load_fw_and_cal(struct r8812f_priv *p)
{
	const struct firmware *fw = NULL;
	u32 cfg1, ver;
	enum rtl8812fe_result res;
	int rc = 0;

	load_cal_once(p);
	if (ioread16(p->mmio + R_MCUFW_CTRL) == 0xc078U) {
		if (ioread32(p->mmio + R_CR) == 0xeaeaeaeaU)
			ensure_mac_powered_on(p);
		p->fw_ready = true;
		return 0;
	}
	rc = request_firmware(&fw, RTL8812FE_FW_NAME, &p->pdev->dev);
	if (rc)
		return rc;
	cfg1 = ioread32(p->mmio + R_SYS_CFG1);
	ver = (cfg1 >> 12) & 0x0fU;
	p->hw_sm = (struct rtl8812fe_hw){
		.io = &p->hal,
		.send_page = r8812f_send_page,
		.interface_mask = RTL8812FE_PCI_MASK,
		.cut_mask = (u8)(ver <= 5U ? (RTL8812FE_CUT_A << ver) : RTL8812FE_CUT_A),
	};
	res = rtl8812fe_pwr_on(&p->hw_sm);
	if (res == RTL8812FE_OK)
		res = rtl8812fe_fw_load(&p->hw_sm, fw->data, fw->size);
	release_firmware(fw);
	if (res != RTL8812FE_OK) {
		pci_err(p->pdev, "fw bringup failed: res=%d step=%d\n", res, p->hw_sm.step);
		return -EIO;
	}
	p->fw_ready = true;
	return 0;
}

static void free_tx_ring_skbs(struct r8812f_priv *p);

static bool fence_dma_master(struct r8812f_priv *p)
{
	if (p->master_set) {
		pci_clear_master(p->pdev);
		p->master_set = false;
	}
	return pci_wait_for_pending_transaction(p->pdev);
}

static u8 restore_ch_bw(struct r8812f_priv *p)
{
	u8 cch = p->cur_ch ? p->cur_ch : 36U;
	u8 pch = p->cur_pri_ch ? p->cur_pri_ch : cch;
	enum nl80211_chan_width bw = p->cur_ch ? p->cur_bw : NL80211_CHAN_WIDTH_20;
	u8 pri20 = p->cur_ch ? p->cur_pri : 0U;
	u8 pri40 = p->cur_ch ? p->cur_pri40 : 0U;

	if (bw == NL80211_CHAN_WIDTH_20) {
		cch = pch;
		pri20 = 0U;
		pri40 = 0U;
	}
	set_ch_bw(p, cch, pch, pri20, pri40, bw);
	return pch;
}

struct r8812f_stall_info {
	u32 qid;
	u16 pending;
	u16 hw_idx;
	u16 host_idx;
	u16 raw_hw;
	bool invalid;
	unsigned long invalid_cnt;
};

static void clear_bcn_state(struct r8812f_priv *p)
{
	unsigned long flags;

	spin_lock_irqsave(&p->bcn_lock, flags);
	WRITE_ONCE(p->bcn_enabled, false);
	p->bcn_vif = NULL;
	p->bcn_hw_init = false;
	p->bcn_space_hw = 0;
	spin_unlock_irqrestore(&p->bcn_lock, flags);
}

static void quiesce_for_tx_recovery(struct r8812f_priv *p, bool bar_ok)
{
	unsigned long flags;

	ieee80211_stop_queues(p->hw);
	spin_lock_irqsave(&p->himr_lock, flags);
	WRITE_ONCE(p->started, false);
	p->himr0 = 0;
	if (bar_ok) {
		iowrite32(0U, p->mmio + R_HIMR0);
		iowrite32(0U, p->mmio + R_HIMR1);
		(void)ioread32(p->mmio + R_HIMR0);
	}
	spin_unlock_irqrestore(&p->himr_lock, flags);

	if (bar_ok) {
		iowrite32(ioread32(p->mmio + R_PCIE_CTRL) | B_STOP_BCNQ,
			  p->mmio + R_PCIE_CTRL);
		iowrite8(0xffU, p->mmio + R_TXPAUSE);
		iowrite8(B_DIS_TSF_UDT, p->mmio + R_BCN_CTRL);
	}
	sync_tx_submitters(p);
}

static void reset_pcie_dma_ptrs(struct r8812f_priv *p)
{
	u32 pc = ioread32(p->mmio + R_PCIE_CTRL);

	iowrite32(pc | B_PCIE_RST_PTR, p->mmio + R_PCIE_CTRL);
	udelay(10);
	pc &= ~((7U << B_PCIE_MAX_TXDMA_SH) | (7U << B_PCIE_MAX_RXDMA_SH) |
		B_PCIE_RST_PTR);
	pc |= B_RXTAG_MODE | (7U << B_PCIE_MAX_TXDMA_SH) |
	      (7U << B_PCIE_MAX_RXDMA_SH) | B_STOP_BCNQ;
	iowrite32(pc, p->mmio + R_PCIE_CTRL);
	iowrite32(0xffffffffU, p->mmio + 0x0210U);
	iowrite32(0xffffffffU, p->mmio + R_HISR0);
	iowrite32(0xffffffffU, p->mmio + R_HISR1);
}

static bool tx_wd_check_ring(struct r8812f_priv *p, u32 qid,
			     struct r8812f_stall_info *out)
{
	struct r8812f_tx_ring *ring = &p->txq[qid];
	unsigned long timeout = msecs_to_jiffies(R8812F_TX_STALL_TIMEOUT_MS);
	unsigned long flags;
	u16 pending;
	bool stalled;

	spin_lock_irqsave(&ring->lock, flags);
	pending = txq_pending_slots(ring);
	stalled = tx_ring_stalled(pending, jiffies, ring->last_progress_jiffies,
				  timeout);
	spin_unlock_irqrestore(&ring->lock, flags);
	if (!stalled)
		return false;

	reclaim_tx_ring(p, qid);
	spin_lock_irqsave(&ring->lock, flags);
	pending = txq_pending_slots(ring);
	stalled = tx_ring_stalled(pending, jiffies, ring->last_progress_jiffies,
				  timeout);
	if (stalled) {
		*out = (struct r8812f_stall_info){
			.qid = qid,
			.pending = pending,
			.hw_idx = ring->hw_idx,
			.host_idx = ring->host_idx,
			.raw_hw = ring->last_raw_hw_idx,
			.invalid = ring->last_hw_idx_invalid,
			.invalid_cnt = ring->invalid_hw_idx_cnt,
		};
	}
	spin_unlock_irqrestore(&ring->lock, flags);
	return stalled;
}

static bool tx_wd_find_stall(struct r8812f_priv *p, struct r8812f_stall_info *out)
{
	u32 q;

	for (q = 0; q < R8812F_NUM_TXQ; q++) {
		if (tx_wd_check_ring(p, q, out))
			return true;
	}
	return false;
}

static void restart_after_tx_unwind(struct r8812f_priv *p,
				    const struct r8812f_stall_info *st)
{
	unsigned long flags;
	bool bcn_on;

	pci_set_master(p->pdev);
	p->master_set = true;
	reset_pcie_dma_ptrs(p);
	program_rings_hw(p);

	spin_lock_irqsave(&p->bcn_lock, flags);
	p->bcn_hw_init = false;
	p->bcn_space_hw = 0;
	bcn_on = READ_ONCE(p->bcn_enabled) && p->bcn_vif;
	spin_unlock_irqrestore(&p->bcn_lock, flags);

	iowrite16(0x0000U, p->mmio + R_TXPAUSE);
	napi_enable(&p->napi);
	p->napi_enabled = true;
	WRITE_ONCE(p->started, true);
	refresh_himr0(p);
	if (bcn_on)
		queue_work(system_highpri_wq, &p->bcn_work);
	ieee80211_wake_queues(p->hw);
	dev_warn_ratelimited(&p->pdev->dev,
			     "TX q%u stall recovered (pending=%u raw_hw=0x%04x recoveries=%lu)\n",
			     st->qid, st->pending, st->raw_hw, p->tx_recovery_cnt);
}

/* Entered and exited with p->conf_lock held; briefly drops it for NAPI/work sync. */
static bool r8812f_recover_tx_stall_locked(struct r8812f_priv *p,
					   const struct r8812f_stall_info *st)
{
	bool bar_ok = tx_bar_accessible(p);
	bool irq_reg = p->irq_registered;
	bool napi_en = p->napi_enabled;

	p->tx_stall_cnt++;
	dev_warn_ratelimited(&p->pdev->dev,
			     "TX q%u stall detected (pending=%u hw=%u host=%u raw_hw=0x%04x invalid=%u inv_cnt=%lu bar_ok=%u stalls=%lu)\n",
			     st->qid, st->pending, st->hw_idx, st->host_idx,
			     st->raw_hw, st->invalid ? 1U : 0U, st->invalid_cnt,
			     bar_ok ? 1U : 0U, p->tx_stall_cnt);
	quiesce_for_tx_recovery(p, bar_ok);
	/* Claim NAPI teardown under conf_lock; stop() waits on tx_wd_work first. */
	p->napi_enabled = false;
	mutex_unlock(&p->conf_lock);

	if (irq_reg)
		synchronize_irq(p->pdev->irq);
	if (napi_en)
		napi_disable(&p->napi);
	cancel_work_sync(&p->bcn_work);

	mutex_lock(&p->conf_lock);
	if (READ_ONCE(p->stopping))
		return false;
	if (!fence_dma_master(p)) {
		p->dma_quarantined = true;
		pci_err(p->pdev,
			"TX q%u stall DMA fence failed; retaining mapped TX buffers\n",
			st->qid);
		return false;
	}
	free_tx_ring_skbs(p);
	p->dma_quarantined = false;
	if (!bar_ok) {
		pci_err(p->pdev,
			"TX q%u stall on inaccessible BAR; rings unwound, leaving queues stopped\n",
			st->qid);
		return false;
	}
	if (p->tx_stall_consec >= R8812F_TX_STALL_MAX_RECOVERIES) {
		pci_err(p->pdev,
			"TX q%u hit %u consecutive stalls; rings unwound, leaving queues stopped\n",
			st->qid, R8812F_TX_STALL_MAX_RECOVERIES);
		return false;
	}
	p->tx_stall_consec++;
	p->tx_recovery_cnt++;
	restart_after_tx_unwind(p, st);
	return true;
}

static void r8812f_tx_wd_work_fn(struct work_struct *work)
{
	struct r8812f_priv *p = container_of(work, struct r8812f_priv,
					     tx_wd_work.work);
	struct r8812f_stall_info st = { 0 };
	bool rearm;

	mutex_lock(&p->conf_lock);
	if (!READ_ONCE(p->started) || READ_ONCE(p->stopping))
		goto out;
	if (tx_wd_find_stall(p, &st))
		rearm = r8812f_recover_tx_stall_locked(p, &st);
	else
		rearm = READ_ONCE(p->started) && !READ_ONCE(p->stopping);
	if (rearm)
		queue_delayed_work(system_wq, &p->tx_wd_work,
				   msecs_to_jiffies(R8812F_TX_WD_PERIOD_MS));
out:
	mutex_unlock(&p->conf_lock);
}

static int r8812f_clear_quarantine(struct r8812f_priv *p)
{
	if (!p->dma_quarantined)
		return 0;
	if (!fence_dma_master(p)) {
		pci_err(p->pdev, "DMA fence still failing; refusing start\n");
		return -EIO;
	}
	free_tx_ring_skbs(p);
	p->dma_quarantined = false;
	return 0;
}

static int r8812f_start(struct ieee80211_hw *hw)
{
	struct r8812f_priv *p = hw->priv;
	u8 pch;
	int rc;

	mutex_lock(&p->conf_lock);
	if (READ_ONCE(p->started)) {
		rc = 0;
		goto out;
	}
	rc = r8812f_clear_quarantine(p);
	if (rc)
		goto out;
	WRITE_ONCE(p->stopping, false);
	p->tx_stall_consec = 0U;
	clear_bcn_state(p);
	if (!p->master_set) {
		pci_set_master(p->pdev);
		p->master_set = true;
	}
	rc = load_fw_and_cal(p);
	if (rc)
		goto err_master;
	load_bb_rf_tables(p);
	init_llt_and_mac(p);
	program_rings_hw(p);
	write_mac_addr(p, R_MACID, p->mac_addr);
	pch = restore_ch_bw(p);

	iowrite32(0U, p->mmio + R_HIMR0);
	iowrite32(0U, p->mmio + R_HIMR1);
	if (!p->napi_enabled) {
		napi_enable(&p->napi);
		p->napi_enabled = true;
	}
	if (!p->irq_registered) {
		rc = request_irq(p->pdev->irq, r8812f_isr, IRQF_SHARED, DRV_NAME, p);
		if (rc) {
			napi_disable(&p->napi);
			p->napi_enabled = false;
			goto err_master;
		}
		p->irq_registered = true;
	}
	WRITE_ONCE(p->started, true);
	refresh_himr0(p);
	ieee80211_wake_queues(p->hw);
	queue_delayed_work(system_wq, &p->tx_wd_work,
			   msecs_to_jiffies(R8812F_TX_WD_PERIOD_MS));
	pci_info(p->pdev, "started 5GHz CH%u (cch=%u bw=%u pri=%u/%u cal=%u irq=%d)\n",
		 pch, p->cur_ch, p->cur_bw, p->cur_pri, p->cur_pri40,
		 p->cal_loaded, p->pdev->irq);
	goto out;

err_master:
	(void)fence_dma_master(p);
out:
	mutex_unlock(&p->conf_lock);
	return rc;
}

static void r8812f_stop(struct ieee80211_hw *hw, bool suspend)
{
	struct r8812f_priv *p = hw->priv;
	bool was_started;

	(void)suspend;
	mutex_lock(&p->conf_lock);
	WRITE_ONCE(p->stopping, true);
	was_started = READ_ONCE(p->started);
	if (was_started)
		quiesce_for_tx_recovery(p, tx_bar_accessible(p));
	clear_bcn_state(p);
	if (p->irq_registered) {
		free_irq(p->pdev->irq, p);
		p->irq_registered = false;
	}
	mutex_unlock(&p->conf_lock);

	/* Cancel after free_irq() and outside conf_lock to avoid work deadlocks. */
	cancel_delayed_work_sync(&p->tx_wd_work);
	cancel_work_sync(&p->bcn_work);
	cancel_delayed_work_sync(&p->rssi_work);

	mutex_lock(&p->conf_lock);
	if (p->napi_enabled) {
		napi_disable(&p->napi);
		p->napi_enabled = false;
	}
	if (fence_dma_master(p)) {
		free_tx_ring_skbs(p);
		p->dma_quarantined = false;
	} else {
		p->dma_quarantined = true;
		pci_err(p->pdev, "DMA fence failed during stop; retaining TX SKBs\n");
	}
	if (was_started)
		pci_info(p->pdev,
			 "stopped (rx_ok=%lu rx_err=%lu tx_ok=%ld tx_stall=%lu tx_recov=%lu bcn_ok=%lu bcn_err=%lu)\n",
			 p->rx_ok_cnt, p->rx_err_cnt,
			 atomic_long_read(&p->tx_ok_cnt),
			 p->tx_stall_cnt, p->tx_recovery_cnt,
			 p->bcn_ok_cnt, p->bcn_err_cnt);
	mutex_unlock(&p->conf_lock);
}

static void stop_beacon_locked(struct r8812f_priv *p, struct ieee80211_vif *vif)
{
	struct r8812f_vif *rvif = (struct r8812f_vif *)vif->drv_priv;
	unsigned long flags;
	bool detached = false;

	spin_lock_irqsave(&p->bcn_lock, flags);
	rvif->bcn_en = false;
	if (p->bcn_vif == vif) {
		WRITE_ONCE(p->bcn_enabled, false);
		p->bcn_vif = NULL;
		p->bcn_hw_init = false;
		p->bcn_space_hw = 0;
		detached = true;
	}
	spin_unlock_irqrestore(&p->bcn_lock, flags);
	if (detached && READ_ONCE(p->started)) {
		iowrite32(ioread32(p->mmio + R_PCIE_CTRL) | B_STOP_BCNQ, p->mmio + R_PCIE_CTRL);
		iowrite8(B_DIS_TSF_UDT, p->mmio + R_BCN_CTRL);
		refresh_himr0(p);
	}
}

static int r8812f_add_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct r8812f_priv *p = hw->priv;
	struct r8812f_vif *rvif = (struct r8812f_vif *)vif->drv_priv;
	u8 port;
	int rc = 0;

	if (vif->type == NL80211_IFTYPE_AP)
		port = 0U;
	else if (vif->type == NL80211_IFTYPE_STATION)
		port = 1U;
	else
		return -EOPNOTSUPP;

	mutex_lock(&p->conf_lock);
	if (!READ_ONCE(p->started)) {
		rc = -ENODEV;
		goto out;
	}
	if (p->vifs[port]) {
		rc = -ENOSPC;
		goto out;
	}
	memset(rvif, 0, sizeof(*rvif));
	rvif->vif = vif;
	rvif->port = port;
	rvif->active = true;
	p->vifs[port] = rvif;
	write_mac_addr(p, port == 0U ? R_MACID : R_MACID1, vif->addr);
	if (port == 0U) {
		write_mac_addr(p, R_BSSID, vif->addr);
		set_port_msr(p, 0U, 3U);
	} else {
		set_port_msr(p, 1U, 0U);
	}
out:
	mutex_unlock(&p->conf_lock);
	return rc;
}

static void r8812f_remove_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	static const u8 zero_mac[ETH_ALEN] = { 0 };
	struct r8812f_priv *p = hw->priv;
	struct r8812f_vif *rvif = (struct r8812f_vif *)vif->drv_priv;
	u8 port = rvif->port;

	mutex_lock(&p->conf_lock);
	if (p->bcn_vif == vif)
		stop_beacon_locked(p, vif);
	if (port < R8812F_MAX_VIFS && p->vifs[port] == rvif) {
		p->vifs[port] = NULL;
		if (READ_ONCE(p->started)) {
			set_port_msr(p, port, 0U);
			write_mac_addr(p, port == 0U ? R_MACID : R_MACID1, zero_mac);
			write_mac_addr(p, port == 0U ? R_BSSID : R_BSSID1, zero_mac);
		}
	}
	rvif->bcn_en = false;
	rvif->active = false;
	rvif->vif = NULL;
	mutex_unlock(&p->conf_lock);
}

static void pri_idx_from_chandef(const struct cfg80211_chan_def *cd,
				 u8 *pri20, u8 *pri40)
{
	u8 hw_bw = hw_bw_from_chan_width(cd->width);
	u32 cf1 = cd->center_freq1 ? cd->center_freq1 : cd->chan->center_freq;

	(void)rtl8812fe_tx_pri_idx(hw_bw, cd->chan->center_freq, cf1, pri20, pri40);
}

static int r8812f_config(struct ieee80211_hw *hw, int radio_idx, u32 changed)
{
	struct r8812f_priv *p = hw->priv;
	const struct cfg80211_chan_def *cd = &hw->conf.chandef;

	(void)radio_idx;
	mutex_lock(&p->conf_lock);
	if ((changed & IEEE80211_CONF_CHANGE_CHANNEL) && READ_ONCE(p->started) && cd->chan) {
		u8 pch = (u8)ieee80211_frequency_to_channel(cd->chan->center_freq);
		u8 cch = cd->center_freq1 ?
			 (u8)ieee80211_frequency_to_channel(cd->center_freq1) : pch;
		u8 pri20, pri40;

		if (!cch)
			cch = pch;
		pri_idx_from_chandef(cd, &pri20, &pri40);
		set_ch_bw(p, cch, pch, pri20, pri40, cd->width);
		if (READ_ONCE(p->bcn_enabled))
			queue_work(system_highpri_wq, &p->bcn_work);
	}
	mutex_unlock(&p->conf_lock);
	return 0;
}

static void start_beacon_locked(struct r8812f_priv *p, struct ieee80211_vif *vif)
{
	struct r8812f_vif *rvif = (struct r8812f_vif *)vif->drv_priv;
	unsigned long flags;

	spin_lock_irqsave(&p->bcn_lock, flags);
	if (p->bcn_vif != vif)
		p->bcn_hw_init = false;
	rvif->bcn_en = true;
	p->bcn_vif = vif;
	WRITE_ONCE(p->bcn_enabled, true);
	spin_unlock_irqrestore(&p->bcn_lock, flags);
	refresh_himr0(p);
	queue_work(system_highpri_wq, &p->bcn_work);
}

static bool vif_attached(const struct r8812f_priv *p, const struct r8812f_vif *rvif)
{
	return READ_ONCE(p->started) && rvif->port < R8812F_MAX_VIFS &&
	       p->vifs[rvif->port] == rvif;
}

static void bss_update_beacon(struct r8812f_priv *p, struct ieee80211_vif *vif,
			      const struct ieee80211_bss_conf *info, u64 changed)
{
	struct r8812f_vif *rvif = (struct r8812f_vif *)vif->drv_priv;

	if (vif->type != NL80211_IFTYPE_AP || rvif->port != 0U || p->vifs[0] != rvif)
		return;
	if (changed & BSS_CHANGED_BEACON_INT)
		p->bcn_int = clamp_t(u16, info->beacon_int ? info->beacon_int : 100U, 20U, 1000U);
	if (changed & BSS_CHANGED_BEACON_ENABLED) {
		if (info->enable_beacon)
			start_beacon_locked(p, vif);
		else
			stop_beacon_locked(p, vif);
	} else if ((changed & BSS_CHANGED_BEACON) && bcn_ready(p, vif)) {
		queue_work(system_highpri_wq, &p->bcn_work);
	}
}

static void r8812f_bss_info_changed(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
				    struct ieee80211_bss_conf *info, u64 changed)
{
	struct r8812f_priv *p = hw->priv;
	struct r8812f_vif *rvif = (struct r8812f_vif *)vif->drv_priv;

	mutex_lock(&p->conf_lock);
	if (!vif_attached(p, rvif)) {
		mutex_unlock(&p->conf_lock);
		return;
	}
	if ((changed & BSS_CHANGED_BSSID) && info->bssid)
		write_mac_addr(p, rvif->port == 0U ? R_BSSID : R_BSSID1, info->bssid);
	if ((changed & BSS_CHANGED_ASSOC) && vif->type == NL80211_IFTYPE_STATION)
		set_port_msr(p, rvif->port, vif->cfg.assoc ? 2U : 0U);
	if (changed & (BSS_CHANGED_BEACON_INT | BSS_CHANGED_BEACON_ENABLED |
		       BSS_CHANGED_BEACON))
		bss_update_beacon(p, vif, info, changed);
	mutex_unlock(&p->conf_lock);
}

static void r8812f_configure_filter(struct ieee80211_hw *hw, unsigned int changed,
				    unsigned int *total, u64 mc)
{
	struct r8812f_priv *p = hw->priv;
	u32 rcr = B_RCR_ACCEPT_BASE;

	(void)changed;
	(void)mc;
	*total &= (FIF_ALLMULTI | FIF_OTHER_BSS | FIF_BCN_PRBRESP_PROMISC | FIF_PROBE_REQ);
	if (*total & FIF_OTHER_BSS)
		rcr |= BIT(0);
	mutex_lock(&p->conf_lock);
	p->rcr = rcr;
	if (READ_ONCE(p->started))
		iowrite32(rcr, p->mmio + R_RCR);
	mutex_unlock(&p->conf_lock);
}

static u8 vht_mcs_from_code(u16 code)
{
	if (code == 2U)
		return 9U;
	if (code == 1U)
		return 8U;
	return 7U;
}

static u8 sta_vht_max_mcs(const struct ieee80211_sta *sta, u8 nss)
{
	u16 map = le16_to_cpu(sta->deflink.vht_cap.vht_mcs.rx_mcs_map);
	u16 code = (u16)((map >> ((nss - 1U) * 2U)) & 0x03U);
	int cap = READ_ONCE(vht_max_mcs);
	u8 max_mcs;

	if (code == 3U && nss > 1U)
		code = map & 0x03U;
	max_mcs = vht_mcs_from_code(code);
	if (cap >= 0 && cap <= 9 && max_mcs > (u8)cap)
		max_mcs = (u8)cap;
	return max_mcs;
}

static u8 sta_ra_bw(const struct r8812f_priv *p, const struct ieee80211_sta *sta)
{
	u8 ch_bw = hw_bw_from_chan_width(READ_ONCE(p->cur_bw));
	u8 sta_bw = RTL8812FE_BW_20MHZ;

	if (sta->deflink.bandwidth >= IEEE80211_STA_RX_BW_80)
		sta_bw = RTL8812FE_BW_80MHZ;
	else if (sta->deflink.bandwidth == IEEE80211_STA_RX_BW_40)
		sta_bw = RTL8812FE_BW_40MHZ;
	return sta_bw > ch_bw ? ch_bw : sta_bw;
}

static bool sta_ra_sgi(const struct ieee80211_sta *sta, u8 bw)
{
	if (bw == RTL8812FE_BW_80MHZ)
		return !!(sta->deflink.vht_cap.cap & IEEE80211_VHT_CAP_SHORT_GI_80);
	if (bw == RTL8812FE_BW_40MHZ)
		return !!(sta->deflink.ht_cap.cap & IEEE80211_HT_CAP_SGI_40);
	return !!(sta->deflink.ht_cap.cap & IEEE80211_HT_CAP_SGI_20);
}

static void r8812f_fill_sta_ra_params(const struct r8812f_priv *p,
				      const struct ieee80211_sta *sta,
				      u8 macid,
				      struct rtl8812fe_h2c_ra_params *out)
{
	bool is_vht = sta->deflink.vht_cap.vht_supported;
	bool is_ht = sta->deflink.ht_cap.ht_supported;
	u8 nss = clamp_t(u8, sta->deflink.rx_nss ? sta->deflink.rx_nss : 1U, 1U, 2U);
	u8 bw = sta_ra_bw(p, sta);
	u8 max_mcs = 7U;
	bool ldpc = false;
	bool stbc = false;

	if (is_vht) {
		max_mcs = sta_vht_max_mcs(sta, nss);
		ldpc = !!(sta->deflink.vht_cap.cap & IEEE80211_VHT_CAP_RXLDPC);
		stbc = !!(sta->deflink.vht_cap.cap & IEEE80211_VHT_CAP_RXSTBC_MASK);
	} else if (is_ht) {
		if (nss >= 2U && sta->deflink.ht_cap.mcs.rx_mask[1])
			max_mcs = 15U;
		ldpc = !!(sta->deflink.ht_cap.cap & IEEE80211_HT_CAP_LDPC_CODING);
		stbc = !!(sta->deflink.ht_cap.cap & IEEE80211_HT_CAP_RX_STBC);
	}
	*out = (struct rtl8812fe_h2c_ra_params){
		.macid = macid,
		.bw = bw,
		.is_vht = is_vht,
		.is_ht = is_ht,
		.nss = nss,
		.max_mcs = max_mcs,
		.sgi = (is_ht || is_vht) ? sta_ra_sgi(sta, bw) : false,
		.ldpc = ldpc,
		.stbc = stbc,
	};
}

static int r8812f_h2c_wait_slot(const struct r8812f_priv *p, u8 slot)
{
	u8 mask = (u8)BIT(slot);
	u32 i;

	for (i = 0; i < R8812F_H2C_POLL_MAX; i++) {
		u8 busy = ioread8(p->mmio + RTL8812FE_REG_HMETFR);

		if (busy == 0xffU || busy == 0xeaU)
			return -EIO;
		if (!(busy & mask))
			return 0;
		udelay(R8812F_H2C_POLL_US);
	}
	return -ETIMEDOUT;
}

static int r8812f_h2c_write_locked(struct r8812f_priv *p,
				   const u8 pkt[RTL8812FE_H2C_PKT_LEN],
				   u8 *slot_out)
{
	u16 box_reg, ext_reg;
	u8 slot;
	int rc;

	if (!READ_ONCE(p->started) || !READ_ONCE(p->fw_ready))
		return -ENODEV;
	slot = p->h2c_box_idx & (RTL8812FE_H2C_MAX_HMEBOX - 1U);
	*slot_out = slot;
	if (rtl8812fe_h2c_box_regs(slot, &box_reg, &ext_reg) != RTL8812FE_H2C_OK)
		return -EINVAL;
	rc = r8812f_h2c_wait_slot(p, slot);
	if (rc)
		return rc;
	/* Write extended word (bytes 4..7) first; base word triggers FW. */
	iowrite32(rtl8812fe_get32(pkt + 4), p->mmio + ext_reg);
	wmb();
	iowrite32(rtl8812fe_get32(pkt), p->mmio + box_reg);
	p->h2c_box_idx = (u8)((slot + 1U) & (RTL8812FE_H2C_MAX_HMEBOX - 1U));
	return 0;
}

static int r8812f_h2c_send_pkt(struct r8812f_priv *p,
			       const u8 pkt[RTL8812FE_H2C_PKT_LEN])
{
	unsigned long flags;
	u8 slot = 0U;
	int rc;

	spin_lock_irqsave(&p->h2c_lock, flags);
	rc = r8812f_h2c_write_locked(p, pkt, &slot);
	if (rc) {
		p->h2c_tx_err_cnt++;
	} else {
		p->h2c_tx_ok_cnt++;
		if (pkt[0] == RTL8812FE_H2C_CMD_RSSI_SETTING)
			p->h2c_rssi_ok_cnt++;
	}
	spin_unlock_irqrestore(&p->h2c_lock, flags);
	if (rc)
		dev_warn_ratelimited(&p->pdev->dev,
				     "H2C cmd 0x%02x slot %u failed: %d\n",
				     pkt[0], slot, rc);
	return rc;
}

static int r8812f_h2c_send_sta_ra(struct r8812f_priv *p,
				  const struct ieee80211_sta *sta)
{
	const struct r8812f_sta *rsta = (const struct r8812f_sta *)sta->drv_priv;
	struct rtl8812fe_h2c_ra_params params;
	u8 pkt[RTL8812FE_H2C_PKT_LEN];
	enum rtl8812fe_h2c_status st;

	bool valid = READ_ONCE(rsta->valid);
	u8 macid = READ_ONCE(rsta->macid);

	if (!valid || !macid || macid > RTL8812FE_H2C_MAX_MACID) {
		unsigned long flags;

		spin_lock_irqsave(&p->h2c_lock, flags);
		p->h2c_tx_err_cnt++;
		spin_unlock_irqrestore(&p->h2c_lock, flags);
		return -EINVAL;
	}
	r8812f_fill_sta_ra_params(p, sta, macid, &params);
	st = rtl8812fe_h2c_build_ra_pkt(&params, pkt);
	if (st != RTL8812FE_H2C_OK) {
		unsigned long flags;

		spin_lock_irqsave(&p->h2c_lock, flags);
		p->h2c_tx_err_cnt++;
		spin_unlock_irqrestore(&p->h2c_lock, flags);
		dev_warn_ratelimited(&p->pdev->dev,
				     "H2C RA build failed macid=%u st=%d\n",
				     rsta->macid, st);
		return -EINVAL;
	}
	return r8812f_h2c_send_pkt(p, pkt);
}

static int r8812f_current_rssi_dbm(const struct r8812f_priv *p, int fallback_dbm)
{
	s8 rssi = READ_ONCE(p->last_rx_rssi);

	if (rssi >= RTL8812FE_RX_RSSI_MIN_DBM && rssi <= RTL8812FE_RX_RSSI_MAX_DBM)
		return (int)rssi;
	return fallback_dbm;
}

static int r8812f_h2c_send_rssi(struct r8812f_priv *p, u8 macid,
				int rssi_dbm, bool is_ra_reset)
{
	u8 pkt[RTL8812FE_H2C_PKT_LEN];
	enum rtl8812fe_h2c_status st;

	if (!macid || macid > RTL8812FE_H2C_MAX_MACID)
		return -EINVAL;
	st = rtl8812fe_h2c_build_rssi_pkt(macid, rssi_dbm, is_ra_reset, pkt);
	if (st != RTL8812FE_H2C_OK)
		return -EINVAL;
	return r8812f_h2c_send_pkt(p, pkt);
}

static void r8812f_rssi_work_fn(struct work_struct *work)
{
	struct r8812f_priv *p = container_of(work, struct r8812f_priv,
					     rssi_work.work);
	unsigned long id;
	bool any = false;
	int rssi_dbm;

	mutex_lock(&p->conf_lock);
	if (!READ_ONCE(p->started) || !READ_ONCE(h2c_ra_enable))
		goto out;
	rssi_dbm = r8812f_current_rssi_dbm(p, 0);
	for_each_set_bit(id, p->assoc_map, RTL8812FE_H2C_MAX_MACID + 1U) {
		any = true;
		if (rssi_dbm)
			(void)r8812f_h2c_send_rssi(p, (u8)id, rssi_dbm, false);
	}
	if (any)
		queue_delayed_work(system_wq, &p->rssi_work,
				   msecs_to_jiffies(R8812F_RSSI_PERIOD_MS));
out:
	mutex_unlock(&p->conf_lock);
}

static void r8812f_sta_assoc(struct r8812f_priv *p, const struct ieee80211_sta *sta)
{
	struct r8812f_sta *rsta = (struct r8812f_sta *)sta->drv_priv;
	u8 macid;

	mutex_lock(&p->conf_lock);
	macid = READ_ONCE(rsta->macid);
	if (READ_ONCE(rsta->valid) && macid && macid <= RTL8812FE_H2C_MAX_MACID)
		set_bit(macid, p->assoc_map);
	if (READ_ONCE(h2c_ra_enable) && !r8812f_h2c_send_sta_ra(p, sta)) {
		int dbm = r8812f_current_rssi_dbm(p, -60);

		WRITE_ONCE(rsta->ra_cfg_sent, true);
		(void)r8812f_h2c_send_rssi(p, macid, dbm, true);
		queue_delayed_work(system_wq, &p->rssi_work,
				   msecs_to_jiffies(R8812F_RSSI_PERIOD_MS));
	}
	mutex_unlock(&p->conf_lock);
}

static void r8812f_sta_disassoc(struct r8812f_priv *p, const struct ieee80211_sta *sta)
{
	struct r8812f_sta *rsta = (struct r8812f_sta *)sta->drv_priv;
	u8 macid;

	mutex_lock(&p->conf_lock);
	macid = READ_ONCE(rsta->macid);
	if (macid && macid <= RTL8812FE_H2C_MAX_MACID)
		clear_bit(macid, p->assoc_map);
	WRITE_ONCE(rsta->ra_cfg_sent, false);
	mutex_unlock(&p->conf_lock);
}

static int r8812f_sta_add(const struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			  struct ieee80211_sta *sta)
{
	struct r8812f_priv *p = hw->priv;
	struct r8812f_sta *rsta = (struct r8812f_sta *)sta->drv_priv;
	unsigned long id;

	(void)vif;
	mutex_lock(&p->conf_lock);
	id = find_next_zero_bit(p->macid_map, RTL8812FE_H2C_MAX_MACID + 1U, 1U);
	if (id > RTL8812FE_H2C_MAX_MACID) {
		mutex_unlock(&p->conf_lock);
		return -ENOSPC;
	}
	set_bit(id, p->macid_map);
	rsta->macid = (u8)id;
	WRITE_ONCE(rsta->ampdu_tid_mask, 0);
	memset(rsta->ampdu_max_agg, 0, sizeof(rsta->ampdu_max_agg));
	WRITE_ONCE(rsta->ra_cfg_sent, false);
	WRITE_ONCE(rsta->valid, true);
	mutex_unlock(&p->conf_lock);
	return 0;
}

static int r8812f_sta_remove(const struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			     struct ieee80211_sta *sta)
{
	struct r8812f_priv *p = hw->priv;
	struct r8812f_sta *rsta = (struct r8812f_sta *)sta->drv_priv;
	unsigned int active;

	(void)vif;
	mutex_lock(&p->conf_lock);
	active = hweight16(READ_ONCE(rsta->ampdu_tid_mask));
	if (active)
		p->ampdu_active_cnt = p->ampdu_active_cnt > active ?
			p->ampdu_active_cnt - active : 0UL;
	smp_store_release(&rsta->ampdu_tid_mask, 0);
	if (rsta->valid && rsta->macid && rsta->macid <= RTL8812FE_H2C_MAX_MACID) {
		clear_bit(rsta->macid, p->assoc_map);
		clear_bit(rsta->macid, p->macid_map);
	}
	WRITE_ONCE(rsta->ra_cfg_sent, false);
	WRITE_ONCE(rsta->valid, false);
	WRITE_ONCE(rsta->macid, 0U);
	mutex_unlock(&p->conf_lock);
	return 0;
}

static int r8812f_sta_state(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			    struct ieee80211_sta *sta,
			    enum ieee80211_sta_state old_state,
			    enum ieee80211_sta_state new_state)
{
	if (old_state == IEEE80211_STA_NOTEXIST && new_state == IEEE80211_STA_NONE)
		return r8812f_sta_add(hw, vif, sta);
	if (old_state == IEEE80211_STA_NONE && new_state == IEEE80211_STA_NOTEXIST)
		return r8812f_sta_remove(hw, vif, sta);
	if (old_state == IEEE80211_STA_AUTH && new_state == IEEE80211_STA_ASSOC)
		r8812f_sta_assoc(hw->priv, sta);
	else if (old_state == IEEE80211_STA_ASSOC && new_state == IEEE80211_STA_AUTH)
		r8812f_sta_disassoc(hw->priv, sta);
	return 0;
}

static int r8812f_conf_tx(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			  unsigned int link_id, u16 ac,
			  const struct ieee80211_tx_queue_params *params)
{
	(void)hw;
	(void)vif;
	(void)link_id;
	(void)ac;
	(void)params;
	return 0;
}

static u64 r8812f_get_tsf(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct r8812f_priv *p = hw->priv;
	u32 lo, hi;

	(void)vif;
	if (!READ_ONCE(p->started))
		return 0;
	hi = ioread32(p->mmio + R_TSFTR + 4U);
	lo = ioread32(p->mmio + R_TSFTR);
	if (hi != ioread32(p->mmio + R_TSFTR + 4U)) {
		hi = ioread32(p->mmio + R_TSFTR + 4U);
		lo = ioread32(p->mmio + R_TSFTR);
	}
	return ((u64)hi << 32) | lo;
}

static void r8812f_set_tsf(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u64 tsf)
{
	struct r8812f_priv *p = hw->priv;

	(void)vif;
	if (!READ_ONCE(p->started))
		return;
	iowrite32((u32)tsf, p->mmio + R_TSFTR);
	iowrite32((u32)(tsf >> 32), p->mmio + R_TSFTR + 4U);
}

static void r8812f_reset_tsf(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct r8812f_priv *p = hw->priv;

	(void)vif;
	if (!READ_ONCE(p->started))
		return;
	iowrite8(0x01U, p->mmio + R_DUAL_TSF_RST);
}

static int ampdu_tx_start(const struct r8812f_priv *p,
			  const struct ieee80211_ampdu_params *params)
{
	const struct r8812f_sta *rsta = params->sta ?
		(const struct r8812f_sta *)params->sta->drv_priv : NULL;

	if (params->tid >= 8U || !rsta || !READ_ONCE(rsta->valid))
		return -EINVAL;
	if (!READ_ONCE(p->started))
		return -ENODEV;
	return IEEE80211_AMPDU_TX_START_IMMEDIATE;
}

static int ampdu_tx_op(struct r8812f_priv *p, const struct ieee80211_ampdu_params *params)
{
	struct r8812f_sta *rsta = params->sta ?
		(struct r8812f_sta *)params->sta->drv_priv : NULL;
	u16 tid = params->tid;
	u8 factor, max_agg;

	if (tid >= 8U || !rsta)
		return -EINVAL;
	factor = min_t(u8, params->sta->deflink.ht_cap.ampdu_factor, 3U);
	max_agg = (u8)min_t(u32, (1U << (3U + factor)) - 1U, 31U);
	if (params->buf_size)
		max_agg = min_t(u8, max_agg, min_t(u16, params->buf_size, 31U));
	mutex_lock(&p->conf_lock);
	if (!READ_ONCE(rsta->valid)) {
		mutex_unlock(&p->conf_lock);
		return -EINVAL;
	}
	WRITE_ONCE(rsta->ampdu_max_agg[tid], max_t(u8, max_agg, 1U));
	if (!(READ_ONCE(rsta->ampdu_tid_mask) & BIT(tid))) {
		p->ampdu_active_cnt++;
		/* Publish ampdu_max_agg[tid] before enabling the TID bit for TX. */
		smp_store_release(&rsta->ampdu_tid_mask,
				  READ_ONCE(rsta->ampdu_tid_mask) | BIT(tid));
	}
	mutex_unlock(&p->conf_lock);
	return 0;
}

static void ampdu_tx_stop(struct r8812f_priv *p, const struct ieee80211_ampdu_params *params)
{
	struct r8812f_sta *rsta = params->sta ?
		(struct r8812f_sta *)params->sta->drv_priv : NULL;
	u16 tid = params->tid;

	if (tid >= 8U || !rsta)
		return;
	mutex_lock(&p->conf_lock);
	if (READ_ONCE(rsta->ampdu_tid_mask) & BIT(tid)) {
		smp_store_release(&rsta->ampdu_tid_mask,
				  READ_ONCE(rsta->ampdu_tid_mask) & ~BIT(tid));
		if (p->ampdu_active_cnt)
			p->ampdu_active_cnt--;
	}
	mutex_unlock(&p->conf_lock);
}

static void ampdu_tx_stop_cb(struct r8812f_priv *p, struct ieee80211_vif *vif,
			     const struct ieee80211_ampdu_params *params)
{
	ampdu_tx_stop(p, params);
	if (params->sta && params->tid < 8U)
		ieee80211_stop_tx_ba_cb_irqsafe(vif, params->sta->addr, params->tid);
}

static int r8812f_ampdu_action(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			       struct ieee80211_ampdu_params *params)
{
	struct r8812f_priv *p = hw->priv;

	switch (params->action) {
	case IEEE80211_AMPDU_RX_START:
	case IEEE80211_AMPDU_RX_STOP:
		return 0;
	case IEEE80211_AMPDU_TX_START:
		return ampdu_tx_start(p, params);
	case IEEE80211_AMPDU_TX_OPERATIONAL:
		return ampdu_tx_op(p, params);
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		ampdu_tx_stop(p, params);
		return 0;
	case IEEE80211_AMPDU_TX_STOP_CONT:
		ampdu_tx_stop_cb(p, vif, params);
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

static const struct ieee80211_ops r8812f_ops = {
	.tx = r8812f_tx,
	.wake_tx_queue = ieee80211_handle_wake_tx_queue,
	.start = r8812f_start,
	.stop = r8812f_stop,
	.add_interface = r8812f_add_interface,
	.remove_interface = r8812f_remove_interface,
	.config = r8812f_config,
	.bss_info_changed = r8812f_bss_info_changed,
	.configure_filter = r8812f_configure_filter,
	.sta_state = r8812f_sta_state,
	.conf_tx = r8812f_conf_tx,
	.ampdu_action = r8812f_ampdu_action,
	.add_chanctx = ieee80211_emulate_add_chanctx,
	.remove_chanctx = ieee80211_emulate_remove_chanctx,
	.change_chanctx = ieee80211_emulate_change_chanctx,
	.switch_vif_chanctx = ieee80211_emulate_switch_vif_chanctx,
	.get_tsf = r8812f_get_tsf,
	.set_tsf = r8812f_set_tsf,
	.reset_tsf = r8812f_reset_tsf,
};

static int alloc_dma_rings(struct r8812f_priv *p)
{
	struct device *dev = &p->pdev->dev;
	u32 q, i;

	p->bcn_bd = dma_alloc_coherent(dev, sizeof(*p->bcn_bd), &p->bcn_bd_dma, GFP_KERNEL);
	p->bcn_buf = dma_alloc_coherent(dev, RTL8812FE_TXPAGE_MAX_FRAME,
					&p->bcn_buf_dma, GFP_KERNEL);
	p->rx.bd = dma_alloc_coherent(dev, RTL8812FE_RX_RING_SIZE * sizeof(*p->rx.bd),
				      &p->rx.bd_dma, GFP_KERNEL);
	if (!p->bcn_bd || !p->bcn_buf || !p->rx.bd)
		return -ENOMEM;

	for (i = 0; i < RTL8812FE_RX_RING_SIZE; i++) {
		struct sk_buff *skb = dev_alloc_skb(R8812F_RX_BUF_SZ);
		dma_addr_t dma;

		if (!skb)
			return -ENOMEM;
		dma = dma_map_single(dev, skb->data, R8812F_RX_BUF_SZ, DMA_FROM_DEVICE);
		if (dma_mapping_error(dev, dma)) {
			dev_kfree_skb_any(skb);
			return -ENOMEM;
		}
		p->rx.skb[i] = skb;
		p->rx.skb_dma[i] = dma;
		(void)rtl8812fe_rxbd_init(&p->rx.bd[i], (u32)dma, R8812F_RX_BUF_SZ);
	}

	for (q = 0; q < R8812F_NUM_TXQ; q++) {
		struct r8812f_tx_ring *ring = &p->txq[q];

		ring->reg_idx = txq_idx[q];
		ring->bd = dma_alloc_coherent(dev, R8812F_TX_RING_SZ * sizeof(*ring->bd),
					      &ring->bd_dma, GFP_KERNEL);
		ring->desc = dma_alloc_coherent(dev, R8812F_TX_RING_SZ * sizeof(*ring->desc),
						&ring->desc_dma, GFP_KERNEL);
		if (!ring->bd || !ring->desc)
			return -ENOMEM;
	}
	return 0;
}

static void free_tx_ring_skbs(struct r8812f_priv *p)
{
	struct device *dev = &p->pdev->dev;
	u32 q, i;

	for (q = 0; q < R8812F_NUM_TXQ; q++) {
		struct r8812f_tx_ring *ring = &p->txq[q];
		unsigned long flags;

		spin_lock_irqsave(&ring->lock, flags);
		for (i = 0; i < R8812F_TX_RING_SZ; i++) {
			if (!ring->skb[i])
				continue;
			dma_unmap_single(dev, ring->skb_dma[i],
					 ring->skb[i]->len, DMA_TO_DEVICE);
			ieee80211_free_txskb(p->hw, ring->skb[i]);
			ring->skb[i] = NULL;
			ring->skb_dma[i] = 0;
		}
		ring->host_idx = 0;
		ring->hw_idx = 0;
		ring->last_hw_idx_invalid = false;
		ring->last_progress_jiffies = jiffies;
		spin_unlock_irqrestore(&ring->lock, flags);
	}
}

static void free_tx_rings(struct r8812f_priv *p)
{
	struct device *dev = &p->pdev->dev;
	u32 q;

	free_tx_ring_skbs(p);
	for (q = 0; q < R8812F_NUM_TXQ; q++) {
		struct r8812f_tx_ring *ring = &p->txq[q];

		if (ring->desc) {
			dma_free_coherent(dev, R8812F_TX_RING_SZ * sizeof(*ring->desc),
					  ring->desc, ring->desc_dma);
			ring->desc = NULL;
		}
		if (ring->bd) {
			dma_free_coherent(dev, R8812F_TX_RING_SZ * sizeof(*ring->bd),
					  ring->bd, ring->bd_dma);
			ring->bd = NULL;
		}
	}
}

static void free_dma_rings(struct r8812f_priv *p)
{
	struct device *dev = &p->pdev->dev;
	u32 i;

	free_tx_rings(p);
	for (i = 0; i < RTL8812FE_RX_RING_SIZE; i++) {
		if (!p->rx.skb[i])
			continue;
		dma_unmap_single(dev, p->rx.skb_dma[i],
				 R8812F_RX_BUF_SZ, DMA_FROM_DEVICE);
		dev_kfree_skb_any(p->rx.skb[i]);
		p->rx.skb[i] = NULL;
		p->rx.skb_dma[i] = 0;
	}
	if (p->rx.bd) {
		dma_free_coherent(dev, RTL8812FE_RX_RING_SIZE * sizeof(*p->rx.bd),
				  p->rx.bd, p->rx.bd_dma);
		p->rx.bd = NULL;
	}
	if (p->bcn_buf) {
		dma_free_coherent(dev, RTL8812FE_TXPAGE_MAX_FRAME,
				  p->bcn_buf, p->bcn_buf_dma);
		p->bcn_buf = NULL;
	}
	if (p->bcn_bd) {
		dma_free_coherent(dev, sizeof(*p->bcn_bd), p->bcn_bd, p->bcn_bd_dma);
		p->bcn_bd = NULL;
	}
}

static void init_band_5g(struct r8812f_priv *p)
{
	memcpy(p->channels, r8812f_5g_channels, sizeof(p->channels));
	memcpy(p->rates, r8812f_5g_rates, sizeof(p->rates));
	p->band_5ghz.n_channels = ARRAY_SIZE(p->channels);
	p->band_5ghz.channels = p->channels;
	p->band_5ghz.n_bitrates = ARRAY_SIZE(p->rates);
	p->band_5ghz.bitrates = p->rates;
	p->band_5ghz.ht_cap.ht_supported = true;
	p->band_5ghz.ht_cap.cap = IEEE80211_HT_CAP_SUP_WIDTH_20_40 |
				  IEEE80211_HT_CAP_SGI_20 | IEEE80211_HT_CAP_SGI_40;
	p->band_5ghz.ht_cap.ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K;
	p->band_5ghz.ht_cap.ampdu_density = IEEE80211_HT_MPDU_DENSITY_8;
	p->band_5ghz.ht_cap.mcs.rx_mask[0] = 0xffU;
	p->band_5ghz.ht_cap.mcs.rx_mask[1] = 0xffU;
	p->band_5ghz.ht_cap.mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED;
	p->band_5ghz.vht_cap.vht_supported = true;
	p->band_5ghz.vht_cap.cap = IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_11454 |
				   IEEE80211_VHT_CAP_SHORT_GI_80 |
				   IEEE80211_VHT_CAP_RXLDPC |
				   (3U << IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT);
	p->band_5ghz.vht_cap.vht_mcs.rx_mcs_map = cpu_to_le16(0xfffaU);
	p->band_5ghz.vht_cap.vht_mcs.tx_mcs_map = cpu_to_le16(0xfffaU);
}

static void r8812f_setup_wiphy(struct pci_dev *pdev, struct ieee80211_hw *hw,
			       struct r8812f_priv *p)
{
	int rc;

	rc = of_get_mac_address(pdev->dev.of_node, p->mac_addr);
	if (rc || !is_valid_ether_addr(p->mac_addr)) {
		eth_random_addr(p->mac_addr);
		pci_warn(pdev, "no DT MAC, using local address\n");
	}
	SET_IEEE80211_PERM_ADDR(hw, p->mac_addr);
	init_band_5g(p);
	hw->wiphy->bands[NL80211_BAND_5GHZ] = &p->band_5ghz;
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_AP) | BIT(NL80211_IFTYPE_STATION);
	hw->wiphy->iface_combinations = r8812f_combs;
	hw->wiphy->n_iface_combinations = ARRAY_SIZE(r8812f_combs);
	hw->wiphy->max_scan_ssids = 4;
	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, AMPDU_AGGREGATION);
	ieee80211_hw_set(hw, SPECTRUM_MGMT);
	ieee80211_hw_set(hw, MFP_CAPABLE);
	hw->queues = 4;
	hw->max_rates = 2;
	hw->max_rate_tries = 7;
	hw->sta_data_size = sizeof(struct r8812f_sta);
	hw->vif_data_size = sizeof(struct r8812f_vif);
}

#ifdef CONFIG_DEBUG_FS
static void r8812f_dbg_snapshot(void *ctx, struct rtl8812fe_dbg_snapshot *snap)
{
	struct r8812f_priv *p = ctx;

	memset(snap, 0, sizeof(*snap));
	mutex_lock(&p->conf_lock);
	snap->started = READ_ONCE(p->started);
	snap->cal_loaded = p->cal_loaded;
	snap->cur_pri_ch = READ_ONCE(p->cur_pri_ch);
	snap->cur_ch = p->cur_ch;
	snap->cur_bw = (u8)READ_ONCE(p->cur_bw);
	snap->cur_pri = READ_ONCE(p->cur_pri);
	snap->cur_pri40 = READ_ONCE(p->cur_pri40);
	snap->rx_ok = READ_ONCE(p->rx_ok_cnt);
	snap->rx_err = READ_ONCE(p->rx_err_cnt);
	snap->rx_rdu = READ_ONCE(p->rx_rdu_cnt);
	snap->rx_ring_sz = RTL8812FE_RX_RING_SIZE;
	snap->tx_ok = (unsigned long)atomic_long_read(&p->tx_ok_cnt);
	snap->tx_drop_full = READ_ONCE(p->tx_drop_full_cnt);
	snap->tx_q_stop = READ_ONCE(p->tx_q_stop_cnt);
	snap->napi_polls = READ_ONCE(p->napi_polls_cnt);
	snap->ampdu_tx_ok = READ_ONCE(p->ampdu_tx_ok_cnt);
	snap->ampdu_active = READ_ONCE(p->ampdu_active_cnt);
	snap->bcn_ok = READ_ONCE(p->bcn_ok_cnt);
	snap->bcn_err = READ_ONCE(p->bcn_err_cnt);
	snap->h2c_ra_enable = READ_ONCE(h2c_ra_enable);
	snap->h2c_tx_ok = READ_ONCE(p->h2c_tx_ok_cnt);
	snap->h2c_tx_err = READ_ONCE(p->h2c_tx_err_cnt);
	snap->h2c_rssi_ok = READ_ONCE(p->h2c_rssi_ok_cnt);
	snap->data_hw_ra_cnt = (unsigned long)atomic_long_read(&p->data_hw_ra_cnt);
	snap->data_seeded_cnt = (unsigned long)atomic_long_read(&p->data_seeded_cnt);
	snap->last_bcn_dw4 = READ_ONCE(p->last_bcn_dw4);
	snap->last_bcn_dw5 = READ_ONCE(p->last_bcn_dw5);
	snap->last_mgmt_dw4 = READ_ONCE(p->last_mgmt_dw4);
	snap->last_mgmt_dw5 = READ_ONCE(p->last_mgmt_dw5);
	snap->last_data_dw4 = READ_ONCE(p->last_data_dw4);
	snap->last_data_dw5 = READ_ONCE(p->last_data_dw5);
	snap->last_rx_rssi = READ_ONCE(p->last_rx_rssi);
	snap->last_rx_rate = READ_ONCE(p->last_rx_rate);
	snap->last_rx_bw = READ_ONCE(p->last_rx_bw);
	if (snap->started) {
		snap->regs_valid = true;
		snap->rcr = ioread32(p->mmio + R_RCR);
		snap->msr = ioread8(p->mmio + R_MSR);
		snap->cr = ioread32(p->mmio + R_CR);
		snap->hisr0 = ioread32(p->mmio + R_HISR0);
		snap->int_mig = ioread32(p->mmio + R_INT_MIG);
		snap->fwhw420 = ioread8(p->mmio + R_FWHW_TXQ_CTRL);
		snap->data_sc = ioread8(p->mmio + R_DATA_SC);
		snap->trxptcl_ctl = ioread32(p->mmio + R_WMAC_TRXPTCL_CTL);
		snap->cck_check = ioread32(p->mmio + R_CCK_CHECK);
		snap->reg_09b0 = ioread32(p->mmio + 0x09b0U);
		snap->reg_1a00 = ioread32(p->mmio + 0x1a00U);
		snap->rf18_a = rf_read(p, 0, 0x18U);
		snap->rf18_b = rf_read(p, 1, 0x18U);
	}
	mutex_unlock(&p->conf_lock);
}

static int r8812f_dbg_igi_get(void *ctx, u64 *val)
{
	struct r8812f_priv *p = ctx;
	int cur;

	mutex_lock(&p->conf_lock);
	if (READ_ONCE(p->started))
		cur = (int)(ioread32(p->mmio + R_IGI_JAGUAR3) & M_IGI_PATH_A);
	else
		cur = READ_ONCE(igi);
	mutex_unlock(&p->conf_lock);
	*val = cur >= 0 ? (u64)cur : 0x20ULL;
	return 0;
}

static int r8812f_dbg_igi_set(void *ctx, u64 val)
{
	struct r8812f_priv *p = ctx;
	u32 clamped = clamp_t(u32, (u32)min_t(u64, val, 0xffULL),
			      R8812F_IGI_MIN, R8812F_IGI_MAX);

	mutex_lock(&p->conf_lock);
	WRITE_ONCE(igi, (int)clamped);
	if (READ_ONCE(p->started))
		write_igi(p, clamped);
	mutex_unlock(&p->conf_lock);
	return 0;
}

static void r8812f_register_debugfs(struct ieee80211_hw *hw,
				    struct r8812f_priv *p)
{
	rtl8812fe_debugfs_init(hw, &p->dbg, p, r8812f_dbg_snapshot);
	rtl8812fe_debugfs_add_igi(&p->dbg, r8812f_dbg_igi_get, r8812f_dbg_igi_set);
}
#else
static inline void r8812f_register_debugfs(struct ieee80211_hw *hw,
					   struct r8812f_priv *p)
{
	(void)hw;
	(void)p;
}
#endif

static int r8812f_napi_init(struct r8812f_priv *p)
{
	p->napi_dev = alloc_netdev_dummy(0);
	if (!p->napi_dev)
		return -ENOMEM;
	netif_napi_add_weight(p->napi_dev, &p->napi, r8812f_napi_poll,
			      R8812F_NAPI_BUDGET);
	return 0;
}

static void r8812f_napi_fini(struct r8812f_priv *p)
{
	if (p->napi_dev) {
		netif_napi_del(&p->napi);
		free_netdev(p->napi_dev);
		p->napi_dev = NULL;
	}
}

static int r8812f_init_hal_and_txpage(struct r8812f_priv *p)
{
	struct rtl8812fe_txpage_cfg tcfg;
	u32 q;

	p->hal = (struct rtl8812fe_hal){
		.ctx = p, .read8 = hal_r8, .write8 = hal_w8, .read16 = hal_r16,
		.write16 = hal_w16, .read32 = hal_r32, .write32 = hal_w32, .udelay = hal_ud,
	};
	mutex_init(&p->conf_lock);
	spin_lock_init(&p->himr_lock);
	spin_lock_init(&p->bcn_lock);
	spin_lock_init(&p->h2c_lock);
	set_bit(0, p->macid_map);
	for (q = 0; q < R8812F_NUM_TXQ; q++) {
		spin_lock_init(&p->txq[q].lock);
		p->txq[q].last_progress_jiffies = jiffies;
	}
	if (r8812f_napi_init(p))
		return -ENOMEM;
	INIT_WORK(&p->bcn_work, r8812f_bcn_work_fn);
	INIT_DELAYED_WORK(&p->rssi_work, r8812f_rssi_work_fn);
	INIT_DELAYED_WORK(&p->tx_wd_work, r8812f_tx_wd_work_fn);
	pci_set_master(p->pdev);
	p->master_set = true;
	if (alloc_dma_rings(p))
		return -ENOMEM;
	tcfg = (struct rtl8812fe_txpage_cfg){
		.ops = &r8812f_tp_ops, .ctx = p, .buf = p->bcn_buf,
		.buf_cap = RTL8812FE_TXPAGE_MAX_FRAME, .dma_addr = (u32)p->bcn_buf_dma,
		.timeout_us = 10000U,
	};
	return rtl8812fe_txpage_init(&p->txpage, &tcfg) == RTL8812FE_TXPAGE_OK ? 0 : -EINVAL;
}

static int r8812f_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct ieee80211_hw *hw;
	struct r8812f_priv *p;
	int rc;

	(void)id;
	rc = pci_enable_device_mem(pdev);
	if (rc)
		return rc;
	if (pci_resource_len(pdev, RTL8812FE_BAR) != RTL8812FE_BAR_SIZE) {
		rc = -ENODEV;
		goto err_dis;
	}
	rc = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (rc)
		goto err_dis;
	rc = pcim_iomap_regions(pdev, BIT(RTL8812FE_BAR), DRV_NAME);
	if (rc)
		goto err_dis;

	hw = ieee80211_alloc_hw(sizeof(*p), &r8812f_ops);
	if (!hw) {
		rc = -ENOMEM;
		goto err_dis;
	}
	SET_IEEE80211_DEV(hw, &pdev->dev);
	p = hw->priv;
	p->pdev = pdev;
	p->hw = hw;
	p->mmio = pcim_iomap_table(pdev)[RTL8812FE_BAR];
	rc = r8812f_init_hal_and_txpage(p);
	if (rc)
		goto err_dma;

	r8812f_setup_wiphy(pdev, hw, p);
	pci_set_drvdata(pdev, hw);
	rc = ieee80211_register_hw(hw);
	if (rc)
		goto err_dma;
	r8812f_register_debugfs(hw, p);
	pci_info(pdev, "registered rtl8812fe 5GHz mac80211 radio\n");
	return 0;

err_dma:
	(void)fence_dma_master(p);
	free_dma_rings(p);
	r8812f_napi_fini(p);
	pci_set_drvdata(pdev, NULL);
	ieee80211_free_hw(hw);
err_dis:
	pci_disable_device(pdev);
	return rc;
}

static void r8812f_remove(struct pci_dev *pdev)
{
	struct ieee80211_hw *hw = pci_get_drvdata(pdev);
	struct r8812f_priv *p;
	unsigned long flags;

	if (!hw)
		return;
	p = hw->priv;
	rtl8812fe_debugfs_remove(&p->dbg);
	ieee80211_unregister_hw(hw);
	spin_lock_irqsave(&p->himr_lock, flags);
	WRITE_ONCE(p->stopping, true);
	WRITE_ONCE(p->started, false);
	p->himr0 = 0;
	spin_unlock_irqrestore(&p->himr_lock, flags);
	clear_bcn_state(p);
	cancel_delayed_work_sync(&p->tx_wd_work);
	cancel_work_sync(&p->bcn_work);
	cancel_delayed_work_sync(&p->rssi_work);
	if (p->irq_registered) {
		free_irq(pdev->irq, p);
		p->irq_registered = false;
	}
	if (p->napi_enabled) {
		napi_disable(&p->napi);
		p->napi_enabled = false;
	}
	if (p->napi_dev) {
		netif_napi_del(&p->napi);
		free_netdev(p->napi_dev);
		p->napi_dev = NULL;
	}
	if (fence_dma_master(p))
		free_dma_rings(p);
	else
		pci_err(pdev, "DMA fence failed during remove; retaining DMA rings\n");
	pci_set_drvdata(pdev, NULL);
	ieee80211_free_hw(hw);
	pci_disable_device(pdev);
}

static const struct pci_device_id r8812f_ids[] = {
	{ PCI_DEVICE(RTL8812FE_VENDOR_ID, RTL8812FE_DEVICE_ID) },
	{}
};
MODULE_DEVICE_TABLE(pci, r8812f_ids);

static struct pci_driver r8812f_driver = {
	.name = DRV_NAME,
	.id_table = r8812f_ids,
	.probe = r8812f_probe,
	.remove = r8812f_remove,
};
module_pci_driver(r8812f_driver);

MODULE_DESCRIPTION("Realtek RTL8812FR 5 GHz PCIe mac80211 driver");
MODULE_LICENSE("GPL v2");
