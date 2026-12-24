// SPDX-License-Identifier: GPL-2.0-only
/* 2T2R TX/RX IQ calibration (IQK/LOK) for RTL8192FE (RFE type 3). */
#include <linux/delay.h>

#include "rtl8192fe.h"

#define IQK_DELAY_MS		15
#define IQK_TOLERANCE		5

struct rtl92fe_iqk_path_cfg {
	u8 rf_path;
	u16 reg_tx_tone;
	u16 reg_rx_tone;
	u16 reg_tx_pi;
	u16 reg_rx_pi;
	u16 reg_tx_before;
	u16 reg_tx_after;
	u16 reg_tx_poll;
	u16 reg_rx_before;
	u16 reg_rx_after;
	u16 reg_rx_poll;
	u16 reg_tx_imbal;
	u16 reg_tx_afe;
	u16 reg_rx_imbal;
	u16 reg_rx_ext;
	u32 rx_ext_mask;
	u32 eac_tx_fail;
	u32 eac_rx_fail;
	u32 b820_val;
	u32 rx_step1_56;
	u32 rx_step2_rsp;
	u32 ecca_x_bit;
	u32 ecca_y_bit;
};

static const struct rtl92fe_iqk_path_cfg iqk_paths[2] = {
	{
		.rf_path = 0,
		.reg_tx_tone = 0x0e30,
		.reg_rx_tone = 0x0e34,
		.reg_tx_pi = 0x0e38,
		.reg_rx_pi = 0x0e3c,
		.reg_tx_before = 0x0e94,
		.reg_tx_after = 0x0e9c,
		.reg_tx_poll = 0x0e98,
		.reg_rx_before = 0x0ea4,
		.reg_rx_after = 0x0eac,
		.reg_rx_poll = 0x0ea8,
		.reg_tx_imbal = 0x0c80,
		.reg_tx_afe = 0x0c94,
		.reg_rx_imbal = 0x0c14,
		.reg_rx_ext = 0x0ca0,
		.rx_ext_mask = 0xf0000000u,
		.eac_tx_fail = BIT(28),
		.eac_rx_fail = BIT(27),
		.b820_val = 0x01000100u,
		.rx_step1_56 = 0x27u,
		.rx_step2_rsp = 0x0046a8d1u,
		.ecca_x_bit = BIT(31),
		.ecca_y_bit = BIT(29),
	},
	{
		.rf_path = 1,
		.reg_tx_tone = 0x0e50,
		.reg_rx_tone = 0x0e54,
		.reg_tx_pi = 0x0e58,
		.reg_rx_pi = 0x0e5c,
		.reg_tx_before = 0x0eb4,
		.reg_tx_after = 0x0ebc,
		.reg_tx_poll = 0x0eb8,
		.reg_rx_before = 0x0ec4,
		.reg_rx_after = 0x0ecc,
		.reg_rx_poll = 0x0ec8,
		.reg_tx_imbal = 0x0c88,
		.reg_tx_afe = 0x0c9c,
		.reg_rx_imbal = 0x0c1c,
		.reg_rx_ext = 0x0ca8,
		.rx_ext_mask = 0x000000f0u,
		.eac_tx_fail = BIT(31),
		.eac_rx_fail = BIT(30),
		.b820_val = 0x01000000u,
		.rx_step1_56 = 0x67u,
		.rx_step2_rsp = 0x0046a911u,
		.ecca_x_bit = BIT(27),
		.ecca_y_bit = BIT(25),
	},
};

static void iqk_save_regs(struct rtl92fe_priv *priv, const u16 *regs, u32 *buf, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		buf[i] = rtl_r32(priv, regs[i]);
}

static void iqk_restore_regs(struct rtl92fe_priv *priv, const u16 *regs, const u32 *buf, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		rtl_w32(priv, regs[i], buf[i]);
}

static void iqk_enter_common_bb(struct rtl92fe_priv *priv, const struct rtl92fe_iqk_path_cfg *p)
{
	rtl_w32(priv, 0x088c, 0xccf000c0u);
	rtl_w32(priv, 0x0d94, 0x44ffbb44u);
	rtl_w32(priv, 0x0e70, 0x00400040u);
	rtl_w32(priv, 0x0c04, 0x6f005403u);
	rtl_w32(priv, 0x0c08, 0x000804e4u);
	rtl_w32(priv, 0x0874, 0x04203400u);
	rtl_w32(priv, 0x0820, p->b820_val);
}

