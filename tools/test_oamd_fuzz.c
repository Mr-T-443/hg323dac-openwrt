/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host-only adversarial fuzz and state-machine torture harness for oamd.
 * Exercises pdu.c, disc.c, link.c, status.c, cfg.c, and oui/{ctc,tk,kt,pmc,
 * dasan,gcom,cortina,util}.c under ASan/UBSan with deterministic xorshift64*.
 */
#include "cfg.h"
#include "disc.h"
#include "link.h"
#include "oam.h"
#include "oui/cortina.h"
#include "oui/ctc.h"
#include "oui/dasan.h"
#include "oui/gcom.h"
#include "oui/kt.h"
#include "oui/pmc.h"
#include "oui/tk.h"
#include "status.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CANARY_BYTE		0xa5u
#define CANARY_LEN		32u
#define DEFAULT_SEED		0x9e3779b97f4a7c15ULL
#define DEFAULT_PDU_ITERS	60000u
#define DEFAULT_CTC_ITERS	60000u
#define DEFAULT_FSM_ITERS	60000u
#define DEFAULT_WRAP_ITERS	40000u
#define DEFAULT_STAT_ITERS	40000u

static uint64_t g_rng = DEFAULT_SEED;

static uint64_t rng_u64(void)
{
	uint64_t x = g_rng;

	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	g_rng = x;
	return x * 2685821657736338717ULL;
}

static uint32_t rng_u32(void)
{
	return (uint32_t)(rng_u64() >> 32);
}

static uint32_t rng_range(uint32_t n)
{
	return n ? (rng_u32() % n) : 0u;
}

static void fill_rand(uint8_t *buf, uint32_t len)
{
	uint32_t i;

	for (i = 0; i < len; i++)
		buf[i] = (uint8_t)(rng_u32() & 0xffu);
}

static void set_canary(uint8_t *buf, uint32_t off)
{
	memset(buf + off, CANARY_BYTE, CANARY_LEN);
}

static void check_canary(const uint8_t *buf, uint32_t off, const char *ctx)
{
	uint32_t i;

	for (i = 0; i < CANARY_LEN; i++) {
		if (buf[off + i] != CANARY_BYTE) {
			fprintf(stderr, "FAIL: canary clobbered in %s at +%u\n", ctx, i);
			abort();
		}
	}
}

static void write_oam_hdr(uint8_t *f, uint16_t flags, uint8_t code)
{
	static const uint8_t sa[6] = { 0x02, 0x10, 0x20, 0x30, 0x40, 0x50 };

	(void)oam_put_hdr(f, sa, flags, code);
}

static void flip_some_bits(uint8_t *buf, uint32_t len)
{
	uint32_t flips = 1u + rng_range(6u);
	uint32_t i;

	if (!len)
		return;
	for (i = 0; i < flips; i++)
		buf[rng_range(len)] ^= (uint8_t)(1u << rng_range(8u));
}

static uint32_t pick_pdu_len(void)
{
	static const uint32_t edge[] = { 0, 1, 17, 18, 19, 59, 60, 128, 1513, 1514, 1515, 2048 };
	uint32_t pick = rng_range(4u);

	if (pick == 0u)
		return edge[rng_range((uint32_t)(sizeof(edge) / sizeof(edge[0])))];
	if (pick == 1u)
		return rng_range(64u);
	if (pick == 2u)
		return rng_range(320u);
	return rng_range(2049u);
}

static void build_adv_tlv_payload(uint8_t *data, uint32_t len)
{
	uint32_t pos = 0;

	while (pos < len) {
		uint32_t r = rng_range(5u);

		if (r == 0u) {
			data[pos++] = OAM_TLV_END;
			continue;
		}
		if (len - pos < 2u) {
			data[pos++] = OAM_TLV_LOCAL;
			continue;
		}
		data[pos] = (r == 1u) ? OAM_TLV_LOCAL : ((r == 2u) ? OAM_TLV_REMOTE : OAM_TLV_ORG);
		data[pos + 1u] = (r == 3u) ? (uint8_t)rng_range(4u) :
				 (uint8_t)((r == 4u) ? 16u : rng_range(256u));
		pos += 2u;
	}
}

static void fuzz_tlv_walk(const struct oam_pdu *p)
{
	uint32_t off = 0, prev = 0, blen = 0, steps = 0;
	const uint8_t *body = NULL;
	uint8_t type = 0;
	int rc;

	while ((rc = oam_tlv_next(p->data, p->len, &off, &type, &body, &blen)) == 1) {
		assert(off > prev && off <= p->len);
		assert(body >= p->data && body + blen <= p->data + p->len);
		if (type == OAM_TLV_LOCAL && blen == OAM_INFO_TLV_LEN - 2u) {
			struct oam_info info;

			oam_get_info(body - 2, &info);
		}
		prev = off;
		steps++;
		assert(steps <= p->len);
	}
	assert(rc == 0 || rc == -1);
}

