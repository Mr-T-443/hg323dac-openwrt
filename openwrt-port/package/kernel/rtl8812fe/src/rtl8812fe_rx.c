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

#define RXDESC_DW3_OFFSET	12U
#define RXDESC_DW4_OFFSET	16U
/* Note: HalComRXDesc.h defines DW4[5:4] as BW on 8881A/8192E; verify live
 * RTL8812F silicon against Jaguar3 PHYSTS rxsc before relying on DW4[5:4].
 */
#define RXDESC_DW4_BW_SHIFT	4U
#define RXDESC_DW4_BW_MASK	0x03U
#define RXDESC_BW_CODE_20	0U
#define RXDESC_BW_CODE_40	1U
#define RXDESC_BW_CODE_80	2U

/* Jaguar3 (PHYSTS 3rd type) layout used by RTL8812F (2T2R, paths A/B). */
#define PHYSTS_OFF_PAGE		0U
#define PHYSTS_OFF_PWDB_A	1U
#define PHYSTS_OFF_PWDB_B	2U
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

static u8 decode_bw_mhz(u32 bw_code)
{
	switch (bw_code) {
	case RXDESC_BW_CODE_40:
		return RTL8812FE_RX_BW_40MHZ;
	case RXDESC_BW_CODE_80:
		return RTL8812FE_RX_BW_80MHZ;
	case RXDESC_BW_CODE_20:
	default:
		return RTL8812FE_RX_BW_20MHZ;
	}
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

static bool decode_physts_rssi(const u8 *phy, u16 phy_len, int8_t *rssi_out)
{
	u8 page;
	int pwdb;

	if (phy_len < RTL8812FE_RX_PHYSTS_MIN_LEN)
		return false;

	page = phy[PHYSTS_OFF_PAGE] & PHYSTS_PAGE_MASK;
	if (page > PHYSTS_PAGE_OFDM_MAX)
		return false;

	pwdb = select_physts_pwdb(phy, page);
	if (pwdb < 0)
		return false;

	*rssi_out = clamp_rssi_dbm(pwdb);
	return true;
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
	u32 dw3, dw4;

	if (!out || !validate_rx_frame(bd, bd_len, buf, buf_len, &info))
		return false;

	dw3 = rtl8812fe_get32(buf + RXDESC_DW3_OFFSET);
	dw4 = rtl8812fe_get32(buf + RXDESC_DW4_OFFSET);
	meta.rx_rate = (u8)(dw3 & RTL8812FE_RX_RATE_MASK);
	meta.bw_mhz = decode_bw_mhz((dw4 >> RXDESC_DW4_BW_SHIFT) & RXDESC_DW4_BW_MASK);
	meta.physt = !!(info.dw0 & RXDESC_PHYST);
	if (meta.physt && info.drv_info >= RTL8812FE_RX_PHYSTS_MIN_LEN) {
		meta.has_rssi = decode_physts_rssi(buf + sizeof(struct rtl8812fe_rxdesc),
						   info.drv_info, &meta.rssi_dbm);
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
