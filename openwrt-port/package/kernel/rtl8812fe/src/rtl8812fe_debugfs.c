// SPDX-License-Identifier: GPL-2.0-only
/* Debugfs telemetry and clamped IGI tuning for RTL8812FR. */
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <net/mac80211.h>

#include "rtl8812fe_debugfs.h"

#ifdef CONFIG_DEBUG_FS

static int rtl8812fe_stats_show(struct seq_file *s, void *unused)
{
	const struct rtl8812fe_debugfs *dbg = s->private;
	struct rtl8812fe_dbg_snapshot snap = { 0 };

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
	seq_printf(s, "rx_rdu: %lu\n", snap.rx_rdu);
	seq_printf(s, "rx_ring_sz: %u\n", snap.rx_ring_sz);
	seq_printf(s, "tx_ok: %lu\n", snap.tx_ok);
	seq_printf(s, "tx_drop_full: %lu\n", snap.tx_drop_full);
	seq_printf(s, "tx_q_stop: %lu\n", snap.tx_q_stop);
	seq_printf(s, "napi_polls: %lu\n", snap.napi_polls);
	seq_printf(s, "ampdu_tx_ok: %lu\n", snap.ampdu_tx_ok);
	seq_printf(s, "ampdu_active: %lu\n", snap.ampdu_active);
	seq_printf(s, "bcn_ok: %lu\n", snap.bcn_ok);
	seq_printf(s, "bcn_err: %lu\n", snap.bcn_err);
	seq_printf(s, "h2c_ra_enable: %u\n", (unsigned int)snap.h2c_ra_enable);
	seq_printf(s, "h2c_tx_ok: %lu\n", snap.h2c_tx_ok);
	seq_printf(s, "h2c_tx_err: %lu\n", snap.h2c_tx_err);
	seq_printf(s, "h2c_rssi_ok: %lu\n", snap.h2c_rssi_ok);
	seq_printf(s, "data_hw_ra_cnt: %lu\n", snap.data_hw_ra_cnt);
	seq_printf(s, "data_seeded_cnt: %lu\n", snap.data_seeded_cnt);
	seq_printf(s, "last_bcn_dw4: 0x%08x\n", snap.last_bcn_dw4);
	seq_printf(s, "last_bcn_dw5: 0x%08x\n", snap.last_bcn_dw5);
	seq_printf(s, "last_mgmt_dw4: 0x%08x\n", snap.last_mgmt_dw4);
	seq_printf(s, "last_mgmt_dw5: 0x%08x\n", snap.last_mgmt_dw5);
	seq_printf(s, "last_data_dw4: 0x%08x\n", snap.last_data_dw4);
	seq_printf(s, "last_data_dw5: 0x%08x\n", snap.last_data_dw5);
	seq_printf(s, "last_rx_rssi: %d\n", (int)snap.last_rx_rssi);
	seq_printf(s, "last_rx_rate: 0x%02x\n", snap.last_rx_rate);
	seq_printf(s, "last_rx_bw: %u\n", snap.last_rx_bw);
	if (snap.regs_valid) {
		seq_printf(s, "R_RCR: 0x%08x\n", snap.rcr);
		seq_printf(s, "R_MSR: 0x%02x\n", snap.msr);
		seq_printf(s, "R_CR: 0x%08x\n", snap.cr);
		seq_printf(s, "R_HISR0: 0x%08x\n", snap.hisr0);
		seq_printf(s, "int_mig: 0x%08x\n", snap.int_mig);
		seq_printf(s, "fwhw420: 0x%02x\n", snap.fwhw420);
		seq_printf(s, "R_DATA_SC: 0x%02x\n", snap.data_sc);
		seq_printf(s, "R_WMAC_TRXPTCL_CTL: 0x%08x\n", snap.trxptcl_ctl);
		seq_printf(s, "R_CCK_CHECK: 0x%08x\n", snap.cck_check);
		seq_printf(s, "0x09b0: 0x%08x\n", snap.reg_09b0);
		seq_printf(s, "0x1a00: 0x%08x\n", snap.reg_1a00);
		seq_printf(s, "rf18_a: 0x%05x\n", snap.rf18_a);
		seq_printf(s, "rf18_b: 0x%05x\n", snap.rf18_b);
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

static int rtl8812fe_igi_get(void *data, u64 *val)
{
	const struct rtl8812fe_debugfs *dbg = data;

	if (!dbg || !dbg->igi_get || !val)
		return -ENODEV;
	return dbg->igi_get(dbg->ctx, val);
}

static int rtl8812fe_igi_set(void *data, u64 val)
{
	const struct rtl8812fe_debugfs *dbg = data;

	if (!dbg || !dbg->igi_set)
		return -ENODEV;
	return dbg->igi_set(dbg->ctx, val);
}
DEFINE_DEBUGFS_ATTRIBUTE(rtl8812fe_igi_fops, rtl8812fe_igi_get,
			 rtl8812fe_igi_set, "0x%02llx\n");

void rtl8812fe_debugfs_add_igi(struct rtl8812fe_debugfs *dbg,
			       int (*get)(void *ctx, u64 *val),
			       int (*set)(void *ctx, u64 val))
{
	if (!dbg || !dbg->dir || !get || !set)
		return;
	dbg->igi_get = get;
	dbg->igi_set = set;
	debugfs_create_file_unsafe("igi", 0644, dbg->dir, dbg,
				   &rtl8812fe_igi_fops);
}

void rtl8812fe_debugfs_remove(struct rtl8812fe_debugfs *dbg)
{
	if (!dbg)
		return;
	debugfs_remove_recursive(dbg->dir);
	dbg->dir = NULL;
	dbg->ctx = NULL;
	dbg->snapshot = NULL;
	dbg->igi_get = NULL;
	dbg->igi_set = NULL;
}

#endif
