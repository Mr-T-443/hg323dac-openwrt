/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure C11 freestanding RTL8812F H2C rate-adaptation and C2H TX-report codec.
 *
 * Command IDs and C2H layouts follow the Realtek 88XX HALMAC / vendor driver
 * convention (verified C2H IDs match sibling rtl8192fe/src/reg.h).  MMIO
 * HMEBOX mailbox registers (0x01cc/0x01d0/0x01f0) are defined below; note
 * that rtl8812fe_proto.h offsets 0x1320..0x132c correspond to H2CQ TXBD
 * queue registers (DESA/NUM/IDX) alongside H2CQ_CSR (0x1330) on 88XX silicon.
 * Do not enable firmware RA (clear TXDESC USERATE) on live hardware until
 * H2C_CMD_MACID_CFG and C2H TX-report round-trips are verified on target.
 */
#ifndef RTL8812FE_H2C_H
#define RTL8812FE_H2C_H

#include "rtl8812fe_proto.h"

#define RTL8812FE_H2C_PKT_LEN		8U
#define RTL8812FE_H2C_MAX_MACID		127U
#define RTL8812FE_H2C_MAX_RSSI		100U
#define RTL8812FE_H2C_RSSI_OFFSET_DBM	110
#define RTL8812FE_H2C_MAX_HMEBOX	4U

/* Realtek 88XX / HALMAC V0 4-slot 8-byte MMIO H2C mailbox registers. */
#define RTL8812FE_REG_HMETFR		0x01ccU
#define RTL8812FE_REG_HMEBOX0		0x01d0U
#define RTL8812FE_REG_HMEBOX0_EX	0x01f0U

/* Realtek 88XX / RTL8812F H2C command IDs (Hal88XXFirmware.h / halmac). */
#define RTL8812FE_H2C_CMD_MACID_CFG	0x40U
#define RTL8812FE_H2C_CMD_RSSI_SETTING	0x42U
#define RTL8812FE_H2C_CMD_AP_REQ_TXRPT	0x43U

/* Bitmasks for H2C_CMD_MACID_CFG byte 2 (SGI/RAID) and byte 3 (flags). */
#define RTL8812FE_MACID_CFG_RAID_MASK	0x1fU
#define RTL8812FE_MACID_CFG_SGI_BIT	(1U << 7)	/* byte 2 bit 7 */
#define RTL8812FE_MACID_CFG_BW_SHIFT	0U		/* byte 3 bits 1:0 */
#define RTL8812FE_MACID_CFG_BW_MASK	0x03U
#define RTL8812FE_MACID_CFG_LDPC_BIT	(1U << 2)	/* byte 3 bit 2 */
#define RTL8812FE_MACID_CFG_NO_UPDATE	(1U << 3)	/* byte 3 bit 3 */
#define RTL8812FE_MACID_CFG_VHT_EN	(1U << 4)	/* byte 3 bit 4 (WHT_EN) */
#define RTL8812FE_MACID_CFG_DISPT	(1U << 6)	/* byte 3 bit 6 (DisableTXPowerTraining) */

/* Rate-mask bit positions (88XX 32-bit rate bitmap for 5 GHz). */
#define RTL8812FE_RMASK_OFDM_SHIFT	4U
#define RTL8812FE_RMASK_OFDM_ALL	0x0ff0U		/* 6..54 Mbps (bits 4..11) */
#define RTL8812FE_RMASK_HT_1SS_SHIFT	12U
#define RTL8812FE_RMASK_HT_1SS_ALL	0x000ff000U	/* MCS 0..7 (bits 12..19) */
#define RTL8812FE_RMASK_HT_2SS_SHIFT	20U
#define RTL8812FE_RMASK_HT_2SS_ALL	0x0ff00000U	/* MCS 8..15 (bits 20..27) */
#define RTL8812FE_RMASK_VHT_1SS_SHIFT	12U
#define RTL8812FE_RMASK_VHT_2SS_SHIFT	22U
#define RTL8812FE_RMASK_VHT_MCS_MASK	0x03ffU		/* 10 bits: MCS 0..9 */

/* C2H packet IDs (aligned with sibling rtl8192fe/src/reg.h). */
#define RTL8812FE_C2H_MAX_LEN		256U
#define RTL8812FE_C2H_TX_REPORT		0x03U
#define RTL8812FE_C2H_TX_RATE		0x04U
#define RTL8812FE_C2H_TX_RETRY		0x0dU
#define RTL8812FE_C2H_EXTEND_IND	0xffU
#define RTL8812FE_EXT_C2H_CCX_RPT	0x0fU

#define RTL8812FE_C2H_HDR_LEN		2U
#define RTL8812FE_C2H_TX_RPT_MIN_LEN	8U
#define RTL8812FE_C2H_TX_RATE_MIN_LEN	14U
#define RTL8812FE_C2H_TX_RETRY_MIN_LEN	11U
#define RTL8812FE_C2H_CCX_RPT_LEN	20U