static void fuzz_pad_and_info(uint8_t *padbuf, const struct oam_info *local)
{
	uint32_t plen = rng_range(80u), pmax = rng_range(128u);

	if (plen > pmax)
		plen = pmax;
	fill_rand(padbuf, pmax);
	set_canary(padbuf, pmax);
	assert(oam_pad(padbuf, plen, pmax) <= pmax);
	if (pmax >= OAM_INFO_TLV_LEN)
		oam_put_info(padbuf, OAM_TLV_LOCAL, local);
	check_canary(padbuf, pmax, "oam_pad");
}

static void fuzz_one_pdu(uint8_t *buf)
{
	uint32_t len = pick_pdu_len();
	struct oam_pdu p;

	fill_rand(buf, len);
	if (len >= OAM_HDR_LEN && rng_range(2u) == 0u) {
		write_oam_hdr(buf, (uint16_t)rng_u32(), (uint8_t)rng_u32());
		if (rng_range(2u) == 0u)
			build_adv_tlv_payload(buf + OAM_HDR_LEN, len - OAM_HDR_LEN);
		if (rng_range(4u) == 0u)
			flip_some_bits(buf, len);
	}
	set_canary(buf, len);
	if (oam_parse(buf, len, &p) == 0) {
		assert(p.sa >= buf && p.sa + 6u <= buf + len);
		assert(p.data >= buf && p.data + p.len == buf + len);
		fuzz_tlv_walk(&p);
	}
	check_canary(buf, len, "oam_parse");
}

static void run_pdu_fuzz(uint32_t iters)
{
	uint8_t buf[2048 + CANARY_LEN];
	uint8_t padbuf[128 + CANARY_LEN];
	struct oam_info local = { .revision = 1, .pdu_size = 1518, .version = 1 };
	uint32_t i;

	for (i = 0; i < iters; i++) {
		fuzz_one_pdu(buf);
		if (i < 5000u)
			fuzz_pad_and_info(padbuf, &local);
	}
}

struct fuzz_env {
	uint32_t fail_mask;
	uint32_t notes;
	uint32_t no_prov_notes;
	uint32_t agrees;
	uint32_t reboots;
	uint32_t hw_up_calls;
	uint32_t hw_up_ok;
	uint32_t hw_down_calls;
	uint32_t reg_calls;
	int force_up_fail;
};

static int f_maybe_fail(struct fuzz_env *e, uint32_t bit)
{
	if (e->fail_mask & (1u << bit))
		return -1;
	return 0;
}

static int f_fec_get(void *ctx, unsigned idx)
{
	(void)idx;
	return f_maybe_fail(ctx, 0) ? -1 : (int)rng_range(2u);
}

static int f_fec_set(void *ctx, unsigned idx, int on)
{
	(void)idx;
	(void)on;
	return f_maybe_fail(ctx, 1);
}

static int f_churn(void *ctx, unsigned idx, unsigned ki, const uint8_t key[3])
{
	(void)idx;
	(void)ki;
	(void)key;
	return f_maybe_fail(ctx, 2);
}

static int f_tx_power(void *ctx, uint32_t seconds)
{
	(void)seconds;
	return f_maybe_fail(ctx, 3);
}

static int f_optics(void *ctx, uint8_t out[10])
{
	if (f_maybe_fail(ctx, 4))
		return -1;
	fill_rand(out, 10u);
	return 0;
}

static int f_uni_link(void *ctx)
{
	return f_maybe_fail(ctx, 5) ? -1 : (int)rng_range(2u);
}

static uint32_t f_rand(void *ctx)
{
	(void)ctx;
	return rng_u32();
}

static void f_reboot(void *ctx)
{
	struct fuzz_env *e = ctx;

	e->reboots++;
}

static void f_note(void *ctx, const char *what)
{
	struct fuzz_env *e = ctx;

	e->notes++;
	if (strstr(what, "without re-provisioning"))
		e->no_prov_notes++;
	if (strstr(what, "CTC version agreed"))
		e->agrees++;
}

