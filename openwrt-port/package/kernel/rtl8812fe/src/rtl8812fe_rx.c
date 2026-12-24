// SPDX-License-Identifier: GPL-2.0-only
#include "rtl8812fe_rx.h"

#define RXBD_COMPLETE	(RTL8812FE_RXBD_FS | RTL8812FE_RXBD_LS)
#define RXDESC_CRC_ERR	(1U << 14)
#define RXDESC_ICV_ERR	(1U << 15)

static bool parse_rxdesc(const u8 *buf, size_t bytes, u16 tag,
			 struct rtl8812fe_rx_completion *out)
{
	u32 dw0 = rtl8812fe_get32(buf);
	u16 length = dw0 & RTL8812FE_RX_LEN_MASK;
	u16 drv_info = ((dw0 >> 16) & 0xfU) * 8U;
	u16 shift = (dw0 >> 24) & 3U;
	u16 offset = sizeof(struct rtl8812fe_rxdesc) + drv_info + shift;

	if (!length || offset > bytes || length > bytes - offset)
		return false;

	out->tag = tag;
	out->offset = offset;
	out->length = length;
	out->crc_error = !!(dw0 & RXDESC_CRC_ERR);
	out->icv_error = !!(dw0 & RXDESC_ICV_ERR);
	return true;
}

bool rtl8812fe_rx_parse(const u8 *bd, size_t bd_len, const u8 *buf, size_t buf_len,
			struct rtl8812fe_rx_completion *out)
{
	u32 control = 0;
	u16 bytes = 0;

	if (!bd || bd_len < sizeof(struct rtl8812fe_rxbd) || !buf || !out)
		return false;

	control = rtl8812fe_get32(bd);
	if ((control & RXBD_COMPLETE) != RXBD_COMPLETE)
		return false;
	bytes = control & RTL8812FE_RX_LEN_MASK;
	if (bytes < sizeof(struct rtl8812fe_rxdesc) || bytes > buf_len)
		return false;

	return parse_rxdesc(buf, bytes, (control >> 16) & RTL8812FE_RX_TAG_MASK, out);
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
