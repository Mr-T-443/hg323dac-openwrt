// SPDX-License-Identifier: GPL-2.0-only
/*
 * Adversarial host test suite for tools/dxs_tlv_check.{h,c}:
 *   1. Header/config validation, bare and wrapped synthetic TLV streams
 *   2. Truncated-at-every-offset exhaustion (bare and wrapped)
 *   3. Integer-overflow/underflow lengths (UINT32_MAX, UINT32_MAX-7, etc.)
 *   4. Bad magic, bad version, bad end marker, trailing garbage, cap limits
 *   5. Bus-wedge (0xf1f1/0xffff/0x0000) and repeated-fault boundary tests
 *   6. 250,000-iteration deterministic seeded fuzzing (reports seed on fail)
 *
 * Strictly synthetic test patterns; zero real vendor firmware or coeff bytes.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dxs_tlv_check.h"

#define FUZZ_SEED		0xd8571234U
#define FUZZ_ITERS		250000U
#define FUZZ_BUF_CAP		192U
#define TEST_BUF_CAP		4200U
#define TEST_WRAP_PREFIX_BYTE	0x12U
#define TEST_SYNTH_VER		0x00020001U
#define TEST_ALT_VER		0x00030004U
#define TEST_FILL_SEED		0x25U
#define TEST_EMBED_END_LEN	12U
#define TEST_BUS_SLICE_LEN	32U
#define TEST_BYTE_MASK		0xffU
#define TEST_SHIFT_8		8U
#define TEST_SHIFT_16		16U
#define TEST_SHIFT_24		24U
#define TEST_U32_MAX		0xffffffffU
#define TEST_LEN_M1		(TEST_U32_MAX - 1U)
#define TEST_LEN_M7		(TEST_U32_MAX - 7U)
#define TEST_LEN_M8		(TEST_U32_MAX - 8U)
#define TEST_SMALL_CAP		32U
#define TEST_WORD_SAMPLE_A	0x0084U
#define TEST_WORD_SAMPLE_B	0x1234U
#define TEST_WORD_F1_MINUS1	0xf1f0U
#define TEST_WORD_F1_PLUS1	0xf1f2U
#define TEST_WORD_FF_MINUS1	0xfffeU
#define TEST_U32_F1_MINUS1	0xf1f1f1f0U
#define TEST_U32_F1_PLUS1	0xf1f1f1f2U
#define TEST_U32_FF_MINUS1	0xfffffffeU
#define TEST_MAX_FRAME_OVER	(DXS_TLV_DEFAULT_MAX_FRAME + 1U)
#define TEST_TWO_TLV_COUNT	2U

static const uint8_t test_magic[DXS_TLV_MAGIC_LEN] = {
	'!', 'b', 'b', 'd', 'D', 'X', 'S', '!',
};

struct tlv_spec {
	uint16_t tag;
	uint16_t w1;
	uint32_t len;
};

static const struct tlv_spec synth_specs[] = {
	{ DXS_TLV_TAG_COEFF, 1U, 12U },
	{ DXS_TLV_TAG_COEFF_EXT, 1U, 6U },
	{ DXS_TLV_TAG_LINE_CFG, 2U, 8U },
	{ DXS_TLV_TAG_BASIC_CFG, 4U, 8U },
	{ DXS_TLV_TAG_EXT_CFG, 1U, 4U },
	{ DXS_TLV_TAG_RING_CFG, 2U, 4U },
};

static uint32_t rng_state = FUZZ_SEED;
static uint32_t current_iter;
static uint8_t g_buf[TEST_BUF_CAP];
static uint8_t g_fuzz_buf[FUZZ_BUF_CAP];
static uint16_t g_words[TEST_BUS_SLICE_LEN];
static struct dxs_tlv_cfg g_cfg;
static struct dxs_tlv_header g_hdr;
static struct dxs_tlv_record g_rec;
static struct dxs_tlv_summary g_sum;
static struct dxs_bus_cfg g_bcfg;
static struct dxs_bus_report g_brep;

_Noreturn static void die(const char *func, int line, const char *expr)
{
	fprintf(stderr, "FAIL %s:%d: %s (seed=0x%08x iter=%u status=%s)\n",
		func, line, expr, FUZZ_SEED, current_iter,
		dxs_tlv_status_name(g_sum.status));
	exit(EXIT_FAILURE);
}

#define CHECK(expr) ((expr) ? (void)0 : die(__func__, __LINE__, #expr))

static uint32_t rng_next(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

static void put_be16(uint8_t *dst, uint16_t v)
{
	dst[0] = (uint8_t)(v >> TEST_SHIFT_8);
	dst[1] = (uint8_t)(v & TEST_BYTE_MASK);
}

static void put_be32(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v >> TEST_SHIFT_24);
	dst[1] = (uint8_t)((v >> TEST_SHIFT_16) & TEST_BYTE_MASK);
	dst[2] = (uint8_t)((v >> TEST_SHIFT_8) & TEST_BYTE_MASK);
	dst[3] = (uint8_t)(v & TEST_BYTE_MASK);
}

static size_t write_prefix_hdr(uint8_t *dst, bool wrapped, uint32_t ver)
{
	size_t off = 0U;

	if (wrapped) {
		size_t i;

		for (i = 0U; i < DXS_TLV_WRAP_OFFSET; i++)
			dst[off++] = (uint8_t)(TEST_WRAP_PREFIX_BYTE + i);
	}
	memcpy(dst + off, test_magic, DXS_TLV_MAGIC_LEN);
	off += DXS_TLV_MAGIC_LEN;
	put_be32(dst + off, ver);
	return off + DXS_TLV_VER_LEN;
}

static size_t append_tlv(uint8_t *dst, size_t off, uint16_t tag,
			 uint16_t w1, uint32_t plen, uint8_t fill_base)
{
	uint32_t i;

	put_be16(dst + off, tag);
	put_be16(dst + off + 2U, w1);
	put_be32(dst + off + 4U, plen);
	off += DXS_TLV_HDR_LEN;
	for (i = 0U; i < plen; i++)
		dst[off++] = (uint8_t)((fill_base + i) & 0x7fU);
	return off;
}

static size_t build_stream(uint8_t *dst, bool wrapped, uint32_t ver,
			   const struct tlv_spec *specs, size_t count)
{
	size_t off = write_prefix_hdr(dst, wrapped, ver);
	size_t i;

	for (i = 0U; i < count; i++) {
		off = append_tlv(dst, off, specs[i].tag, specs[i].w1,
				 specs[i].len, (uint8_t)(TEST_FILL_SEED + i));
	}
	put_be32(dst + off, DXS_TLV_END_MARKER);
	return off + DXS_TLV_END_LEN;
}

static size_t specs_payload_sum(const struct tlv_spec *specs, size_t count)
{
	size_t sum = 0U;
	size_t i;

	for (i = 0U; i < count; i++)
		sum += (size_t)specs[i].len;
	return sum;
}

static void verify_iter_matches(const uint8_t *buf, size_t len,
				const struct tlv_spec *specs, size_t count,
				bool wrapped)
{
	size_t cursor = wrapped ? (DXS_TLV_WRAP_OFFSET + DXS_TLV_MIN_HDR_LEN) :
				  DXS_TLV_MIN_HDR_LEN;
	size_t next_cur = 0U;
	size_t i;

	for (i = 0U; i < count; i++) {
		CHECK(dxs_tlv_next(buf, len, cursor, NULL, &g_rec,
				   &next_cur) == DXS_TLV_OK);
		CHECK(g_rec.tag == specs[i].tag);
		CHECK(g_rec.w1 == specs[i].w1);
		CHECK(g_rec.len == specs[i].len);
		CHECK(g_rec.hdr_offset == cursor);
		CHECK(g_rec.val_offset == cursor + DXS_TLV_HDR_LEN);
		CHECK(next_cur == g_rec.val_offset + (size_t)specs[i].len);
		cursor = next_cur;
	}
	CHECK(dxs_tlv_next(buf, len, cursor, NULL, &g_rec, &next_cur) ==
	      DXS_TLV_END);
	CHECK(next_cur == len);
}

static void test_valid_streams(void)
{
	static const struct tlv_spec zero_spec = { DXS_TLV_TAG_VER, 1U, 0U };
	size_t count = sizeof(synth_specs) / sizeof(synth_specs[0]);
	size_t len;
	size_t off;

	len = build_stream(g_buf, false, TEST_SYNTH_VER, NULL, 0U);
	CHECK(len == DXS_TLV_MIN_FRAME_LEN);
	CHECK(dxs_tlv_validate_stream(g_buf, len, NULL, &g_sum) == DXS_TLV_OK);
	CHECK(!g_sum.header.has_wrapper && g_sum.header.version == TEST_SYNTH_VER);
	CHECK(g_sum.tlv_count == 0U && g_sum.payload_bytes == 0U);
	CHECK(g_sum.end_offset == len && g_sum.trailing_bytes == 0U);

	len = build_stream(g_buf, true, TEST_SYNTH_VER, synth_specs, count);
	CHECK(dxs_tlv_validate_stream(g_buf, len, NULL, &g_sum) == DXS_TLV_OK);
	CHECK(g_sum.header.has_wrapper && g_sum.header.magic_offset == DXS_TLV_WRAP_OFFSET);
	CHECK(g_sum.tlv_count == (uint32_t)count);
	CHECK(g_sum.payload_bytes == specs_payload_sum(synth_specs, count));
	CHECK(g_sum.end_offset == len && g_sum.trailing_bytes == 0U);
	verify_iter_matches(g_buf, len, synth_specs, count, true);

	len = build_stream(g_buf, false, TEST_SYNTH_VER, &zero_spec, 1U);
	CHECK(dxs_tlv_validate_stream(g_buf, len, NULL, &g_sum) == DXS_TLV_OK);
	CHECK(g_sum.tlv_count == 1U && g_sum.payload_bytes == 0U);

	/* End-marker byte sequence embedded inside declared TLV payload. */
	off = write_prefix_hdr(g_buf, false, TEST_SYNTH_VER);
	off = append_tlv(g_buf, off, DXS_TLV_TAG_RING_CFG, 2U,
			 TEST_EMBED_END_LEN, TEST_FILL_SEED);
	put_be32(g_buf + DXS_TLV_MIN_HDR_LEN + DXS_TLV_HDR_LEN + 4U,
		 DXS_TLV_END_MARKER);
	put_be32(g_buf + off, DXS_TLV_END_MARKER);
	len = off + DXS_TLV_END_LEN;
	CHECK(dxs_tlv_validate_stream(g_buf, len, NULL, &g_sum) == DXS_TLV_OK);
	CHECK(g_sum.tlv_count == 1U && g_sum.payload_bytes == TEST_EMBED_END_LEN);
}