static void ctc_fill_info_tlv(uint8_t *buf, uint32_t *len)
{
	static const uint8_t vers[6] = { 0x01, 0x13, 0x20, 0x21, 0x30, 0x99 };
	uint32_t mode = rng_range(5u);

	buf[0] = 0x11;
	buf[1] = 0x11;
	buf[2] = 0x11;
	buf[3] = (mode == 4u) ? (uint8_t)rng_range(4u) : 1u;
	buf[4] = vers[rng_range(6u)];
	if (mode == 0u || mode == 1u) {
		buf[5] = 0x11;
		buf[6] = 0x11;
		buf[7] = 0x11;
		buf[8] = vers[rng_range(6u)];
		*len = 9u;
	} else if (mode == 2u) {
		*len = 5u;
	} else {
		*len = rng_range(40u);
		if (*len >= 5u)
			fill_rand(buf + 5u, *len - 5u);
	}
}

static void ctc_fill_set_or_get(uint8_t *buf, uint32_t *len, uint8_t op)
{
	static const uint8_t branches[5] = { 0x07, 0x09, 0xc7, 0xc9, 0x36 };
	static const uint16_t leaves[9] = {
		0x0001, 0x0006, 0x0013, 0x0021, 0x0031, 0x0041, 0x0081, 0x00a1, 0x013a
	};
	uint32_t pos = 4u, cap = 4u + rng_range(380u);

	buf[0] = 0x11;
	buf[1] = 0x11;
	buf[2] = 0x11;
	buf[3] = op;
	while (pos + 4u < cap) {
		uint8_t br = branches[rng_range(5u)];
		uint16_t lf = leaves[rng_range(9u)];

		buf[pos++] = br;
		oam_put16(buf + pos, lf);
		pos += 2u;
		if (br == 0x36u) {
			buf[pos++] = 1u;
			buf[pos++] = (uint8_t)rng_range(4u);
		} else if (op == CTC_OP_SET_REQ) {
			uint32_t w = (rng_range(4u) == 0u) ? 0u : rng_range(32u);
			uint32_t actual = (w == 0u) ? (cap - pos - 1u) : w;

			if (actual > 128u)
				actual = 128u;
			if (pos + 1u + actual > cap)
				break;
			buf[pos++] = (uint8_t)w;
			fill_rand(buf + pos, actual);
			pos += actual;
		}
	}
	*len = pos;
}

static void ctc_fill_pdu(uint8_t *buf, uint32_t *len)
{
	static const uint8_t ops[9] = {
		CTC_OP_GET_REQ, CTC_OP_SET_REQ, CTC_OP_AUTH, CTC_OP_SWDL,
		CTC_OP_CHURNING, CTC_OP_DBA, CTC_OP_EVENT, CTC_OP_GET_RESP, 0x55
	};
	uint32_t pick = rng_range(4u);

	if (pick == 0u) {
		*len = rng_range(1600u);
		fill_rand(buf, *len);
		return;
	}
	if (pick == 1u) {
		ctc_fill_set_or_get(buf, len, ops[rng_range(2u)]);
		return;
	}
	*len = 4u + rng_range(256u);
	fill_rand(buf, *len);
	buf[0] = 0x11;
	buf[1] = 0x11;
	buf[2] = 0x11;
	buf[3] = ops[rng_range(9u)];
}

static void assert_ctc_restart_round(struct ctc *c, const uint8_t *list_tlv,
				     uint32_t list_len, const uint8_t *pick_tlv,
				     uint32_t pick_len, uint8_t *out, uint32_t out_sz)
{
	uint32_t n;

	n = ctc_info(NULL, c, list_tlv, list_len, out, out_sz);
	assert(n == 27u && c->disc_state == 2u && c->version == 0u);
	assert(c->auth == CTC_AUTH_NONE && c->sets_unauthed == 0u && c->auth_implicit == 0u);
	n = ctc_info(NULL, c, pick_tlv, pick_len, out, out_sz);
	assert(n == 7u && c->disc_state == 3u && c->version == 0x30u);
}

static void run_ctc_restart_burst_test(void)
{
	static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };
	static const uint8_t list_tlv[9] = { 0x11, 0x11, 0x11, 1, 0x30, 0x11, 0x11, 0x11, 0x30 };
	static const uint8_t pick_tlv[5] = { 0x11, 0x11, 0x11, 1, 0x30 };
	struct ctc_cfg cc = {
		.oui = { 0x11, 0x11, 0x11 }, .vendor_id = "TEST", .model = "MODL",
		.hw_ver = "HW", .sw_ver = "SW", .ext_model = "EXT", .fw_ver = "FW",
	};
	struct fuzz_env env = { .fail_mask = 0 };
	struct ctc_env eops = { .ctx = &env, .note = f_note, .random = f_rand };
	struct ctc c;
	uint8_t out[64];
	uint32_t k, n;

	ctc_init(&c, 0, mac, &cc, &eops);
	n = ctc_info(NULL, &c, list_tlv, sizeof(list_tlv), out, sizeof(out));
	assert(n == 27u && c.disc_state == 2u);
	n = ctc_info(NULL, &c, pick_tlv, sizeof(pick_tlv), out, sizeof(out));
	assert(n == 7u && c.disc_state == 3u && c.disc_agrees == 1u);
	c.sets_unauthed = 3u;
	c.auth = CTC_AUTH_OK;
	c.auth_implicit = 1u;
	for (k = 0; k < 16u; k++)
		assert_ctc_restart_round(&c, list_tlv, sizeof(list_tlv),
					 pick_tlv, sizeof(pick_tlv), out, sizeof(out));
	assert(c.agrees_no_prov == 16u && env.no_prov_notes == 5u);
}

