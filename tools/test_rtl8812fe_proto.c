// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_proto.h"

#define SEED 0x8812f812U
#define ITERATIONS 1000000U
#define READY (RTL8812FE_PRESENT | RTL8812FE_VALID)

static u32 state = SEED;
static unsigned int iteration = 0;

static void fail(const char *func, int line, const char *expr)
{
	fprintf(stderr, "%s line %d failed: %s (seed %#x, iteration %u)\n",
		func, line, expr, SEED, iteration);
	exit(EXIT_FAILURE);
}

#define CHECK(expr) ((expr) ? (void)0 : fail(__func__, __LINE__, #expr))

static u32 random_word(void)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

static void check_words(u8 words[][4], size_t count)
{
	for (size_t i = 0; i < count; i++) {
		u32 value = 0xfedcba98U - (u32)i;

		rtl8812fe_put32(words[i], value);
		CHECK(words[i][0] == 0x98 - i);
		CHECK(words[i][1] == 0xba);
		CHECK(words[i][2] == 0xdc);
		CHECK(words[i][3] == 0xfe);
	}
	for (size_t i = 0; i < count; i++)
		CHECK(rtl8812fe_get32(words[i]) == 0xfedcba98U - i);
}

static void test_descriptors(void)
{
	static struct rtl8812fe_txdesc tx;
	static struct rtl8812fe_rxdesc rx;

	check_words(tx.dw, 12);
	check_words(rx.dw, 6);
	CHECK(rtl8812fe_txdesc_init(&tx, 0x1234));
	CHECK(rtl8812fe_get32(tx.dw[0]) == 0x00301234);
	for (size_t i = 1; i < 12; i++)
		CHECK(!rtl8812fe_get32(tx.dw[i]));
	CHECK(rtl8812fe_txdesc_init(&tx, 65535));
	CHECK(!rtl8812fe_txdesc_init(&tx, 65536));
	CHECK(!rtl8812fe_txdesc_init(&tx, SIZE_MAX));
	CHECK(!rtl8812fe_txdesc_init(&tx, 0));
	CHECK(!rtl8812fe_txdesc_init(NULL, 1));
	rtl8812fe_put32(rx.dw[0], 0xffffc321);
	CHECK(rtl8812fe_rx_length(&rx) == 0x321);
	CHECK(RTL8812FE_BCN_STRIDE == 128);
}

static void test_pages(void)
{
	CHECK(rtl8812fe_tx_pages(0) == 0);
	CHECK(rtl8812fe_tx_pages(1) == 1);
	CHECK(rtl8812fe_tx_pages(127) == 1);
	CHECK(rtl8812fe_tx_pages(128) == 1);
	CHECK(rtl8812fe_tx_pages(129) == 2);
	CHECK(rtl8812fe_tx_pages(SIZE_MAX) == SIZE_MAX / 128 + 1);
	for (size_t i = 1; i <= 2048; i++) {
		CHECK(rtl8812fe_tx_pages(i * 128 - 1) == i);
		CHECK(rtl8812fe_tx_pages(i * 128) == i);
		CHECK(rtl8812fe_tx_pages(i * 128 + 1) == i + 1);
	}
}

static void test_txbd(void)
{
	static struct rtl8812fe_txbd bd;
	static struct rtl8812fe_buffer buf[] = {
		{ 0x12345678, 48 }, { 0x1000, 80 }, { 0x2000, 1 }, { UINT32_MAX, 1 }
	};

	CHECK(rtl8812fe_txbd_pack(&bd, buf, 4));
	CHECK(rtl8812fe_get32(bd.slot[0].control) == 0x00020030);
	CHECK(rtl8812fe_get32(bd.slot[0].address) == 0x12345678);
	CHECK(rtl8812fe_get32(bd.slot[3].address) == UINT32_MAX);
	CHECK(rtl8812fe_txbd_pack(&bd, buf, 2));
	CHECK(rtl8812fe_get32(bd.slot[0].control) == 0x00010030);
	CHECK(rtl8812fe_get32(bd.slot[1].control) == 80);
	CHECK(!rtl8812fe_get32(bd.slot[3].address));
	CHECK(!rtl8812fe_txbd_pack(&bd, buf, 0));
	CHECK(!rtl8812fe_txbd_pack(&bd, buf, 5));
	CHECK(!rtl8812fe_txbd_pack(&bd, buf, SIZE_MAX));
	CHECK(!rtl8812fe_txbd_pack(&bd, NULL, 2));
	CHECK(!rtl8812fe_txbd_pack(NULL, buf, 2));
	buf[3].length = 2;
	CHECK(!rtl8812fe_txbd_pack(&bd, buf, 4));
	CHECK(rtl8812fe_get32(bd.slot[0].control) == 0x00010030);
	buf[0].length = 47;
	CHECK(!rtl8812fe_txbd_pack(&bd, buf, 1));
	buf[0].length = 65536;
	CHECK(!rtl8812fe_txbd_pack(&bd, buf, 1));
	for (size_t i = 0; i < 4; i++)
		buf[i] = (struct rtl8812fe_buffer){ 0, 65535 };
	CHECK(rtl8812fe_txbd_pack(&bd, buf, 4));
	CHECK(rtl8812fe_get32(bd.slot[0].control) == 0x0800ffff);
}