static int iqk_oneshot_wait(struct rtl92fe_priv *priv, u16 poll_reg)
{
	int ktime = 0;
	u32 val = 0;

	rtl_w32(priv, 0x0e48, 0xfa005800u);
	rtl_w32(priv, 0x0e48, 0xf8005800u);
	msleep(IQK_DELAY_MS);
	while (ktime < 21) {
		if (pci_channel_offline(priv->pdev))
			return -EIO;
		val = rtl_r32(priv, poll_reg);
		if (val == 0xffffffffu)
			return -EIO;
		if (val)
			return 0;
		usleep_range(5000, 6000);
		ktime += 5;
	}
	return -ETIMEDOUT;
}

static u8 iqk_run_tx(struct rtl92fe_priv *priv, const struct rtl92fe_iqk_path_cfg *p,
		     s32 *tx_x, s32 *tx_y, bool *io_err)
{
	u32 reg_eac = 0, before = 0, after = 0, iqk_i, iqk_q;
	int i, wait_rc;

	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
	iqk_enter_common_bb(priv, p);

	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00010u, 0x1u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00800u, 0x1u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0x56, 0x00fffu, 0x0e9u);
	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x808000u);

	rtl_w32(priv, 0x0e30, 0x38008c1cu);
	rtl_w32(priv, 0x0e34, 0x38008c1cu);
	rtl_w32(priv, 0x0e50, 0x38008c1cu);
	rtl_w32(priv, 0x0e54, 0x38008c1cu);
	rtl_w32(priv, p->reg_tx_tone, 0x18008c1cu);

	rtl_w32(priv, p->reg_tx_pi, 0x8214000fu);
	rtl_w32(priv, p->reg_rx_pi, 0x28140000u);
	rtl_w32(priv, 0x0e40, 0x01007c00u);
	rtl_w32(priv, 0x0e44, 0x01004800u);
	rtl92fe_set_bb_reg(priv, 0x0040, 0x20u, 0x0u);
	rtl_w32(priv, 0x0e4c, 0x00e62911u);

	wait_rc = iqk_oneshot_wait(priv, p->reg_tx_poll);
	if (wait_rc == -EIO) {
		*io_err = true;
		return 0;
	}
	rtl92fe_set_bb_reg(priv, 0x0040, 0x20u, 0x1u);

	if (!wait_rc) {
		reg_eac = rtl_r32(priv, 0x0eac);
		before = rtl_r32(priv, p->reg_tx_before);
		after = rtl_r32(priv, p->reg_tx_after);
	}

	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
	if (!wait_rc && !(reg_eac & p->eac_tx_fail) &&
	    ((before >> 16) & 0x3ffu) != 0x142 &&
	    ((after >> 16) & 0x3ffu) != 0x42) {
		rtl92fe_set_rf_reg(priv, p->rf_path, 0xef, BIT(4), 0x1u);
		iqk_i = rtl92fe_get_rf_reg(priv, p->rf_path, 0x58, 0xfc000u);
		iqk_q = rtl92fe_get_rf_reg(priv, p->rf_path, 0x58, 0x003f0u);
		for (i = 0; i < 8; i++) {
			rtl92fe_set_rf_reg(priv, p->rf_path, 0x33, 0x1c000u, i);
			rtl92fe_set_rf_reg(priv, p->rf_path, 0x33, 0x00fc0u, iqk_i);
			rtl92fe_set_rf_reg(priv, p->rf_path, 0x33, 0x0003fu, iqk_q);
		}
		rtl92fe_set_rf_reg(priv, p->rf_path, 0x00, BIT(14), 0x0u);
		rtl92fe_set_rf_reg(priv, p->rf_path, 0xef, BIT(4), 0x0u);
		rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00810u, 0x0u);
		*tx_x = (s32)((before >> 16) & 0x3ffu);
		*tx_y = (s32)((after >> 16) & 0x3ffu);
		return 0x01;
	}
	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00810u, 0x0u);
	return 0;
}

