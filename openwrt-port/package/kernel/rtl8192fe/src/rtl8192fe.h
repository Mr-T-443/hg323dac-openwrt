/* SPDX-License-Identifier: GPL-2.0-only */
/* Driver-wide state, calibration, DMA rings, and module prototypes for RTL8192FE. */
#ifndef _RTL8192FE_H
#define _RTL8192FE_H

#include <linux/atomic.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>
#include <net/mac80211.h>

#include "reg.h"

#define RTL92FE_FW_NAME		"rtlwifi/rtl8192fufw.bin"
#define RTL92FE_CAL_NAME	"rtlwifi/r15-8192fe-cal.bin"
#define R15_CAL_MAGIC		"R15C"
#define R15_CAL_VERSION		1
#define R15_CAL_LEN		124

#define RTL92FE_LEGACY_RATES	GENMASK(11, 0)
#define RTL92FE_NUM_TXQ		6 /* MGNT, VO, VI, BE, BK, HI0 */
#define RTL92FE_TX_RING_SIZE	64
#define RTL92FE_RX_RING_SIZE	256
#define RTL92FE_RX_BUF_SIZE	3072
#define RTL92FE_RX_REPLENISH_BATCH 16
#define RTL92FE_RXTAG_MASK	0x1fffu
#define RTL92FE_RXTAG_INVALID	0xffffu
#define RTL92FE_MAX_BCN_LEN	512
#define RTL92FE_MAX_VIFS	2
#define RTL92FE_MAX_MACIDS	32

enum rtl92fe_txq_id {
	RTL92FE_Q_MGNT = 0,
	RTL92FE_Q_VO = 1,
	RTL92FE_Q_VI = 2,
	RTL92FE_Q_BE = 3,
	RTL92FE_Q_BK = 4,
	RTL92FE_Q_HI0 = 5,
};

struct rtl92fe_cal_blob {
	u8 magic[4];
	__le16 version;
	__le16 rfe_type;
	__le16 flags;
	__le16 total_len;
	u8 ther;
	u8 xcap;
	u8 kfree_en;
	u8 pa_type;
	u8 tssi_en;
	u8 tx2path;
	u8 regd_etsi;
	u8 rsvd;
	u8 cck_a[14];
	u8 cck_b[14];
	u8 ht40_1s_a[14];
	u8 ht40_1s_b[14];
	u8 diff_ht40_2s[14];
	u8 diff_ht20[14];
	u8 diff_ofdm[14];
	__le16 rsvd2;
	__le32 crc32;
} __packed;

struct rtl92fe_tx_ring {
	struct rtl92fe_txbd *bd;
	dma_addr_t bd_dma;
	struct rtl92fe_tx_desc *desc;
	dma_addr_t desc_dma;
	struct sk_buff *skb[RTL92FE_TX_RING_SIZE];
	dma_addr_t skb_dma[RTL92FE_TX_RING_SIZE];
	u16 reg_rwptr;
	u16 host_idx;
	u16 hw_idx;
	unsigned long last_progress_jiffies;
	spinlock_t lock;
};

struct rtl92fe_rx_ring {
	struct rtl92fe_rxbd *bd;
	dma_addr_t bd_dma;
	struct sk_buff *skb[RTL92FE_RX_RING_SIZE];
	dma_addr_t skb_dma[RTL92FE_RX_RING_SIZE];
	struct sk_buff *frag_skb;
	u16 frag_target_len;
	u8 frag_phy_info[16];
	u8 frag_phy_len;
	u8 frag_rx_rate;
	u8 frag_ch;
	bool frag_crc32;
	bool frag_c2h;
	u16 host_idx;
	u16 rx_tag;
};

struct rtl92fe_vif {
	struct ieee80211_vif *vif;
	u8 port;
	bool active;
	bool beacon_enabled;
	u8 edca_valid;
	struct ieee80211_tx_queue_params edca[4];
	u8 bssid[ETH_ALEN];
};

struct rtl92fe_sta {
	u8 macid;
	bool valid;
	u8 addr[ETH_ALEN];
	bool ht_supported;
	bool bw40;
	u8 mcs_mask[2];
	u16 ampdu_tid_mask;
	u8 ampdu_max_agg[8];
	u8 last_tx_rate;
	u8 last_tx_bw;
	s8 last_tx_mcs;
};

struct rtl92fe_priv {
	struct pci_dev *pdev;
	struct ieee80211_hw *hw;
	void __iomem *io;
	struct mutex conf_mutex;

	struct ieee80211_supported_band band_2ghz;
	struct ieee80211_channel channels[13];
	struct ieee80211_rate rates[12];

