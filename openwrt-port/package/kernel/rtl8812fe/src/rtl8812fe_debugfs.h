/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RTL8812FE_DEBUGFS_H
#define RTL8812FE_DEBUGFS_H

#include <linux/types.h>

struct dentry;
struct ieee80211_hw;

struct rtl8812fe_dbg_snapshot {
	bool started;
	bool cal_loaded;
	u8 cur_pri_ch;
	u8 cur_ch;
	u8 cur_bw;
	u8 cur_pri;
	u8 cur_pri40;
	unsigned long rx_ok;
	unsigned long rx_err;
	unsigned long rx_rdu;
	u16 rx_ring_sz;
	unsigned long tx_ok;
	unsigned long tx_drop_full;
	unsigned long tx_q_stop;
	unsigned long napi_polls;
	unsigned long ampdu_tx_ok;
	unsigned long ampdu_active;
	unsigned long bcn_ok;
	unsigned long bcn_err;
	bool h2c_ra_enable;
	unsigned long h2c_tx_ok;
	unsigned long h2c_tx_err;
	unsigned long h2c_rssi_ok;
	unsigned long data_hw_ra_cnt;
	unsigned long data_seeded_cnt;
	bool regs_valid;
	u32 rcr;
	u8 msr;
	u32 cr;
	u32 hisr0;
	u32 int_mig;
	u8 fwhw420;
	u8 data_sc;
	u32 trxptcl_ctl;
	u32 cck_check;
	u32 reg_09b0;
	u32 reg_1a00;
	u32 rf18_a;
	u32 rf18_b;
	u32 last_bcn_dw4;
	u32 last_bcn_dw5;
	u32 last_mgmt_dw4;
	u32 last_mgmt_dw5;
	u32 last_data_dw4;
	u32 last_data_dw5;
	s8 last_rx_rssi;
	u8 last_rx_rate;
	u8 last_rx_bw;
};

struct rtl8812fe_debugfs {
	struct dentry *dir;
	void *ctx;
	void (*snapshot)(void *ctx, struct rtl8812fe_dbg_snapshot *snap);
	int (*igi_get)(void *ctx, u64 *val);
	int (*igi_set)(void *ctx, u64 val);
};

#ifdef CONFIG_DEBUG_FS
void rtl8812fe_debugfs_init(struct ieee80211_hw *hw,
			    struct rtl8812fe_debugfs *dbg,
			    void *ctx,
			    void (*snapshot)(void *ctx,
					     struct rtl8812fe_dbg_snapshot *snap));
void rtl8812fe_debugfs_add_igi(struct rtl8812fe_debugfs *dbg,
			       int (*get)(void *ctx, u64 *val),
			       int (*set)(void *ctx, u64 val));
void rtl8812fe_debugfs_remove(struct rtl8812fe_debugfs *dbg);
#else
static inline void
rtl8812fe_debugfs_init(struct ieee80211_hw *hw,
		       struct rtl8812fe_debugfs *dbg,
		       void *ctx,
		       void (*snapshot)(void *ctx,
					struct rtl8812fe_dbg_snapshot *snap))
{
	(void)hw;
	(void)dbg;
	(void)ctx;
	(void)snapshot;
}

static inline void
rtl8812fe_debugfs_add_igi(struct rtl8812fe_debugfs *dbg,
			  int (*get)(void *ctx, u64 *val),
			  int (*set)(void *ctx, u64 val))
{
	(void)dbg;
	(void)get;
	(void)set;
}

static inline void rtl8812fe_debugfs_remove(struct rtl8812fe_debugfs *dbg)
{
	(void)dbg;
}
#endif

#endif
