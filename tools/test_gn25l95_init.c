// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit test for GN25L95 PW2 unlock & RAM-only calibration load logic.
 * Uses strictly synthetic buffers (no vendor calibration or firmware bytes)
 * and mocks SMBus byte transfers to verify safety invariants.
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;

#define BIT(n)			(1U << (n))
#define ARRAY_SIZE(a)		(sizeof(a) / sizeof((a)[0]))

#define GN25L95_A2		0x100
#define GN25L95_A2_PASSWORD	0x7b
#define GN25L95_A2_PAGE		0x7f

#define GN25L95_TBL2_SAFE_MODE		0xa0
#define GN25L95_TBL2_ER_CTRL		0xa5
#define GN25L95_TBL2_ER_CTRL_AUTO	BIT(0)
#define GN25L95_TBL2_APCSET		0xa8
#define GN25L95_TBL2_ACCESS_CTRL	0xc4
#define GN25L95_TBL2_PERSIST		0xc7
#define GN25L95_TBL2_PERSIST_OFF	(BIT(1) | BIT(0))
#define GN25L95_TBL2_PW2		0xcd
#define GN25L95_TBL2_END		0xf8

#define GN25L95_CAL_SIZE	0x400
#define GN25L95_BIN_A2_LO	0x100
#define GN25L95_BIN_TBL0	0x180
#define GN25L95_BIN_TBL2	0x200
#define GN25L95_BIN_LUT4	0x280
#define GN25L95_BIN_LUT5	0x300
#define GN25L95_BIN_LUT6	0x380
#define GN25L95_BIN_TBL2_C4	(GN25L95_BIN_TBL2 + (GN25L95_TBL2_ACCESS_CTRL - 0x80))
#define GN25L95_BIN_TBL2_C7	(GN25L95_BIN_TBL2 + (GN25L95_TBL2_PERSIST - 0x80))
#define GN25L95_BIN_TBL2_PW2	(GN25L95_BIN_TBL2 + (GN25L95_TBL2_PW2 - 0x80))

#define MAX_LOG			4096

struct write_rec {
	u8 page;
	u16 reg;
	u8 val;
};

struct mock_chip {
	u8 a0[0x100];
	u8 a2_lo[0x80];
	u8 tables[8][0x80];
	u8 page;
	u8 pw_latch[4];
	u8 req_pw2[4];
	bool require_pw2;
	bool allow_ff_or_zero_pw;
	bool allow_zero_pw_only;
	bool cold_boot_blank;
	bool force_c7_ff;
	bool force_b1_ff;
	bool force_a9_zero;
	bool force_b7_zero;
	u8 fail_t2_read;
	bool force_c7_post_clear;
	bool t2_locked_reads_ff;
	int fail_after_writes;
	int write_count;
	bool tx_disable_touched;
	bool a0_written;
	bool a2_6e_written;
	bool t0_hi_written;
	bool t2_hi_written;
	bool t2_c7_first_t2_write;
	bool saw_any_t2_data_write;
	bool saw_c4_clear_before_c7_ok;
	bool saw_c7_verified_write;
	struct write_rec log[MAX_LOG];
	size_t log_len;
	int warn_count;
	int info_count;
	char last_warn[256];
	char warns[8][256];
	size_t warn_stored;
};

struct gn25l95 {
	struct mock_chip *chip;
	bool has_pw2;
	u8 pw2[4];
};

struct gn25l95_t2_rb {
	u8 a0;
	u8 a5;
	u8 a8;
	u8 a9[4];
	u8 b1;
	u8 b7;
	u8 bb;
	u8 c0;
	u8 c7;
	u8 d1;
};

static const u8 gn25l95_default_pw[4] = { 0xff, 0xff, 0xff, 0xff };

static void mock_record_warn(struct gn25l95 *gn, const char *msg)
{
	struct mock_chip *c = gn->chip;

	c->warn_count++;
	(void)snprintf(c->last_warn, sizeof(c->last_warn), "%s", msg);
	if (c->warn_stored < ARRAY_SIZE(c->warns)) {
		(void)snprintf(c->warns[c->warn_stored],
			       sizeof(c->warns[c->warn_stored]), "%s", msg);
		c->warn_stored++;
	}
}

static bool mock_t2_unlocked(const struct mock_chip *c)
{
	static const u8 ff[4] = { 0xff, 0xff, 0xff, 0xff };
	static const u8 zero[4] = { 0x00, 0x00, 0x00, 0x00 };

	if (c->allow_zero_pw_only)
		return memcmp(c->pw_latch, zero, 4) == 0;
	if (c->cold_boot_blank)
		return memcmp(c->pw_latch, ff, 4) == 0 ||
		       memcmp(c->pw_latch, zero, 4) == 0;
	if (c->allow_ff_or_zero_pw)
		return memcmp(c->pw_latch, ff, 4) == 0 ||
		       memcmp(c->pw_latch, zero, 4) == 0 ||
		       memcmp(c->pw_latch, c->req_pw2, 4) == 0;
	if (!c->require_pw2)
		return true;
	return memcmp(c->pw_latch, c->req_pw2, 4) == 0;
}