static void test_config_and_null_guards(void)
{
	CHECK(dxs_tlv_validate_stream(NULL, 16U, NULL, &g_sum) ==
	      DXS_TLV_ERR_INVAL);
	CHECK(dxs_tlv_validate_stream(g_buf, 16U, NULL, NULL) ==
	      DXS_TLV_ERR_INVAL);
	CHECK(dxs_tlv_parse_header(NULL, 16U, NULL, &g_hdr) ==
	      DXS_TLV_ERR_INVAL);
	CHECK(dxs_tlv_parse_header(g_buf, 16U, NULL, NULL) ==
	      DXS_TLV_ERR_INVAL);
	CHECK(dxs_tlv_next(NULL, 16U, 0U, NULL, &g_rec, NULL) ==
	      DXS_TLV_ERR_INVAL);
	CHECK(!dxs_tlv_cfg_valid(NULL));

	dxs_tlv_default_cfg(&g_cfg);
	CHECK(dxs_tlv_cfg_valid(&g_cfg));
	g_cfg.max_frame_len = DXS_TLV_MIN_FRAME_LEN - 1U;
	CHECK(!dxs_tlv_cfg_valid(&g_cfg));
	CHECK(dxs_tlv_validate_stream(g_buf, 16U, &g_cfg, &g_sum) ==
	      DXS_TLV_ERR_INVAL);
	dxs_tlv_default_cfg(&g_cfg);
	g_cfg.max_frame_len = DXS_TLV_HARD_MAX_FRAME + 1U;
	CHECK(!dxs_tlv_cfg_valid(&g_cfg));
	dxs_tlv_default_cfg(&g_cfg);
	g_cfg.max_tlvs = 0U;
	CHECK(!dxs_tlv_cfg_valid(&g_cfg));
	g_cfg.max_tlvs = DXS_TLV_HARD_MAX_TLVS + 1U;
	CHECK(!dxs_tlv_cfg_valid(&g_cfg));
	dxs_tlv_default_cfg(&g_cfg);
	g_cfg.max_tlv_len = 0U;
	CHECK(!dxs_tlv_cfg_valid(&g_cfg));
	g_cfg.max_tlv_len = g_cfg.max_frame_len + 1U;
	CHECK(!dxs_tlv_cfg_valid(&g_cfg));

	dxs_tlv_default_cfg(NULL);
	dxs_bus_default_cfg(NULL);
}