static u8 iqk_run_rx(struct rtl92fe_priv *priv, const struct rtl92fe_iqk_path_cfg *p,
		     s32 *rx_x, s32 *rx_y, bool *io_err)
{
	u32 reg_eac, before_tx, after_tx, before_rx = 0, after_rx = 0, tx_val;
	u8 res = 0;
	int wait_rc;

	/* Step 1: TXIMR measurement */
	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00002u, 0x1u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0x35, 0xfffffu, 0x0u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00800u, 0x1u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0x56, 0x003ffu, p->rx_step1_56);
	iqk_enter_common_bb(priv, p);
	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x808000u);

	rtl_w32(priv, 0x0e30, 0x38008c1cu);
	rtl_w32(priv, 0x0e34, 0x38008c1cu);
	rtl_w32(priv, 0x0e50, 0x38008c1cu);
	rtl_w32(priv, 0x0e54, 0x38008c1cu);
	rtl_w32(priv, p->reg_tx_tone, 0x18008c1cu);
	rtl_w32(priv, p->reg_tx_pi, 0x82160027u);
	rtl_w32(priv, p->reg_rx_pi, 0x28160000u);
	rtl_w32(priv, 0x0e40, 0x01007c00u);
	rtl_w32(priv, 0x0e44, 0x01004800u);
	rtl92fe_set_bb_reg(priv, 0x0040, 0x20u, 0x0u);
	rtl_w32(priv, 0x0e4c, 0x0086a911u);

	wait_rc = iqk_oneshot_wait(priv, p->reg_tx_poll);
	if (wait_rc == -EIO) {
		*io_err = true;
		return 0;
	}
	rtl92fe_set_bb_reg(priv, 0x0040, 0x20u, 0x1u);
	if (wait_rc) {
		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
		rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00802u, 0x0u);
		rtl92fe_set_rf_reg(priv, p->rf_path, 0x35, 0xfffffu, 0x02000u);
		return 0;
	}

	reg_eac = rtl_r32(priv, 0x0eac);
	before_tx = rtl_r32(priv, p->reg_tx_before);
	after_tx = rtl_r32(priv, p->reg_tx_after);
	if ((reg_eac & p->eac_tx_fail) ||
	    ((before_tx >> 16) & 0x3ffu) == 0x142 ||
	    ((after_tx >> 16) & 0x3ffu) == 0x42) {
		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
		rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00802u, 0x0u);
		rtl92fe_set_rf_reg(priv, p->rf_path, 0x35, 0xfffffu, 0x02000u);
		return 0;
	}
	res |= 0x01;
	tx_val = 0x80007c00u | (before_tx & 0x03ff0000u) | ((after_tx & 0x03ff0000u) >> 16);
	rtl_w32(priv, 0x0e40, tx_val);

	/* Step 2: RX IQK */
	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00002u, 0x1u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0x35, 0xfffffu, 0x0u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00800u, 0x1u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0x56, 0x003ffu, 0x1e0u);
	iqk_enter_common_bb(priv, p);
	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x808000u);

	rtl_w32(priv, 0x0e30, 0x38008c1cu);
	rtl_w32(priv, 0x0e34, 0x38008c1cu);
	rtl_w32(priv, 0x0e50, 0x38008c1cu);
	rtl_w32(priv, 0x0e54, 0x38008c1cu);
	rtl_w32(priv, p->reg_rx_tone, 0x18008c1cu);
	rtl_w32(priv, p->reg_tx_pi, 0x82170000u);
	rtl_w32(priv, p->reg_rx_pi, 0x28170000u);
	rtl_w32(priv, 0x0e44, 0x01004800u);
	rtl_w32(priv, 0x0e4c, p->rx_step2_rsp);

	wait_rc = iqk_oneshot_wait(priv, p->reg_rx_poll);
	if (wait_rc == -EIO) {
		*io_err = true;
		return 0;
	}

	if (!wait_rc) {
		reg_eac = rtl_r32(priv, 0x0eac);
		before_rx = rtl_r32(priv, p->reg_rx_before);
		after_rx = rtl_r32(priv, p->reg_rx_after);
	}

	rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
	rtl_w32(priv, 0x0820, 0x01000100u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0xdf, 0x00802u, 0x0u);
	rtl92fe_set_rf_reg(priv, p->rf_path, 0x35, 0xfffffu, 0x02000u);

	if (!wait_rc && !(reg_eac & p->eac_rx_fail) &&
	    ((before_rx >> 16) & 0x3ffu) != 0x132 &&
	    ((after_rx >> 16) & 0x3ffu) != 0x36) {
		*rx_x = (s32)((before_rx >> 16) & 0x3ffu);
		*rx_y = (s32)((after_rx >> 16) & 0x3ffu);
		res |= 0x02;
	}
	return res;
}

