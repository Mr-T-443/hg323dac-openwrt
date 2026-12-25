// SPDX-License-Identifier: GPL-2.0-only
#include "rtl8812fe_rx.h"

#define RXBD_COMPLETE		(RTL8812FE_RXBD_FS | RTL8812FE_RXBD_LS)
#define RXBD_TAG_SHIFT		16U

#define RXDESC_CRC_ERR		(1U << 14)
#define RXDESC_ICV_ERR		(1U << 15)
#define RXDESC_DRV_INFO_SHIFT	16U
#define RXDESC_DRV_INFO_MASK	0x0fU
#define RXDESC_DRV_INFO_UNIT	8U
#define RXDESC_SHIFT_SHIFT	24U
#define RXDESC_SHIFT_MASK	0x03U
#define RXDESC_PHYST		(1U << 26)

#define RXDESC_DW1_OFFSET	4U
#define RXDESC_DW1_AMSDU	(1U << 13)
#define RXDESC_DW1_PAGGR	(1U << 15)
#define RXDESC_DW1_MF		(1U << 27)

#define RXDESC_DW2_OFFSET	8U
#define RXDESC_DW2_C2H		(1U << 28)
#define RXDESC_DW2_FCS_OK	(1U << 31)

#define RXDESC_DW3_OFFSET	12U

/* Jaguar3 (PHYSTS 3rd type) layout used by RTL8812F (2T2R, paths A/B).
 * Byte 5 holds l_rxsc in [3:0] and ht_rxsc in [7:4] on pages 0..5.
 */
#define PHYSTS_OFF_PAGE		0U
#define PHYSTS_OFF_PWDB_A	1U
#define PHYSTS_OFF_PWDB_B	2U
#define PHYSTS_OFF_RXSC		5U
#define PHYSTS_RXSC_MASK	0x0fU
#define PHYSTS_RXSC_SHIFT_HT	4U
#define PHYSTS_RXSC_FULL_BW	0U
#define PHYSTS_RXSC_20_MAX	8U
#define PHYSTS_RXSC_40_MIN	9U
#define PHYSTS_RXSC_40_MAX	12U
#define PHYSTS_PAGE_MASK	0x0fU
#define PHYSTS_PAGE_CCK		0U
#define PHYSTS_PAGE_OFDM_MAX	5U
#define PHYSTS_PWDB_MAX		0x7fU
#define PHYSTS_RSSI_OFFSET_DBM	110

struct rx_frame_info {
	u32 dw0;
	u16 tag;
	u16 drv_info;
	u16 offset;
	u16 length;
};

static bool validate_rx_frame(const u8 *bd, size_t bd_len, const u8 *buf,
			      size_t buf_len, struct rx_frame_info *info)
{
	u32 control, dw0;
	u16 bytes, length, drv_info, shift, offset;

	if (!bd || bd_len < sizeof(struct rtl8812fe_rxbd) || !buf)
		return false;

	control = rtl8812fe_get32(bd);
	if ((control & RXBD_COMPLETE) != RXBD_COMPLETE)
		return false;

	bytes = (u16)(control & RTL8812FE_RX_LEN_MASK);
	if (bytes < sizeof(struct rtl8812fe_rxdesc) || bytes > buf_len)
		return false;

	dw0 = rtl8812fe_get32(buf);
	length = (u16)(dw0 & RTL8812FE_RX_LEN_MASK);
	drv_info = (u16)(((dw0 >> RXDESC_DRV_INFO_SHIFT) & RXDESC_DRV_INFO_MASK) *
			 RXDESC_DRV_INFO_UNIT);
	shift = (u16)((dw0 >> RXDESC_SHIFT_SHIFT) & RXDESC_SHIFT_MASK);
	offset = (u16)(sizeof(struct rtl8812fe_rxdesc) + drv_info + shift);

	if (!length || offset > bytes || length > (size_t)bytes - offset)
		return false;

	info->dw0 = dw0;
	info->tag = (u16)((control >> RXBD_TAG_SHIFT) & RTL8812FE_RX_TAG_MASK);
	info->drv_info = drv_info;
	info->offset = offset;
	info->length = length;
	return true;
}

static bool decode_rxsc_bw_mhz(u8 rxsc, u8 *bw_out)
{
	if (rxsc == PHYSTS_RXSC_FULL_BW) {
		*bw_out = RTL8812FE_RX_BW_20MHZ;
		return false;
	}
	if (rxsc <= PHYSTS_RXSC_20_MAX) {
		*bw_out = RTL8812FE_RX_BW_20MHZ;
		return true;
	}
	if (rxsc <= PHYSTS_RXSC_40_MAX) {
		*bw_out = RTL8812FE_RX_BW_40MHZ;
		return true;
	}
	*bw_out = RTL8812FE_RX_BW_80MHZ;
	return true;
}