static void test_truncated_every_offset_one(bool wrapped)
{
	size_t count = sizeof(synth_specs) / sizeof(synth_specs[0]);
	size_t full_len = build_stream(g_buf, wrapped, TEST_SYNTH_VER,
				       synth_specs, count);
	size_t cut;

	CHECK(dxs_tlv_validate_stream(g_buf, full_len, NULL, &g_sum) ==
	      DXS_TLV_OK);
	for (cut = 0U; cut < full_len; cut++) {
		enum dxs_tlv_status st = dxs_tlv_validate_stream(g_buf, cut,
								 NULL, &g_sum);

		CHECK(st < 0);
		if (cut == 0U)
			CHECK(st == DXS_TLV_ERR_UNDERFLOW);
		if (cut == full_len - DXS_TLV_END_LEN)
			CHECK(st == DXS_TLV_ERR_NO_END_MARKER);
	}
}

static void test_truncated_every_offset(void)
{
	size_t hdr_len;

	test_truncated_every_offset_one(false);
	test_truncated_every_offset_one(true);
	hdr_len = write_prefix_hdr(g_buf, false, TEST_SYNTH_VER);
	CHECK(dxs_tlv_parse_header(g_buf, hdr_len, NULL, &g_hdr) == DXS_TLV_OK);
	CHECK(dxs_tlv_validate_stream(g_buf, hdr_len, NULL, &g_sum) ==
	      DXS_TLV_ERR_NO_END_MARKER);
}

