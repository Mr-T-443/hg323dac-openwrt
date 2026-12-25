// SPDX-License-Identifier: GPL-2.0-only
/* Read-only debugfs telemetry for RTL8812FR runtime state and MAC registers. */
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <net/mac80211.h>

#include "rtl8812fe_debugfs.h"

#ifdef CONFIG_DEBUG_FS

static int rtl8812fe_stats_show(struct seq_file *s, void *unused)
{
	const struct rtl8812fe_debugfs *dbg = s->private;
	struct rtl8812fe_dbg_snapshot snap;

	(void)unused;
	if (!dbg || !dbg->snapshot)
		return -ENODEV;
	dbg->snapshot(dbg->ctx, &snap);
	seq_printf(s, "started: %u\n", snap.started ? 1U : 0U);
	seq_printf(s, "cur_pri_ch: %u\n", snap.cur_pri_ch);
	seq_printf(s, "cur_ch: %u\n", snap.cur_ch);
	seq_printf(s, "cur_bw: %u\n", snap.cur_bw);
	seq_printf(s, "cur_pri: %u\n", snap.cur_pri);
	seq_printf(s, "cur_pri40: %u\n", snap.cur_pri40);
	seq_printf(s, "cal_loaded: %u\n", snap.cal_loaded ? 1U : 0U);
	seq_printf(s, "rx_ok: %lu\n", snap.rx_ok);
	seq_printf(s, "rx_err: %lu\n", snap.rx_err);
	seq_printf(s, "tx_ok: %lu\n", snap.tx_ok);
	seq_printf(s, "bcn_ok: %lu\n", snap.bcn_ok);
	seq_printf(s, "bcn_err: %lu\n", snap.bcn_err);
	if (snap.regs_valid) {
		seq_printf(s, "R_RCR: 0x%08x\n", snap.rcr);
		seq_printf(s, "R_MSR: 0x%02x\n", snap.msr);
		seq_printf(s, "R_CR: 0x%08x\n", snap.cr);
		seq_printf(s, "R_HISR0: 0x%08x\n", snap.hisr0);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl8812fe_stats);

void rtl8812fe_debugfs_init(struct ieee80211_hw *hw,
			    struct rtl8812fe_debugfs *dbg,
			    void *ctx,
			    void (*snapshot)(void *ctx,
					     struct rtl8812fe_dbg_snapshot *snap))
{
	struct dentry *dir;

	if (!hw || !hw->wiphy || !hw->wiphy->debugfsdir || !dbg || !snapshot)
		return;
	dir = debugfs_create_dir("rtl8812fe", hw->wiphy->debugfsdir);
	if (IS_ERR_OR_NULL(dir))
		return;
	dbg->dir = dir;
	dbg->ctx = ctx;
	dbg->snapshot = snapshot;
	debugfs_create_file("stats", 0444, dir, dbg, &rtl8812fe_stats_fops);
}

void rtl8812fe_debugfs_remove(struct rtl8812fe_debugfs *dbg)
{
	if (!dbg)
		return;
	debugfs_remove_recursive(dbg->dir);
	dbg->dir = NULL;
	dbg->ctx = NULL;
	dbg->snapshot = NULL;
}

#endif
