// SPDX-License-Identifier: GPL-2.0-only
/*
 * Freestanding pure-C11 DXS TLV container validator and SPI bus-wedge guard
 * for HG323DAC IC12 offline prep and future driver reuse.
 */

#include "dxs_tlv_check.h"

#define DXS_TLV_U32_MAX		0xffffffffU
#define DXS_TLV_SIZE_MAX	(~((size_t)0U))
#define DXS_TLV_W1_OFF		2U
#define DXS_TLV_LEN_OFF		4U
#define DXS_TLV_BYTE_MASK	0xffU
#define DXS_TLV_SHIFT_8		8U
#define DXS_TLV_SHIFT_16	16U
#define DXS_TLV_SHIFT_24	24U

struct dxs_tlv_status_entry {
	enum dxs_tlv_status code;
	const char *name;
};

struct dxs_tlv_tag_entry {
	uint16_t tag;
	const char *name;
};

static const uint8_t dxs_tlv_magic[DXS_TLV_MAGIC_LEN] = {
	'!', 'b', 'b', 'd', 'D', 'X', 'S', '!',
};

static const struct dxs_tlv_status_entry dxs_tlv_status_table[] = {
	{ DXS_TLV_OK, "OK" },
	{ DXS_TLV_END, "END" },
	{ DXS_TLV_ERR_INVAL, "ERR_INVAL" },
	{ DXS_TLV_ERR_UNDERFLOW, "ERR_UNDERFLOW" },
	{ DXS_TLV_ERR_TRUNCATED, "ERR_TRUNCATED" },
	{ DXS_TLV_ERR_BAD_MAGIC, "ERR_BAD_MAGIC" },
	{ DXS_TLV_ERR_BAD_VERSION, "ERR_BAD_VERSION" },
	{ DXS_TLV_ERR_NO_END_MARKER, "ERR_NO_END_MARKER" },
	{ DXS_TLV_ERR_TRAILING_GARBAGE, "ERR_TRAILING_GARBAGE" },
	{ DXS_TLV_ERR_LEN_OVERFLOW, "ERR_LEN_OVERFLOW" },
	{ DXS_TLV_ERR_FRAME_TOO_LARGE, "ERR_FRAME_TOO_LARGE" },
	{ DXS_TLV_ERR_TLV_TOO_LARGE, "ERR_TLV_TOO_LARGE" },
	{ DXS_TLV_ERR_TOO_MANY_TLVS, "ERR_TOO_MANY_TLVS" },
};

static const struct dxs_tlv_tag_entry dxs_tlv_tag_table[] = {
	{ DXS_TLV_TAG_COEFF, "COEFF" },
	{ DXS_TLV_TAG_COEFF_EXT, "COEFF_EXT" },
	{ DXS_TLV_TAG_VER, "VER" },
	{ DXS_TLV_TAG_LINE_CFG, "LINE_CFG" },
	{ DXS_TLV_TAG_BASIC_CFG, "BASIC_CFG" },
	{ DXS_TLV_TAG_DCDC_CFG, "DCDC_CFG" },
	{ DXS_TLV_TAG_RING_CFG, "RING_CFG" },
	{ DXS_TLV_TAG_EXT_CFG, "EXT_CFG" },
	{ DXS_TLV_END_TAG, "END_MARKER" },
};

static void dxs_zero_bytes(void *dst, size_t n)
{
	uint8_t *p = (uint8_t *)dst;
	size_t i;

	for (i = 0U; i < n; i++)
		p[i] = 0U;
}

static bool dxs_bytes_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
	size_t i;

	for (i = 0U; i < n; i++) {
		if (a[i] != b[i])
			return false;
	}
	return true;
}

static uint16_t dxs_be16(const uint8_t *p)
{
	uint16_t hi = (uint16_t)((uint16_t)p[0] << DXS_TLV_SHIFT_8);
	uint16_t lo = (uint16_t)(p[1] & DXS_TLV_BYTE_MASK);

	return (uint16_t)(hi | lo);
}

static uint32_t dxs_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << DXS_TLV_SHIFT_24) |
	       ((uint32_t)p[1] << DXS_TLV_SHIFT_16) |
	       ((uint32_t)p[2] << DXS_TLV_SHIFT_8) |
	       (uint32_t)p[3];
}

