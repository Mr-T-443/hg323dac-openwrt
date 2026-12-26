// SPDX-License-Identifier: GPL-2.0-only
/*
 * Pure C11 freestanding RTL8812F H2C rate-adaptation and C2H TX-report codec.
 * Zero libc allocation; safe for both __KERNEL__ and host C11 builds.
 */
#include "rtl8812fe_h2c.h"

#define H2C_RSSI_RESET_BIT	(1U << 0)
#define H2C_TXRPT_PERIODIC_BIT	(1U << 0)

#define C2H_CCX_HDR_LEN		4U
#define C2H_CCX_STATUS_OFF	(C2H_CCX_HDR_LEN + 0U)
#define C2H_CCX_RATE_OFF	(C2H_CCX_HDR_LEN + 1U)
#define C2H_CCX_SWDEF_OFF	(C2H_CCX_HDR_LEN + 2U)
#define C2H_CCX_RETRY_OFF	(C2H_CCX_HDR_LEN + 3U)
#define C2H_CCX_MACID_OFF	(C2H_CCX_HDR_LEN + 4U)
#define C2H_CCX_DROP_RL_BIT	(1U << 6)
#define C2H_CCX_DROP_LT_BIT	(1U << 7)
#define C2H_CCX_OK_BIT		(1U << 0)

#define C2H_TXRPT_MACID_OFF	2U
#define C2H_TXRPT_OK_OFF	3U
#define C2H_TXRPT_FAIL_OFF	5U

#define C2H_TXRATE_MACID_OFF	2U
#define C2H_TXRATE_RATE_OFF	3U

#define C2H_TXRETRY_MACID_OFF	2U
#define C2H_TXRETRY_CNT_OFF	3U

static void zero_pkt(u8 out[RTL8812FE_H2C_PKT_LEN])
{
	for (size_t i = 0; i < RTL8812FE_H2C_PKT_LEN; i++)
		out[i] = 0U;
}

static bool raid_is_valid(u8 raid)
{
	switch (raid) {
	case RTL8812FE_RAID_OFDM:
	case RTL8812FE_RAID_HT_1SS:
	case RTL8812FE_RAID_HT_2SS:
	case RTL8812FE_RAID_VHT_1SS:
	case RTL8812FE_RAID_VHT_2SS:
		return true;
	default:
		return false;
	}
}