static void run_ctc_fuzz(uint32_t iters)
{
	static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
	struct ctc_cfg cc = {
		.oui = { 0x11, 0x11, 0x11 }, .vendor_id = "TEST", .model = "MODL",
		.hw_ver = "HW1", .sw_ver = "SW1", .ext_model = "EXT", .fw_ver = "FW1",
		.accept_reboot = 1, .swdl_reject = 0,
	};
	struct fuzz_env env = { 0 };
	struct ctc_env eops = {
		.ctx = &env, .fec_get = f_fec_get, .fec_set = f_fec_set,
		.churn_key = f_churn, .tx_power = f_tx_power, .optics = f_optics,
		.uni_link = f_uni_link, .random = f_rand, .reboot = f_reboot, .note = f_note,
	};
	struct ctc c;
	uint8_t in[1600], out[OAM_MAX_FRAME + CANARY_LEN];
	uint32_t i, now = 0xffffff00u;

	run_ctc_restart_burst_test();
	ctc_init(&c, 0, mac, &cc, &eops);
	for (i = 0; i < iters; i++) {
		uint32_t len = 0, room = (rng_range(5u) == 0u) ? rng_range(32u) : rng_range(1515u);
		uint32_t ret;

		env.fail_mask = rng_u32();
		now += 1u + rng_range(400u);
		set_canary(out, room);
		if (rng_range(3u) == 0u) {
			ctc_fill_info_tlv(in, &len);
			ret = ctc_info(NULL, &c, in, len, out, room);
		} else if (rng_range(20u) == 0u) {
			ctc_reset(NULL, &c);
			ret = 0u;
		} else {
			ctc_fill_pdu(in, &len);
			ret = ctc_pdu(NULL, &c, in, len, out, room, now);
		}
		assert(ret <= room);
		check_canary(out, room, "ctc");
		assert(c.disc_state >= 1u && c.disc_state <= 3u);
		if (i % 64u == 0u)
			ctc_tick(NULL, &c, now);
	}
}

static int fsm_send(void *ctx, unsigned idx, const uint8_t *f, uint32_t len)
{
	(void)idx;
	assert(f && len >= OAM_MIN_FRAME && len <= OAM_MAX_FRAME);
	return f_maybe_fail(ctx, 6);
}

static int fsm_reg(void *ctx, unsigned idx, const uint8_t m[6])
{
	struct fuzz_env *e = ctx;

	(void)idx;
	(void)m;
	e->reg_calls++;
	return f_maybe_fail(ctx, 7);
}

static int fsm_drop(void *ctx, unsigned idx)
{
	(void)idx;
	return f_maybe_fail(ctx, 8);
}

static int fsm_lb(void *ctx, unsigned idx, int on)
{
	(void)idx;
	(void)on;
	return f_maybe_fail(ctx, 9);
}

static int fsm_up(void *ctx, unsigned idx, int up)
{
	struct fuzz_env *e = ctx;

	(void)idx;
	if (!up) {
		e->hw_down_calls++;
		return f_maybe_fail(ctx, 10);
	}
	e->hw_up_calls++;
	if (e->force_up_fail || f_maybe_fail(ctx, 11))
		return -1;
	e->hw_up_ok++;
	return 0;
}

static void check_link_invariants(const struct oam_link *l, const struct fuzz_env *e)
{
	assert(l->disc.state <= OAM_DISC_SEND_ANY);
	assert(l->up_retries <= OAM_UP_MAX_TRIES);
	assert(oam_link_max_data(l) <= OAM_MAX_FRAME - OAM_HDR_LEN);
	if (l->los || !oam_disc_done(&l->disc))
		assert(!l->up);
	if (l->up)
		assert(e->hw_up_ok > 0u);
}

