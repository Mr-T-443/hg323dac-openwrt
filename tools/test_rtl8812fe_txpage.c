// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_txpage.h"

#define SEED 0x8812f02bU
#define FUZZ_ITERS 50000U
#define BASE_DMA 0x04000000U

struct mock_tx {
	bool submit_ok;
	enum rtl8812fe_txpage_status wait_status;
	bool reset_ok;
	unsigned int submits;
	unsigned int waits;
	unsigned int resets;
	u32 last_dma;
	u32 last_total;
	u32 last_timeout;
	struct rtl8812fe_txbd last_bd;
};

static _Alignas(32) u8 dma_storage[RTL8812FE_TXPAGE_MAX_FRAME + 64];
static u8 payload_buf[RTL8812FE_TXPAGE_MAX_PAYLOAD + 32];
static struct mock_tx mock;
static struct rtl8812fe_txpage tp;
static u32 rng = SEED;
static unsigned int fuzz_iter;

static void fail(const char *func, int line, const char *expr)
{
	fprintf(stderr, "%s:%d failed: %s (seed=%#x iter=%u state=%d owned=%d)\n",
		func, line, expr, SEED, fuzz_iter, tp.state, tp.host_owned);
	exit(EXIT_FAILURE);
}

#define CHECK(expr) ((expr) ? (void)0 : fail(__func__, __LINE__, #expr))

static u32 next_u32(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static bool mock_submit(void *ctx, const struct rtl8812fe_txbd *bd,
			u32 dma_addr, u32 total_len)
{
	struct mock_tx *m = ctx;

	CHECK(m == &mock && bd != NULL);
	CHECK(!tp.host_owned && tp.state == RTL8812FE_TXPAGE_IN_FLIGHT);
	CHECK((rtl8812fe_get32(bd->slot[0].control) & RTL8812FE_BCN_OWN) != 0);
	m->submits++;
	m->last_dma = dma_addr;
	m->last_total = total_len;
	m->last_bd = *bd;
	return m->submit_ok;
}

static enum rtl8812fe_txpage_status mock_wait(void *ctx, u32 dma_addr,
					      u32 total_len, u32 timeout_us)
{
	struct mock_tx *m = ctx;

	CHECK(m == &mock);
	CHECK(dma_addr == m->last_dma && total_len == m->last_total);
	CHECK(!tp.host_owned && tp.state == RTL8812FE_TXPAGE_IN_FLIGHT);
	m->waits++;
	m->last_timeout = timeout_us;
	return m->wait_status;
}

static bool mock_reset(void *ctx)
{
	struct mock_tx *m = ctx;

	CHECK(m == &mock);
	m->resets++;
	return m->reset_ok;
}

static const struct rtl8812fe_txpage_ops mock_ops = {
	.submit = mock_submit,
	.wait_done = mock_wait,
	.reset_fence = mock_reset,
};

static void reset_state(u32 max_seg_bytes, u32 dma_addr, u32 cap)
{
	struct rtl8812fe_txpage_cfg cfg = {
		.ops = &mock_ops,
		.ctx = &mock,
		.buf = dma_storage,
		.buf_cap = cap,
		.dma_addr = dma_addr,
		.timeout_us = 10000U,
		.max_seg_bytes = max_seg_bytes,
	};

	memset(&mock, 0, sizeof(mock));
	mock.submit_ok = true;
	mock.wait_status = RTL8812FE_TXPAGE_OK;
	mock.reset_ok = true;
	memset(dma_storage, 0xa5, sizeof(dma_storage));
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_OK);
	CHECK(rtl8812fe_txpage_host_owned(&tp));
}

static void fill_pattern(u32 len, u8 seed)
{
	for (u32 i = 0; i < len; i++)
		payload_buf[i] = (u8)(seed + i * 37U);
}

