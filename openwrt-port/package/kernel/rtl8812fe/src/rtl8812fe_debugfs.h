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
	unsigned long tx_ok;
	unsigned long bcn_ok;
	unsigned long bcn_err;
	bool regs_valid;
	u32 rcr;
	u8 msr;
	u32 cr;
	u32 hisr0;
};

struct rtl8812fe_debugfs {
	struct dentry *dir;
	void *ctx;
	void (*snapshot)(void *ctx, struct rtl8812fe_dbg_snapshot *snap);
};

#ifdef CONFIG_DEBUG_FS
void rtl8812fe_debugfs_init(struct ieee80211_hw *hw,
			    struct rtl8812fe_debugfs *dbg,
			    void *ctx,
			    void (*snapshot)(void *ctx,
					     struct rtl8812fe_dbg_snapshot *snap));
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

static inline void rtl8812fe_debugfs_remove(struct rtl8812fe_debugfs *dbg)
{
	(void)dbg;
}
#endif

#endif