static void test_overflow_and_underflow(void)
{
	static const uint32_t bad_lens[] = {
		TEST_U32_MAX, TEST_LEN_M1, TEST_LEN_M7, TEST_LEN_M8,
	};
	size_t i;
	size_t off;
	size_t next_cur = 0U;

	for (i = 0U; i < sizeof(bad_lens) / sizeof(bad_lens[0]); i++) {
		off = write_prefix_hdr(g_buf, false, TEST_SYNTH_VER);
		put_be16(g_buf + off, DXS_TLV_TAG_COEFF);
		put_be16(g_buf + off + 2U, 1U);
		put_be32(g_buf + off + 4U, bad_lens[i]);
		off += DXS_TLV_HDR_LEN;
		put_be32(g_buf + off, DXS_TLV_END_MARKER);
		off += DXS_TLV_END_LEN;
		CHECK(dxs_tlv_validate_stream(g_buf, off, NULL, &g_sum) ==
		      DXS_TLV_ERR_LEN_OVERFLOW);
	}

	/* Cursor past buffer end rejects underflow without wraparound. */
	off = build_stream(g_buf, false, TEST_SYNTH_VER, NULL, 0U);
	CHECK(dxs_tlv_next(g_buf, off, off + 1U, NULL, &g_rec, &next_cur) ==
	      DXS_TLV_ERR_UNDERFLOW);
	CHECK(dxs_tlv_next(g_buf, off, (size_t)(~((size_t)0U)), NULL,
			   &g_rec, &next_cur) == DXS_TLV_ERR_UNDERFLOW);
	CHECK(dxs_tlv_next(g_buf, off, off, NULL, &g_rec, &next_cur) ==
	      DXS_TLV_ERR_NO_END_MARKER);
	/* 5 non-end bytes remaining cannot hold a full 8-byte TLV header. */
	memset(g_buf + DXS_TLV_MIN_HDR_LEN, 0x11, 5U);
	CHECK(dxs_tlv_next(g_buf, DXS_TLV_MIN_HDR_LEN + 5U,
			   DXS_TLV_MIN_HDR_LEN, NULL, &g_rec, &next_cur) ==
	      DXS_TLV_ERR_TRUNCATED);
}