static void verify_bd_and_desc(u32 len, u32 dma_addr, u32 expected_slots)
{
	u32 total = RTL8812FE_TXPAGE_DESC_SIZE + len;
	u32 pages = (total + RTL8812FE_TX_PAGE - 1U) / RTL8812FE_TX_PAGE;
	u32 ctrl0 = rtl8812fe_get32(mock.last_bd.slot[0].control);
	u32 sum = 0;

	CHECK(rtl8812fe_get32(dma_storage) == (len | (48U << 16)));
	CHECK(rtl8812fe_get32(dma_storage + 4) == (RTL8812FE_TXPAGE_QSEL_RSVD << 8));
	for (u32 dw = 2; dw < 12; dw++)
		CHECK(rtl8812fe_get32(dma_storage + dw * 4U) == 0);
	CHECK(memcmp(dma_storage + 48, payload_buf, len) == 0);
	CHECK((ctrl0 & RTL8812FE_BCN_OWN) != 0);
	CHECK(((ctrl0 >> 16) & 0x7fffU) == pages);
	CHECK(rtl8812fe_get32(mock.last_bd.slot[0].address) == dma_addr);
	CHECK(tp.last_payload == len && tp.last_total == total);
	CHECK(tp.last_pages == pages && tp.last_slots == expected_slots);
	for (u32 i = 0; i < expected_slots; i++) {
		u32 sctrl = rtl8812fe_get32(mock.last_bd.slot[i].control);
		u32 saddr = rtl8812fe_get32(mock.last_bd.slot[i].address);
		u32 slen = sctrl & 0xffffU;

		CHECK(saddr == dma_addr + sum);
		CHECK(slen > 0);
		sum += slen;
	}
	for (u32 i = expected_slots; i < RTL8812FE_TXBD_SLOTS; i++) {
		CHECK(rtl8812fe_get32(mock.last_bd.slot[i].control) == 0);
		CHECK(rtl8812fe_get32(mock.last_bd.slot[i].address) == 0);
	}
	CHECK(sum == total);
	CHECK((rtl8812fe_get32(tp.bd.slot[0].control) & RTL8812FE_BCN_OWN) == 0);
	CHECK(rtl8812fe_txpage_host_owned(&tp));
}

static __attribute__((__noinline__)) void test_sizes_and_pages(void)
{
	static const u32 lens[] = { 1, 80, 81, 128, 129, 4096, 8192 };

	reset_state(0, BASE_DMA, RTL8812FE_TXPAGE_MAX_FRAME);
	for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
		u32 len = lens[i];

		fill_pattern(len, (u8)(i + 3));
		CHECK(rtl8812fe_txpage_send_page(&tp, payload_buf, len));
		verify_bd_and_desc(len, BASE_DMA, 1);
	}
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 0) == RTL8812FE_TXPAGE_ERR_BOUNDS);
	CHECK(!rtl8812fe_txpage_send_page(&tp, payload_buf, 8193));
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 8193) == RTL8812FE_TXPAGE_ERR_BOUNDS);
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, UINT32_MAX) == RTL8812FE_TXPAGE_ERR_BOUNDS);
	CHECK(mock.submits == sizeof(lens) / sizeof(lens[0]));
	CHECK(tp.completions == mock.submits);
}

static __attribute__((__noinline__)) void test_multi_slot_txbd(void)
{
	reset_state(2060U, BASE_DMA, RTL8812FE_TXPAGE_MAX_FRAME);
	fill_pattern(8192U, 0x11);
	CHECK(rtl8812fe_txpage_send_page(&tp, payload_buf, 8192U));
	verify_bd_and_desc(8192U, BASE_DMA, 4);

	/* 2059 * 4 = 8236 < 8240 requires 5 slots -> must reject cleanly. */
	reset_state(2059U, BASE_DMA, RTL8812FE_TXPAGE_MAX_FRAME);
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 8192U) == RTL8812FE_TXPAGE_ERR_BOUNDS);
	CHECK(mock.submits == 0 && rtl8812fe_txpage_host_owned(&tp));

	/* Exactly 3 slots: 48 + 4000 = 4048; cap 2000 -> 2000 + 2000 + 48. */
	reset_state(2000U, BASE_DMA, RTL8812FE_TXPAGE_MAX_FRAME);
	fill_pattern(4000U, 0x55);
	CHECK(rtl8812fe_txpage_send_page(&tp, payload_buf, 4000U));
	verify_bd_and_desc(4000U, BASE_DMA, 3);
}

