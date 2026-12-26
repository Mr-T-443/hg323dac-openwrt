// SPDX-License-Identifier: GPL-2.0-only
#include "rtl8812fe_txpage.h"

static void zero_bytes(u8 *dst, size_t n)
{
	for (size_t i = 0; i < n; i++)
		dst[i] = 0;
}

static void copy_bytes(u8 *dst, const u8 *src, size_t n)
{
	for (size_t i = 0; i < n; i++)
		dst[i] = src[i];
}

static bool aligned_ptr(const void *ptr)
{
	return ((uintptr_t)ptr & (RTL8812FE_TXPAGE_ALIGN - 1U)) == 0;
}

static bool aligned_dma(u32 addr)
{
	return (addr & (RTL8812FE_TXPAGE_ALIGN - 1U)) == 0;
}

static bool dma_range_ok(u32 addr, u32 len)
{
	return len != 0 && len - 1U <= ~(u32)0 - addr;
}

static bool ranges_overlap(const u8 *a, size_t a_len, const u8 *b, size_t b_len)
{
	uintptr_t as = (uintptr_t)a;
	uintptr_t bs = (uintptr_t)b;

	if (!a_len || !b_len)
		return false;
	if (a_len - 1U > ~(uintptr_t)0 - as || b_len - 1U > ~(uintptr_t)0 - bs)
		return true;
	/* Use inclusive ends so ranges ending at UINTPTR_MAX never wrap to 0. */
	return as <= bs + (b_len - 1U) && bs <= as + (a_len - 1U);
}

static bool cfg_ops_valid(const struct rtl8812fe_txpage_ops *ops)
{
	return ops && ops->submit && ops->wait_done && ops->reset_fence;
}

static bool cfg_seg_valid(u32 max_seg_bytes)
{
	return max_seg_bytes == 0 ||
	       (max_seg_bytes >= RTL8812FE_TXPAGE_DESC_SIZE &&
		max_seg_bytes <= RTL8812FE_TXPAGE_MAX_FRAME);
}

static __attribute__((__noinline__)) void build_txdesc_rsvd(u8 *dst, u32 payload_len)
{
	struct rtl8812fe_txdesc desc = { 0 };
	u32 dw1 = (RTL8812FE_TXPAGE_QSEL_RSVD & 0x1fU) << 8;

	(void)rtl8812fe_txdesc_init(&desc, payload_len);
	rtl8812fe_put32(desc.dw[1], dw1);
	copy_bytes(dst, &desc.dw[0][0], sizeof(desc));
}

static u32 split_buffers(u32 dma_addr, u32 total_len, u32 max_seg,
			 struct rtl8812fe_buffer out[RTL8812FE_TXBD_SLOTS])
{
	u32 limit = max_seg ? max_seg : total_len;
	u32 offset = 0;
	u32 count = 0;

	while (offset < total_len) {
		u32 chunk = total_len - offset;

		if (count >= RTL8812FE_TXBD_SLOTS)
			return 0;
		if (chunk > limit)
			chunk = limit;
		out[count].address = dma_addr + offset;
		out[count].length = chunk;
		offset += chunk;
		count++;
	}
	return count;
}

static void set_bd_own(struct rtl8812fe_txbd *bd, bool own)
{
	u32 ctrl = rtl8812fe_get32(bd->slot[0].control);

	if (own)
		ctrl |= RTL8812FE_BCN_OWN;
	else
		ctrl &= ~RTL8812FE_BCN_OWN;
	rtl8812fe_put32(bd->slot[0].control, ctrl);
}

static __attribute__((__noinline__)) enum rtl8812fe_txpage_status
prepare_frame(struct rtl8812fe_txpage *tp, const u8 *data, u32 len)
{
	struct rtl8812fe_buffer bufs[RTL8812FE_TXBD_SLOTS] = { 0 };
	u32 total;
	u32 slots;

	if (!len || len > RTL8812FE_TXPAGE_MAX_PAYLOAD)
		return RTL8812FE_TXPAGE_ERR_BOUNDS;
	total = RTL8812FE_TXPAGE_DESC_SIZE + len;
	if (total > tp->buf_cap || !dma_range_ok(tp->dma_addr, total))
		return RTL8812FE_TXPAGE_ERR_BOUNDS;
	if (ranges_overlap(tp->buf, tp->buf_cap, data, len))
		return RTL8812FE_TXPAGE_ERR_OVERLAP;

	slots = split_buffers(tp->dma_addr, total, tp->max_seg_bytes, bufs);
	if (!slots || !rtl8812fe_txbd_pack(&tp->bd, bufs, slots))
		return RTL8812FE_TXPAGE_ERR_BOUNDS;

	build_txdesc_rsvd(tp->buf, len);
	copy_bytes(tp->buf + RTL8812FE_TXPAGE_DESC_SIZE, data, len);
	tp->last_payload = len;
	tp->last_total = total;
	tp->last_pages = (u32)rtl8812fe_tx_pages(total);
	tp->last_slots = slots;
	return RTL8812FE_TXPAGE_OK;
}