static bool mock_read_t2_override(const struct mock_chip *c, u8 sub, u8 *val)
{
	if (c->t2_locked_reads_ff && !mock_t2_unlocked(c)) {
		*val = 0xff;
		return true;
	}
	if (sub == GN25L95_TBL2_PERSIST && c->force_c7_ff) {
		*val = 0xff;
		return true;
	}
	if (sub == GN25L95_TBL2_PERSIST && c->force_c7_post_clear &&
	    c->saw_any_t2_data_write) {
		*val = 0x00;
		return true;
	}
	return false;
}

static bool mock_read_t2_rb_override(const struct mock_chip *c, u8 sub, u8 *val)
{
	if (sub == 0xb1 && c->force_b1_ff) {
		*val = 0xff;
		return true;
	}
	if (sub >= 0xa9 && sub <= 0xac && c->force_a9_zero) {
		*val = 0x00;
		return true;
	}
	if (sub == 0xb7 && c->force_b7_zero) {
		*val = 0x00;
		return true;
	}
	return false;
}

static int mock_read_a2_lo(const struct mock_chip *c, u8 sub, u8 *val)
{
	if (sub >= GN25L95_A2_PASSWORD && sub < GN25L95_A2_PASSWORD + 4)
		*val = 0x00;
	else if (sub == GN25L95_A2_PAGE)
		*val = c->page;
	else
		*val = c->a2_lo[sub];
	return 0;
}

static int gn25l95_read(const struct gn25l95 *gn, u16 reg, u8 *val)
{
	const struct mock_chip *c = gn->chip;
	u8 sub = (u8)(reg & 0xff);

	if (reg < 0x100) {
		*val = c->a0[sub];
		return 0;
	}
	if (reg >= 0x200)
		return -EINVAL;
	if (sub < 0x80)
		return mock_read_a2_lo(c, sub, val);
	if (c->page == 2 && sub == c->fail_t2_read)
		return -EREMOTEIO;
	if (c->page == 2 && (mock_read_t2_override(c, sub, val) ||
			     mock_read_t2_rb_override(c, sub, val)))
		return 0;
	*val = c->tables[c->page & 0x07][sub - 0x80];
	return 0;
}

static void mock_log_write(struct mock_chip *c, u16 reg, u8 val)
{
	if (c->log_len < MAX_LOG) {
		c->log[c->log_len].page = c->page;
		c->log[c->log_len].reg = reg;
		c->log[c->log_len].val = val;
		c->log_len++;
	}
}

static void mock_track_t2_write(struct mock_chip *c, u8 sub, u8 val)
{
	bool persist_off = (val & GN25L95_TBL2_PERSIST_OFF) ==
			   GN25L95_TBL2_PERSIST_OFF;

	if (sub >= 0xf8)
		c->t2_hi_written = true;
	if (sub == GN25L95_TBL2_PERSIST && !c->saw_any_t2_data_write) {
		c->t2_c7_first_t2_write = true;
		if (persist_off)
			c->saw_c7_verified_write = true;
		return;
	}
	if (sub == GN25L95_TBL2_ACCESS_CTRL && val == 0x00 &&
	    !c->saw_c7_verified_write) {
		c->saw_c4_clear_before_c7_ok = true;
		return;
	}
	if (sub != GN25L95_TBL2_PERSIST)
		c->saw_any_t2_data_write = true;
}

static void mock_track_write(struct mock_chip *c, u8 sub, u8 val)
{
	if (sub == 0x6e)
		c->a2_6e_written = true;
	if (sub < 0x80)
		return;
	if (c->page == 0 && sub >= 0xf8)
		c->t0_hi_written = true;
	if (c->page == 2)
		mock_track_t2_write(c, sub, val);
}

static void mock_select_page(struct mock_chip *c, u8 page)
{
	const u8 *pw2 = &c->tables[2][GN25L95_TBL2_PW2 - 0x80];

	/* The initial default unlock must last through the table load. */
	if (page == 2 && !memcmp(pw2, c->req_pw2, sizeof(c->req_pw2)))
		c->cold_boot_blank = false;
	c->page = page;
}

static void mock_store_a2_byte(struct mock_chip *c, u8 sub, u8 val)
{
	if (sub < 0x80) {
		if (sub >= GN25L95_A2_PASSWORD && sub < GN25L95_A2_PASSWORD + 4)
			c->pw_latch[sub - GN25L95_A2_PASSWORD] = val;
		else if (sub == GN25L95_A2_PAGE)
			mock_select_page(c, val);
		else
			c->a2_lo[sub] = val;
		return;
	}
	if ((c->page == 2 || (c->page >= 4 && c->page <= 6)) &&
	    !mock_t2_unlocked(c))
		return;
	c->tables[c->page & 0x07][sub - 0x80] = val;
}

static int gn25l95_write(struct gn25l95 *gn, u16 reg, u8 val)
{
	struct mock_chip *c = gn->chip;
	u8 sub = (u8)(reg & 0xff);

	if (c->fail_after_writes >= 0 && c->write_count >= c->fail_after_writes)
		return -EIO;
	c->write_count++;
	mock_log_write(c, reg, val);

	if (reg < 0x100) {
		c->a0_written = true;
		c->a0[sub] = val;
		return 0;
	}
	if (reg >= 0x200)
		return -EINVAL;
	mock_track_write(c, sub, val);
	mock_store_a2_byte(c, sub, val);
	return 0;
}