static void build_link_frame(uint8_t *f, uint32_t *len)
{
	static const uint8_t codes[7] = {
		OAM_CODE_INFO, OAM_CODE_VAR_REQ, OAM_CODE_LOOPBACK,
		OAM_CODE_ORG, OAM_CODE_EVENT, 0x05, 0xff
	};
	uint8_t code = codes[rng_range(7u)];
	uint16_t flags = (rng_range(2u) == 0u) ? OAM_F_LOCAL_STABLE : (uint16_t)rng_u32();
	uint32_t body_len = rng_range(160u);

	write_oam_hdr(f, flags, code);
	fill_rand(f + OAM_HDR_LEN, body_len);
	if (code == OAM_CODE_INFO && body_len >= OAM_INFO_TLV_LEN) {
		f[OAM_HDR_LEN] = OAM_TLV_LOCAL;
		f[OAM_HDR_LEN + 1u] = OAM_INFO_TLV_LEN;
		if (body_len >= 2u * OAM_INFO_TLV_LEN && rng_range(3u) == 0u) {
			f[OAM_HDR_LEN + OAM_INFO_TLV_LEN] = OAM_TLV_ORG;
			f[OAM_HDR_LEN + OAM_INFO_TLV_LEN + 1u] = 11u;
			f[OAM_HDR_LEN + OAM_INFO_TLV_LEN + 2u] = 0x11;
			f[OAM_HDR_LEN + OAM_INFO_TLV_LEN + 3u] = 0x11;
			f[OAM_HDR_LEN + OAM_INFO_TLV_LEN + 4u] = 0x11;
			f[OAM_HDR_LEN + OAM_INFO_TLV_LEN + 5u] = 1u;
			f[OAM_HDR_LEN + OAM_INFO_TLV_LEN + 6u] = 0x30;
		}
	} else if (code == OAM_CODE_LOOPBACK && body_len >= 1u) {
		f[OAM_HDR_LEN] = (uint8_t)(1u + rng_range(3u));
	} else if (code == OAM_CODE_ORG && body_len >= 4u) {
		f[OAM_HDR_LEN] = 0x11;
		f[OAM_HDR_LEN + 1u] = 0x11;
		f[OAM_HDR_LEN + 2u] = 0x11;
	}
	*len = OAM_HDR_LEN + body_len;
}

struct fsm_ctx {
	struct oam_link l;
	struct oam_org orgs[7];
	struct ctc ctc;
	struct tk tk;
	struct kt kt;
	struct gcom gcom;
	struct cortina cortina;
	struct pmc pmc;
	struct dasan dasan;
	struct ctc_cfg cc;
	struct fuzz_env env;
	struct oam_hw hw;
	struct ctc_env eops;
};

static void fsm_setup(struct fsm_ctx *x, const uint8_t mac[6])
{
	struct oam_info local = {
		.revision = 1, .pdu_size = OAM_MAX_PDU_SIZE, .version = 1,
		.config = OAM_CFG_LOOPBACK | OAM_CFG_VARS,
		.oui = { 0x02, 0x00, 0x00 }, .vendor = { 1, 2, 3, 4 },
	};

	memset(x, 0, sizeof(*x));
	x->hw.ctx = &x->env;
	x->hw.send = fsm_send;
	x->hw.reg_start = fsm_reg;
	x->hw.reg_drop = fsm_drop;
	x->hw.loopback = fsm_lb;
	x->hw.oam_up = fsm_up;
	x->eops.ctx = &x->env;
	x->eops.fec_get = f_fec_get;
	x->eops.fec_set = f_fec_set;
	x->eops.churn_key = f_churn;
	x->eops.tx_power = f_tx_power;
	x->eops.optics = f_optics;
	x->eops.uni_link = f_uni_link;
	x->eops.random = f_rand;
	x->eops.note = f_note;
	x->cc.oui[0] = 0x11;
	x->cc.oui[1] = 0x11;
	x->cc.oui[2] = 0x11;
	memcpy(x->cc.vendor_id, "TEST", 5);
	oam_link_init(&x->l, 0, mac, &local, &x->hw);
	ctc_init(&x->ctc, 0, mac, &x->cc, &x->eops);
	ctc_org(&x->orgs[0], &x->ctc);
	tk_init(&x->tk, mac, NULL, "TEST");
	tk_org(&x->orgs[1], &x->tk);
	kt_init(&x->kt);
	kt_org(&x->orgs[2], &x->kt);
	gcom_org(&x->orgs[3], &x->gcom);
	cortina_init(&x->cortina);
	cortina_org(&x->orgs[4], &x->cortina);
	pmc_init(&x->pmc);
	pmc_org(&x->orgs[5], &x->pmc);
	dasan_init(&x->dasan, NULL, "TEST", 1);
	dasan_org(&x->orgs[6], &x->dasan);
	for (unsigned k = 0; k < 7u; k++)
		assert(oam_link_org_add(&x->l, &x->orgs[k]) == 0);
}

