// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.h"

#define SEED 0x8812f003U
#define FUZZ_ITERS 50000U
#define BD_SIZE 8U
#define DESC_SIZE 24U
#define MAX_BYTES 0x3fffU
#define COMPLETE 0xc000U

/* Force unaligned reads of both control words. */
static _Alignas(4) u8 bd_storage[1 + BD_SIZE];
static _Alignas(4) u8 buf_storage[1 + MAX_BYTES];
static u8 *const bd = bd_storage + 1;
static u8 *const buf = buf_storage + 1;
static u32 rng = SEED;
static u32 iteration;

static void check(bool ok, const char *expr, const char *func, int line)
{
	if (ok)
		return;
	fprintf(stderr, "%s:%d failed %s (seed=%#x iter=%u bd=%#x desc=%#x)\n",
		func, line, expr, SEED, iteration, rtl8812fe_get32(bd), rtl8812fe_get32(buf));
	exit(EXIT_FAILURE);
}

#define CHECK(expr) check((expr), #expr, __func__, __LINE__)

static u32 random_word(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static void test_lengths(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };

	for (u32 len = 1; len <= 4096; len++) {
		u32 bytes = DESC_SIZE + len;

		rtl8812fe_put32(bd, COMPLETE | bytes);
		rtl8812fe_put32(buf, len);
		CHECK(rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, &rx));
		CHECK(rx.length == len);
		CHECK(rx.offset == DESC_SIZE);
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes - 1, &rx));
		rtl8812fe_put32(bd, COMPLETE | (bytes - 1));
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, &rx));
	}
}

static void test_bounds(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };
	const u32 bytes = DESC_SIZE + 1;

	rtl8812fe_put32(buf, 1);
	for (u32 flags = 0; flags < 3; flags++) {
		rtl8812fe_put32(bd, (flags << 14) | bytes);
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, &rx));
	}
	rtl8812fe_put32(bd, COMPLETE | bytes);
	CHECK(!rtl8812fe_rx_parse(NULL, BD_SIZE, buf, bytes, &rx));
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, NULL, bytes, &rx));
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, bytes, NULL));
	for (size_t i = 0; i < BD_SIZE; i++)
		CHECK(!rtl8812fe_rx_parse(bd + (BD_SIZE - i), i, buf, bytes, &rx));
	for (size_t i = 0; i < bytes; i++) {
		rtl8812fe_put32(bd, COMPLETE | i);
		CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf + (MAX_BYTES - i), i, &rx));
	}
	rtl8812fe_put32(bd, COMPLETE | MAX_BYTES);
	rtl8812fe_put32(buf, 0);
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, MAX_BYTES, &rx));
	rtl8812fe_put32(buf, MAX_BYTES - DESC_SIZE);
	CHECK(rtl8812fe_rx_parse(bd, BD_SIZE, buf, MAX_BYTES, &rx));
	rtl8812fe_put32(buf, MAX_BYTES);
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, MAX_BYTES, &rx));
}

static void test_metadata(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };
	const u32 offset = DESC_SIZE + 15 * 8 + 3;
	u16 expected = 0;

	for (u32 tag = 0; tag < 8192; tag++) {
		rtl8812fe_put32(bd, 0xe000c000U | (tag << 16) | (offset + 1));
		rtl8812fe_put32(buf, 0x030f0001U | ((tag % 4) << 14));
		CHECK(rtl8812fe_rx_parse(bd, BD_SIZE, buf, offset + 1, &rx));
		CHECK(rx.tag == tag);
		CHECK(rx.tag == expected);
		CHECK(rx.crc_error == !!(tag & 1));
		CHECK(rx.icv_error == !!(tag & 2));
		CHECK(rx.offset == offset);
		CHECK(rx.length == 1);
		expected = rtl8812fe_rx_next_tag(rx.tag);
	}
	CHECK(expected == 0);
	rtl8812fe_put32(bd, COMPLETE | (offset - 1));
	CHECK(!rtl8812fe_rx_parse(bd, BD_SIZE, buf, offset + 1, &rx));
}

static void test_ring(void)
{
	static const u16 sizes[] = { 1, 2, RTL8812FE_RX_RING_SIZE, 256 };

	CHECK(RTL8812FE_RX_RING_SIZE == 128);
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		u16 size = sizes[i];

		for (u16 host = 0; host < size; host++) {
			CHECK(rtl8812fe_rx_next(host, size) == (host + 1) % size);
			for (u16 n = 0; n < size; n++)
				CHECK(rtl8812fe_rx_pending(host, (host + n) % size, size) == n);
		}
		CHECK(rtl8812fe_rx_next(size, size) == -1);
		CHECK(rtl8812fe_rx_pending(size, 0, size) == -1);
		CHECK(rtl8812fe_rx_pending(0, size, size) == -1);
	}
	CHECK(rtl8812fe_rx_next(0, 0) == -1);
	CHECK(rtl8812fe_rx_pending(0, 0, 0) == -1);
	CHECK(rtl8812fe_rx_next(0, 3) == -1);
	CHECK(rtl8812fe_rx_pending(0, 0, 127) == -1);
}

static void fuzz_rx(void)
{
	struct rtl8812fe_rx_completion rx = { 0 };
	u32 accepted = 0;

	for (iteration = 0; iteration < FUZZ_ITERS; iteration++) {
		u32 control = random_word();
		u32 desc = random_word();
		size_t bd_len = (iteration & 1) ? BD_SIZE : random_word() % BD_SIZE;
		size_t cap = random_word() % (MAX_BYTES + 1);
		u32 bytes = control % 16384;
		u32 len = desc % 16384;
		u32 offset = DESC_SIZE + ((desc >> 16) % 16) * 8 + (desc >> 24) % 4;
		bool valid = bd_len >= BD_SIZE && (control & COMPLETE) == COMPLETE &&
			     bytes <= cap && len && offset + len <= bytes;

		rtl8812fe_put32(bd, control);
		rtl8812fe_put32(buf, desc);
		CHECK(rtl8812fe_rx_parse(bd, bd_len, buf, cap, &rx) == valid);
		if (valid) {
			accepted++;
			CHECK(rx.length == len);
			CHECK(rx.offset == offset);
			CHECK(rx.tag == (control >> 16) % 8192);
			CHECK(rx.crc_error == !!(desc & 0x4000));
			CHECK(rx.icv_error == !!(desc & 0x8000));
		}
	}
	CHECK(accepted > 0);
	printf("Fuzz completions: %u accepted, %u rejected\n", accepted, FUZZ_ITERS - accepted);
}

int main(void)
{
	test_lengths();
	test_bounds();
	test_metadata();
	test_ring();
	fuzz_rx();
	printf("rtl8812fe RX passed (%u fuzz iterations)\n", FUZZ_ITERS);
	return 0;
}