static u32 mcs_bits(u8 max_mcs, u8 limit)
{
	u8 cap = max_mcs > limit ? limit : max_mcs;

	return (u32)((1U << (u32)(cap + 1U)) - 1U);
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_select_raid(bool is_vht, bool is_ht,
						    u8 nss, u8 *raid_out)
{
	if (!raid_out)
		return RTL8812FE_H2C_ERR_ARG;
	if (nss < 1U || nss > 2U)
		return RTL8812FE_H2C_ERR_RANGE;

	if (is_vht)
		*raid_out = nss >= 2U ? RTL8812FE_RAID_VHT_2SS :
					RTL8812FE_RAID_VHT_1SS;
	else if (is_ht)
		*raid_out = nss >= 2U ? RTL8812FE_RAID_HT_2SS :
					RTL8812FE_RAID_HT_1SS;
	else
		*raid_out = RTL8812FE_RAID_OFDM;

	return RTL8812FE_H2C_OK;
}

static u32 ht_rate_mask(u8 raid, u8 nss, u8 max_mcs)
{
	u32 mask = mcs_bits(max_mcs, 7U) << RTL8812FE_RMASK_HT_1SS_SHIFT;

	if (raid == RTL8812FE_RAID_HT_2SS && nss >= 2U) {
		u8 ss2_max = max_mcs >= 8U ? (u8)(max_mcs - 8U) : 7U;

		mask |= mcs_bits(ss2_max, 7U) << RTL8812FE_RMASK_HT_2SS_SHIFT;
	}
	return mask;
}

static u32 vht_rate_mask(u8 raid, u8 bw, u8 nss, u8 max_mcs)
{
	u8 vht_cap = (bw == RTL8812FE_BW_20MHZ && max_mcs > 8U) ? 8U : 9U;
	u32 ss_bits = mcs_bits(max_mcs, vht_cap) & RTL8812FE_RMASK_VHT_MCS_MASK;
	u32 mask = ss_bits << RTL8812FE_RMASK_VHT_1SS_SHIFT;

	if (raid == RTL8812FE_RAID_VHT_2SS && nss >= 2U)
		mask |= ss_bits << RTL8812FE_RMASK_VHT_2SS_SHIFT;
	return mask;
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_rate_mask(u8 raid, u8 bw, u8 nss,
						  u8 max_mcs, u32 *mask_out)
{
	u32 mask = RTL8812FE_RMASK_OFDM_ALL;

	if (!mask_out)
		return RTL8812FE_H2C_ERR_ARG;
	if (!raid_is_valid(raid) || bw > RTL8812FE_BW_80MHZ ||
	    nss < 1U || nss > 2U)
		return RTL8812FE_H2C_ERR_RANGE;

	if (raid == RTL8812FE_RAID_HT_1SS || raid == RTL8812FE_RAID_HT_2SS)
		mask |= ht_rate_mask(raid, nss, max_mcs);
	else if (raid == RTL8812FE_RAID_VHT_1SS ||
		 raid == RTL8812FE_RAID_VHT_2SS)
		mask |= vht_rate_mask(raid, bw, nss, max_mcs);

	*mask_out = mask;
	return RTL8812FE_H2C_OK;
}

static u8 macid_cfg_flags(const struct rtl8812fe_macid_cfg *cfg)
{
	u8 flags = (u8)(((cfg->bw & RTL8812FE_MACID_CFG_BW_MASK) <<
			 RTL8812FE_MACID_CFG_BW_SHIFT) |
			RTL8812FE_MACID_CFG_DISPT);

	if (cfg->ldpc)
		flags |= RTL8812FE_MACID_CFG_LDPC_BIT;
	if (cfg->no_update)
		flags |= RTL8812FE_MACID_CFG_NO_UPDATE;
	if (cfg->raid == RTL8812FE_RAID_VHT_1SS ||
	    cfg->raid == RTL8812FE_RAID_VHT_2SS)
		flags |= RTL8812FE_MACID_CFG_VHT_EN;
	return flags;
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_encode_macid_cfg(
	const struct rtl8812fe_macid_cfg *cfg, u8 out[RTL8812FE_H2C_PKT_LEN])
{
	if (!cfg || !out)
		return RTL8812FE_H2C_ERR_ARG;
	if (cfg->macid > RTL8812FE_H2C_MAX_MACID ||
	    cfg->bw > RTL8812FE_BW_80MHZ || !raid_is_valid(cfg->raid))
		return RTL8812FE_H2C_ERR_RANGE;

	zero_pkt(out);
	out[0] = RTL8812FE_H2C_CMD_MACID_CFG;
	out[1] = cfg->macid;
	out[2] = (u8)((cfg->raid & RTL8812FE_MACID_CFG_RAID_MASK) |
		      (cfg->sgi ? RTL8812FE_MACID_CFG_SGI_BIT : 0U));
	out[3] = macid_cfg_flags(cfg);
	rtl8812fe_put32(out + 4, cfg->rate_mask);
	return RTL8812FE_H2C_OK;
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_build_ra_pkt(
	const struct rtl8812fe_h2c_ra_params *params,
	u8 out[RTL8812FE_H2C_PKT_LEN])
{
	struct rtl8812fe_macid_cfg cfg;
	enum rtl8812fe_h2c_status st;
	u8 raid = 0U;
	u32 mask = 0U;

	if (!params || !out)
		return RTL8812FE_H2C_ERR_ARG;
	st = rtl8812fe_h2c_select_raid(params->is_vht, params->is_ht,
				       params->nss, &raid);
	if (st != RTL8812FE_H2C_OK)
		return st;
	st = rtl8812fe_h2c_rate_mask(raid, params->bw, params->nss,
				     params->max_mcs, &mask);
	if (st != RTL8812FE_H2C_OK)
		return st;

	cfg = (struct rtl8812fe_macid_cfg){
		.macid = params->macid,
		.raid = raid,
		.bw = params->bw,
		.sgi = params->sgi,
		.ldpc = params->ldpc,
		.stbc = params->stbc,
		.no_update = params->no_update,
		.rate_mask = mask,
	};
	return rtl8812fe_h2c_encode_macid_cfg(&cfg, out);
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_box_regs(
	u8 slot, u16 *box_reg, u16 *ext_reg)
{
	if (!box_reg || !ext_reg)
		return RTL8812FE_H2C_ERR_ARG;
	if (slot >= RTL8812FE_H2C_MAX_HMEBOX)
		return RTL8812FE_H2C_ERR_RANGE;

	*box_reg = (u16)(RTL8812FE_REG_HMEBOX0 + (u16)slot * 4U);
	*ext_reg = (u16)(RTL8812FE_REG_HMEBOX0_EX + (u16)slot * 4U);
	return RTL8812FE_H2C_OK;
}

u8 rtl8812fe_h2c_rssi_from_dbm(int rssi_dbm)
{
	const int min_dbm = -RTL8812FE_H2C_RSSI_OFFSET_DBM;
	const int max_dbm = (int)RTL8812FE_H2C_MAX_RSSI -
			    RTL8812FE_H2C_RSSI_OFFSET_DBM;

	/* Compare before arithmetic to avoid signed long overflow on 32-bit MIPS. */
	if (rssi_dbm <= min_dbm)
		return 0U;
	if (rssi_dbm >= max_dbm)
		return (u8)RTL8812FE_H2C_MAX_RSSI;
	return (u8)(rssi_dbm - min_dbm);
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_encode_rssi(
	const struct rtl8812fe_rssi_cfg *cfg, u8 out[RTL8812FE_H2C_PKT_LEN])
{
	if (!cfg || !out)
		return RTL8812FE_H2C_ERR_ARG;
	if (cfg->macid > RTL8812FE_H2C_MAX_MACID ||
	    cfg->rssi > RTL8812FE_H2C_MAX_RSSI)
		return RTL8812FE_H2C_ERR_RANGE;

	zero_pkt(out);
	out[0] = RTL8812FE_H2C_CMD_RSSI_SETTING;
	out[1] = cfg->macid;
	out[3] = (u8)(cfg->rssi & 0x7fU);
	out[4] = cfg->is_ra_reset ? H2C_RSSI_RESET_BIT : 0U;
	return RTL8812FE_H2C_OK;
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_build_rssi_pkt(
	u8 macid, int rssi_dbm, bool is_ra_reset,
	u8 out[RTL8812FE_H2C_PKT_LEN])
{
	struct rtl8812fe_rssi_cfg cfg = {
		.macid = macid,
		.rssi = rtl8812fe_h2c_rssi_from_dbm(rssi_dbm),
		.is_ra_reset = is_ra_reset,
	};

	return rtl8812fe_h2c_encode_rssi(&cfg, out);
}

enum rtl8812fe_h2c_status rtl8812fe_h2c_encode_txrpt_req(
	const struct rtl8812fe_txrpt_req *req, u8 out[RTL8812FE_H2C_PKT_LEN])
{
	if (!req || !out)
		return RTL8812FE_H2C_ERR_ARG;
	if (req->macid > RTL8812FE_H2C_MAX_MACID || req->rpt_type > 1U)
		return RTL8812FE_H2C_ERR_RANGE;

	zero_pkt(out);
	out[0] = RTL8812FE_H2C_CMD_AP_REQ_TXRPT;
	out[1] = req->macid;
	out[2] = 0xffU;
	out[3] = req->rpt_type ? H2C_TXRPT_PERIODIC_BIT : 0U;
	return RTL8812FE_H2C_OK;
}

static enum rtl8812fe_h2c_status decode_tx_report(
	const u8 *buf, size_t len, struct rtl8812fe_c2h_report *out)
{
	if (len < RTL8812FE_C2H_TX_RPT_MIN_LEN)
		return RTL8812FE_H2C_ERR_TRUNC;
	out->kind = RTL8812FE_C2H_KIND_TX_REPORT;
	out->macid = buf[C2H_TXRPT_MACID_OFF] & RTL8812FE_H2C_MAX_MACID;
	out->tx_ok_cnt = rtl8812fe_get16(buf + C2H_TXRPT_OK_OFF);
	out->tx_fail_cnt = rtl8812fe_get16(buf + C2H_TXRPT_FAIL_OFF);
	out->tx_ok = out->tx_ok_cnt > 0U && out->tx_fail_cnt == 0U;
	return RTL8812FE_H2C_OK;
}

static enum rtl8812fe_h2c_status decode_ccx_rpt(
	const u8 *buf, size_t len, struct rtl8812fe_c2h_report *out)
{
	u8 status;

	if (len != RTL8812FE_C2H_CCX_RPT_LEN)
		return RTL8812FE_H2C_ERR_TRUNC;
	status = buf[C2H_CCX_STATUS_OFF];
	out->kind = RTL8812FE_C2H_KIND_CCX_RPT;
	out->tx_ok = (status & C2H_CCX_OK_BIT) != 0U;
	out->drop_retry_limit = (status & C2H_CCX_DROP_RL_BIT) != 0U;
	out->drop_lifetime = (status & C2H_CCX_DROP_LT_BIT) != 0U;
	out->final_rate = buf[C2H_CCX_RATE_OFF];
	out->sw_define = buf[C2H_CCX_SWDEF_OFF];
	out->retry_cnt = buf[C2H_CCX_RETRY_OFF];
	out->macid = buf[C2H_CCX_MACID_OFF] & RTL8812FE_H2C_MAX_MACID;
	return RTL8812FE_H2C_OK;
}

static enum rtl8812fe_h2c_status decode_tx_rate(
	const u8 *buf, size_t len, struct rtl8812fe_c2h_report *out)
{
	if (len < RTL8812FE_C2H_TX_RATE_MIN_LEN)
		return RTL8812FE_H2C_ERR_TRUNC;
	out->kind = RTL8812FE_C2H_KIND_TX_RATE;
	out->macid = buf[C2H_TXRATE_MACID_OFF] & RTL8812FE_H2C_MAX_MACID;
	out->final_rate = buf[C2H_TXRATE_RATE_OFF];
	return RTL8812FE_H2C_OK;
}

static enum rtl8812fe_h2c_status decode_tx_retry(
	const u8 *buf, size_t len, struct rtl8812fe_c2h_report *out)
{
	if (len < RTL8812FE_C2H_TX_RETRY_MIN_LEN)
		return RTL8812FE_H2C_ERR_TRUNC;
	out->kind = RTL8812FE_C2H_KIND_TX_RETRY;
	out->macid = buf[C2H_TXRETRY_MACID_OFF] & RTL8812FE_H2C_MAX_MACID;
	out->retry_cnt = buf[C2H_TXRETRY_CNT_OFF];
	return RTL8812FE_H2C_OK;
}

static enum rtl8812fe_h2c_status decode_extend(
	const u8 *buf, size_t len, struct rtl8812fe_c2h_report *out)
{
	if (len < C2H_CCX_HDR_LEN)
		return RTL8812FE_H2C_ERR_TRUNC;
	if (buf[2] == RTL8812FE_EXT_C2H_CCX_RPT)
		return decode_ccx_rpt(buf, len, out);
	return RTL8812FE_H2C_ERR_UNKNOWN_CMD;
}

enum rtl8812fe_h2c_status rtl8812fe_c2h_decode(
	const u8 *buf, size_t len, struct rtl8812fe_c2h_report *out)
{
	if (!buf || !out)
		return RTL8812FE_H2C_ERR_ARG;
	*out = (struct rtl8812fe_c2h_report){ 0 };
	if (len < RTL8812FE_C2H_HDR_LEN)
		return RTL8812FE_H2C_ERR_TRUNC;
	if (len > RTL8812FE_C2H_MAX_LEN)
		return RTL8812FE_H2C_ERR_RANGE;

	out->cmd_id = buf[0];
	out->seq = buf[1];

	switch (buf[0]) {
	case RTL8812FE_C2H_TX_REPORT:
		return decode_tx_report(buf, len, out);
	case RTL8812FE_C2H_TX_RATE:
		return decode_tx_rate(buf, len, out);
	case RTL8812FE_C2H_TX_RETRY:
		return decode_tx_retry(buf, len, out);
	case RTL8812FE_C2H_EXTEND_IND:
		return decode_extend(buf, len, out);
	default:
		return RTL8812FE_H2C_ERR_UNKNOWN_CMD;
	}
}