static const struct dxs_tlv_cfg dxs_tlv_default_cfg_ro = {
	.max_frame_len = DXS_TLV_DEFAULT_MAX_FRAME,
	.max_tlv_len = DXS_TLV_DEFAULT_MAX_TLV_LEN,
	.max_tlvs = DXS_TLV_DEFAULT_MAX_TLVS,
	.expected_version = 0U,
	.allow_wrapped = true,
	.check_version = false,
};

static const struct dxs_bus_cfg dxs_bus_default_cfg_ro = {
	.repeat_limit = DXS_BUS_DEFAULT_REPEAT_LIMIT,
	.flag_any_repeat = false,
};

void dxs_tlv_default_cfg(struct dxs_tlv_cfg *cfg)
{
	if (!cfg)
		return;
	*cfg = dxs_tlv_default_cfg_ro;
}

bool dxs_tlv_cfg_valid(const struct dxs_tlv_cfg *cfg)
{
	if (!cfg)
		return false;
	if (cfg->max_frame_len < DXS_TLV_MIN_FRAME_LEN ||
	    cfg->max_frame_len > DXS_TLV_HARD_MAX_FRAME)
		return false;
	if (cfg->max_tlvs == 0U || cfg->max_tlvs > DXS_TLV_HARD_MAX_TLVS)
		return false;
	if (cfg->max_tlv_len == 0U || cfg->max_tlv_len > cfg->max_frame_len ||
	    cfg->max_tlv_len > DXS_TLV_HARD_MAX_TLV_LEN)
		return false;
	return true;
}

static const struct dxs_tlv_cfg *dxs_tlv_pick_cfg(const struct dxs_tlv_cfg *in)
{
	if (!in)
		return &dxs_tlv_default_cfg_ro;
	return dxs_tlv_cfg_valid(in) ? in : NULL;
}

static enum dxs_tlv_status dxs_tlv_find_magic(const uint8_t *buf, size_t len,
					      bool allow_wrapped,
					      struct dxs_tlv_header *out)
{
	if (dxs_bytes_eq(buf, dxs_tlv_magic, DXS_TLV_MAGIC_LEN)) {
		out->magic_offset = 0U;
		out->has_wrapper = false;
		return DXS_TLV_OK;
	}
	if (!allow_wrapped || len < DXS_TLV_WRAP_OFFSET + DXS_TLV_MAGIC_LEN)
		return DXS_TLV_ERR_BAD_MAGIC;
	if (dxs_bytes_eq(buf + DXS_TLV_WRAP_OFFSET, dxs_tlv_magic,
			 DXS_TLV_MAGIC_LEN)) {
		out->magic_offset = DXS_TLV_WRAP_OFFSET;
		out->has_wrapper = true;
		return DXS_TLV_OK;
	}
	return DXS_TLV_ERR_BAD_MAGIC;
}

static enum dxs_tlv_status dxs_tlv_parse_header_eff(const uint8_t *buf,
						    size_t len,
						    const struct dxs_tlv_cfg *eff,
						    struct dxs_tlv_header *out)
{
	size_t ver_off;
	enum dxs_tlv_status st;

	if (len == 0U)
		return DXS_TLV_ERR_UNDERFLOW;
	if (len > eff->max_frame_len)
		return DXS_TLV_ERR_FRAME_TOO_LARGE;
	if (len < DXS_TLV_MAGIC_LEN)
		return DXS_TLV_ERR_TRUNCATED;
	st = dxs_tlv_find_magic(buf, len, eff->allow_wrapped, out);
	if (st != DXS_TLV_OK)
		return st;
	if (len - out->magic_offset < DXS_TLV_MIN_HDR_LEN)
		return DXS_TLV_ERR_TRUNCATED;
	ver_off = out->magic_offset + DXS_TLV_MAGIC_LEN;
	out->tlv_start_offset = ver_off + DXS_TLV_VER_LEN;
	out->version = dxs_be32(buf + ver_off);
	if (eff->check_version && out->version != eff->expected_version)
		return DXS_TLV_ERR_BAD_VERSION;
	return DXS_TLV_OK;
}

enum dxs_tlv_status dxs_tlv_parse_header(const uint8_t *buf, size_t len,
					 const struct dxs_tlv_cfg *cfg,
					 struct dxs_tlv_header *out)
{
	const struct dxs_tlv_cfg *eff;

	if (!buf || !out)
		return DXS_TLV_ERR_INVAL;
	dxs_zero_bytes(out, sizeof(*out));
	eff = dxs_tlv_pick_cfg(cfg);
	if (!eff)
		return DXS_TLV_ERR_INVAL;
	return dxs_tlv_parse_header_eff(buf, len, eff, out);
}