static void fsm_step(struct fsm_ctx *x, uint32_t now, uint8_t *frame)
{
	uint32_t op = rng_range(12u), flen = 0;

	if (op < 5u) {
		build_link_frame(frame, &flen);
		oam_link_rx(&x->l, frame, flen, now);
	} else if (op < 8u) {
		oam_link_tick(&x->l, now);
	} else if (op == 8u) {
		oam_link_los(&x->l, (int)rng_range(2u), now);
	} else if (op == 9u) {
		oam_link_deregistered(&x->l, now);
	} else if (op == 10u) {
		oam_link_refused(&x->l, now);
	} else {
		oam_link_restart(&x->l, now);
	}
	check_link_invariants(&x->l, &x->env);
}

static void run_fsm_fuzz(uint32_t iters)
{
	static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x03 };
	struct fsm_ctx x;
	uint8_t frame[OAM_MAX_FRAME], dg[OAM_MIN_FRAME];
	uint32_t i, now = 100u;

	fsm_setup(&x, mac);
	for (i = 0; i < iters; i++) {
		x.env.fail_mask = (rng_range(3u) == 0u) ? 0u : rng_u32();
		now += (rng_range(8u) == 0u) ? (1000u + rng_range(70000u)) : rng_range(600u);
		fsm_step(&x, now, frame);
		if (i % 4096u == 0u)
			assert(oam_link_dying_gasp(&x.l, dg) == OAM_MIN_FRAME);
	}
}

static void run_wrap_backoff_check(void)
{
	static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x04 };
	struct fsm_ctx x;
	uint32_t base = UINT32_MAX - 5u, k;

	fsm_setup(&x, mac);
	oam_link_los(&x.l, 0, base);
	for (k = 0; k < 20u; k++)
		oam_link_deregistered(&x.l, base);
	oam_link_tick(&x.l, base + 20000u);
	assert(x.env.reg_calls == 0u);
	oam_link_tick(&x.l, base + 30001u);
	assert(x.env.reg_calls == 1u);
}

static void run_wrap_fuzz(uint32_t iters)
{
	static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x05 };
	struct fsm_ctx x;
	uint8_t frame[OAM_MAX_FRAME];
	uint32_t i, now = UINT32_MAX - 5u;

	run_wrap_backoff_check();
	fsm_setup(&x, mac);
	x.env.force_up_fail = 1;
	for (i = 0; i < iters; i++) {
		uint32_t mono_s = (UINT32_MAX - 5u) + rng_range(40u);
		uint32_t pid = 0;
		char snap[96];
		int rc;

		now += 1u + rng_range(6000u);
		fsm_step(&x, now, frame);
		snprintf(snap, sizeof(snap),
			 "state up\nsample_mono_s %u\nwriter_pid %u\n",
			 (UINT32_MAX - 5u) + rng_range(12u), 1u + rng_range(100u));
		rc = status_validate(snap, mono_s, 20u, &pid);
		assert(rc == 0 || rc == -2);
		if (rc == 0)
			assert(pid > 0u);
	}
	assert(!x.l.up && x.env.hw_up_ok == 0u);
}

static void build_bad_snapshot(char *buf, uint32_t cap)
{
	static const char *const cases[8] = {
		"",
		"state up\nwriter_pid 42\n",
		"state up\nsample_mono_s 100\n",
		"state up\nsample_mono_s -1\nwriter_pid 42\n",
		"state up\nsample_mono_s 100\nwriter_pid 0\n",
		"state up\nsample_mono_s 100\nwriter_pid 4294967296\n",
		"state up\nsample_mono_s 100\nsample_mono_s 100\nwriter_pid 42\n",
		"state up\nsample_mono_s 100\nsample_mono_ms 1\nsample_mono_ms 2\nwriter_pid 42\n",
	};
	uint32_t pick = rng_range(10u);

	if (pick < 8u) {
		snprintf(buf, cap, "%s", cases[pick]);
	} else {
		uint32_t len = rng_range(cap - 1u), j;

		for (j = 0; j < len; j++) {
			uint8_t ch = (uint8_t)rng_range(128u);

			buf[j] = (ch == 0u) ? '\n' : (char)ch;
		}
		buf[len] = '\0';
	}
}