static int gn25l95_write_changed(struct gn25l95 *gn, u16 reg, u8 val)
{
	u8 now = 0;
	int err;

	err = gn25l95_read(gn, reg, &now);
	if (err || now == val)
		return err;
	return gn25l95_write(gn, reg, val);
}

static int gn25l95_write_busy(struct gn25l95 *gn, u16 reg, u8 val)
{
	return gn25l95_write(gn, reg, val);
}

/* ---- Logic mirroring gn25l95.c exactly ---- */

static int gn25l95_write_pw(struct gn25l95 *gn, const u8 pw[4])
{
	unsigned int i;
	int err = 0;

	for (i = 0; i < 4 && !err; i++)
		err = gn25l95_write(gn, GN25L95_A2 + GN25L95_A2_PASSWORD + i,
				    pw[i]);
	return err;
}

static int gn25l95_t2_show(struct gn25l95 *gn)
{
	u8 eectl = 0;
	int err;

	err = gn->has_pw2 ? gn25l95_write_pw(gn, gn->pw2) : 0;
	if (!err)
		err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x02);
	if (!err)
		err = gn25l95_read(gn, GN25L95_A2 + GN25L95_TBL2_PERSIST, &eectl);
	if (!err && (eectl == 0xff ||
		     (eectl & GN25L95_TBL2_PERSIST_OFF) != GN25L95_TBL2_PERSIST_OFF))
		err = -EPERM;
	return err;
}

static int gn25l95_t2_unlock(struct gn25l95 *gn)
{
	const u8 *pw = gn->has_pw2 ? gn->pw2 : gn25l95_default_pw;
	int err = 0;
	unsigned int i;

	for (i = 0; i < 4 && !err; i++)
		err = gn25l95_write_busy(gn, GN25L95_A2 + GN25L95_A2_PASSWORD + i,
					 pw[i]);
	return err ? err : gn25l95_write_busy(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x02);
}

static const u8 gn25l95_zero_pw[4] = { 0x00, 0x00, 0x00, 0x00 };

static bool gn25l95_pw_is_uniform(const u8 pw[4], u8 val)
{
	return pw[0] == val && pw[1] == val && pw[2] == val && pw[3] == val;
}

static int gn25l95_try_pw(struct gn25l95 *gn, const u8 pw[4], u8 *c7)
{
	int err;

	err = gn25l95_write_pw(gn, pw);
	if (!err)
		err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x02);
	if (!err)
		err = gn25l95_read(gn, GN25L95_A2 + GN25L95_TBL2_PERSIST, c7);
	return err;
}

static int gn25l95_unlock_pw2(struct gn25l95 *gn, const u8 *buf,
			      bool *non_default)
{
	const u8 *pw2 = &buf[GN25L95_BIN_TBL2_PW2];
	bool all_zero = gn25l95_pw_is_uniform(pw2, 0x00);
	bool all_ff = gn25l95_pw_is_uniform(pw2, 0xff);
	u8 c7 = 0xff;
	int err;

	*non_default = !all_zero && !all_ff;
	err = gn25l95_try_pw(gn, gn25l95_default_pw, &c7);
	if (err)
		return err;
	if (c7 != 0xff)
		return 0;
	if (*non_default) {
		err = gn25l95_try_pw(gn, pw2, &c7);
		if (err)
			return err;
		if (c7 != 0xff)
			return 0;
	}
	err = gn25l95_try_pw(gn, gn25l95_zero_pw, &c7);
	if (err)
		return err;
	if (c7 != 0xff)
		return 0;
	mock_record_warn(gn, "T2 stayed locked after ff, pw2, and 00");
	return -EIO;
}

static int gn25l95_write_range(struct gn25l95 *gn, u8 page,
			       unsigned int start, unsigned int end,
			       const u8 *src)
{
	unsigned int reg;
	int err;

	err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, page);
	for (reg = start; reg < end && !err; reg++)
		err = gn25l95_write(gn, GN25L95_A2 + reg, src[reg - 0x80]);
	return err;
}

static int gn25l95_prepare_t2(struct gn25l95 *gn, const u8 *buf)
{
	u8 c7 = 0, b1 = 0xff;
	int err;

	err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x02);
	if (!err)
		err = gn25l95_write(gn, GN25L95_A2 + GN25L95_TBL2_PERSIST,
				    buf[GN25L95_BIN_TBL2_C7]);
	if (!err)
		err = gn25l95_read(gn, GN25L95_A2 + GN25L95_TBL2_PERSIST, &c7);
	if (err)
		return err;
	if (c7 == 0xff) {
		(void)gn25l95_read(gn, GN25L95_A2 + 0xb1, &b1);
		mock_record_warn(gn, "T2[0xc7] read back ff");
		return -EIO;
	}
	if ((c7 & GN25L95_TBL2_PERSIST_OFF) != GN25L95_TBL2_PERSIST_OFF) {
		mock_record_warn(gn, "T2[0xc7] read back without PERSIST_OFF");
		return -EPERM;
	}
	return gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_TBL2_ACCESS_CTRL,
				     0x00);
}

