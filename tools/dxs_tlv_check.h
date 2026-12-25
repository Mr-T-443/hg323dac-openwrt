/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Freestanding pure-C11 DXS TLV container validator and SPI bus-wedge guard
 * for HG323DAC IC12 offline prep and future driver reuse.
 *
 * Zero dynamic allocation, zero libc calls, zero proprietary firmware,
 * calibration, or coefficient bytes. Safe to compile in host C11 tests,
 * freestanding objects (-ffreestanding -fno-builtin), or Linux kernel code
 * (under __KERNEL__).
 *
 * Structural framing validated:
 *   - Optional 8-byte outer prefix (bare magic at 0, wrapped magic at 8).
 *   - 8-byte ASCII container magic tag.
 *   - 4-byte big-endian format/version header.
 *   - Zero or more big-endian TLV records (u16 tag, u16 w1, u32 len).
 *   - 4-byte end marker (0x55553333) with zero trailing garbage.
 *
 * Bus-wedge guard classifies 16-bit/32-bit SPI register readbacks (0xf1f1,
 * 0xffff, 0x0000, and repeated identical fault words) using explicit enum
 * status codes with no implicit state machine.
 */

#ifndef HG323DAC_DXS_TLV_CHECK_H
#define HG323DAC_DXS_TLV_CHECK_H

#ifdef __KERNEL__
#include <linux/stddef.h>
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

/* Structural container layout sizes (bytes). */
#define DXS_TLV_WRAP_OFFSET		8U
#define DXS_TLV_MAGIC_LEN		8U
#define DXS_TLV_VER_LEN			4U
#define DXS_TLV_HDR_LEN			8U
#define DXS_TLV_END_LEN			4U
#define DXS_TLV_MIN_HDR_LEN		(DXS_TLV_MAGIC_LEN + DXS_TLV_VER_LEN)
#define DXS_TLV_MIN_FRAME_LEN		(DXS_TLV_MIN_HDR_LEN + DXS_TLV_END_LEN)

/* Default and hard container/TLV validation ceilings. */
#define DXS_TLV_DEFAULT_MAX_FRAME	4096U
#define DXS_TLV_HARD_MAX_FRAME		65536U
#define DXS_TLV_DEFAULT_MAX_TLVS	64U
#define DXS_TLV_HARD_MAX_TLVS		256U
#define DXS_TLV_DEFAULT_MAX_TLV_LEN	2048U
#define DXS_TLV_HARD_MAX_TLV_LEN	65536U

/* End-marker framing constants (big-endian 0x55553333). */
#define DXS_TLV_END_TAG			0x5555U
#define DXS_TLV_END_W1			0x3333U
#define DXS_TLV_END_MARKER		0x55553333U

/* Structural TLV tag identifiers (no proprietary payloads). */
#define DXS_TLV_TAG_COEFF		0x1001U
#define DXS_TLV_TAG_VER			0x1002U
#define DXS_TLV_TAG_LINE_CFG		0x1003U
#define DXS_TLV_TAG_BASIC_CFG		0x1005U
#define DXS_TLV_TAG_DCDC_CFG		0x1007U
#define DXS_TLV_TAG_RING_CFG		0x1008U
#define DXS_TLV_TAG_EXT_CFG		0x1009U
#define DXS_TLV_TAG_COEFF_EXT		0x1020U

/* SPI bus-wedge / fault word sentinels and repeat thresholds. */
#define DXS_BUS_WORD_ZERO		0x0000U
#define DXS_BUS_WORD_WEDGED_F1		0xf1f1U
#define DXS_BUS_WORD_WEDGED_FF		0xffffU
#define DXS_BUS_U32_ZERO		0x00000000U
#define DXS_BUS_U32_WEDGED_F1		0xf1f1f1f1U
#define DXS_BUS_U32_WEDGED_FF		0xffffffffU
#define DXS_BUS_MIN_REPEAT_LIMIT	2U
#define DXS_BUS_DEFAULT_REPEAT_LIMIT	3U
#define DXS_BUS_MAX_REPEAT_LIMIT	16U

_Static_assert(DXS_TLV_HDR_LEN == 8U, "TLV header must be 8 bytes");
_Static_assert(DXS_TLV_MIN_HDR_LEN == 12U, "magic + version must be 12 bytes");
_Static_assert(DXS_TLV_MIN_FRAME_LEN == 16U, "minimal frame must be 16 bytes");
_Static_assert(DXS_TLV_END_MARKER ==
	       (((uint32_t)DXS_TLV_END_TAG << 16) | DXS_TLV_END_W1),
	       "end marker split mismatch");
_Static_assert(DXS_TLV_DEFAULT_MAX_FRAME <= DXS_TLV_HARD_MAX_FRAME,
	       "default frame cap within hard ceiling");
_Static_assert(DXS_TLV_DEFAULT_MAX_TLVS <= DXS_TLV_HARD_MAX_TLVS,
	       "default TLV count cap within hard ceiling");