static int8_t clamp_rssi_dbm(int raw_pwdb)
{
	int dbm = raw_pwdb - PHYSTS_RSSI_OFFSET_DBM;

	if (dbm < RTL8812FE_RX_RSSI_MIN_DBM)
		return RTL8812FE_RX_RSSI_MIN_DBM;
	if (dbm > RTL8812FE_RX_RSSI_MAX_DBM)
		return RTL8812FE_RX_RSSI_MAX_DBM;
	return (int8_t)dbm;
}

static int select_physts_pwdb(const u8 *phy, u8 page)
{
	int best = -1;
	u8 a = phy[PHYSTS_OFF_PWDB_A];
	u8 b = phy[PHYSTS_OFF_PWDB_B];

	if (a <= PHYSTS_PWDB_MAX)
		best = a;
	if (page != PHYSTS_PAGE_CCK && b <= PHYSTS_PWDB_MAX && b > best)
		best = b;
	return best;
}

static void decode_physts_info(const u8 *phy, u16 phy_len,
			       struct rtl8812fe_rx_metadata *meta)
{
	u8 page, rxsc_byte;
	int pwdb;

	if (phy_len < RTL8812FE_RX_PHYSTS_MIN_LEN)
		return;

	page = phy[PHYSTS_OFF_PAGE] & PHYSTS_PAGE_MASK;
	if (page > PHYSTS_PAGE_OFDM_MAX)
		return;

	rxsc_byte = phy[PHYSTS_OFF_RXSC];
	if (page == PHYSTS_PAGE_CCK) {
		meta->rxsc = rxsc_byte & PHYSTS_RXSC_MASK;
		meta->bw_mhz = RTL8812FE_RX_BW_20MHZ;
		meta->has_bw = true;
	} else if (meta->rx_rate <= RTL8812FE_RATE_54M) {
		meta->rxsc = rxsc_byte & PHYSTS_RXSC_MASK;
		meta->has_bw = decode_rxsc_bw_mhz(meta->rxsc, &meta->bw_mhz);
	} else {
		meta->rxsc = (u8)(rxsc_byte >> PHYSTS_RXSC_SHIFT_HT);
		meta->has_bw = decode_rxsc_bw_mhz(meta->rxsc, &meta->bw_mhz);
	}

	pwdb = select_physts_pwdb(phy, page);
	if (pwdb >= 0) {
		meta->rssi_dbm = clamp_rssi_dbm(pwdb);
		meta->has_rssi = true;
	}
}

bool rtl8812fe_rx_parse(const u8 *bd, size_t bd_len, const u8 *buf, size_t buf_len,
			struct rtl8812fe_rx_completion *out)
{
	struct rx_frame_info info;

	if (!out || !validate_rx_frame(bd, bd_len, buf, buf_len, &info))
		return false;

	out->tag = info.tag;
	out->offset = info.offset;
	out->length = info.length;
	out->crc_error = !!(info.dw0 & RXDESC_CRC_ERR);
	out->icv_error = !!(info.dw0 & RXDESC_ICV_ERR);
	return true;
}

bool rtl8812fe_rx_meta(const u8 *bd, size_t bd_len, const u8 *buf, size_t buf_len,
		       struct rtl8812fe_rx_metadata *out)
{
	struct rx_frame_info info;
	struct rtl8812fe_rx_metadata meta = { 0 };
	u32 dw1, dw2, dw3;

	if (!out || !validate_rx_frame(bd, bd_len, buf, buf_len, &info))
		return false;

	dw1 = rtl8812fe_get32(buf + RXDESC_DW1_OFFSET);
	dw2 = rtl8812fe_get32(buf + RXDESC_DW2_OFFSET);
	dw3 = rtl8812fe_get32(buf + RXDESC_DW3_OFFSET);

	meta.rx_rate = (u8)(dw3 & RTL8812FE_RX_RATE_MASK);
	meta.bw_mhz = RTL8812FE_RX_BW_20MHZ;
	meta.physt = !!(info.dw0 & RXDESC_PHYST);
	meta.is_amsdu = !!(dw1 & RXDESC_DW1_AMSDU);
	meta.is_agg = !!(dw1 & RXDESC_DW1_PAGGR);
	meta.more_frag = !!(dw1 & RXDESC_DW1_MF);
	meta.is_c2h = !!(dw2 & RXDESC_DW2_C2H);
	meta.fcs_ok = !!(dw2 & RXDESC_DW2_FCS_OK);

	if (meta.physt && !meta.is_c2h &&
	    info.drv_info >= RTL8812FE_RX_PHYSTS_MIN_LEN) {
		decode_physts_info(buf + sizeof(struct rtl8812fe_rxdesc),
				   info.drv_info, &meta);
	}
	*out = meta;
	return true;
}

static bool valid_index(u16 index, u16 size)
{
	return index < size && !(size & (size - 1U));
}

int rtl8812fe_rx_pending(u16 host, u16 hw, u16 size)
{
	if (!valid_index(host, size) || hw >= size)
		return -1;
	return (hw + (u32)size - host) & (size - 1U);
}

int rtl8812fe_rx_next(u16 index, u16 size)
{
	if (!valid_index(index, size))
		return -1;
	return (index + 1U) & (size - 1U);
}