static int gn25l95_write_t2_body(struct gn25l95 *gn, const u8 *buf)
{
	unsigned int reg;
	int err;

	err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x02);
	for (reg = 0x80; reg < GN25L95_TBL2_END && !err; reg++) {
		if (reg == GN25L95_TBL2_PERSIST ||
		    reg == GN25L95_TBL2_ACCESS_CTRL)
			continue;
		err = gn25l95_write(gn, GN25L95_A2 + reg,
				    buf[GN25L95_BIN_TBL2 + (reg - 0x80)]);
	}
	return err;
}

static int gn25l95_load_tables(struct gn25l95 *gn, const u8 *buf)
{
	int err;

	err = gn25l95_write_range(gn, 0x00, 0x80, GN25L95_TBL2_END,
				  buf + GN25L95_BIN_TBL0);
	if (!err)
		err = gn25l95_write_t2_body(gn, buf);
	if (!err)
		err = gn25l95_write_range(gn, 0x04, 0x80, 0x100,
					  buf + GN25L95_BIN_LUT4);
	if (!err)
		err = gn25l95_write_range(gn, 0x05, 0x80, 0x100,
					  buf + GN25L95_BIN_LUT5);
	if (!err)
		err = gn25l95_write_range(gn, 0x06, 0x80, 0x100,
					  buf + GN25L95_BIN_LUT6);
	return err;
}

static int gn25l95_write_a2_safe(struct gn25l95 *gn, const u8 *buf)
{
	static const u8 pon_regs[] = { 0x6f, 0x72, 0x78, 0x79 };
	unsigned int i;
	int err = 0;

	for (i = 0; i <= 0x4f && !err; i++)
		err = gn25l95_write(gn, GN25L95_A2 + i,
				    buf[GN25L95_BIN_A2_LO + i]);
	for (i = 0; i < ARRAY_SIZE(pon_regs) && !err; i++)
		err = gn25l95_write(gn, GN25L95_A2 + pon_regs[i],
				    buf[GN25L95_BIN_A2_LO + pon_regs[i]]);
	return err;
}

static int gn25l95_enable_t1_alarms(struct gn25l95 *gn, const u8 *buf)
{
	u8 val = 0;
	int err;

	err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x01);
	if (!err)
		err = gn25l95_write(gn, GN25L95_A2 + 0xf8,
				    buf[GN25L95_BIN_TBL0 + 0x78]);
	if (!err)
		err = gn25l95_read(gn, GN25L95_A2 + 0xf9, &val);
	if (!err)
		err = gn25l95_write(gn, GN25L95_A2 + 0xf9, (u8)(val | 0xc0));
	if (!err)
		err = gn25l95_write(gn, GN25L95_A2 + 0xfc,
				    buf[GN25L95_BIN_TBL0 + 0x7c]);
	if (!err)
		err = gn25l95_read(gn, GN25L95_A2 + 0xfd, &val);
	if (!err)
		err = gn25l95_write(gn, GN25L95_A2 + 0xfd, (u8)(val | 0xc0));
	return err;
}

static int gn25l95_finish_t2(struct gn25l95 *gn, const u8 *buf, bool non_default)
{
	u8 val = 0, c7 = 0;
	int err;

	err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x02);
	if (!err && non_default) {
		err = gn25l95_read(gn, GN25L95_A2 + GN25L95_TBL2_PERSIST, &c7);
		if (!err && c7 == 0xff)
			err = gn25l95_try_pw(gn, &buf[GN25L95_BIN_TBL2_PW2], &c7);
	}
	if (!err)
		err = gn25l95_write(gn, GN25L95_A2 + GN25L95_TBL2_SAFE_MODE, 0x6a);
	if (!err)
		err = gn25l95_read(gn, GN25L95_A2 + 0xbb, &val);
	if (!err)
		err = gn25l95_write(gn, GN25L95_A2 + 0xbb, (u8)(val | BIT(0)));
	if (!err)
		err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_TBL2_ACCESS_CTRL,
					    buf[GN25L95_BIN_TBL2_C4]);
	return err;
}

static int gn25l95_read_t2_rb(const struct gn25l95 *gn, struct gn25l95_t2_rb *rb)
{
	static const u8 regs[] = {
		0xa0, 0xa5, 0xa8, 0xa9, 0xaa, 0xab, 0xac,
		0xb1, 0xb7, 0xbb, 0xc0, 0xc7, 0xd1,
	};
	static u8 vals[ARRAY_SIZE(regs)];
	unsigned int i;
	int err = 0;

	for (i = 0; i < ARRAY_SIZE(regs) && !err; i++)
		err = gn25l95_read(gn, GN25L95_A2 + regs[i], &vals[i]);
	if (err)
		return err;
	rb->a0 = vals[0];
	rb->a5 = vals[1];
	rb->a8 = vals[2];
	memcpy(rb->a9, &vals[3], sizeof(rb->a9));
	rb->b1 = vals[7];
	rb->b7 = vals[8];
	rb->bb = vals[9];
	rb->c0 = vals[10];
	rb->c7 = vals[11];
	rb->d1 = vals[12];
	return 0;
}