static void test_rxbd(void)
{
	struct rtl8812fe_rxbd bd = { 0 };

	CHECK(!rtl8812fe_rxbd_init(NULL, 0, 1));
	CHECK(!rtl8812fe_rxbd_init(&bd, 0, 0));
	CHECK(!rtl8812fe_rxbd_init(&bd, 0, 0x4000));
	CHECK(!rtl8812fe_rxbd_init(&bd, UINT32_MAX, 2));
	CHECK(rtl8812fe_rxbd_init(&bd, UINT32_MAX, 1));
	CHECK(rtl8812fe_rxbd_init(&bd, 0xdeadbeef, 0x3fff));
	CHECK(rtl8812fe_get32(bd.buffer.address) == 0xdeadbeef);
	CHECK(rtl8812fe_get32(bd.buffer.control) == 0x3fff);
	for (u32 tag = 0; tag <= 0xffff; tag++) {
		rtl8812fe_put32(bd.buffer.control, (tag << 16) | 0xffff);
		CHECK(rtl8812fe_rx_tag(&bd) == tag % 8192);
	}
}

/* Synthetic image at an odd address, with optional third segment. */
enum { TWO_SEGMENTS = 64 + 4 + 8 + 6 + 8, THREE_SEGMENTS = TWO_SEGMENTS + 2 + 8 };
static u8 storage[THREE_SEGMENTS + 2];
static u8 *const image = storage + 1;

static void make_image(bool emem)
{
	memset(storage, 0, sizeof(storage));
	image[0] = 0x12;
	image[1] = 0x88;
	image[4] = 0x34;
	image[5] = 0x12;
	image[6] = 9;
	image[7] = 3;
	image[16] = 12;
	image[17] = 31;
	image[18] = 23;
	image[19] = 59;
	image[20] = 0xea;
	image[21] = 7;
	image[36] = 4;
	image[48] = 6;
	image[64] = 1;
	image[66] = 4;
	image[74] = 5;
	image[77] = 0xab;
	image[83] = 0xab;
	if (emem) {
		image[24] = 0x10;
		image[52] = 2;
		image[90] = 7;
		image[92] = 7;
	}
}

static void test_fw(void)
{
	static struct rtl8812fe_fw_info info = { 0 };

	make_image(true);
	CHECK(rtl8812fe_fw_parse(image, THREE_SEGMENTS, &info));
	CHECK(info.version == 0x1234 && info.subversion == 9 && info.subindex == 3);
	CHECK(info.year == 2026 && info.month == 12 && info.day == 31);
	CHECK(info.hour == 23 && info.minute == 59);
	CHECK(info.dmem == 4 && info.imem == 6 && info.emem == 2);
	CHECK(!rtl8812fe_fw_parse(NULL, THREE_SEGMENTS, &info));
	CHECK(!rtl8812fe_fw_parse(image, THREE_SEGMENTS, NULL));
	CHECK(!rtl8812fe_fw_parse(image, THREE_SEGMENTS + 1, &info));
	CHECK(!rtl8812fe_fw_parse(image, SIZE_MAX, &info));
}

static void test_fw_corruption(void)
{
	static struct rtl8812fe_fw_info info = { 0 };

	make_image(true);
	for (size_t len = 0; len < THREE_SEGMENTS; len++)
		CHECK(!rtl8812fe_fw_parse(image, len, &info));
	for (size_t i = 64; i < THREE_SEGMENTS; i++) {
		image[i] ^= 0x80;
		CHECK(!rtl8812fe_fw_parse(image, THREE_SEGMENTS, &info));
		image[i] ^= 0x80;
	}
	image[24] = 0;
	CHECK(!rtl8812fe_fw_parse(image, TWO_SEGMENTS, &info));
	make_image(false);
	image[16] = 0;
	CHECK(rtl8812fe_fw_parse(image, TWO_SEGMENTS, &info));
	CHECK(!info.emem && !info.month);
	image[24] = 0x10;
	CHECK(!rtl8812fe_fw_parse(image, TWO_SEGMENTS, &info));
	image[24] = 0;
	image[0] = 0x22;
	CHECK(!rtl8812fe_fw_parse(image, TWO_SEGMENTS, &info));
}