/* ARFR Rate-ID assignments for 5 GHz (MRateIdxToARFRId88XX in Hal88XXFirmware.c). */
enum rtl8812fe_raid {
	RTL8812FE_RAID_HT_2SS		= 4U,	/* 5 GHz HT 2SS MCS 0..15 */
	RTL8812FE_RAID_HT_1SS		= 5U,	/* 5 GHz HT 1SS MCS 0..7 */
	RTL8812FE_RAID_OFDM		= 7U,	/* 5 GHz legacy 6..54 Mbps */
	RTL8812FE_RAID_VHT_2SS		= 9U,	/* 5 GHz VHT 2SS MCS 0..9 */
	RTL8812FE_RAID_VHT_1SS		= 10U,	/* 5 GHz VHT 1SS MCS 0..9 */
};

enum rtl8812fe_h2c_status {
	RTL8812FE_H2C_OK		= 0,
	RTL8812FE_H2C_ERR_ARG		= -1,
	RTL8812FE_H2C_ERR_TRUNC		= -2,
	RTL8812FE_H2C_ERR_UNKNOWN_CMD	= -3,
	RTL8812FE_H2C_ERR_RANGE		= -4,
};

struct rtl8812fe_macid_cfg {
	u8 macid;		/* 0..127 */
	u8 raid;		/* enum rtl8812fe_raid */
	u8 bw;			/* RTL8812FE_BW_{20,40,80}MHZ */
	bool sgi;
	bool ldpc;
	bool stbc;
	bool no_update;
	u32 rate_mask;		/* 32-bit 88XX rate mask */
};

struct rtl8812fe_h2c_ra_params {
	u8 macid;		/* 0..127 */
	u8 bw;			/* RTL8812FE_BW_{20,40,80}MHZ */
	bool is_vht;
	bool is_ht;
	u8 nss;			/* 1..2 */
	u8 max_mcs;		/* peer max MCS index */
	bool sgi;
	bool ldpc;
	bool stbc;
	bool no_update;
};

struct rtl8812fe_rssi_cfg {
	u8 macid;		/* 0..127 */
	u8 rssi;		/* 0..100 (PWDB percentage scale) */
	bool is_ra_reset;
};

struct rtl8812fe_txrpt_req {
	u8 macid;		/* 0..127 */
	u8 rpt_type;		/* 0 = single, 1 = periodic */
};

enum rtl8812fe_c2h_kind {
	RTL8812FE_C2H_KIND_TX_REPORT	= 1,
	RTL8812FE_C2H_KIND_TX_RATE	= 2,
	RTL8812FE_C2H_KIND_TX_RETRY	= 3,
	RTL8812FE_C2H_KIND_CCX_RPT	= 4,
};

struct rtl8812fe_c2h_report {
	u8 kind;		/* enum rtl8812fe_c2h_kind */
	u8 cmd_id;
	u8 seq;
	u8 macid;
	u8 final_rate;		/* hardware rate index */
	u8 retry_cnt;
	bool tx_ok;
	bool drop_retry_limit;
	bool drop_lifetime;
	u8 sw_define;
	u16 tx_ok_cnt;
	u16 tx_fail_cnt;
};

enum rtl8812fe_h2c_status rtl8812fe_h2c_select_raid(bool is_vht, bool is_ht,
						    u8 nss, u8 *raid_out);
enum rtl8812fe_h2c_status rtl8812fe_h2c_rate_mask(u8 raid, u8 bw, u8 nss,
						  u8 max_mcs, u32 *mask_out);

enum rtl8812fe_h2c_status rtl8812fe_h2c_encode_macid_cfg(
	const struct rtl8812fe_macid_cfg *cfg, u8 out[RTL8812FE_H2C_PKT_LEN]);
enum rtl8812fe_h2c_status rtl8812fe_h2c_build_ra_pkt(
	const struct rtl8812fe_h2c_ra_params *params,
	u8 out[RTL8812FE_H2C_PKT_LEN]);
enum rtl8812fe_h2c_status rtl8812fe_h2c_box_regs(
	u8 slot, u16 *box_reg, u16 *ext_reg);
/*
 * H2C_CMD_RSSI_SETTING (0x42) 8-byte Hal88XX/HALMAC mailbox layout:
 * byte 0: cmd_id (0x42), byte 1: macid (0..127), byte 2: reserved (0x00),
 * byte 3: PWDB rssi (0..100, bits 6:0), byte 4 bit 0: is_ra_reset.
 */
u8 rtl8812fe_h2c_rssi_from_dbm(int rssi_dbm);
enum rtl8812fe_h2c_status rtl8812fe_h2c_encode_rssi(
	const struct rtl8812fe_rssi_cfg *cfg, u8 out[RTL8812FE_H2C_PKT_LEN]);
enum rtl8812fe_h2c_status rtl8812fe_h2c_build_rssi_pkt(
	u8 macid, int rssi_dbm, bool is_ra_reset,
	u8 out[RTL8812FE_H2C_PKT_LEN]);
enum rtl8812fe_h2c_status rtl8812fe_h2c_encode_txrpt_req(
	const struct rtl8812fe_txrpt_req *req, u8 out[RTL8812FE_H2C_PKT_LEN]);

enum rtl8812fe_h2c_status rtl8812fe_c2h_decode(
	const u8 *buf, size_t len, struct rtl8812fe_c2h_report *out);

#endif