static int gn25l95_check_t2_rb(struct gn25l95 *gn, const u8 *buf,
			       const struct gn25l95_t2_rb *rb)
{
	const u8 *exp_a9 = &buf[GN25L95_BIN_TBL2 + (0xa9 - 0x80)];
	u8 exp_b7 = buf[GN25L95_BIN_TBL2 + (0xb7 - 0x80)];
	int ret = 0;

	if (rb->c7 == 0xff ||
	    (rb->c7 & GN25L95_TBL2_PERSIST_OFF) != GN25L95_TBL2_PERSIST_OFF) {
		mock_record_warn(gn, "T2[0xc7] missing PERSIST_OFF or ff");
		ret = -EIO;
	}
	if (rb->b1 == 0xff) {
		mock_record_warn(gn, "T2[0xb1] read back ff");
		ret = -EIO;
	}
	/* Live GN25L95 silicon reads T2[0xa9..0xac] back as 0x00 even when cal takes; warn only. */
	if (gn25l95_pw_is_uniform(rb->a9, 0x00) &&
	    !gn25l95_pw_is_uniform(exp_a9, 0x00))
		mock_record_warn(gn, "T2[0xa9..0xac] stayed 00 unexpectedly");
	if (!rb->b7 && exp_b7)
		mock_record_warn(gn, "T2[0xb7] stayed 00 unexpectedly");
	return ret;
}

static int gn25l95_apply_init_bin(struct gn25l95 *gn, const u8 *buf,
				  struct gn25l95_t2_rb *rb, bool *non_default)
{
	int err;

	err = gn25l95_unlock_pw2(gn, buf, non_default);
	if (!err)
		err = gn25l95_prepare_t2(gn, buf);
	if (!err)
		err = gn25l95_load_tables(gn, buf);
	if (!err)
		err = gn25l95_write_a2_safe(gn, buf);
	if (!err)
		err = gn25l95_enable_t1_alarms(gn, buf);
	if (!err)
		err = gn25l95_finish_t2(gn, buf, *non_default);
	if (!err)
		err = gn25l95_read_t2_rb(gn, rb);
	if (!err)
		err = gn25l95_check_t2_rb(gn, buf, rb);
	return err;
}

static struct mock_chip g_chip;
static struct gn25l95 g_gn;
static struct gn25l95_t2_rb g_rb;
static u8 g_buf[GN25L95_CAL_SIZE];

static int mock_init_from_bin(struct gn25l95 *gn, const u8 *buf, size_t len)
{
	bool non_default = false;
	u8 c7;
	int err;

	memset(&g_rb, 0, sizeof(g_rb));
	if (len != GN25L95_CAL_SIZE)
		return -EINVAL;
	c7 = buf[GN25L95_BIN_TBL2_C7];
	if (c7 == 0xff ||
	    (c7 & GN25L95_TBL2_PERSIST_OFF) != GN25L95_TBL2_PERSIST_OFF)
		return -EINVAL;

	err = gn25l95_apply_init_bin(gn, buf, &g_rb, &non_default);
	if (!err) {
		gn->has_pw2 = non_default;
		if (non_default)
			memcpy(gn->pw2, &buf[GN25L95_BIN_TBL2_PW2],
			       sizeof(gn->pw2));
	}
	return err;
}

/* ---- Test helpers ---- */

static void init_chip(struct mock_chip *c)
{
	memset(c, 0, sizeof(*c));
	c->fail_after_writes = -1;
	c->tables[0][0x7a] = 0x5a;
	c->tables[2][0x7a] = 0xa5;
	c->tables[2][GN25L95_TBL2_ACCESS_CTRL - 0x80] = 0x0c;
	c->tables[2][GN25L95_TBL2_PERSIST - 0x80] = 0x03;
}

static void build_synthetic_buf(u8 buf[GN25L95_CAL_SIZE], const u8 pw2[4])
{
	size_t i;

	for (i = 0; i < GN25L95_CAL_SIZE; i++)
		buf[i] = (u8)((i * 37U + 0x13U) & 0xfeU);
	buf[GN25L95_BIN_TBL2_C4] = 0x08;
	buf[GN25L95_BIN_TBL2_C7] = 0x03;
	buf[GN25L95_BIN_TBL2 + (0xa9 - 0x80)] = 0x11;
	buf[GN25L95_BIN_TBL2 + (0xaa - 0x80)] = 0x22;
	buf[GN25L95_BIN_TBL2 + (0xab - 0x80)] = 0x33;
	buf[GN25L95_BIN_TBL2 + (0xac - 0x80)] = 0x44;
	buf[GN25L95_BIN_TBL2 + (0xb1 - 0x80)] = 0x52;
	buf[GN25L95_BIN_TBL2 + (0xb7 - 0x80)] = 0x64;
	buf[GN25L95_BIN_TBL2 + (0xbb - 0x80)] = 0x40;
	memcpy(&buf[GN25L95_BIN_TBL2_PW2], pw2, 4);
}