static void test_bad_magic_version_and_caps(void)
{
	size_t i;
	size_t len;

	len = build_stream(g_buf, false, TEST_SYNTH_VER, synth_specs, 1U);
	for (i = 0U; i < DXS_TLV_MAGIC_LEN; i++) {
		g_buf[i] ^= 0x01U;
		CHECK(dxs_tlv_validate_stream(g_buf, len, NULL, &g_sum) ==
		      DXS_TLV_ERR_BAD_MAGIC);
		g_buf[i] ^= 0x01U;
	}

	len = build_stream(g_buf, true, TEST_SYNTH_VER, synth_specs, 1U);
	dxs_tlv_default_cfg(&g_cfg);
	g_cfg.allow_wrapped = false;
	CHECK(dxs_tlv_validate_stream(g_buf, len, &g_cfg, &g_sum) ==
	      DXS_TLV_ERR_BAD_MAGIC);

	dxs_tlv_default_cfg(&g_cfg);
	g_cfg.check_version = true;
	g_cfg.expected_version = TEST_SYNTH_VER;
	CHECK(dxs_tlv_validate_stream(g_buf, len, &g_cfg, &g_sum) ==
	      DXS_TLV_OK);
	g_cfg.expected_version = TEST_ALT_VER;
	CHECK(dxs_tlv_validate_stream(g_buf, len, &g_cfg, &g_sum) ==
	      DXS_TLV_ERR_BAD_VERSION);

	/* Frame, TLV length, and TLV count caps. */
	dxs_tlv_default_cfg(&g_cfg);
	memset(g_buf, 0, TEST_MAX_FRAME_OVER);
	CHECK(dxs_tlv_validate_stream(g_buf, TEST_MAX_FRAME_OVER, &g_cfg,
				      &g_sum) == DXS_TLV_ERR_FRAME_TOO_LARGE);

	len = build_stream(g_buf, false, TEST_SYNTH_VER, synth_specs,
			   TEST_TWO_TLV_COUNT);
	g_cfg.max_tlv_len = 8U;
	CHECK(dxs_tlv_validate_stream(g_buf, len, &g_cfg, &g_sum) ==
	      DXS_TLV_ERR_TLV_TOO_LARGE);
	dxs_tlv_default_cfg(&g_cfg);
	g_cfg.max_tlvs = TEST_TWO_TLV_COUNT;
	CHECK(dxs_tlv_validate_stream(g_buf, len, &g_cfg, &g_sum) ==
	      DXS_TLV_OK);
	g_cfg.max_tlvs = 1U;
	CHECK(dxs_tlv_validate_stream(g_buf, len, &g_cfg, &g_sum) ==
	      DXS_TLV_ERR_TOO_MANY_TLVS);
}

static void test_bad_end_and_trailing(void)
{
	static const uint32_t bad_ends[] = {
		0x55553332U, 0x55553334U, 0x55543333U, 0x00000000U, 0xffffffffU,
	};
	size_t i;
	size_t len;

	len = build_stream(g_buf, false, TEST_SYNTH_VER, synth_specs, 1U);
	for (i = 0U; i < sizeof(bad_ends) / sizeof(bad_ends[0]); i++) {
		put_be32(g_buf + len - DXS_TLV_END_LEN, bad_ends[i]);
		CHECK(dxs_tlv_validate_stream(g_buf, len, NULL, &g_sum) ==
		      DXS_TLV_ERR_TRUNCATED);
	}
	put_be32(g_buf + len - DXS_TLV_END_LEN, DXS_TLV_END_MARKER);

	g_buf[len] = 0x00U;
	CHECK(dxs_tlv_validate_stream(g_buf, len + 1U, NULL, &g_sum) ==
	      DXS_TLV_ERR_TRAILING_GARBAGE);
	CHECK(g_sum.end_offset == len && g_sum.trailing_bytes == 1U);

	memset(g_buf + len, 0xaa, 12U);
	CHECK(dxs_tlv_validate_stream(g_buf, len + 12U, NULL, &g_sum) ==
	      DXS_TLV_ERR_TRAILING_GARBAGE);
	CHECK(g_sum.end_offset == len && g_sum.trailing_bytes == 12U);

	/* Tag/status name helpers cover known and unknown entries. */
	CHECK(strcmp(dxs_tlv_status_name(DXS_TLV_OK), "OK") == 0);
	CHECK(strcmp(dxs_tlv_status_name(DXS_TLV_ERR_LEN_OVERFLOW),
		     "ERR_LEN_OVERFLOW") == 0);
	CHECK(strcmp(dxs_tlv_status_name((enum dxs_tlv_status)-999),
		     "UNKNOWN") == 0);
	CHECK(strcmp(dxs_tlv_tag_name(DXS_TLV_TAG_COEFF), "COEFF") == 0);
	CHECK(strcmp(dxs_tlv_tag_name(0x1234U), "UNKNOWN_TAG") == 0);
	CHECK(strcmp(dxs_bus_status_name(DXS_BUS_ST_WEDGED_F1),
		     "WEDGED_F1") == 0);
	CHECK(strcmp(dxs_bus_status_name((enum dxs_bus_status)99),
		     "INVALID") == 0);
}