static bool iqk_sim_compare(s32 result[][8], int c1, int c2)
{
	u32 sim_bitmap = 0;
	u8 final_cand[2] = { 0xff, 0xff };
	int i, j;

	for (i = 0; i < 8; i++) {
		s32 t1 = result[c1][i];
		s32 t2 = result[c2][i];
		u32 diff;

		if (i & 1) {
			if (t1 & 0x200)
				t1 |= 0xfffffc00;
			if (t2 & 0x200)
				t2 |= 0xfffffc00;
		}
		diff = (u32)(t1 > t2 ? t1 - t2 : t2 - t1);
		if (diff > IQK_TOLERANCE) {
			if ((i == 2 || i == 6) && !sim_bitmap) {
				if (result[c1][i] + result[c1][i + 1] == 0)
					final_cand[i / 4] = (u8)c2;
				else if (result[c2][i] + result[c2][i + 1] == 0)
					final_cand[i / 4] = (u8)c1;
				else
					sim_bitmap |= BIT(i);
			} else {
				sim_bitmap |= BIT(i);
			}
		}
	}

	if (!sim_bitmap) {
		for (i = 0; i < 2; i++) {
			if (final_cand[i] != 0xff) {
				for (j = i * 4; j < (i + 1) * 4 - 2; j++)
					result[3][j] = result[final_cand[i]][j];
				return false;
			}
		}
		return true;
	}

	if (!(sim_bitmap & 0x03)) {
		result[3][0] = result[c1][0];
		result[3][1] = result[c1][1];
	}
	if (!(sim_bitmap & 0x0c)) {
		result[3][2] = result[c1][2];
		result[3][3] = result[c1][3];
	}
	if (!(sim_bitmap & 0x30)) {
		result[3][4] = result[c1][4];
		result[3][5] = result[c1][5];
	}
	if (!(sim_bitmap & 0xc0)) {
		result[3][6] = result[c1][6];
		result[3][7] = result[c1][7];
	}
	return false;
}

static void iqk_fill_path_matrix(struct rtl92fe_priv *priv,
				 const struct rtl92fe_iqk_path_cfg *p,
				 const s32 *vals)
{
	u32 oldval = (rtl_r32(priv, p->reg_tx_imbal) >> 22) & 0x3ffu;
	s32 x = vals[0], y = vals[1];
	u32 tx_a;
	s32 tx_c;

	if (x & 0x200)
		x |= 0xfffffc00;
	tx_a = (u32)((x * (s32)oldval) >> 8);
	rtl92fe_set_bb_reg(priv, p->reg_tx_imbal, 0x3ffu, tx_a);
	rtl92fe_set_bb_reg(priv, 0x0c4c, p->ecca_x_bit,
			   ((u32)(x * (s32)oldval) >> 7) & 0x1u);

	if (y & 0x200)
		y |= 0xfffffc00;
	tx_c = (y * (s32)oldval) >> 8;
	rtl92fe_set_bb_reg(priv, p->reg_tx_afe, 0xf0000000u, ((u32)tx_c & 0x3c0u) >> 6);
	rtl92fe_set_bb_reg(priv, p->reg_tx_imbal, 0x003f0000u, (u32)tx_c & 0x3fu);
	rtl92fe_set_bb_reg(priv, 0x0c4c, p->ecca_y_bit,
			   ((u32)(y * (s32)oldval) >> 7) & 0x1u);

	if (vals[2] == 0)
		return;

	rtl92fe_set_bb_reg(priv, p->reg_rx_imbal, 0x3ffu, (u32)vals[2] & 0x3ffu);
	rtl92fe_set_bb_reg(priv, p->reg_rx_imbal, 0xfc00u, (u32)vals[3] & 0x3fu);
	rtl92fe_set_bb_reg(priv, p->reg_rx_ext, p->rx_ext_mask, ((u32)vals[3] >> 6) & 0xfu);
}