static void test_reject_bad_len_and_persist(void)
{
	static const u8 pw2[4] = { 0x12, 0x34, 0x56, 0x78 };

	init_chip(&g_chip);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, pw2);

	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE - 1) == -EINVAL);
	assert(g_chip.write_count == 0);

	g_buf[GN25L95_BIN_TBL2_C7] = 0x00;
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EINVAL);
	assert(g_chip.write_count == 0);

	g_buf[GN25L95_BIN_TBL2_C7] = 0x01;
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EINVAL);
	assert(g_chip.write_count == 0);

	g_buf[GN25L95_BIN_TBL2_C7] = 0xff;
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EINVAL);
	assert(g_chip.write_count == 0);
}

static void assert_pw_order(const struct mock_chip *c, const u8 pw2[4])
{
	size_t i;

	/* First 4 writes: default ff; log[4]: page 2 select; log[5..8]: pw2. */
	assert(c->log_len >= 9);
	for (i = 0; i < 4; i++) {
		assert(c->log[i].reg == GN25L95_A2 + GN25L95_A2_PASSWORD + i);
		assert(c->log[i].val == 0xff);
	}
	assert(c->log[4].reg == GN25L95_A2 + GN25L95_A2_PAGE);
	assert(c->log[4].val == 0x02);
	for (i = 0; i < 4; i++) {
		assert(c->log[5 + i].reg == GN25L95_A2 + GN25L95_A2_PASSWORD + i);
		assert(c->log[5 + i].val == pw2[i]);
	}
}

static void test_non_default_pw2_happy_path(void)
{
	static const u8 pw2[4] = { 0x12, 0x34, 0x56, 0x78 };

	init_chip(&g_chip);
	g_chip.require_pw2 = true;
	g_chip.t2_locked_reads_ff = true;
	memcpy(g_chip.req_pw2, pw2, 4);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, pw2);

	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert_pw_order(&g_chip, pw2);
	assert(g_chip.t2_c7_first_t2_write);
	assert(g_chip.saw_c7_verified_write);
	assert(!g_chip.saw_c4_clear_before_c7_ok);
	assert(!g_chip.a0_written);
	assert(!g_chip.a2_6e_written);
	assert(!g_chip.tx_disable_touched);
	assert(!g_chip.t0_hi_written);
	assert(!g_chip.t2_hi_written);
	assert(g_chip.tables[0][0x7a] == 0x5a);
	assert(g_chip.tables[2][0x7a] == 0xa5);
	assert(g_chip.tables[2][GN25L95_TBL2_SAFE_MODE - 0x80] == 0x6a);
	assert((g_chip.tables[2][0xbb - 0x80] & BIT(0)) == BIT(0));
	assert(g_chip.tables[2][GN25L95_TBL2_ACCESS_CTRL - 0x80] == 0x08);
	assert(g_chip.tables[2][GN25L95_TBL2_PERSIST - 0x80] == 0x03);
	assert(g_gn.has_pw2);
	assert(memcmp(g_gn.pw2, pw2, 4) == 0);
	assert(g_chip.warn_count == 0);

	/* Subsequent t2_show / t2_unlock must re-apply stored PW2. */
	memset(g_chip.pw_latch, 0, sizeof(g_chip.pw_latch));
	g_chip.page = 0;
	assert(gn25l95_t2_show(&g_gn) == 0);
	assert(memcmp(g_chip.pw_latch, pw2, 4) == 0);

	memset(g_chip.pw_latch, 0, sizeof(g_chip.pw_latch));
	g_chip.page = 0;
	assert(gn25l95_t2_unlock(&g_gn) == 0);
	assert(memcmp(g_chip.pw_latch, pw2, 4) == 0);
	assert(g_chip.page == 2);
}

static void test_gr6011_default_and_zero_pw2(void)
{
	static const u8 ff_pw[4] = { 0xff, 0xff, 0xff, 0xff };
	static const u8 zero_pw[4] = { 0x00, 0x00, 0x00, 0x00 };

	init_chip(&g_chip);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, ff_pw);

	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert(!g_gn.has_pw2);
	assert(g_chip.info_count == 0);
	assert(g_chip.log[4].reg == GN25L95_A2 + GN25L95_A2_PAGE);
	assert(g_chip.log[4].val == 0x02);

	/* Zero-password GR6011 t2_show must not write A2[0x7b..0x7e]. */
	g_chip.log_len = 0;
	g_chip.page = 0;
	assert(gn25l95_t2_show(&g_gn) == 0);
	assert(g_chip.log_len == 1);
	assert(g_chip.log[0].reg == GN25L95_A2 + GN25L95_A2_PAGE);

	/* t2_unlock on GR6011 must still write ff ff ff ff. */
	memset(g_chip.pw_latch, 0, sizeof(g_chip.pw_latch));
	assert(gn25l95_t2_unlock(&g_gn) == 0);
	assert(memcmp(g_chip.pw_latch, ff_pw, 4) == 0);

	/* All-zero PW2 falls back cleanly to ff ff ff ff (unlocked by default ff). */
	init_chip(&g_chip);
	g_gn.chip = &g_chip;
	build_synthetic_buf(g_buf, zero_pw);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert(!g_gn.has_pw2);
	assert(memcmp(g_chip.pw_latch, ff_pw, 4) == 0);
}