static __attribute__((__noinline__)) void test_alignment_and_overflow(void)
{
	struct rtl8812fe_txpage_cfg cfg = {
		.ops = &mock_ops,
		.ctx = &mock,
		.buf = dma_storage + 1,
		.buf_cap = RTL8812FE_TXPAGE_MAX_FRAME,
		.dma_addr = BASE_DMA,
		.timeout_us = 1000U,
	};

	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_ERR_ALIGN);
	cfg.buf = dma_storage + 16;
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_ERR_ALIGN);
	cfg.buf = dma_storage;
	cfg.dma_addr = BASE_DMA + 4U;
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_ERR_ALIGN);
	cfg.dma_addr = 0xffffffe0U;
	cfg.buf_cap = 64U;
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_ERR_BOUNDS);
	cfg.dma_addr = 0xffffffc0U;
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_OK);
	fill_pattern(16U, 0x22);
	CHECK(rtl8812fe_txpage_send_page(&tp, payload_buf, 16U));
	verify_bd_and_desc(16U, 0xffffffc0U, 1);
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 17U) == RTL8812FE_TXPAGE_ERR_BOUNDS);

	/* Reject overlapping caller payload inside staging buffer. */
	reset_state(0, BASE_DMA, RTL8812FE_TXPAGE_MAX_FRAME);
	CHECK(rtl8812fe_txpage_submit(&tp, dma_storage + 48, 64U) == RTL8812FE_TXPAGE_ERR_OVERLAP);
	CHECK(mock.submits == 0 && rtl8812fe_txpage_host_owned(&tp));

	/* Reject bad init args. */
	CHECK(rtl8812fe_txpage_init(NULL, &cfg) == RTL8812FE_TXPAGE_ERR_ARG);
	CHECK(rtl8812fe_txpage_init(&tp, NULL) == RTL8812FE_TXPAGE_ERR_ARG);
	cfg.max_seg_bytes = 47U;
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_ERR_BOUNDS);
	cfg.max_seg_bytes = 0;
	cfg.buf_cap = 48U;
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_ERR_BOUNDS);
	cfg.buf_cap = RTL8812FE_TXPAGE_MAX_FRAME + 1U;
	CHECK(rtl8812fe_txpage_init(&tp, &cfg) == RTL8812FE_TXPAGE_ERR_BOUNDS);
}

static __attribute__((__noinline__)) void test_timeout_and_submit_fence(void)
{
	/* Timeout keeps buffer fenced (not host-owned) until reset_fence succeeds. */
	reset_state(0, BASE_DMA, RTL8812FE_TXPAGE_MAX_FRAME);
	fill_pattern(128U, 0x33);
	mock.wait_status = RTL8812FE_TXPAGE_PENDING;
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 128U) == RTL8812FE_TXPAGE_ERR_TIMEOUT);
	CHECK(tp.state == RTL8812FE_TXPAGE_FENCED && !rtl8812fe_txpage_host_owned(&tp));
	CHECK(tp.timeouts == 1 && mock.submits == 1);
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 128U) == RTL8812FE_TXPAGE_ERR_STATE);
	CHECK(mock.submits == 1);

	/* Failed reset keeps ownership fenced. */
	mock.reset_ok = false;
	CHECK(!rtl8812fe_txpage_reset(&tp));
	CHECK(tp.state == RTL8812FE_TXPAGE_FENCED && !rtl8812fe_txpage_host_owned(&tp));
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 128U) == RTL8812FE_TXPAGE_ERR_STATE);

	/* Successful reset restores host ownership and clears OWN bit. */
	mock.reset_ok = true;
	mock.wait_status = RTL8812FE_TXPAGE_OK;
	CHECK(rtl8812fe_txpage_reset(&tp));
	CHECK(rtl8812fe_txpage_host_owned(&tp) && tp.resets == 1);
	CHECK((rtl8812fe_get32(tp.bd.slot[0].control) & RTL8812FE_BCN_OWN) == 0);
	CHECK(rtl8812fe_txpage_send_page(&tp, payload_buf, 128U));
	verify_bd_and_desc(128U, BASE_DMA, 1);

	/* Submit failure also fences until reset_fence confirms device quiescence. */
	mock.submit_ok = false;
	CHECK(rtl8812fe_txpage_submit(&tp, payload_buf, 64U) == RTL8812FE_TXPAGE_ERR_SUBMIT);
	CHECK(tp.state == RTL8812FE_TXPAGE_FENCED && !rtl8812fe_txpage_host_owned(&tp));
	CHECK(mock.waits == 2);
	CHECK(rtl8812fe_txpage_reset(&tp));
	CHECK(rtl8812fe_txpage_host_owned(&tp));
}