static void run_status_cfg_fuzz(uint32_t iters)
{
	static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x06 };
	struct fsm_ctx x;
	struct status_in sin;
	uint8_t sbuf[4096 + CANARY_LEN], out6[6];
	char bad[300];
	uint32_t i;

	fsm_setup(&x, mac);
	memset(&sin, 0, sizeof(sin));
	sin.state = "up";
	sin.mac = mac;
	sin.link = &x.l;
	sin.ctc = &x.ctc;
	sin.tk = &x.tk;
	sin.kt = &x.kt;
	sin.pmc = &x.pmc;
	sin.dasan = &x.dasan;
	sin.gcom = &x.gcom;
	sin.cortina = &x.cortina;

	for (i = 0; i < iters; i++) {
		uint32_t pid = 0, max = rng_range(4096u);
		int rc;

		build_bad_snapshot(bad, sizeof(bad));
		rc = status_validate(bad, rng_u32(), rng_range(100u), &pid);
		assert(rc == 0 || rc == -1 || rc == -2);
		if (rc == 0)
			assert(pid > 0u);
		if (i < 4000u) {
			unsigned n;

			sin.sample_mono_s = rng_u32();
			sin.writer_pid = 1u + rng_range(65535u);
			set_canary(sbuf, max);
			n = status_text(&sin, (char *)sbuf, max);
			if (max > 0u)
				assert(n < max && sbuf[n] == '\0');
			else
				assert(n == 0u);
			check_canary(sbuf, max, "status_text");
		}
		if (cfg_parse_mac(bad, out6) == 0)
			assert((out6[0] & 1u) == 0u);
		(void)cfg_parse_hex(bad, out6, (int)(1u + rng_range(6u)));
	}
}

static void build_info_frame(uint8_t *f, uint32_t *len, uint16_t flags)
{
	struct oam_info peer;

	memset(&peer, 0, sizeof(peer));
	peer.version = 1u;
	peer.pdu_size = OAM_MAX_PDU_SIZE;
	peer.config = OAM_CFG_ACTIVE | OAM_CFG_VARS | OAM_CFG_LOOPBACK;
	peer.oui[0] = 0x00u;
	peer.oui[1] = 0x11u;
	peer.oui[2] = 0x22u;
	write_oam_hdr(f, flags, OAM_CODE_INFO);
	oam_put_info(f + OAM_HDR_LEN, OAM_TLV_LOCAL, &peer);
	f[OAM_HDR_LEN + OAM_INFO_TLV_LEN] = OAM_TLV_END;
	*len = oam_pad(f, OAM_HDR_LEN + OAM_INFO_TLV_LEN + 1u, OAM_MIN_FRAME);
}

/* Regression: OLT flips flags 0x0050 -> 0x0008 while keeping RX alive.
 * Verify bounded recovery drops LLID after OAM_DISC_STALL_MS and re-syncs
 * cleanly across 32-bit timestamp wraparound. */
static void run_flag_stall_recovery_check(void)
{
	static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x07 };
	struct fsm_ctx x;
	uint8_t f[OAM_MIN_FRAME];
	uint32_t flen = 0, t = 0xffffffffu - 2000u;
	uint32_t downs_before, regs_before, k;

	fsm_setup(&x, mac);
	x.env.fail_mask = 0;
	oam_link_los(&x.l, 0, t);
	build_info_frame(f, &flen, OAM_F_LOCAL_STABLE | OAM_F_REMOTE_STABLE);
	oam_link_rx(&x.l, f, flen, t);
	oam_link_tick(&x.l, t);
	assert(oam_disc_done(&x.l.disc) && x.l.up == 1u);

	/* Flip 0x0050 -> 0x0008 (OAM_F_LOCAL_EVAL) with continuous 1s RX. */
	build_info_frame(f, &flen, OAM_F_LOCAL_EVAL);
	downs_before = x.env.hw_down_calls;
	regs_before = x.env.reg_calls;
	oam_link_rx(&x.l, f, flen, t + 100u);
	oam_link_tick(&x.l, t + 100u);
	assert(!oam_disc_done(&x.l.disc) && x.l.up == 0u);
	assert(x.env.hw_down_calls == downs_before + 1u);
	assert(x.l.disc.state == OAM_DISC_SEND_LOCAL_REMOTE_OK);
	assert(x.l.cnt.disc_stalls == 0u);

	for (k = 1u; k <= 9u; k++) {
		uint32_t now = t + 100u + k * 1000u;

		oam_link_rx(&x.l, f, flen, now);
		oam_link_tick(&x.l, now);
		assert(x.l.cnt.disc_stalls == 0u);
		assert(x.env.reg_calls == regs_before);
	}

	/* At +10s stall threshold, bounded restart must drop LLID and reset. */
	oam_link_rx(&x.l, f, flen, t + 100u + OAM_DISC_STALL_MS);
	oam_link_tick(&x.l, t + 100u + OAM_DISC_STALL_MS);
	assert(x.l.cnt.disc_stalls == 1u);
	assert(x.l.disc.state == OAM_DISC_PASSIVE_WAIT);
	assert(x.l.reg_fail_streak == 1u);

	/* After OAM_REG_FIRST_MS, registration retries. */
	oam_link_tick(&x.l, t + 100u + OAM_DISC_STALL_MS + OAM_REG_FIRST_MS);
	assert(x.env.reg_calls == regs_before + 1u);

	/* When OLT resumes 0x0050, link completes and clears fail streak. */
	build_info_frame(f, &flen, OAM_F_LOCAL_STABLE | OAM_F_REMOTE_STABLE);
	oam_link_rx(&x.l, f, flen, t + 100u + OAM_DISC_STALL_MS + OAM_REG_FIRST_MS + 50u);
	oam_link_tick(&x.l, t + 100u + OAM_DISC_STALL_MS + OAM_REG_FIRST_MS + 50u);
	assert(oam_disc_done(&x.l.disc) && x.l.up == 1u);
	assert(x.l.reg_fail_streak == 0u);
}