_Static_assert(DXS_TLV_DEFAULT_MAX_TLV_LEN <= DXS_TLV_DEFAULT_MAX_FRAME,
	       "default TLV length cap within default frame cap");
_Static_assert(DXS_BUS_MIN_REPEAT_LIMIT >= 2U,
	       "repeat threshold must require at least 2 identical words");
_Static_assert(DXS_BUS_DEFAULT_REPEAT_LIMIT >= DXS_BUS_MIN_REPEAT_LIMIT &&
	       DXS_BUS_DEFAULT_REPEAT_LIMIT <= DXS_BUS_MAX_REPEAT_LIMIT,
	       "default repeat limit within valid bounds");

enum dxs_tlv_status {
	DXS_TLV_OK = 0,
	DXS_TLV_END = 1,
	DXS_TLV_ERR_INVAL = -22,
	DXS_TLV_ERR_UNDERFLOW = -34,
	DXS_TLV_ERR_TRUNCATED = -74,
	DXS_TLV_ERR_BAD_MAGIC = -75,
	DXS_TLV_ERR_BAD_VERSION = -76,
	DXS_TLV_ERR_NO_END_MARKER = -77,
	DXS_TLV_ERR_TRAILING_GARBAGE = -78,
	DXS_TLV_ERR_LEN_OVERFLOW = -79,
	DXS_TLV_ERR_FRAME_TOO_LARGE = -80,
	DXS_TLV_ERR_TLV_TOO_LARGE = -81,
	DXS_TLV_ERR_TOO_MANY_TLVS = -82,
};

enum dxs_bus_status {
	DXS_BUS_ST_OK = 0,
	DXS_BUS_ST_ZERO = 1,
	DXS_BUS_ST_WEDGED_F1 = 2,
	DXS_BUS_ST_WEDGED_FF = 3,
	DXS_BUS_ST_REPEATED_FAULT = 4,
	DXS_BUS_ST_ERR_INVAL = 5,
};

struct dxs_tlv_cfg {
	size_t max_frame_len;
	size_t max_tlv_len;
	uint32_t max_tlvs;
	uint32_t expected_version;
	bool allow_wrapped;
	bool check_version;
};

struct dxs_tlv_header {
	size_t magic_offset;
	size_t tlv_start_offset;
	uint32_t version;
	bool has_wrapper;
};

struct dxs_tlv_record {
	uint16_t tag;
	uint16_t w1;
	uint32_t len;
	size_t hdr_offset;
	size_t val_offset;
};

struct dxs_tlv_summary {
	struct dxs_tlv_header header;
	uint32_t tlv_count;
	size_t payload_bytes;
	size_t end_offset;
	size_t trailing_bytes;
	enum dxs_tlv_status status;
};

struct dxs_bus_cfg {
	uint8_t repeat_limit;
	bool flag_any_repeat;
};

struct dxs_bus_report {
	enum dxs_bus_status status;
	size_t fault_index;
	size_t f1_count;
	size_t ff_count;
	size_t zero_count;
	size_t max_repeat_run;
	uint16_t fault_word;
	uint16_t max_repeat_word;
};

/* Container configuration, header parsing, TLV iteration, stream check. */
void dxs_tlv_default_cfg(struct dxs_tlv_cfg *cfg);
bool dxs_tlv_cfg_valid(const struct dxs_tlv_cfg *cfg);
enum dxs_tlv_status dxs_tlv_parse_header(const uint8_t *buf, size_t len,
					 const struct dxs_tlv_cfg *cfg,
					 struct dxs_tlv_header *out);
enum dxs_tlv_status dxs_tlv_next(const uint8_t *buf, size_t len, size_t cursor,
				 const struct dxs_tlv_cfg *cfg,
				 struct dxs_tlv_record *rec_out,
				 size_t *next_cursor);
enum dxs_tlv_status dxs_tlv_validate_stream(const uint8_t *buf, size_t len,
					    const struct dxs_tlv_cfg *cfg,
					    struct dxs_tlv_summary *summary);
const char *dxs_tlv_status_name(enum dxs_tlv_status st);
const char *dxs_tlv_tag_name(uint16_t tag);

/* Stateless SPI bus-wedge and repeated fault-word classifiers. */
void dxs_bus_default_cfg(struct dxs_bus_cfg *cfg);
bool dxs_bus_cfg_valid(const struct dxs_bus_cfg *cfg);
bool dxs_bus_word_is_wedged(uint16_t word);
enum dxs_bus_status dxs_bus_classify_word(uint16_t word);
enum dxs_bus_status dxs_bus_classify_u32(uint32_t word);
enum dxs_bus_status dxs_bus_classify_readback(const uint16_t *words,
					      size_t count,
					      const struct dxs_bus_cfg *cfg,
					      struct dxs_bus_report *report);
const char *dxs_bus_status_name(enum dxs_bus_status st);

#endif /* HG323DAC_DXS_TLV_CHECK_H */