int rtl92fe_iq_calibrate(struct rtl92fe_priv *priv)
{
	static const u16 adda_regs[2] = { 0x0d94, 0x0e70 };
	static const u16 bb_regs[9] = {
		0x0c04, 0x0c08, 0x0874, 0x0b68, 0x0b6c, 0x092c, 0x0930, 0x0938, 0x0a04
	};
	u32 adda_bak[2], bb_bak[9], gpio_bak;
	u8 mac_bak[3];
	u32 df_a, r35_a, df_b, r35_b;
	u8 c50_bak, c58_bak;
	s32 result[4][8];
	bool valid[3] = { true, true, true };
	bool io_err = false;
	int i, t, final_cand = 0xff;

	if (pci_channel_offline(priv->pdev) || rtl_r32(priv, 0x0c80) == 0xffffffffu) {
		priv->iqk_ok = false;
		pci_err(priv->pdev, "IQK aborted: BAR offline\n");
		return -EIO;
	}

	memset(result, 0, sizeof(result));
	result[3][0] = result[3][2] = result[3][4] = result[3][6] = 0x100;

	df_a = rtl92fe_get_rf_reg(priv, 0, 0xdf, 0xfffffu);
	r35_a = rtl92fe_get_rf_reg(priv, 0, 0x35, 0xfffffu);
	df_b = rtl92fe_get_rf_reg(priv, 1, 0xdf, 0xfffffu);
	r35_b = rtl92fe_get_rf_reg(priv, 1, 0x35, 0xfffffu);
	c50_bak = rtl_r8(priv, REG_OFDM0_AGC_RSSI_A);
	c58_bak = rtl_r8(priv, REG_OFDM0_AGC_RSSI_B);

	iqk_save_regs(priv, adda_regs, adda_bak, ARRAY_SIZE(adda_regs));
	iqk_save_regs(priv, bb_regs, bb_bak, ARRAY_SIZE(bb_regs));
	mac_bak[0] = rtl_r8(priv, REG_TXPAUSE);
	mac_bak[1] = rtl_r8(priv, REG_BCN_CTRL);
	mac_bak[2] = rtl_r8(priv, REG_BCN_CTRL_1);
	gpio_bak = rtl_r32(priv, 0x0040);

	for (t = 0; t < 3; t++) {
		s32 dummy_x = 0x100, dummy_y = 0;

		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
		rtl92fe_set_bb_reg(priv, 0x087c, BIT(31), 0x1u);
		rtl92fe_set_bb_reg(priv, 0x0520, 0x00ff0000u, 0xffu);

		/* Path B standby during Path A calibration */
		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
		rtl92fe_set_rf_reg(priv, 1, 0x00, 0xfffffu, 0x10000u);
		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x808000u);

		result[t][0] = 0x100;
		for (i = 0; i < 2; i++) {
			if (iqk_run_tx(priv, &iqk_paths[0], &result[t][0], &result[t][1], &io_err) == 0x01)
				break;
			if (io_err)
				goto out_io_err;
		}
		valid[t] &= i < 2;
		for (i = 0; i < 2; i++) {
			if (iqk_run_rx(priv, &iqk_paths[0], &result[t][2], &result[t][3], &io_err) == 0x03)
				break;
			if (io_err)
				goto out_io_err;
		}
		valid[t] &= i < 2;

		/* Path A standby during Path B calibration */
		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
		rtl92fe_set_rf_reg(priv, 0, 0x00, 0xfffffu, 0x10000u);
		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x808000u);

		result[t][4] = 0x100;
		for (i = 0; i < 2; i++) {
			if (iqk_run_tx(priv, &iqk_paths[1], &result[t][4], &result[t][5], &io_err) == 0x01)
				break;
			if (io_err)
				goto out_io_err;
		}
		valid[t] &= i < 2;
		for (i = 0; i < 2; i++) {
			if (iqk_run_rx(priv, &iqk_paths[1], &result[t][6], &result[t][7], &io_err) == 0x03)
				break;
			if (io_err)
				goto out_io_err;
		}
		valid[t] &= i < 2;
		(void)dummy_x;
		(void)dummy_y;

		/* Restore BB & MAC parameters after round */
		rtl92fe_set_bb_reg(priv, 0x0e28, 0xffffff00u, 0x000000u);
		rtl_w32(priv, 0x088c, 0xcc0000c0u);
		rtl_w32(priv, 0x0d94, 0x44bbbb44u);
		rtl_w32(priv, 0x0e70, 0x80408040u);
		rtl_w32(priv, 0x0c04, 0x6f005433u);
		rtl_w32(priv, 0x0c08, 0x000004e4u);
		rtl_w32(priv, 0x0874, 0x04003400u);
		rtl_w32(priv, 0x0820, 0x01000100u);

		iqk_restore_regs(priv, adda_regs, adda_bak, ARRAY_SIZE(adda_regs));
		rtl_w8(priv, REG_TXPAUSE, mac_bak[0]);
		rtl_w8(priv, REG_BCN_CTRL, mac_bak[1]);
		rtl_w8(priv, REG_BCN_CTRL_1, mac_bak[2]);
		rtl_w32(priv, 0x0040, gpio_bak);
		iqk_restore_regs(priv, bb_regs, bb_bak, ARRAY_SIZE(bb_regs));
		rtl92fe_set_bb_reg(priv, 0x087c, BIT(31), 0x0u);

		rtl_w8(priv, REG_OFDM0_AGC_RSSI_A, 0x50);
		rtl_w8(priv, REG_OFDM0_AGC_RSSI_A, c50_bak);
		rtl_w8(priv, REG_OFDM0_AGC_RSSI_B, 0x50);
		rtl_w8(priv, REG_OFDM0_AGC_RSSI_B, c58_bak);

		if (t == 1 && valid[0] && valid[1] && iqk_sim_compare(result, 0, 1)) {
			final_cand = 0;
			break;
		}
		if (t == 2) {
			if (valid[0] && valid[2] && iqk_sim_compare(result, 0, 2)) {
				final_cand = 0;
				break;
			}
			final_cand = valid[1] && valid[2] && iqk_sim_compare(result, 1, 2) ? 1 : 3;
		}
	}

	rtl92fe_set_bb_reg(priv, 0x0e30, 0x3ff00000u, 0x100u);
	rtl92fe_set_bb_reg(priv, 0x0e20, 0x000003ffu, 0x000u);
	rtl92fe_set_bb_reg(priv, 0x0e50, 0x3ff00000u, 0x100u);
	rtl92fe_set_bb_reg(priv, 0x0e24, 0x000003ffu, 0x000u);

	if (final_cand < 4) {
		if (result[final_cand][0] != 0)
			iqk_fill_path_matrix(priv, &iqk_paths[0], &result[final_cand][0]);
		if (result[final_cand][4] != 0)
			iqk_fill_path_matrix(priv, &iqk_paths[1], &result[final_cand][4]);
	}

	rtl92fe_set_rf_reg(priv, 0, 0xdf, 0xfffffu, df_a);
	rtl92fe_set_rf_reg(priv, 0, 0x35, 0xfffffu, r35_a);
	rtl92fe_set_rf_reg(priv, 1, 0xdf, 0xfffffu, df_b);
	rtl92fe_set_rf_reg(priv, 1, 0x35, 0xfffffu, r35_b);

	if (pci_channel_offline(priv->pdev) || rtl_r32(priv, 0x0c80) == 0xffffffffu)
		goto out_io_err;

	priv->iqk_ok = (final_cand < 3);
	if (!priv->iqk_ok)
		pci_warn(priv->pdev, "IQK did not converge (cand=%d), using partial/fallback matrix\n",
			 final_cand);

	pci_info(priv->pdev,
		 "IQK cand=%d ok=%u TX0=0x%x/0x%x RX0=0x%x/0x%x TX1=0x%x/0x%x RX1=0x%x/0x%x 0xc80=0x%08x 0xc88=0x%08x\n",
		 final_cand, priv->iqk_ok ? 1 : 0,
		 result[final_cand < 4 ? final_cand : 3][0],
		 result[final_cand < 4 ? final_cand : 3][1],
		 result[final_cand < 4 ? final_cand : 3][2],
		 result[final_cand < 4 ? final_cand : 3][3],
		 result[final_cand < 4 ? final_cand : 3][4],
		 result[final_cand < 4 ? final_cand : 3][5],
		 result[final_cand < 4 ? final_cand : 3][6],
		 result[final_cand < 4 ? final_cand : 3][7],
		 rtl_r32(priv, 0x0c80), rtl_r32(priv, 0x0c88));
	return 0;

out_io_err:
	priv->iqk_ok = false;
	pci_err(priv->pdev, "IQK aborted: BAR offline\n");
	return -EIO;
}