static void test_fw_sizes(void)
{
	static const size_t offsets[] = { 36, 48, 52 };
	static const u32 sizes[] = { 0, 1, 65538, 131074, 0xfffffff8, UINT32_MAX };
	static u8 large[64 + 65536 + 65536 + 131072 + 24];
	static struct rtl8812fe_fw_info info = { .version = 42 };

	for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		for (size_t j = 0; j < sizeof(sizes) / sizeof(sizes[0]); j++) {
			make_image(true);
			rtl8812fe_put32(image + offsets[i], sizes[j]);
			CHECK(!rtl8812fe_fw_parse(image, THREE_SEGMENTS, &info));
			CHECK(info.version == 42);
		}
	}
	make_image(true);
	memcpy(large, image, 64);
	rtl8812fe_put32(large + 36, 65536);
	rtl8812fe_put32(large + 48, 65536);
	rtl8812fe_put32(large + 52, 131072);
	CHECK(rtl8812fe_fw_parse(large, sizeof(large), &info));
	rtl8812fe_put32(large + 36, 65538);
	rtl8812fe_put32(large + 48, 65534);
	CHECK(!rtl8812fe_fw_parse(large, sizeof(large), &info));
	rtl8812fe_put32(large + 36, 65535);
	rtl8812fe_put32(large + 48, 65535);
	CHECK(!rtl8812fe_fw_parse(large, sizeof(large) - 2, &info));
}

static struct rtl8812fe_cal cal;

static void make_cal(void)
{
	memset(&cal, 0, sizeof(cal));
	cal.xcap[0] = 78;
	cal.xcap[1] = 127;
	cal.ther = 50;
	cal.ht40_1s[0][0] = (struct rtl8812fe_power){ READY, 0 };
	cal.ht40_1s[1][195] = (struct rtl8812fe_power){ READY, 97 };
	CHECK(rtl8812fe_cal_seal(&cal));
}

static void reject_with_good_crc(void)
{
	rtl8812fe_put32(cal.crc, rtl8812fe_cal_crc(&cal));
	CHECK(!rtl8812fe_cal_valid(&cal, sizeof(cal)));
}

static void test_cal_format(void)
{
	u8 *bytes = (u8 *)&cal;

	make_cal();
	CHECK(!memcmp(cal.magic, "F12C", 4));
	CHECK(rtl8812fe_get32(cal.crc) == 0x7b13d552U);
	CHECK(rtl8812fe_cal_valid(&cal, sizeof(cal)));
	CHECK(!rtl8812fe_cal_valid(NULL, sizeof(cal)));
	CHECK(!rtl8812fe_cal_seal(NULL));
	CHECK(!rtl8812fe_cal_valid(&cal, sizeof(cal) + 1));
	CHECK(!rtl8812fe_cal_valid(&cal, SIZE_MAX));
	for (size_t len = 0; len < sizeof(cal); len++)
		CHECK(!rtl8812fe_cal_valid(&cal, len));
	for (size_t i = 0; i < sizeof(cal); i++) {
		bytes[i] ^= 1;
		CHECK(!rtl8812fe_cal_valid(&cal, sizeof(cal)));
		bytes[i] ^= 1;
	}
	cal.magic[0] ^= 1;
	reject_with_good_crc();
	make_cal();
	cal.version++;
	reject_with_good_crc();
	make_cal();
	cal.length[1] = 0;
	reject_with_good_crc();
}

static void test_xcap(void)
{
	static const u8 trims[] = { 0, 1, 78, 126, 127, 128, 255 };

	make_cal();
	for (size_t i = 0; i < sizeof(trims); i++) {
		for (size_t j = 0; j < sizeof(trims); j++) {
			bool ok = trims[i] < 128 && trims[j] < 128;

			cal.xcap[0] = trims[i];
			cal.xcap[1] = trims[j];
			CHECK(rtl8812fe_cal_seal(&cal) == ok);
			rtl8812fe_put32(cal.crc, rtl8812fe_cal_crc(&cal));
			CHECK(rtl8812fe_cal_valid(&cal, sizeof(cal)) == ok);
		}
	}
}