static void test_bus_word_boundaries(void)
{
	CHECK(dxs_bus_classify_word(DXS_BUS_WORD_ZERO) == DXS_BUS_ST_ZERO);
	CHECK(dxs_bus_classify_word(0x0001U) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_word(TEST_WORD_F1_MINUS1) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_word(DXS_BUS_WORD_WEDGED_F1) ==
	      DXS_BUS_ST_WEDGED_F1);
	CHECK(dxs_bus_classify_word(TEST_WORD_F1_PLUS1) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_word(TEST_WORD_FF_MINUS1) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_word(DXS_BUS_WORD_WEDGED_FF) ==
	      DXS_BUS_ST_WEDGED_FF);

	CHECK(!dxs_bus_word_is_wedged(DXS_BUS_WORD_ZERO));
	CHECK(!dxs_bus_word_is_wedged(TEST_WORD_F1_MINUS1));
	CHECK(dxs_bus_word_is_wedged(DXS_BUS_WORD_WEDGED_F1));
	CHECK(!dxs_bus_word_is_wedged(TEST_WORD_F1_PLUS1));
	CHECK(!dxs_bus_word_is_wedged(TEST_WORD_FF_MINUS1));
	CHECK(dxs_bus_word_is_wedged(DXS_BUS_WORD_WEDGED_FF));

	CHECK(dxs_bus_classify_u32(DXS_BUS_U32_ZERO) == DXS_BUS_ST_ZERO);
	CHECK(dxs_bus_classify_u32(1U) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_u32(TEST_U32_F1_MINUS1) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_u32(DXS_BUS_U32_WEDGED_F1) ==
	      DXS_BUS_ST_WEDGED_F1);
	CHECK(dxs_bus_classify_u32(TEST_U32_F1_PLUS1) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_u32(TEST_U32_FF_MINUS1) == DXS_BUS_ST_OK);
	CHECK(dxs_bus_classify_u32(DXS_BUS_U32_WEDGED_FF) ==
	      DXS_BUS_ST_WEDGED_FF);
}