static bool dxs_tlv_is_end_marker(const uint8_t *p)
{
	return dxs_be32(p) == DXS_TLV_END_MARKER;
}

static enum dxs_tlv_status dxs_tlv_check_len(size_t val_off, size_t len,
					     uint32_t tlen, size_t max_tlv_len)
{
	size_t rem;

	if (tlen > DXS_TLV_U32_MAX - DXS_TLV_HDR_LEN)
		return DXS_TLV_ERR_LEN_OVERFLOW;
	if (val_off > (size_t)DXS_TLV_U32_MAX - (size_t)tlen)
		return DXS_TLV_ERR_LEN_OVERFLOW;
	if ((size_t)tlen > DXS_TLV_SIZE_MAX - val_off)
		return DXS_TLV_ERR_LEN_OVERFLOW;
	rem = len - val_off;
	if ((size_t)tlen > rem)
		return DXS_TLV_ERR_TRUNCATED;
	if ((size_t)tlen > max_tlv_len)
		return DXS_TLV_ERR_TLV_TOO_LARGE;
	return DXS_TLV_OK;
}

static enum dxs_tlv_status dxs_tlv_parse_at(const uint8_t *buf, size_t len,
					    size_t cursor,
					    size_t max_tlv_len,
					    struct dxs_tlv_record *rec_out,
					    size_t *next_cursor)
{
	size_t rem;
	size_t val_off;
	uint32_t tlen;
	enum dxs_tlv_status st;

	if (cursor > len)
		return DXS_TLV_ERR_UNDERFLOW;
	rem = len - cursor;
	if (rem == 0U)
		return DXS_TLV_ERR_NO_END_MARKER;
	if (rem < DXS_TLV_END_LEN)
		return DXS_TLV_ERR_TRUNCATED;
	if (dxs_tlv_is_end_marker(buf + cursor)) {
		rec_out->hdr_offset = cursor;
		rec_out->val_offset = cursor + DXS_TLV_END_LEN;
		*next_cursor = cursor + DXS_TLV_END_LEN;
		return DXS_TLV_END;
	}
	if (rem < DXS_TLV_HDR_LEN)
		return DXS_TLV_ERR_TRUNCATED;
	tlen = dxs_be32(buf + cursor + DXS_TLV_LEN_OFF);
	val_off = cursor + DXS_TLV_HDR_LEN;
	st = dxs_tlv_check_len(val_off, len, tlen, max_tlv_len);
	if (st != DXS_TLV_OK)
		return st;
	rec_out->tag = dxs_be16(buf + cursor);
	rec_out->w1 = dxs_be16(buf + cursor + DXS_TLV_W1_OFF);
	rec_out->len = tlen;
	rec_out->hdr_offset = cursor;
	rec_out->val_offset = val_off;
	*next_cursor = val_off + (size_t)tlen;
	return DXS_TLV_OK;
}

enum dxs_tlv_status dxs_tlv_next(const uint8_t *buf, size_t len, size_t cursor,
				 const struct dxs_tlv_cfg *cfg,
				 struct dxs_tlv_record *rec_out,
				 size_t *next_cursor)
{
	const struct dxs_tlv_cfg *eff;

	if (!buf || !rec_out || !next_cursor)
		return DXS_TLV_ERR_INVAL;
	dxs_zero_bytes(rec_out, sizeof(*rec_out));
	eff = dxs_tlv_pick_cfg(cfg);
	if (!eff)
		return DXS_TLV_ERR_INVAL;
	return dxs_tlv_parse_at(buf, len, cursor, eff->max_tlv_len,
				rec_out, next_cursor);
}

static enum dxs_tlv_status dxs_tlv_walk_stream(const uint8_t *buf, size_t len,
					       const struct dxs_tlv_cfg *eff,
					       struct dxs_tlv_summary *summary)
{
	size_t cursor = summary->header.tlv_start_offset;