static void test_cal_entries(void)
{
	u8 value = 0xff;

	make_cal();
	CHECK(!rtl8812fe_cal_power(&cal, 0, 2, &value));
	CHECK(value == 0xff);
	CHECK(rtl8812fe_cal_power(&cal, 0, 1, &value) && value == 0);
	CHECK(rtl8812fe_cal_power(&cal, 1, 196, &value) && value == 97);
	CHECK(!rtl8812fe_cal_power(NULL, 0, 1, &value));
	CHECK(!rtl8812fe_cal_power(&cal, 0, 1, NULL));
	CHECK(!rtl8812fe_cal_power(&cal, 0, 0, &value));
	CHECK(!rtl8812fe_cal_power(&cal, 0, 197, &value));
	CHECK(!rtl8812fe_cal_power(&cal, 1, SIZE_MAX, &value));
	CHECK(!rtl8812fe_cal_power(&cal, 2, 1, &value));
	CHECK(!rtl8812fe_cal_power(&cal, SIZE_MAX, 1, &value));
	cal.ht40_1s[0][1] = (struct rtl8812fe_power){ RTL8812FE_PRESENT, 42 };
	CHECK(rtl8812fe_cal_seal(&cal));
	CHECK(!rtl8812fe_cal_power(&cal, 0, 2, &value));
	cal.ht40_1s[0][1].flags = RTL8812FE_VALID;
	reject_with_good_crc();
	cal.ht40_1s[0][1].flags = 0x83;
	reject_with_good_crc();
	cal.ht40_1s[0][1].flags = 0;
	reject_with_good_crc();
	make_cal();
	cal.ht40_1s[1][195].flags = RTL8812FE_PRESENT;
	reject_with_good_crc();
}

static void test_cal_channels(void)
{
	u8 value = 0;

	make_cal();
	for (size_t path = 0; path < 2; path++) {
		for (size_t i = 0; i < 196; i++) {
			cal.ht40_1s[path][i].flags = READY;
			cal.ht40_1s[path][i].value = (u8)(i + path);
		}
	}
	CHECK(rtl8812fe_cal_seal(&cal));
	CHECK(rtl8812fe_cal_valid(&cal, sizeof(cal)));
	for (size_t path = 0; path < 2; path++) {
		for (size_t ch = 1; ch <= 196; ch++) {
			CHECK(rtl8812fe_cal_power(&cal, path, ch, &value));
			CHECK(value == ch - 1 + path);
		}
	}
}

static void fuzz_fw(void)
{
	static struct rtl8812fe_fw_info info = { 0 };
	size_t pos = random_word() % THREE_SEGMENTS;
	u8 old = image[pos];
	size_t len = random_word() % (THREE_SEGMENTS + 2);
	bool structural = pos < 2 || pos == 24 || (pos >= 36 && pos < 40) ||
			  (pos >= 48 && pos < 56) || pos >= 64;
	u8 mask = pos == 24 ? 0x10 : (u8)(1U << (random_word() % 8));

	image[pos] ^= mask;
	CHECK(rtl8812fe_fw_parse(image, THREE_SEGMENTS, &info) == !structural);
	image[pos] = old;
	CHECK(rtl8812fe_fw_parse(image, len, &info) == (len == THREE_SEGMENTS));
}

/* Vary every header word while keeping the signature and layout plausible. */
static void fuzz_header(void)
{
	static u8 data[64 + 24 + 3 * 32];
	static struct rtl8812fe_fw_info info = { 0 };
	u32 d = 2 + random_word() % 16 * 2;
	u32 i = 2 + random_word() % 16 * 2;
	u32 e = random_word() % 17 * 2;
	size_t len = 64 + 16 + d + i + (e ? e + 8 : 0);

	for (size_t pos = 0; pos < 64; pos += 4)
		rtl8812fe_put32(data + pos, random_word());
	rtl8812fe_put16(data, 0x8812);
	data[24] = (data[24] & ~0x10U) | (e ? 0x10 : 0);
	rtl8812fe_put32(data + 36, d);
	rtl8812fe_put32(data + 48, i);
	rtl8812fe_put32(data + 52, e);
	CHECK(rtl8812fe_fw_parse(data, len, &info));
	CHECK(info.dmem == d && info.imem == i && info.emem == e);
	CHECK(info.version == data[4] + 256 * data[5]);
	rtl8812fe_put32(data + 48, random_word() | 0x80000000U);
	CHECK(!rtl8812fe_fw_parse(data, len, &info));
}

static void fuzz_inputs(void)
{
	u8 *bytes = (u8 *)&cal;

	make_cal();
	make_image(true);
	for (iteration = 0; iteration < ITERATIONS; iteration++) {
		u32 word = random_word();
		size_t index = random_word() % sizeof(cal);
		u8 bit = (u8)(1U << (word % 8));

		CHECK(rtl8812fe_tx_pages(word) == ((uint64_t)word + 127) / 128);
		bytes[index] ^= bit;
		CHECK(!rtl8812fe_cal_valid(&cal, sizeof(cal)));
		bytes[index] ^= bit;
		fuzz_fw();
		fuzz_header();
	}
}

int main(void)
{
	test_descriptors();
	test_pages();
	test_txbd();
	test_rxbd();
	test_fw();
	test_fw_corruption();
	test_fw_sizes();
	test_cal_format();
	test_xcap();
	test_cal_entries();
	test_cal_channels();
	fuzz_inputs();
	printf("rtl8812fe: PASS (%u iterations, seed %#x)\n", ITERATIONS, SEED);
	return EXIT_SUCCESS;
}
