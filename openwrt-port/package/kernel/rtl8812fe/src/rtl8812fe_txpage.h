/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RTL8812FE_TXPAGE_H
#define RTL8812FE_TXPAGE_H

#include "rtl8812fe_hw.h"

/* Cache-line alignment for non-coherent MIPS32 DMA rings and staging buffers. */
#define RTL8812FE_TXPAGE_ALIGN		32U
#define RTL8812FE_TXPAGE_DESC_SIZE	48U
#define RTL8812FE_TXPAGE_MAX_PAYLOAD	RTL8812FE_FW_CHUNK
#define RTL8812FE_TXPAGE_MAX_FRAME	(RTL8812FE_TXPAGE_DESC_SIZE + RTL8812FE_TXPAGE_MAX_PAYLOAD)
/* HALMAC V1 reserved-page / beacon queue selector (TXDESC DW1[12:8]). */
#define RTL8812FE_TXPAGE_QSEL_RSVD	0x10U

_Static_assert(RTL8812FE_TXPAGE_DESC_SIZE == sizeof(struct rtl8812fe_txdesc),
	       "TXDESC V1 size");
_Static_assert(RTL8812FE_TXPAGE_MAX_FRAME <= 0xffffU, "TXDESC length field");

enum rtl8812fe_txpage_state {
	RTL8812FE_TXPAGE_IDLE = 0,
	RTL8812FE_TXPAGE_IN_FLIGHT = 1,
	RTL8812FE_TXPAGE_FENCED = 2,
};

enum rtl8812fe_txpage_status {
	RTL8812FE_TXPAGE_OK = 0,
	RTL8812FE_TXPAGE_PENDING = 1,
	RTL8812FE_TXPAGE_ERR_ARG = -1,
	RTL8812FE_TXPAGE_ERR_STATE = -2,
	RTL8812FE_TXPAGE_ERR_ALIGN = -3,
	RTL8812FE_TXPAGE_ERR_BOUNDS = -4,
	RTL8812FE_TXPAGE_ERR_OVERLAP = -5,
	RTL8812FE_TXPAGE_ERR_SUBMIT = -6,
	RTL8812FE_TXPAGE_ERR_TIMEOUT = -7,
};

/* Transport callbacks owning cache sync, doorbell write, completion wait, and reset fence. */
struct rtl8812fe_txpage_ops {
	bool (*submit)(void *ctx, const struct rtl8812fe_txbd *bd,
		       u32 dma_addr, u32 total_len);
	enum rtl8812fe_txpage_status (*wait_done)(void *ctx, u32 dma_addr,
						  u32 total_len, u32 timeout_us);
	bool (*reset_fence)(void *ctx);
};

struct rtl8812fe_txpage_cfg {
	const struct rtl8812fe_txpage_ops *ops;
	void *ctx;
	u8 *buf;
	u32 buf_cap;
	u32 dma_addr;
	u32 timeout_us;
	/* Optional per-TXBD-slot cap (>= 48 B) to split across slots 0..3; 0 uses slot 0. */
	u32 max_seg_bytes;
};

struct rtl8812fe_txpage {
	const struct rtl8812fe_txpage_ops *ops;
	void *ctx;
	u8 *buf;
	u32 buf_cap;
	u32 dma_addr;
	u32 timeout_us;
	u32 max_seg_bytes;
	enum rtl8812fe_txpage_state state;
	struct rtl8812fe_txbd bd;
	u32 last_payload;
	u32 last_total;
	u32 last_pages;
	u32 last_slots;
	u32 submissions;
	u32 completions;
	u32 timeouts;
	u32 resets;
	bool host_owned;
};

enum rtl8812fe_txpage_status rtl8812fe_txpage_init(struct rtl8812fe_txpage *tp,
						   const struct rtl8812fe_txpage_cfg *cfg);
enum rtl8812fe_txpage_status rtl8812fe_txpage_submit(struct rtl8812fe_txpage *tp,
						     const u8 *data, u32 len);
/* Implements struct rtl8812fe_hw.send_page(ctx, data, len) with ctx = struct rtl8812fe_txpage *. */
bool rtl8812fe_txpage_send_page(void *ctx, const u8 *data, u32 len);
/* Must succeed after any submit failure or timeout before host may reuse buf. */
bool rtl8812fe_txpage_reset(struct rtl8812fe_txpage *tp);
bool rtl8812fe_txpage_host_owned(const struct rtl8812fe_txpage *tp);

#endif