static void test_coldboot_and_zero_pw_regressions(void)
{
	static const u8 pw2[4] = { 0x12, 0x34, 0x56, 0x78 };
	static const u8 ff_pw[4] = { 0xff, 0xff, 0xff, 0xff };
	static const u8 zero_pw[4] = { 0x00, 0x00, 0x00, 0x00 };

	/* (a) Cold-boot blank chip: ff unlocks, non-default pw2 would re-lock before T2 load. */
	init_chip(&g_chip);
	g_chip.require_pw2 = true;
	g_chip.cold_boot_blank = true;
	g_chip.t2_locked_reads_ff = true;
	memcpy(g_chip.req_pw2, pw2, 4);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, pw2);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert(g_chip.saw_c7_verified_write);
	assert(g_chip.saw_any_t2_data_write);
	assert(!g_chip.cold_boot_blank);
	assert(g_chip.warn_count == 0);
	assert(memcmp(g_chip.pw_latch, pw2, 4) == 0);
	assert(g_gn.has_pw2);
	assert(memcmp(g_gn.pw2, pw2, 4) == 0);
	assert(g_chip.log[4].reg == GN25L95_A2 + GN25L95_A2_PAGE);
	assert(g_chip.log[5].reg != GN25L95_A2 + GN25L95_A2_PASSWORD);

	/* (b) Warm-boot chip where only non-default pw2 unlocks. */
	init_chip(&g_chip);
	g_chip.require_pw2 = true;
	g_chip.t2_locked_reads_ff = true;
	memcpy(g_chip.req_pw2, pw2, 4);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, pw2);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert_pw_order(&g_chip, pw2);
	assert(g_gn.has_pw2);

	/* (c) Chip where only 0x00000000 unlocks. */
	init_chip(&g_chip);
	g_chip.require_pw2 = true;
	g_chip.allow_zero_pw_only = true;
	g_chip.t2_locked_reads_ff = true;
	memcpy(g_chip.req_pw2, zero_pw, 4);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, ff_pw);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert(memcmp(g_chip.pw_latch, zero_pw, 4) == 0);

	/* (d) Locked chip where ff, pw2, and 00 all fail -> -EIO with zero T2 writes. */
	init_chip(&g_chip);
	g_chip.require_pw2 = true;
	g_chip.force_c7_ff = true;
	g_chip.t2_locked_reads_ff = true;
	memcpy(g_chip.req_pw2, pw2, 4);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, pw2);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EIO);
	assert(!g_chip.saw_any_t2_data_write);
	assert(!g_chip.t2_c7_first_t2_write);
	assert(!g_gn.has_pw2);
}

static void test_calibration_readback(void)
{
	static const u8 pw2[4] = { 0x12, 0x34, 0x56, 0x78 };

	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	build_synthetic_buf(g_buf, pw2);

	/* Live GN25L95 silicon reads T2[0xa9..0xac] back as 0x00 even when cal takes; warn only. */
	init_chip(&g_chip);
	g_chip.force_a9_zero = true;
	assert(mock_init_from_bin(&g_gn, g_buf, sizeof(g_buf)) == 0);
	assert(g_gn.has_pw2);
	assert(strstr(g_chip.last_warn, "0xa9..0xac") != NULL);

	init_chip(&g_chip);
	g_chip.force_b7_zero = true;
	assert(mock_init_from_bin(&g_gn, g_buf, sizeof(g_buf)) == 0);
	assert(g_gn.has_pw2);
	assert(strstr(g_chip.last_warn, "0xb7") != NULL);

	init_chip(&g_chip);
	g_gn.has_pw2 = false;
	g_chip.fail_t2_read = 0xb7;
	assert(mock_init_from_bin(&g_gn, g_buf, sizeof(g_buf)) == -EREMOTEIO);
	assert(!g_gn.has_pw2);
	assert(!g_chip.a2_6e_written);
	assert(g_chip.tables[2][GN25L95_TBL2_ACCESS_CTRL - 0x80] ==
	       g_buf[GN25L95_BIN_TBL2_C4]);

	init_chip(&g_chip);
	memset(&g_buf[GN25L95_BIN_TBL2 + (0xa9 - 0x80)], 0, 4);
	g_buf[GN25L95_BIN_TBL2 + (0xb7 - 0x80)] = 0;
	assert(mock_init_from_bin(&g_gn, g_buf, sizeof(g_buf)) == 0);
	assert(g_chip.warn_count == 0);
	assert(g_gn.has_pw2);
}