	u8 mac_addrs[RTL92FE_MAX_VIFS][ETH_ALEN] __aligned(2);
	struct rtl92fe_vif *vifs[RTL92FE_MAX_VIFS];
	struct rtl92fe_sta *stas[RTL92FE_MAX_MACIDS];
	unsigned long macid_map;

	bool cal_loaded;
	struct rtl92fe_cal_blob cal;

	u8 cur_channel;
	u8 cur_rx_ch;
	u8 cur_bw; /* 0 = 20 MHz, 1 = 40 MHz */
	u8 cur_primary_ch; /* 1 = upper, 2 = lower, 0 = none */
	u16 beacon_int;
	u32 filter_flags;
	u32 rcr;
	u32 rrsr_rates;
	bool short_preamble;
	bool cts_prot;
	u32 himr0;
	bool running;
	bool bcn_enabled;
	bool hw_started;
	bool suspended;
	bool scanning;
	bool retuning;
	bool hw_failed;
	unsigned long rx_recovery;
	bool pci_enabled;
	bool lck_ok;
	bool iqk_ok;
	s16 txpower_dbm;
	u8 tx_pwr_atten;

	struct rtl92fe_tx_ring txq[RTL92FE_NUM_TXQ];
	struct rtl92fe_rx_ring rxq;

	struct rtl92fe_txbd *bcn_bd;
	dma_addr_t bcn_bd_dma;
	struct rtl92fe_tx_desc *bcn_desc;
	dma_addr_t bcn_desc_dma;
	u8 *bcn_buf;
	dma_addr_t bcn_buf_dma;
	spinlock_t bcn_lock;
	spinlock_t himr_lock;
	bool irq_masked;
	bool c2h_txrpt_active;
	u32 irq_epoch;
	struct work_struct bcn_work;
	struct ieee80211_vif *bcn_vif;

	struct napi_struct napi;
	struct net_device *napi_dev;

	u64 irq_cnt;
	u64 rx_ok_cnt;
	u64 rx_rdu_cnt;
	u64 rx_drop_cnt;
	atomic64_t tx_dma_reclaimed_cnt;
	atomic64_t tx_dma_noack_requested_cnt;
	atomic64_t tx_dma_status_requested_cnt;
	atomic64_t tx_bench_assumed_ack_cnt;
	u64 tx_bd_err_cnt;
	u64 tx_bcn_ok_cnt;
	u64 tx_bcn_err_cnt;
	atomic64_t bcn_desc_busy_cnt;
	u64 rx_tag_mismatch;
	u64 rx_err_cnt;
	u64 rx_c2h_cnt;
	u64 c2h_irq_cnt;
	u64 c2h_malformed_cnt;
	u64 c2h_ccx_ok_cnt;
	u64 c2h_ccx_fail_cnt;
	u64 c2h_txrpt_cnt;
	u64 c2h_txrpt_ok_cnt;
	u64 c2h_txrpt_fail_cnt;
	u64 c2h_txretry_cnt;
	u8 c2h_last_cmd;
	u8 c2h_last_seq;
	u8 c2h_ccx_last_macid;
	u8 c2h_ccx_last_swdef;
	u8 c2h_ccx_last_state;
	u8 c2h_txrpt_last_macid;
	u8 c2h_txrpt_last_rate;
	atomic64_t tx_data_seeded_cnt;
	atomic64_t tx_data_hw_ra_cnt;
	u32 last_data_tx_dw3;
	u32 last_data_tx_dw4;
	u32 last_data_tx_dw5;
	u8 last_data_tx_rate;
	u8 last_data_tx_bw;
	u8 last_data_tx_sc;
	s8 last_data_tx_mcs;
	u8 c2h_swdef_seq;
	u64 tx_drain_timeout_cnt;
	u64 tx_stall_cnt;
	u64 cam_err_cnt;
	struct delayed_work therm_work;
	bool ther_triggered;
	bool ther_valid;
	u8 ther_avg[4];
	u8 ther_avg_idx;
	u8 ther_last_raw;
	u8 ther_cur;
	s16 ther_delta;
	unsigned long ther_last_jiffies;
	s8 ther_ofs_cck[2];
	s8 ther_ofs_ofdm[2];
	struct dentry *dbgfs_dir;
};

/* For normal runtime I/O, not the stop or recovery path. */
static inline bool rtl92fe_io_active(struct rtl92fe_priv *priv)
{
	return READ_ONCE(priv->running) && !READ_ONCE(priv->hw_failed) &&
	       !pci_channel_offline(priv->pdev);
}

static inline u8 rtl_r8(struct rtl92fe_priv *priv, u16 reg)
{
	return readb(priv->io + reg);
}