static void test_bus_readback_cases(void)
{
	static const uint16_t zeros3[] = { 0x0000U, 0x0000U, 0x0000U };
	static const uint16_t zeros_brk[] = { 0x0000U, 0x0000U, 0x0084U, 0x0000U };
	static const uint16_t f1_one[] = { TEST_WORD_SAMPLE_A, DXS_BUS_WORD_WEDGED_F1 };
	static const uint16_t ff_one[] = { TEST_WORD_SAMPLE_A, DXS_BUS_WORD_WEDGED_FF };
	static const uint16_t f1_two[] = { DXS_BUS_WORD_WEDGED_F1, DXS_BUS_WORD_WEDGED_F1 };
	static const uint16_t f1_three[] = {
		DXS_BUS_WORD_WEDGED_F1, DXS_BUS_WORD_WEDGED_F1, DXS_BUS_WORD_WEDGED_F1,
	};
	static const uint16_t ff_three[] = {
		DXS_BUS_WORD_WEDGED_FF, DXS_BUS_WORD_WEDGED_FF, DXS_BUS_WORD_WEDGED_FF,
	};
	static const uint16_t f1_then_z3[] = {
		DXS_BUS_WORD_WEDGED_F1, 0x0000U, 0x0000U, 0x0000U,
	};
	static const uint16_t norm_rep[] = {
		TEST_WORD_SAMPLE_B, TEST_WORD_SAMPLE_B, TEST_WORD_SAMPLE_B,
	};

	CHECK(dxs_bus_classify_readback(NULL, 1U, NULL, &g_brep) ==
	      DXS_BUS_ST_ERR_INVAL);
	CHECK(dxs_bus_classify_readback(zeros3, 3U, NULL, NULL) ==
	      DXS_BUS_ST_ERR_INVAL);
	CHECK(dxs_bus_classify_readback(NULL, 0U, NULL, &g_brep) ==
	      DXS_BUS_ST_OK);

	CHECK(!dxs_bus_cfg_valid(NULL));
	dxs_bus_default_cfg(&g_bcfg);
	CHECK(dxs_bus_cfg_valid(&g_bcfg));
	g_bcfg.repeat_limit = 1U;
	CHECK(!dxs_bus_cfg_valid(&g_bcfg));
	CHECK(dxs_bus_classify_readback(zeros3, 3U, &g_bcfg, &g_brep) ==
	      DXS_BUS_ST_ERR_INVAL);
	g_bcfg.repeat_limit = DXS_BUS_MAX_REPEAT_LIMIT + 1U;
	CHECK(!dxs_bus_cfg_valid(&g_bcfg));

	CHECK(dxs_bus_classify_readback(zeros_brk, 4U, NULL, &g_brep) ==
	      DXS_BUS_ST_OK);
	CHECK(g_brep.zero_count == 3U && g_brep.max_repeat_run == 2U);
	CHECK(dxs_bus_classify_readback(zeros3, 3U, NULL, &g_brep) ==
	      DXS_BUS_ST_REPEATED_FAULT);
	CHECK(g_brep.fault_index == 2U && g_brep.fault_word == 0x0000U);

	CHECK(dxs_bus_classify_readback(f1_one, 2U, NULL, &g_brep) ==
	      DXS_BUS_ST_WEDGED_F1);
	CHECK(g_brep.fault_index == 1U && g_brep.f1_count == 1U);
	CHECK(dxs_bus_classify_readback(ff_one, 2U, NULL, &g_brep) ==
	      DXS_BUS_ST_WEDGED_FF);
	CHECK(g_brep.fault_index == 1U && g_brep.ff_count == 1U);
	CHECK(dxs_bus_classify_readback(f1_two, 2U, NULL, &g_brep) ==
	      DXS_BUS_ST_WEDGED_F1);
	CHECK(dxs_bus_classify_readback(f1_three, 3U, NULL, &g_brep) ==
	      DXS_BUS_ST_REPEATED_FAULT);
	CHECK(g_brep.fault_index == 2U && g_brep.f1_count == 3U);
	CHECK(dxs_bus_classify_readback(ff_three, 3U, NULL, &g_brep) ==
	      DXS_BUS_ST_REPEATED_FAULT);
	CHECK(g_brep.fault_index == 2U && g_brep.ff_count == 3U);
	CHECK(dxs_bus_classify_readback(f1_then_z3, 4U, NULL, &g_brep) ==
	      DXS_BUS_ST_WEDGED_F1);
	CHECK(g_brep.fault_index == 0U && g_brep.zero_count == 3U);

	dxs_bus_default_cfg(&g_bcfg);
	CHECK(dxs_bus_classify_readback(norm_rep, 3U, &g_bcfg, &g_brep) ==
	      DXS_BUS_ST_OK);
	g_bcfg.flag_any_repeat = true;
	CHECK(dxs_bus_classify_readback(norm_rep, 3U, &g_bcfg, &g_brep) ==
	      DXS_BUS_ST_REPEATED_FAULT);
	CHECK(g_brep.fault_word == TEST_WORD_SAMPLE_B);

	g_bcfg.flag_any_repeat = false;
	g_bcfg.repeat_limit = DXS_BUS_MIN_REPEAT_LIMIT;
	CHECK(dxs_bus_classify_readback(f1_two, 2U, &g_bcfg, &g_brep) ==
	      DXS_BUS_ST_REPEATED_FAULT);
}

static void fuzz_verify_ok_stream(const uint8_t *buf, size_t len,
				  const struct dxs_tlv_cfg *cfg,
				  const struct dxs_tlv_summary *sum)
{
	size_t cursor = sum->header.tlv_start_offset;
	size_t next_cur = 0U;
	size_t pay_sum = 0U;
	uint32_t seen = 0U;

	CHECK(sum->end_offset == len && sum->trailing_bytes == 0U);
	CHECK(sum->tlv_count <= cfg->max_tlvs);
	for (;;) {
		enum dxs_tlv_status st = dxs_tlv_next(buf, len, cursor, cfg,
						      &g_rec, &next_cur);

		if (st == DXS_TLV_END) {
			CHECK(next_cur == len);
			break;
		}
		CHECK(st == DXS_TLV_OK);
		CHECK(g_rec.val_offset <= len);
		CHECK((size_t)g_rec.len <= len - g_rec.val_offset);
		CHECK((size_t)g_rec.len <= cfg->max_tlv_len);
		pay_sum += (size_t)g_rec.len;
		seen++;
		cursor = next_cur;
	}
	CHECK(seen == sum->tlv_count && pay_sum == sum->payload_bytes);
}