/* One early answer followed by a missed RX used to suppress two ticks. */
static void run_keepalive_check(uint32_t base)
{
	struct oam_disc d;
	const struct oam_info info = { .version = 1 };
	uint32_t first = base + 10u;

	oam_disc_init(&d, &info);
	oam_disc_link(&d, 1, base);
	assert(!oam_disc_tick(&d, base));
	oam_disc_rx(&d, OAM_F_LOCAL_STABLE, &info, 1, first);
	assert(oam_disc_tick(&d, first));
	oam_disc_sent(&d, OAM_CODE_INFO, first);
	assert(!oam_disc_tick(&d, base + 1000u));
	assert(oam_disc_tick(&d, first + 1000u));
	/* A failed send leaves the deadline due until the next success. */
	assert(oam_disc_tick(&d, first + 1050u));
	oam_disc_sent(&d, OAM_CODE_INFO, first + 1050u);
	oam_disc_sent(&d, OAM_CODE_ORG, first + 1900u);
	assert(!oam_disc_tick(&d, first + 2049u));
	assert(oam_disc_tick(&d, first + 2050u));
	oam_disc_sent(&d, OAM_CODE_INFO, first + 2050u);
	assert(!oam_disc_tick(&d, first + OAM_LOST_LINK_MS));
	assert(d.state == OAM_DISC_PASSIVE_WAIT);
}

static void run_deterministic_edge_checks(void)
{
	uint32_t pid = 0;

	/* Duplicate sample_mono_ms must be rejected. */
	assert(status_validate(
		"state up\nsample_mono_s 100\nsample_mono_ms 1\nsample_mono_ms 2\nwriter_pid 9\n",
		105u, 20u, &pid) == -1);
	/* Missing required fields, negative, zero PID, future, and stale. */
	assert(status_validate("state up\nsample_mono_s -5\nwriter_pid 9\n", 10u, 20u, &pid) == -1);
	assert(status_validate("state up\nsample_mono_s 10\nwriter_pid 0\n", 10u, 20u, &pid) == -1);
	assert(status_validate("state up\nsample_mono_s 15\nwriter_pid 9\n", 10u, 20u, &pid) == -2);
	assert(status_validate("state up\nsample_mono_s 10\nwriter_pid 9\n", 31u, 20u, &pid) == -2);
	/* Valid rollover across UINT32_MAX - 5. */
	assert(status_validate(
		"state up\nsample_mono_s 4294967291\nwriter_pid 9\n",
		5u, 20u, &pid) == 0 && pid == 9u);
}

int main(int argc, char **argv)
{
	uint32_t scale = 1u;

	if (argc > 1)
		g_rng = strtoull(argv[1], NULL, 0) | 1ULL;
	if (argc > 2) {
		unsigned long v = strtoul(argv[2], NULL, 10);

		scale = (v > 0ul && v <= 10ul) ? (uint32_t)v : 1u;
	}
	run_deterministic_edge_checks();
	run_keepalive_check(0u);
	run_keepalive_check(UINT32_MAX - 500u);
	run_flag_stall_recovery_check();
	run_pdu_fuzz(DEFAULT_PDU_ITERS * scale);
	run_ctc_fuzz(DEFAULT_CTC_ITERS * scale);
	run_fsm_fuzz(DEFAULT_FSM_ITERS * scale);
	run_wrap_fuzz(DEFAULT_WRAP_ITERS * scale);
	run_status_cfg_fuzz(DEFAULT_STAT_ITERS * scale);
	printf("PASS: test_oamd_fuzz (%u iterations, seed=0x%llx)\n",
	       (DEFAULT_PDU_ITERS + DEFAULT_CTC_ITERS + DEFAULT_FSM_ITERS +
		DEFAULT_WRAP_ITERS + DEFAULT_STAT_ITERS) * scale,
	       (unsigned long long)DEFAULT_SEED);
	return 0;
}