static inline u16 rtl_r16(struct rtl92fe_priv *priv, u16 reg)
{
	return readw(priv->io + reg);
}

static inline u32 rtl_r32(struct rtl92fe_priv *priv, u16 reg)
{
	return readl(priv->io + reg);
}

static inline void rtl_w8(struct rtl92fe_priv *priv, u16 reg, u8 val)
{
	writeb(val, priv->io + reg);
}

static inline void rtl_w16(struct rtl92fe_priv *priv, u16 reg, u16 val)
{
	writew(val, priv->io + reg);
}

static inline void rtl_w32(struct rtl92fe_priv *priv, u16 reg, u32 val)
{
	writel(val, priv->io + reg);
}

static inline void rtl_rmw8(struct rtl92fe_priv *priv, u16 reg, u8 mask, u8 val)
{
	u8 v = rtl_r8(priv, reg);

	rtl_w8(priv, reg, (v & ~mask) | (val & mask));
}

/* fw.c */
int rtl92fe_reset_dirty_hw(struct rtl92fe_priv *priv);
int rtl92fe_init_pon(struct rtl92fe_priv *priv, int clk_mhz);
int rtl92fe_power_off(struct rtl92fe_priv *priv);
int rtl92fe_load_fw(struct rtl92fe_priv *priv, const char *name);
int rtl92fe_load_cal(struct rtl92fe_priv *priv, const char *name);

/* phy.c */
u32 rtl92fe_get_bb_reg(struct rtl92fe_priv *priv, u16 reg, u32 mask);
void rtl92fe_set_bb_reg(struct rtl92fe_priv *priv, u16 reg, u32 mask, u32 val);
u32 rtl92fe_get_rf_reg(struct rtl92fe_priv *priv, u8 path, u8 addr, u32 mask);
void rtl92fe_set_rf_reg(struct rtl92fe_priv *priv, u8 path, u8 addr, u32 mask, u32 val);
int rtl92fe_phy_init(struct rtl92fe_priv *priv, u8 ch);
int rtl92fe_set_channel_bw(struct rtl92fe_priv *priv, u8 channel, u8 bw, u8 pri_ch, u8 pri_rx_ch);
void rtl92fe_phy_update_txpower_state(struct rtl92fe_priv *priv, int dbm);
void rtl92fe_phy_set_txpower(struct rtl92fe_priv *priv, int dbm);
void rtl92fe_thermal_reset(struct rtl92fe_priv *priv);
void rtl92fe_thermal_track(struct rtl92fe_priv *priv);

/* iqk.c */
int rtl92fe_iq_calibrate(struct rtl92fe_priv *priv);

/* dma.c */
int rtl92fe_dma_alloc(struct rtl92fe_priv *priv);
void rtl92fe_dma_free(struct rtl92fe_priv *priv);
int rtl92fe_mac_dma_init(struct rtl92fe_priv *priv);
void rtl92fe_dma_quiesce(struct rtl92fe_priv *priv);
void rtl92fe_dma_stop(struct rtl92fe_priv *priv);
void rtl92fe_c2h_txrpt_sync(struct rtl92fe_priv *priv);
void rtl92fe_c2h_txrpt_stop(struct rtl92fe_priv *priv);
void rtl92fe_dma_free_tx_skbs(struct rtl92fe_priv *priv);
int rtl92fe_tx_flush_rings(struct rtl92fe_priv *priv);
void rtl92fe_rx_drain_pre_retune(struct rtl92fe_priv *priv);
void rtl92fe_check_tx_stalls(struct rtl92fe_priv *priv);
void rtl92fe_sync_submitters(struct rtl92fe_priv *priv);
void rtl92fe_request_rx_recovery(struct rtl92fe_priv *priv);
void rtl92fe_set_rcr(struct rtl92fe_priv *priv, u32 rcr);
void rtl92fe_program_rrsr(struct rtl92fe_priv *priv);
void rtl92fe_sync_bw_mac_regs(struct rtl92fe_priv *priv, u8 bw);
void rtl92fe_update_beacon(struct rtl92fe_priv *priv, struct ieee80211_vif *vif);
void rtl92fe_stop_beacon(struct rtl92fe_priv *priv, struct ieee80211_vif *vif);
void rtl92fe_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *control,
		struct sk_buff *skb);
irqreturn_t rtl92fe_irq_handler(int irq, void *dev_id);
int rtl92fe_napi_poll(struct napi_struct *napi, int budget);

/* debugfs.c */
void rtl92fe_debugfs_init(struct rtl92fe_priv *priv);
void rtl92fe_debugfs_exit(struct rtl92fe_priv *priv);

#endif /* _RTL8192FE_H */