static void fuzz_setup_mock(u32 mode)
{
	memset(&mock, 0, sizeof(mock));
	mock.submit_ok = mode != 0;
	mock.wait_status = (mode == 1) ? RTL8812FE_TXPAGE_ERR_TIMEOUT :
			   (mode == 2) ? RTL8812FE_TXPAGE_PENDING :
					 RTL8812FE_TXPAGE_OK;
	mock.reset_ok = mode != 2;
}

static bool fuzz_len_valid(u32 len, u32 cap, u32 max_seg)
{
	u32 max_allowed = cap;

	if (max_seg)
		max_allowed = max_seg > UINT32_MAX / 4U ? UINT32_MAX : max_seg * 4U;
	return len > 0 && len <= RTL8812FE_TXPAGE_MAX_PAYLOAD &&
	       len + 48U <= cap && len + 48U <= max_allowed;
}

static void fuzz_check_result(enum rtl8812fe_txpage_status st, u32 mode,
			      u32 len, u32 dma_addr, u32 max_seg)
{
	u32 expected_slots;

	if (mode == 0) {
		CHECK(st == RTL8812FE_TXPAGE_ERR_SUBMIT && !rtl8812fe_txpage_host_owned(&tp));
		CHECK(rtl8812fe_txpage_reset(&tp) && rtl8812fe_txpage_host_owned(&tp));
		return;
	}
	if (mode == 1 || mode == 2) {
		CHECK(st == RTL8812FE_TXPAGE_ERR_TIMEOUT && !rtl8812fe_txpage_host_owned(&tp));
		CHECK(rtl8812fe_txpage_reset(&tp) == mock.reset_ok);
		CHECK(rtl8812fe_txpage_host_owned(&tp) == mock.reset_ok);
		return;
	}
	expected_slots = max_seg ? ((len + 48U + max_seg - 1U) / max_seg) : 1U;
	CHECK(st == RTL8812FE_TXPAGE_OK);
	verify_bd_and_desc(len, dma_addr, expected_slots);
}

static __attribute__((__noinline__)) void fuzz_iteration(void)
{
	u32 r = next_u32();
	u32 cap = 49U + (r % (RTL8812FE_TXPAGE_MAX_FRAME - 48U));
	u32 max_seg = (next_u32() % 4U) ? (48U + (next_u32() % 4096U)) : 0U;
	u32 dma_addr = (next_u32() & ~31U);
	u32 len = next_u32() % (RTL8812FE_TXPAGE_MAX_PAYLOAD + 32U);
	u32 mode = next_u32() % 10U;
	bool dma_ok = cap - 1U <= ~(u32)0 - dma_addr;
	struct rtl8812fe_txpage_cfg cfg = {
		.ops = &mock_ops,
		.ctx = &mock,
		.buf = dma_storage,
		.buf_cap = cap,
		.dma_addr = dma_addr,
		.timeout_us = 1U + (next_u32() % 50000U),
		.max_seg_bytes = max_seg,
	};
	enum rtl8812fe_txpage_status init_st = rtl8812fe_txpage_init(&tp, &cfg);
	u32 pat_len = len > RTL8812FE_TXPAGE_MAX_PAYLOAD ?
		      RTL8812FE_TXPAGE_MAX_PAYLOAD + 1U : len;
	enum rtl8812fe_txpage_status st;

	CHECK(init_st == (dma_ok ? RTL8812FE_TXPAGE_OK : RTL8812FE_TXPAGE_ERR_BOUNDS));
	if (!dma_ok)
		return;
	fuzz_setup_mock(mode);
	fill_pattern(pat_len, (u8)r);
	st = rtl8812fe_txpage_submit(&tp, payload_buf, len);
	if (!fuzz_len_valid(len, cap, max_seg)) {
		CHECK(st == RTL8812FE_TXPAGE_ERR_BOUNDS);
		CHECK(mock.submits == 0 && rtl8812fe_txpage_host_owned(&tp));
		return;
	}
	fuzz_check_result(st, mode, len, dma_addr, max_seg);
}

int main(void)
{
	test_sizes_and_pages();
	test_multi_slot_txbd();
	test_alignment_and_overflow();
	test_timeout_and_submit_fence();
	for (fuzz_iter = 0; fuzz_iter < FUZZ_ITERS; fuzz_iter++)
		fuzz_iteration();
	printf("rtl8812fe_txpage: PASS (%u fuzz iterations, seed %#x)\n", FUZZ_ITERS, SEED);
	return EXIT_SUCCESS;
}