	for (;;) {
		size_t rem;
		size_t val_off;
		uint32_t tlen;
		enum dxs_tlv_status st;

		if (cursor > len)
			return DXS_TLV_ERR_UNDERFLOW;
		rem = len - cursor;
		if (rem == 0U)
			return DXS_TLV_ERR_NO_END_MARKER;
		if (rem < DXS_TLV_END_LEN)
			return DXS_TLV_ERR_TRUNCATED;
		if (dxs_tlv_is_end_marker(buf + cursor)) {
			summary->end_offset = cursor + DXS_TLV_END_LEN;
			summary->trailing_bytes = len - summary->end_offset;
			return (summary->trailing_bytes == 0U) ?
			       DXS_TLV_OK : DXS_TLV_ERR_TRAILING_GARBAGE;
		}
		if (rem < DXS_TLV_HDR_LEN)
			return DXS_TLV_ERR_TRUNCATED;
		tlen = dxs_be32(buf + cursor + DXS_TLV_LEN_OFF);
		val_off = cursor + DXS_TLV_HDR_LEN;
		st = dxs_tlv_check_len(val_off, len, tlen, eff->max_tlv_len);
		if (st != DXS_TLV_OK)
			return st;
		if (summary->tlv_count >= eff->max_tlvs)
			return DXS_TLV_ERR_TOO_MANY_TLVS;
		summary->tlv_count++;
		summary->payload_bytes += (size_t)tlen;
		cursor = val_off + (size_t)tlen;
	}
}

enum dxs_tlv_status dxs_tlv_validate_stream(const uint8_t *buf, size_t len,
					    const struct dxs_tlv_cfg *cfg,
					    struct dxs_tlv_summary *summary)
{
	const struct dxs_tlv_cfg *eff;
	enum dxs_tlv_status st;

	if (!buf || !summary)
		return DXS_TLV_ERR_INVAL;
	dxs_zero_bytes(summary, sizeof(*summary));
	eff = dxs_tlv_pick_cfg(cfg);
	if (!eff) {
		summary->status = DXS_TLV_ERR_INVAL;
		return DXS_TLV_ERR_INVAL;
	}
	st = dxs_tlv_parse_header_eff(buf, len, eff, &summary->header);
	if (st != DXS_TLV_OK) {
		summary->status = st;
		return st;
	}
	st = dxs_tlv_walk_stream(buf, len, eff, summary);
	summary->status = st;
	return st;
}

const char *dxs_tlv_status_name(enum dxs_tlv_status st)
{
	size_t i;
	size_t count = sizeof(dxs_tlv_status_table) /
		       sizeof(dxs_tlv_status_table[0]);

	for (i = 0U; i < count; i++) {
		if (dxs_tlv_status_table[i].code == st)
			return dxs_tlv_status_table[i].name;
	}
	return "UNKNOWN";
}

const char *dxs_tlv_tag_name(uint16_t tag)
{
	size_t i;
	size_t count = sizeof(dxs_tlv_tag_table) /
		       sizeof(dxs_tlv_tag_table[0]);

	for (i = 0U; i < count; i++) {
		if (dxs_tlv_tag_table[i].tag == tag)
			return dxs_tlv_tag_table[i].name;
	}
	return "UNKNOWN_TAG";
}

/* ---- Stateless SPI bus-wedge and repeated fault-word classifiers ---- */

void dxs_bus_default_cfg(struct dxs_bus_cfg *cfg)
{
	if (!cfg)
		return;
	*cfg = dxs_bus_default_cfg_ro;
}

bool dxs_bus_cfg_valid(const struct dxs_bus_cfg *cfg)
{
	if (!cfg)
		return false;
	return cfg->repeat_limit >= DXS_BUS_MIN_REPEAT_LIMIT &&
	       cfg->repeat_limit <= DXS_BUS_MAX_REPEAT_LIMIT;
}

static const struct dxs_bus_cfg *dxs_bus_pick_cfg(const struct dxs_bus_cfg *in)
{
	if (!in)
		return &dxs_bus_default_cfg_ro;
	return dxs_bus_cfg_valid(in) ? in : NULL;
}

bool dxs_bus_word_is_wedged(uint16_t word)
{
	return word == DXS_BUS_WORD_WEDGED_F1 ||
	       word == DXS_BUS_WORD_WEDGED_FF;
}

enum dxs_bus_status dxs_bus_classify_word(uint16_t word)
{
	if (word == DXS_BUS_WORD_WEDGED_F1)
		return DXS_BUS_ST_WEDGED_F1;
	if (word == DXS_BUS_WORD_WEDGED_FF)
		return DXS_BUS_ST_WEDGED_FF;
	if (word == DXS_BUS_WORD_ZERO)
		return DXS_BUS_ST_ZERO;
	return DXS_BUS_ST_OK;
}

