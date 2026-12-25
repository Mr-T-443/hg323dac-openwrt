/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RTL8812FE_RX_H
#define RTL8812FE_RX_H

#include "rtl8812fe_proto.h"

#define RTL8812FE_RX_RING_SIZE		256U

#define RTL8812FE_RX_RATE_MASK		0x7fU
#define RTL8812FE_RATE_1M		0x00U
#define RTL8812FE_RATE_11M		0x03U
#define RTL8812FE_RATE_6M		0x04U
#define RTL8812FE_RATE_54M		0x0bU
#define RTL8812FE_RATE_MCS0		0x0cU
#define RTL8812FE_RATE_MCS15		0x1bU
#define RTL8812FE_RATE_VHT1SS_MCS0	0x2cU
#define RTL8812FE_RATE_VHT1SS_MCS9	0x35U
#define RTL8812FE_RATE_VHT2SS_MCS0	0x36U
#define RTL8812FE_RATE_VHT2SS_MCS9	0x3fU

#define RTL8812FE_RX_BW_20MHZ		20U
#define RTL8812FE_RX_BW_40MHZ		40U
#define RTL8812FE_RX_BW_80MHZ		80U

#define RTL8812FE_RX_PHYSTS_MIN_LEN	8U
#define RTL8812FE_RX_RSSI_MIN_DBM	(-100)
#define RTL8812FE_RX_RSSI_MAX_DBM	(-10)

struct rtl8812fe_rx_completion {
	u16 tag;
	u16 offset;
	u16 length;
	bool crc_error;
	bool icv_error;
};

struct rtl8812fe_rx_metadata {
	u8 rx_rate;
	u8 bw_mhz;
	int8_t rssi_dbm;
	bool physt;
	bool has_rssi;
	/* Additive Jaguar3 PHYSTS and RXDESC DW1/DW2 fields (0 when absent). */
	u8 rxsc;
	bool has_bw;
	bool is_agg;
	bool is_amsdu;
	bool more_frag;
	bool is_c2h;
	bool fcs_ok;
};

/* The RXBD byte count includes RXDESC, driver info and alignment padding.
 * Success means a complete frame. Check both error flags before delivery.
 */
bool rtl8812fe_rx_parse(const u8 *bd, size_t bd_len, const u8 *buf, size_t buf_len,
			struct rtl8812fe_rx_completion *out);

/* Extract RXDESC rate/flags and optional Jaguar3 PHYSTS RSSI/BW metadata from
 * a complete RX buffer without altering rtl8812fe_rx_parse(). Never reads past
 * the validated RXBD byte count or buf_len. On RTL8812F, DW4[5:4] is not BW;
 * BW is decoded from Jaguar3 PHYSTS byte 5 (l_rxsc/ht_rxsc) when PHYST=1,
 * C2H=0, drv_info >= 8, and page is 0..5. When rxsc == 0 (full channel BW),
 * has_bw is false and bw_mhz defaults to 20 MHz so callers may substitute
 * their active channel width. Sets has_rssi=false and rssi_dbm=0 when PHYST=0,
 * C2H=1, drv_info < 8, or PHYSTS page/PWDB bytes are unsupported or invalid.
 */
bool rtl8812fe_rx_meta(const u8 *bd, size_t bd_len, const u8 *buf, size_t buf_len,
		       struct rtl8812fe_rx_metadata *out);

static inline u16 rtl8812fe_rx_next_tag(u16 tag)
{
	return (tag + 1U) & RTL8812FE_RX_TAG_MASK;
}

/* Both helpers return -1 for invalid indices or a non-power-of-two size. */
int rtl8812fe_rx_pending(u16 host, u16 hw, u16 size);
int rtl8812fe_rx_next(u16 index, u16 size);

#endif
