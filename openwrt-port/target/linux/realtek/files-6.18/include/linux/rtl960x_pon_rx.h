/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_RTL960X_PON_RX_H
#define _LINUX_RTL960X_PON_RX_H

#include <linux/types.h>

struct sk_buff;

typedef bool (*rtl960x_pon_rx_fn)(void *ctx, struct sk_buff *skb,
				  u8 src_port, u8 stream_id, u8 reason);

int rtl960x_pon_rx_register(rtl960x_pon_rx_fn fn, void *ctx);
void rtl960x_pon_rx_unregister(rtl960x_pon_rx_fn fn);
bool rtl960x_pon_rx_dispatch(struct sk_buff *skb, u8 src_port,
			     u8 stream_id, u8 reason);

#endif /* _LINUX_RTL960X_PON_RX_H */
