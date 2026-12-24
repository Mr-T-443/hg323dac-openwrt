/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RTL8812FE_RX_H
#define RTL8812FE_RX_H

#include "rtl8812fe_proto.h"

#define RTL8812FE_RX_RING_SIZE 128U

struct rtl8812fe_rx_completion {
	u16 tag;
	u16 offset;
	u16 length;
	bool crc_error;
	bool icv_error;
};

/* The RXBD byte count includes RXDESC, driver info and alignment padding.
 * Success means a complete frame. Check both error flags before delivery.
 */
bool rtl8812fe_rx_parse(const u8 *bd, size_t bd_len, const u8 *buf, size_t buf_len,
			struct rtl8812fe_rx_completion *out);

static inline u16 rtl8812fe_rx_next_tag(u16 tag)
{
	return (tag + 1U) & RTL8812FE_RX_TAG_MASK;
}

/* Both helpers return -1 for invalid indices or a non-power-of-two size. */
int rtl8812fe_rx_pending(u16 host, u16 hw, u16 size);
int rtl8812fe_rx_next(u16 index, u16 size);

#endif