static void test_locked_and_readback_warnings(void)
{
	static const u8 good_pw[4] = { 0x12, 0x34, 0x56, 0x78 };
	static const u8 bad_pw[4] = { 0xaa, 0xbb, 0xcc, 0xdd };

	/* Wrong PW2 -> locked reads return ff -> prepare_t2 fails -EIO. */
	init_chip(&g_chip);
	g_chip.require_pw2 = true;
	g_chip.t2_locked_reads_ff = true;
	memcpy(g_chip.req_pw2, good_pw, 4);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, bad_pw);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EIO);
	assert(!g_gn.has_pw2);
	assert(!g_chip.saw_any_t2_data_write);
	assert(!g_chip.saw_c4_clear_before_c7_ok);
	assert(g_chip.warn_count == 1);

	/* T2[0xb1] stuck at ff -> fails -EIO with warning. */
	init_chip(&g_chip);
	g_chip.force_b1_ff = true;
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, good_pw);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EIO);
	assert(!g_gn.has_pw2);
	assert(g_chip.warn_count == 1);
	assert(strstr(g_chip.last_warn, "0xb1") != NULL);

	/* Report both unexpected-zero warnings without failing init_from_bin. */
	init_chip(&g_chip);
	g_chip.force_a9_zero = true;
	g_chip.force_b7_zero = true;
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, good_pw);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert(g_gn.has_pw2);
	assert(g_chip.warn_count == 2);
	assert(strstr(g_chip.warns[0], "0xa9..0xac") != NULL);
	assert(strstr(g_chip.warns[1], "0xb7") != NULL);

	/* T2[0xc7] loses PERSIST_OFF at final readback -> fails -EIO. */
	init_chip(&g_chip);
	g_chip.force_c7_post_clear = true;
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, good_pw);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EIO);
	assert(!g_gn.has_pw2);
	assert(g_chip.warn_count >= 1);

	/* Midway I2C write failure leaves stored PW2 unset. */
	init_chip(&g_chip);
	g_chip.fail_after_writes = 20;
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, good_pw);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == -EIO);
	assert(!g_gn.has_pw2);

	/* t2_show rejects ff readback (locked table). */
	init_chip(&g_chip);
	g_chip.force_c7_ff = true;
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	assert(gn25l95_t2_show(&g_gn) == -EPERM);
}

static u16 mock_a2_rx_word_be(u8 msb, u8 lsb)
{
	/* Linux SMBus WORD_DATA returns wire byte 0 (MSB) in low byte. */
	u16 smbus_word = (u16)msb | ((u16)lsb << 8);

	return (u16)((smbus_word >> 8) | (smbus_word << 8));
}

static long mock_div_round_closest(long num, long den)
{
	return (num + den / 2) / den;
}

static void test_rx_ddm_audit(void)
{
	static const u8 pw[4] = { 0x12, 0x34, 0x56, 0x78 };
	unsigned int rx_off = 0x60 + 2 * 4;
	unsigned int i;

	/* A2[0x68..0x69] big-endian SFF-8472 word (0.1 uW) -> hwmon integer uW. */
	assert(rx_off == 0x68);
	assert(mock_a2_rx_word_be(0x00, 0x28) == 40);
	assert(mock_div_round_closest(40, 10) == 4);
	assert(mock_a2_rx_word_be(0x00, 0x2c) == 44);
	assert(mock_div_round_closest(44, 10) == 4);
	assert(mock_a2_rx_word_be(0x00, 0x2d) == 45);
	assert(mock_div_round_closest(45, 10) == 5);
	assert(mock_a2_rx_word_be(0x00, 0x36) == 54);
	assert(mock_div_round_closest(54, 10) == 5);
	assert(mock_a2_rx_word_be(0x00, 0x3f) == 63);
	assert(mock_div_round_closest(63, 10) == 6);

	/* init_from_bin copies A2[0x38..0x4b] and preserves T2[0xc0]/T2[0xd1]. */
	init_chip(&g_chip);
	g_gn.chip = &g_chip;
	g_gn.has_pw2 = false;
	memset(g_gn.pw2, 0, sizeof(g_gn.pw2));
	build_synthetic_buf(g_buf, pw);
	g_buf[GN25L95_BIN_TBL2 + (0xc0 - 0x80)] = 0x55;
	g_buf[GN25L95_BIN_TBL2 + (0xd1 - 0x80)] = 0x3a;
	for (i = 0x38; i <= 0x4b; i++)
		g_buf[GN25L95_BIN_A2_LO + i] = (u8)(0x80 + i);
	assert(mock_init_from_bin(&g_gn, g_buf, GN25L95_CAL_SIZE) == 0);
	assert(g_chip.tables[2][0xc0 - 0x80] == 0x55);
	assert(g_chip.tables[2][0xd1 - 0x80] == 0x3a);
	for (i = 0x38; i <= 0x4b; i++)
		assert(g_chip.a2_lo[i] == (u8)(0x80 + i));
	assert(!g_chip.a2_6e_written);
}

int main(void)
{
	test_reject_bad_len_and_persist();
	test_non_default_pw2_happy_path();
	test_gr6011_default_and_zero_pw2();
	test_coldboot_and_zero_pw_regressions();
	test_calibration_readback();
	test_locked_and_readback_warnings();
	test_rx_ddm_audit();
	puts("OK: all GN25L95 init_from_bin & PW2 tests passed");
	return 0;
}