static size_t fuzz_mutate_stream(uint32_t r, size_t len)
{
	if ((r & 8U) != 0U) {
		size_t pos = rng_next() % len;

		g_fuzz_buf[pos] ^= (uint8_t)(1U << (rng_next() & 7U));
	}
	if ((r & 16U) != 0U && len >= DXS_TLV_MIN_FRAME_LEN + DXS_TLV_HDR_LEN) {
		put_be32(g_fuzz_buf + DXS_TLV_MIN_HDR_LEN + 4U,
			 ((r & 32U) != 0U) ? TEST_U32_MAX : TEST_LEN_M7);
	}
	if ((r & 64U) != 0U)
		len = rng_next() % len;
	if ((r & 128U) != 0U && len < FUZZ_BUF_CAP - 4U)
		g_fuzz_buf[len++] = (uint8_t)(r & TEST_BYTE_MASK);
	return len;
}

static size_t fuzz_make_stream(uint32_t r)
{
	size_t len;

	if ((r & 3U) == 0U) {
		size_t i;

		len = r % FUZZ_BUF_CAP;
		for (i = 0U; i < len; i++)
			g_fuzz_buf[i] = (uint8_t)(rng_next() & TEST_BYTE_MASK);
		return len;
	}
	len = build_stream(g_fuzz_buf, (r & 4U) != 0U, TEST_SYNTH_VER,
			   synth_specs, (r >> 3) % 6U);
	return fuzz_mutate_stream(r, len);
}

static void fuzz_check_bus(uint32_t r)
{
	size_t cnt = (r % TEST_BUS_SLICE_LEN) + 1U;
	size_t i;
	bool saw_wedge = false;
	enum dxs_bus_status st;

	for (i = 0U; i < cnt; i++) {
		uint32_t x = rng_next();

		if ((x & 15U) == 0U)
			g_words[i] = DXS_BUS_WORD_WEDGED_F1;
		else if ((x & 15U) == 1U)
			g_words[i] = DXS_BUS_WORD_WEDGED_FF;
		else if ((x & 7U) == 0U)
			g_words[i] = DXS_BUS_WORD_ZERO;
		else
			g_words[i] = (uint16_t)(x >> TEST_SHIFT_16);
		if (dxs_bus_word_is_wedged(g_words[i]))
			saw_wedge = true;
	}
	dxs_bus_default_cfg(&g_bcfg);
	g_bcfg.flag_any_repeat = (r & 1U) != 0U;
	st = dxs_bus_classify_readback(g_words, cnt, &g_bcfg, &g_brep);
	CHECK(st == g_brep.status && st != DXS_BUS_ST_ERR_INVAL);
	if (saw_wedge)
		CHECK(st != DXS_BUS_ST_OK);
	if (st != DXS_BUS_ST_OK)
		CHECK(g_brep.fault_index < cnt);
}

static void test_fuzz_250k(void)
{
	dxs_tlv_default_cfg(&g_cfg);
	g_cfg.max_tlv_len = TEST_SMALL_CAP;
	g_cfg.max_tlvs = 8U;
	for (current_iter = 0U; current_iter < FUZZ_ITERS; current_iter++) {
		uint32_t r = rng_next();
		size_t len = fuzz_make_stream(r);
		enum dxs_tlv_status st = dxs_tlv_validate_stream(g_fuzz_buf,
								 len, &g_cfg,
								 &g_sum);

		CHECK(st == g_sum.status);
		if (st == DXS_TLV_OK)
			fuzz_verify_ok_stream(g_fuzz_buf, len, &g_cfg, &g_sum);
		if ((current_iter & 3U) == 0U)
			fuzz_check_bus(r);
	}
	current_iter = 0U;
}

int main(void)
{
	test_valid_streams();
	test_config_and_null_guards();
	test_truncated_every_offset();
	test_overflow_and_underflow();
	test_bad_magic_version_and_caps();
	test_bad_end_and_trailing();
	test_bus_word_boundaries();
	test_bus_readback_cases();
	test_fuzz_250k();
	printf("PASS dxs_tlv_check: fuzz=%u seed=0x%08x\n",
	       FUZZ_ITERS, FUZZ_SEED);
	return EXIT_SUCCESS;
}