enum dxs_bus_status dxs_bus_classify_u32(uint32_t word)
{
	if (word == DXS_BUS_U32_WEDGED_F1)
		return DXS_BUS_ST_WEDGED_F1;
	if (word == DXS_BUS_U32_WEDGED_FF)
		return DXS_BUS_ST_WEDGED_FF;
	if (word == DXS_BUS_U32_ZERO)
		return DXS_BUS_ST_ZERO;
	return DXS_BUS_ST_OK;
}

static bool dxs_bus_is_repeat_cand(uint16_t word, bool flag_any)
{
	if (flag_any)
		return true;
	return dxs_bus_classify_word(word) != DXS_BUS_ST_OK;
}

static enum dxs_bus_status dxs_bus_scan_wedges(const uint16_t *words,
					       size_t count,
					       struct dxs_bus_report *rep)
{
	enum dxs_bus_status wedge = DXS_BUS_ST_OK;
	size_t i;

	for (i = 0U; i < count; i++) {
		enum dxs_bus_status ws = dxs_bus_classify_word(words[i]);

		if (ws == DXS_BUS_ST_WEDGED_F1) {
			rep->f1_count++;
		} else if (ws == DXS_BUS_ST_WEDGED_FF) {
			rep->ff_count++;
		} else {
			if (ws == DXS_BUS_ST_ZERO)
				rep->zero_count++;
			continue;
		}
		if (wedge == DXS_BUS_ST_OK) {
			wedge = ws;
			rep->fault_index = i;
			rep->fault_word = words[i];
		}
	}
	return wedge;
}

static size_t dxs_bus_find_repeat(const uint16_t *words, size_t count,
				  const struct dxs_bus_cfg *eff,
				  struct dxs_bus_report *rep)
{
	size_t rep_idx = count;
	size_t cur_run = 0U;
	uint16_t prev_word = 0U;
	bool has_prev = false;
	size_t i;

	for (i = 0U; i < count; i++) {
		uint16_t w = words[i];

		cur_run = (has_prev && prev_word == w) ? (cur_run + 1U) : 1U;
		prev_word = w;
		has_prev = true;
		if (!dxs_bus_is_repeat_cand(w, eff->flag_any_repeat))
			continue;
		if (cur_run > rep->max_repeat_run) {
			rep->max_repeat_run = cur_run;
			rep->max_repeat_word = w;
		}
		if (rep_idx == count && cur_run >= (size_t)eff->repeat_limit)
			rep_idx = i;
	}
	return rep_idx;
}

enum dxs_bus_status dxs_bus_classify_readback(const uint16_t *words,
					      size_t count,
					      const struct dxs_bus_cfg *cfg,
					      struct dxs_bus_report *report)
{
	const struct dxs_bus_cfg *eff;
	enum dxs_bus_status wedge_st;
	size_t rep_idx;

	if (!report || (!words && count > 0U))
		return DXS_BUS_ST_ERR_INVAL;
	dxs_zero_bytes(report, sizeof(*report));
	eff = dxs_bus_pick_cfg(cfg);
	if (!eff) {
		report->status = DXS_BUS_ST_ERR_INVAL;
		return DXS_BUS_ST_ERR_INVAL;
	}
	wedge_st = dxs_bus_scan_wedges(words, count, report);
	rep_idx = dxs_bus_find_repeat(words, count, eff, report);
	if (rep_idx < count && dxs_bus_word_is_wedged(words[rep_idx])) {
		report->fault_index = rep_idx;
		report->fault_word = words[rep_idx];
		report->status = DXS_BUS_ST_REPEATED_FAULT;
	} else if (wedge_st != DXS_BUS_ST_OK) {
		report->status = wedge_st;
	} else if (rep_idx < count) {
		report->fault_index = rep_idx;
		report->fault_word = words[rep_idx];
		report->status = DXS_BUS_ST_REPEATED_FAULT;
	} else {
		report->status = DXS_BUS_ST_OK;
	}
	return report->status;
}

const char *dxs_bus_status_name(enum dxs_bus_status st)
{
	static const char *const names[] = {
		"OK", "ZERO", "WEDGED_F1", "WEDGED_FF",
		"REPEATED_FAULT", "ERR_INVAL",
	};
	size_t count = sizeof(names) / sizeof(names[0]);

	if ((unsigned int)st >= (unsigned int)count)
		return "INVALID";
	return names[st];
}