static bool cfg_bounds_valid(const struct rtl8812fe_txpage_cfg *cfg)
{
	if (cfg->buf_cap < RTL8812FE_TXPAGE_DESC_SIZE + 1U ||
	    cfg->buf_cap > RTL8812FE_TXPAGE_MAX_FRAME)
		return false;
	return dma_range_ok(cfg->dma_addr, cfg->buf_cap) &&
	       cfg_seg_valid(cfg->max_seg_bytes);
}

static enum rtl8812fe_txpage_status check_init_cfg(const struct rtl8812fe_txpage_cfg *cfg)
{
	if (!cfg || !cfg_ops_valid(cfg->ops) || !cfg->buf || !cfg->timeout_us)
		return RTL8812FE_TXPAGE_ERR_ARG;
	if (!aligned_ptr(cfg->buf) || !aligned_dma(cfg->dma_addr))
		return RTL8812FE_TXPAGE_ERR_ALIGN;
	if (!cfg_bounds_valid(cfg))
		return RTL8812FE_TXPAGE_ERR_BOUNDS;
	return RTL8812FE_TXPAGE_OK;
}

enum rtl8812fe_txpage_status rtl8812fe_txpage_init(struct rtl8812fe_txpage *tp,
						   const struct rtl8812fe_txpage_cfg *cfg)
{
	enum rtl8812fe_txpage_status st;

	if (!tp)
		return RTL8812FE_TXPAGE_ERR_ARG;
	st = check_init_cfg(cfg);
	if (st != RTL8812FE_TXPAGE_OK)
		return st;

	zero_bytes((u8 *)tp, sizeof(*tp));
	tp->ops = cfg->ops;
	tp->ctx = cfg->ctx;
	tp->buf = cfg->buf;
	tp->buf_cap = cfg->buf_cap;
	tp->dma_addr = cfg->dma_addr;
	tp->timeout_us = cfg->timeout_us;
	tp->max_seg_bytes = cfg->max_seg_bytes;
	tp->state = RTL8812FE_TXPAGE_IDLE;
	tp->host_owned = true;
	return RTL8812FE_TXPAGE_OK;
}

static enum rtl8812fe_txpage_status finish_wait(struct rtl8812fe_txpage *tp,
						enum rtl8812fe_txpage_status wait_st)
{
	if (wait_st == RTL8812FE_TXPAGE_OK) {
		set_bd_own(&tp->bd, false);
		tp->completions++;
		tp->state = RTL8812FE_TXPAGE_IDLE;
		tp->host_owned = true;
		return RTL8812FE_TXPAGE_OK;
	}
	tp->timeouts++;
	tp->state = RTL8812FE_TXPAGE_FENCED;
	return wait_st == RTL8812FE_TXPAGE_PENDING ?
	       RTL8812FE_TXPAGE_ERR_TIMEOUT : wait_st;
}

enum rtl8812fe_txpage_status rtl8812fe_txpage_submit(struct rtl8812fe_txpage *tp,
						     const u8 *data, u32 len)
{
	enum rtl8812fe_txpage_status st;

	if (!tp || !data || !cfg_ops_valid(tp->ops) || !tp->buf)
		return RTL8812FE_TXPAGE_ERR_ARG;
	if (tp->state != RTL8812FE_TXPAGE_IDLE || !tp->host_owned)
		return RTL8812FE_TXPAGE_ERR_STATE;

	st = prepare_frame(tp, data, len);
	if (st != RTL8812FE_TXPAGE_OK)
		return st;

	set_bd_own(&tp->bd, true);
	tp->host_owned = false;
	tp->state = RTL8812FE_TXPAGE_IN_FLIGHT;
	tp->submissions++;

	if (!tp->ops->submit(tp->ctx, &tp->bd, tp->dma_addr, tp->last_total)) {
		tp->state = RTL8812FE_TXPAGE_FENCED;
		return RTL8812FE_TXPAGE_ERR_SUBMIT;
	}
	st = tp->ops->wait_done(tp->ctx, tp->dma_addr, tp->last_total, tp->timeout_us);
	return finish_wait(tp, st);
}

bool rtl8812fe_txpage_send_page(void *ctx, const u8 *data, u32 len)
{
	struct rtl8812fe_txpage *tp = ctx;

	return rtl8812fe_txpage_submit(tp, data, len) == RTL8812FE_TXPAGE_OK;
}

bool rtl8812fe_txpage_reset(struct rtl8812fe_txpage *tp)
{
	if (!tp || !cfg_ops_valid(tp->ops))
		return false;
	if (!tp->ops->reset_fence(tp->ctx))
		return false;

	set_bd_own(&tp->bd, false);
	tp->resets++;
	tp->state = RTL8812FE_TXPAGE_IDLE;
	tp->host_owned = true;
	return true;
}

bool rtl8812fe_txpage_host_owned(const struct rtl8812fe_txpage *tp)
{
	return tp && tp->host_owned && tp->state == RTL8812FE_TXPAGE_IDLE;
}
