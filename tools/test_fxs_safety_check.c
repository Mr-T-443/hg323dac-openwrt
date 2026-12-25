// SPDX-License-Identifier: GPL-2.0-only
/*
 * Adversarial host test suite for tools/fxs_safety_check.{h,c}:
 *   1. Boundary saturation (0, 1, cap-1, cap, cap+1, 2^32+x, UINT64_MAX)
 *   2. Exhaustive state x event transition matrix + illegal jump rejection
 *   3. Bus-wedge (0xf1f1/0xffff), DC/DC fault, SPI payload & corrupt-ctx tests
 *   4. u32 wraparound torture (UINT32_MAX - 5 + 20 ticks + full cap straddle)
 *   5. 200,000-iteration deterministic-seed state-machine fuzzing w/ oracle
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fxs_safety_check.h"

#define FUZZ_SEED	0xf85a323dU
#define FUZZ_ITERS	200000U
#define U32_WRAP_START	(UINT32_MAX - 5U)

static uint32_t rng_state = FUZZ_SEED;
static uint32_t current_iter;
static struct fxs_safe_ctx g_ctx;
static struct fxs_safe_cfg g_cfg;

_Noreturn static void die(const char *func, int line, const char *expr)
{
	fprintf(stderr,
		"FAIL %s:%d: %s (seed=0x%08x iter=%u state=%s lf=%d cal=%d fault=%s)\n",
		func, line, expr, FUZZ_SEED, current_iter,
		fxs_safe_state_name(g_ctx.state), (int)g_ctx.linefeed,
		(int)g_ctx.cal_state, fxs_safe_fault_name(g_ctx.fault));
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

static void enter_state(struct fxs_safe_ctx *ctx, enum fxs_safe_state st,
			bool test_mode, uint32_t now_ms)
{
	g_cfg.max_ring_burst_ms = fxs_safe_ring_ceiling_ms(test_mode);
	g_cfg.cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS;
	g_cfg.test_mode = test_mode;

	CHECK(fxs_safe_init(ctx, &g_cfg, now_ms) == FXS_SAFE_OK);
	if (st == FXS_SAFE_ST_POWER_DOWN)
		return;
	if (st == FXS_SAFE_ST_FAULT_LATCHED) {
		CHECK(fxs_safe_step(ctx, FXS_SAFE_EV_DCDC_FAULT, now_ms, 0U) ==
		      FXS_SAFE_OK);
		return;
	}
	CHECK(fxs_safe_step(ctx, FXS_SAFE_EV_CAL_START, now_ms, 0U) ==
	      FXS_SAFE_OK);
	CHECK(fxs_safe_step(ctx, FXS_SAFE_EV_CAL_OK, now_ms + 10U, 0U) ==
	      FXS_SAFE_OK);
	if (st == FXS_SAFE_ST_ACTIVE)
		CHECK(fxs_safe_step(ctx, FXS_SAFE_EV_OFF_HOOK,
				    now_ms + 20U, 0U) == FXS_SAFE_OK);
	if (st == FXS_SAFE_ST_RINGING)
		CHECK(fxs_safe_step(ctx, FXS_SAFE_EV_RING_START,
				    now_ms + 20U, 1000U) == FXS_SAFE_OK);
	CHECK(ctx->state == st && fxs_safe_ctx_valid(ctx));
}

static void check_linefeed_invariant(const struct fxs_safe_ctx *ctx)
{
	CHECK(fxs_safe_ctx_valid(ctx));
	if (ctx->state == FXS_SAFE_ST_POWER_DOWN ||
	    ctx->state == FXS_SAFE_ST_FAULT_LATCHED)
		CHECK(ctx->linefeed == FXS_SAFE_LF_POWER_DOWN);
	else if (ctx->state == FXS_SAFE_ST_STANDBY)
		CHECK(ctx->linefeed == FXS_SAFE_LF_STANDBY);
	else if (ctx->state == FXS_SAFE_ST_ACTIVE)
		CHECK(ctx->linefeed == FXS_SAFE_LF_ACTIVE);
	else if (ctx->state == FXS_SAFE_ST_RINGING)
		CHECK(ctx->linefeed == FXS_SAFE_LF_RINGING);
}

static void test_time_boundary_u64(void)
{
	static uint64_t delta;
	const uint64_t cap = FXS_SAFE_MAX_RING_BURST_MS;

	CHECK(fxs_safe_elapsed_u64(0U, 0U, &delta) && delta == 0U);
	CHECK(fxs_safe_elapsed_u64(1U, 0U, &delta) && delta == 1U);
	CHECK(fxs_safe_elapsed_u64(cap - 1U, 0U, &delta) && delta == cap - 1U);
	CHECK(fxs_safe_elapsed_u64(cap, 0U, &delta) && delta == cap);
	CHECK(fxs_safe_elapsed_u64(cap + 1U, 0U, &delta) && delta == cap + 1U);
	CHECK(fxs_safe_elapsed_u64(UINT64_MAX, 0U, &delta) &&
	      delta == UINT64_MAX);
	CHECK(!fxs_safe_elapsed_u64(5U, 6U, &delta) && delta == UINT64_MAX);
	CHECK(!fxs_safe_elapsed_u64(10U, 0U, NULL));

	CHECK(!fxs_safe_expired_u64(0U, 0U, 1U));
	CHECK(fxs_safe_expired_u64(0U, 0U, 0U));
	CHECK(!fxs_safe_expired_u64(cap - 1U, 0U, cap));
	CHECK(fxs_safe_expired_u64(cap, 0U, cap));
	CHECK(fxs_safe_expired_u64(cap + 1U, 0U, cap));
	CHECK(!fxs_safe_expired_u64(UINT64_MAX - 1U, 0U, UINT64_MAX));
	CHECK(fxs_safe_expired_u64(UINT64_MAX, 0U, UINT64_MAX));
	CHECK(fxs_safe_expired_u64(0U, 1U, cap));
}

static void test_cap_saturation_one(uint32_t cap, bool test_mode)
{
	static uint64_t bad_vals[4];
	static uint64_t good_vals[3];
	const uint64_t high_wrap = ((uint64_t)UINT32_MAX + 1ULL) + 500ULL;
	size_t i;

	g_cfg.max_ring_burst_ms = cap;
	g_cfg.cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS;
	g_cfg.test_mode = test_mode;
	bad_vals[0] = 0U;
	bad_vals[1] = cap + 1ULL;
	bad_vals[2] = high_wrap;
	bad_vals[3] = UINT64_MAX;
	good_vals[0] = 1U;
	good_vals[1] = cap - 1ULL;
	good_vals[2] = cap;

	CHECK(fxs_safe_init(&g_ctx, &g_cfg, 100U) == FXS_SAFE_OK);
	for (i = 0U; i < sizeof(bad_vals) / sizeof(bad_vals[0]); i++) {
		CHECK(!fxs_safe_ring_ms_valid(bad_vals[i], test_mode));
		enter_state(&g_ctx, FXS_SAFE_ST_STANDBY, test_mode, 100U);
		CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_RING_START,
				    200U, bad_vals[i]) == FXS_SAFE_ERR_RANGE);
		CHECK(g_ctx.state == FXS_SAFE_ST_STANDBY);
	}
	for (i = 0U; i < sizeof(good_vals) / sizeof(good_vals[0]); i++) {
		CHECK(fxs_safe_ring_ms_valid(good_vals[i], test_mode));
		enter_state(&g_ctx, FXS_SAFE_ST_STANDBY, test_mode, 100U);
		CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_RING_START,
				    200U, good_vals[i]) == FXS_SAFE_OK);
		CHECK(g_ctx.state == FXS_SAFE_ST_RINGING);
		CHECK(g_ctx.ring_limit_ms == (uint32_t)good_vals[i]);
	}
}

static void test_config_and_boundaries(void)
{
	g_cfg.max_ring_burst_ms = 0U;
	g_cfg.cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS;
	g_cfg.test_mode = false;

	test_time_boundary_u64();
	test_cap_saturation_one(FXS_SAFE_MAX_RING_BURST_MS, false);
	test_cap_saturation_one(FXS_SAFE_TEST_RING_CAP_MS, true);

	CHECK(!fxs_safe_cal_ms_valid(0U));
	CHECK(fxs_safe_cal_ms_valid(1U));
	CHECK(fxs_safe_cal_ms_valid(FXS_SAFE_CAL_TIMEOUT_MS - 1U));
	CHECK(fxs_safe_cal_ms_valid(FXS_SAFE_CAL_TIMEOUT_MS));
	CHECK(!fxs_safe_cal_ms_valid(FXS_SAFE_CAL_TIMEOUT_MS + 1ULL));
	CHECK(!fxs_safe_cal_ms_valid(UINT64_MAX));

	CHECK(fxs_safe_init(&g_ctx, NULL, 0U) == FXS_SAFE_OK);
	CHECK(g_ctx.max_ring_burst_ms == FXS_SAFE_MAX_RING_BURST_MS);
	CHECK(g_ctx.cal_timeout_ms == FXS_SAFE_CAL_TIMEOUT_MS);
	CHECK(fxs_safe_init(NULL, NULL, 0U) == FXS_SAFE_ERR_INVAL);

	g_cfg.max_ring_burst_ms = 0U;
	g_cfg.cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS;
	g_cfg.test_mode = false;
	CHECK(fxs_safe_init(&g_ctx, &g_cfg, 1U) == FXS_SAFE_ERR_INVAL);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
	g_cfg.max_ring_burst_ms = FXS_SAFE_MAX_RING_BURST_MS + 1U;
	CHECK(fxs_safe_init(&g_ctx, &g_cfg, 1U) == FXS_SAFE_ERR_INVAL);
	g_cfg.test_mode = true;
	g_cfg.max_ring_burst_ms = FXS_SAFE_TEST_RING_CAP_MS + 1U;
	CHECK(fxs_safe_init(&g_ctx, &g_cfg, 1U) == FXS_SAFE_ERR_INVAL);
	g_cfg.max_ring_burst_ms = FXS_SAFE_TEST_RING_CAP_MS;
	g_cfg.cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS + 1U;
	CHECK(fxs_safe_init(&g_ctx, &g_cfg, 1U) == FXS_SAFE_ERR_INVAL);
}

struct oracle_rule {
	enum fxs_safe_state from;
	enum fxs_safe_event ev;
	enum fxs_safe_state to;
};

static const struct oracle_rule oracle_rules[] = {
	{ FXS_SAFE_ST_POWER_DOWN, FXS_SAFE_EV_CAL_START, FXS_SAFE_ST_POWER_DOWN },
	{ FXS_SAFE_ST_POWER_DOWN, FXS_SAFE_EV_CAL_OK, FXS_SAFE_ST_STANDBY },
	{ FXS_SAFE_ST_STANDBY, FXS_SAFE_EV_OFF_HOOK, FXS_SAFE_ST_ACTIVE },
	{ FXS_SAFE_ST_STANDBY, FXS_SAFE_EV_RING_START, FXS_SAFE_ST_RINGING },
	{ FXS_SAFE_ST_ACTIVE, FXS_SAFE_EV_ON_HOOK, FXS_SAFE_ST_STANDBY },
	{ FXS_SAFE_ST_RINGING, FXS_SAFE_EV_OFF_HOOK, FXS_SAFE_ST_ACTIVE },
	{ FXS_SAFE_ST_RINGING, FXS_SAFE_EV_RING_STOP, FXS_SAFE_ST_STANDBY },
};

static bool oracle_universal(enum fxs_safe_state st, enum fxs_safe_event ev,
			     enum fxs_safe_state *to_out)
{
	if (ev == FXS_SAFE_EV_TICK) {
		*to_out = st;
		return true;
	}
	if (ev == FXS_SAFE_EV_TIMEOUT || ev == FXS_SAFE_EV_BUS_WEDGE ||
	    ev == FXS_SAFE_EV_DCDC_FAULT) {
		*to_out = FXS_SAFE_ST_FAULT_LATCHED;
		return true;
	}
	if (ev == FXS_SAFE_EV_COLD_RESET) {
		*to_out = FXS_SAFE_ST_POWER_DOWN;
		return true;
	}
	if (ev == FXS_SAFE_EV_POWER_DOWN && st != FXS_SAFE_ST_FAULT_LATCHED) {
		*to_out = FXS_SAFE_ST_POWER_DOWN;
		return true;
	}
	return false;
}

static bool expected_cell(enum fxs_safe_state st, enum fxs_safe_event ev,
			  enum fxs_safe_state *to_out)
{
	size_t i;

	if (oracle_universal(st, ev, to_out))
		return true;
	for (i = 0U; i < sizeof(oracle_rules) / sizeof(oracle_rules[0]); i++) {
		if (oracle_rules[i].from == st && oracle_rules[i].ev == ev) {
			*to_out = oracle_rules[i].to;
			return true;
		}
	}
	return false;
}

static void check_cal_precondition(void)
{
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_CAL_OK, 1050U, 0U) ==
	      FXS_SAFE_ERR_STATE);
	CHECK(g_ctx.state == FXS_SAFE_ST_POWER_DOWN);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_CAL_START, 1050U, 0U) ==
	      FXS_SAFE_OK);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_CAL_START, 1060U, 0U) ==
	      FXS_SAFE_ERR_STATE);
}

static void check_matrix_cell(enum fxs_safe_state st, enum fxs_safe_event ev)
{
	static enum fxs_safe_state exp_to;
	static enum fxs_safe_state got_to;
	bool exp_ok;
	enum fxs_safe_rc rc;

	exp_to = FXS_SAFE_ST_POWER_DOWN;
	got_to = FXS_SAFE_ST_POWER_DOWN;
	exp_ok = expected_cell(st, ev, &exp_to);

	CHECK(fxs_safe_validate_transition(st, ev, &got_to) == exp_ok);
	enter_state(&g_ctx, st, false, 1000U);
	if (st == FXS_SAFE_ST_POWER_DOWN && ev == FXS_SAFE_EV_CAL_OK)
		check_cal_precondition();
	rc = fxs_safe_step(&g_ctx, ev, 1100U, 500U);
	if (exp_ok) {
		CHECK(got_to == exp_to && rc == FXS_SAFE_OK &&
		      g_ctx.state == exp_to);
	} else {
		CHECK(rc == FXS_SAFE_ERR_STATE && g_ctx.state == st);
	}
	check_linefeed_invariant(&g_ctx);
}

static void test_transition_matrix(void)
{
	unsigned int s;
	unsigned int e;

	for (s = 0U; s < (unsigned int)FXS_SAFE_ST_COUNT; s++) {
		CHECK(strcmp(fxs_safe_state_name((enum fxs_safe_state)s),
			     "INVALID") != 0);
		for (e = 0U; e < (unsigned int)FXS_SAFE_EV_COUNT; e++)
			check_matrix_cell((enum fxs_safe_state)s,
					  (enum fxs_safe_event)e);
	}
	CHECK(!fxs_safe_edge_allowed(FXS_SAFE_ST_POWER_DOWN,
				     FXS_SAFE_ST_RINGING));
	CHECK(!fxs_safe_edge_allowed(FXS_SAFE_ST_POWER_DOWN,
				     FXS_SAFE_ST_ACTIVE));
	CHECK(!fxs_safe_edge_allowed(FXS_SAFE_ST_ACTIVE,
				     FXS_SAFE_ST_RINGING));
	CHECK(!fxs_safe_edge_allowed(FXS_SAFE_ST_FAULT_LATCHED,
				     FXS_SAFE_ST_ACTIVE));
	CHECK(!fxs_safe_edge_allowed(FXS_SAFE_ST_FAULT_LATCHED,
				     FXS_SAFE_ST_STANDBY));
	CHECK(!fxs_safe_edge_allowed(FXS_SAFE_ST_FAULT_LATCHED,
				     FXS_SAFE_ST_RINGING));
	CHECK(fxs_safe_edge_allowed(FXS_SAFE_ST_FAULT_LATCHED,
				    FXS_SAFE_ST_POWER_DOWN));
	CHECK(!fxs_safe_validate_transition(FXS_SAFE_ST_COUNT,
					    FXS_SAFE_EV_TICK, NULL));
	CHECK(!fxs_safe_validate_transition(FXS_SAFE_ST_POWER_DOWN,
					    FXS_SAFE_EV_COUNT, NULL));
	CHECK(strcmp(fxs_safe_state_name(FXS_SAFE_ST_COUNT), "INVALID") == 0);
	CHECK(strcmp(fxs_safe_fault_name(FXS_SAFE_FLT_COUNT), "INVALID") == 0);
	CHECK(strcmp(fxs_safe_event_name(FXS_SAFE_EV_COUNT), "INVALID") == 0);
}

static void test_bus_wedge_and_corruption(void)
{
	static const uint16_t ok_words[] = { 0x0000U, 0x0084U, 0xf1f0U,
					     0xf1f2U, 0xfffeU, 0x1234U };
	size_t i;

	CHECK(fxs_safe_spi_mbx_len_valid(0U));
	CHECK(fxs_safe_spi_mbx_len_valid(FXS_SAFE_SPI_MAX_DATA_BYTES));
	CHECK(!fxs_safe_spi_mbx_len_valid(FXS_SAFE_SPI_MAX_DATA_BYTES + 1U));
	CHECK(!fxs_safe_spi_mbx_len_valid(SIZE_MAX));

	enter_state(&g_ctx, FXS_SAFE_ST_RINGING, true, 50U);
	for (i = 0U; i < sizeof(ok_words) / sizeof(ok_words[0]); i++) {
		CHECK(!fxs_safe_reg_is_wedged(ok_words[i]));
		CHECK(fxs_safe_check_bus_word(&g_ctx, ok_words[i], 60U) ==
		      FXS_SAFE_OK);
	}
	CHECK(fxs_safe_check_bus_word(&g_ctx, 0xf1f1U, 70U) ==
	      FXS_SAFE_ERR_BUS_WEDGE);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED &&
	      g_ctx.linefeed == FXS_SAFE_LF_POWER_DOWN &&
	      g_ctx.fault == FXS_SAFE_FLT_BUS_WEDGE);
	/* Secondary DC/DC fault preserves first latched fault cause. */
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_DCDC_FAULT, 80U, 0U) ==
	      FXS_SAFE_OK);
	CHECK(g_ctx.fault == FXS_SAFE_FLT_BUS_WEDGE);

	enter_state(&g_ctx, FXS_SAFE_ST_ACTIVE, false, 100U);
	CHECK(fxs_safe_check_bus_word(&g_ctx, 0xffffU, 110U) ==
	      FXS_SAFE_ERR_BUS_WEDGE);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED &&
	      g_ctx.linefeed == FXS_SAFE_LF_POWER_DOWN);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_COLD_RESET, 120U, 0U) ==
	      FXS_SAFE_OK);
	CHECK(g_ctx.state == FXS_SAFE_ST_POWER_DOWN &&
	      g_ctx.fault == FXS_SAFE_FLT_NONE);

	/* Corrupted state fails closed immediately. */
	g_ctx.linefeed = FXS_SAFE_LF_RINGING;
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_TICK, 130U, 0U) ==
	      FXS_SAFE_ERR_INVAL);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED &&
	      g_ctx.linefeed == FXS_SAFE_LF_POWER_DOWN &&
	      g_ctx.fault == FXS_SAFE_FLT_CORRUPT_STATE);
	CHECK(fxs_safe_step(NULL, FXS_SAFE_EV_TICK, 0U, 0U) ==
	      FXS_SAFE_ERR_INVAL);
	CHECK(fxs_safe_check_bus_word(NULL, 0xf1f1U, 0U) ==
	      FXS_SAFE_ERR_INVAL);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_COUNT, 0U, 0U) ==
	      FXS_SAFE_ERR_INVAL);
}

static void test_u32_wrap_ticks(void)
{
	uint32_t i;

	g_cfg.max_ring_burst_ms = FXS_SAFE_TEST_RING_CAP_MS;
	g_cfg.cal_timeout_ms = 20U;
	g_cfg.test_mode = true;

	CHECK(fxs_safe_elapsed_u32(UINT32_MAX, UINT32_MAX - 5U) == 5U);
	CHECK(fxs_safe_elapsed_u32(0U, UINT32_MAX) == 1U);
	CHECK(fxs_safe_elapsed_u32(U32_WRAP_START + 20U, U32_WRAP_START) == 20U);
	CHECK(!fxs_safe_expired_u32(U32_WRAP_START + 19U, U32_WRAP_START, 20U));
	CHECK(fxs_safe_expired_u32(U32_WRAP_START + 20U, U32_WRAP_START, 20U));

	/* Calibration 20 ms torture across UINT32_MAX - 5 + 20 ticks. */
	CHECK(fxs_safe_init(&g_ctx, &g_cfg, U32_WRAP_START) == FXS_SAFE_OK);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_CAL_START,
			    U32_WRAP_START, 0U) == FXS_SAFE_OK);
	for (i = 0U; i < 20U; i++) {
		CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_TICK,
				    U32_WRAP_START + i, 0U) == FXS_SAFE_OK);
		CHECK(g_ctx.state == FXS_SAFE_ST_POWER_DOWN);
		CHECK(g_ctx.cal_state == FXS_SAFE_CAL_RUNNING);
	}
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_TICK,
			    U32_WRAP_START + 20U, 0U) == FXS_SAFE_ERR_TIMEOUT);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
	CHECK(g_ctx.linefeed == FXS_SAFE_LF_POWER_DOWN);
	CHECK(g_ctx.fault == FXS_SAFE_FLT_CAL_TIMEOUT);
}

static void test_u32_wrap_ring_and_late(void)
{
	uint32_t i;

	/* Ring 20 ms torture across UINT32_MAX - 5 + 20 ticks. */
	enter_state(&g_ctx, FXS_SAFE_ST_STANDBY, true, U32_WRAP_START - 100U);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_RING_START,
			    U32_WRAP_START, 20U) == FXS_SAFE_OK);
	for (i = 0U; i < 20U; i++) {
		CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_TICK,
				    U32_WRAP_START + i, 0U) == FXS_SAFE_OK);
		CHECK(g_ctx.state == FXS_SAFE_ST_RINGING);
		CHECK(g_ctx.linefeed == FXS_SAFE_LF_RINGING);
	}
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_TICK,
			    U32_WRAP_START + 20U, 0U) == FXS_SAFE_ERR_TIMEOUT);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
	CHECK(g_ctx.linefeed == FXS_SAFE_LF_POWER_DOWN);
	CHECK(g_ctx.fault == FXS_SAFE_FLT_RING_TIMEOUT);

	/* Late CAL_OK and late RING_STOP straddling UINT32_MAX fail closed. */
	enter_state(&g_ctx, FXS_SAFE_ST_POWER_DOWN, false, UINT32_MAX - 1000U);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_CAL_START,
			    UINT32_MAX - 1000U, 0U) == FXS_SAFE_OK);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_CAL_OK,
			    (UINT32_MAX - 1000U) + FXS_SAFE_CAL_TIMEOUT_MS,
			    0U) == FXS_SAFE_ERR_TIMEOUT);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
	CHECK(g_ctx.fault == FXS_SAFE_FLT_CAL_TIMEOUT);

	enter_state(&g_ctx, FXS_SAFE_ST_STANDBY, false, UINT32_MAX - 2000U);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_RING_START,
			    UINT32_MAX - 1500U,
			    FXS_SAFE_MAX_RING_BURST_MS) == FXS_SAFE_OK);
	CHECK(fxs_safe_step(&g_ctx, FXS_SAFE_EV_RING_STOP,
			    (UINT32_MAX - 1500U) + FXS_SAFE_MAX_RING_BURST_MS,
			    0U) == FXS_SAFE_ERR_TIMEOUT);
	CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
	CHECK(g_ctx.fault == FXS_SAFE_FLT_RING_TIMEOUT);
}

static void test_u32_wraparound_torture(void)
{
	test_u32_wrap_ticks();
	test_u32_wrap_ring_and_late();
}

static uint64_t fuzz_arg_ms(uint32_t r)
{
	static const uint64_t picks[] = {
		0U, 1U, 20U, 2999U, 3000U, 3001U, 5000U, 9999U,
		10000U, 10001U, ((uint64_t)UINT32_MAX + 1ULL) + 10U,
		UINT64_MAX,
	};

	if ((r & 3U) == 0U)
		return (uint64_t)(r % 12000U);
	return picks[r % (sizeof(picks) / sizeof(picks[0]))];
}

static uint32_t fuzz_advance_ms(uint32_t now_ms, uint32_t r)
{
	static const uint32_t jumps[] = {
		0U, 1U, 5U, 19U, 20U, 500U, 2999U, 3001U, 5000U, 10001U,
	};

	if ((r & 31U) == 0U)
		return U32_WRAP_START + (r % 30U);
	return now_ms + jumps[r % (sizeof(jumps) / sizeof(jumps[0]))];
}

struct fuzz_snap {
	enum fxs_safe_state prev;
	enum fxs_safe_cal_state prev_cal;
	uint32_t prev_enter;
	uint32_t prev_ring_lim;
};

static uint16_t fuzz_pick_word(uint32_t r)
{
	if ((r & 64U) != 0U)
		return 0xf1f1U;
	if ((r & 128U) != 0U)
		return 0xffffU;
	return (uint16_t)(r >> 16);
}

static void fuzz_bus_step(uint32_t r, uint32_t now_ms)
{
	uint16_t word = fuzz_pick_word(r);
	enum fxs_safe_rc rc = fxs_safe_check_bus_word(&g_ctx, word, now_ms);

	if (fxs_safe_reg_is_wedged(word)) {
		CHECK(rc == FXS_SAFE_ERR_BUS_WEDGE);
		CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
	}
	check_linefeed_invariant(&g_ctx);
}

static void fuzz_check_tick(const struct fuzz_snap *snap, uint32_t now_ms,
			    enum fxs_safe_rc rc)
{
	if (snap->prev == FXS_SAFE_ST_RINGING &&
	    fxs_safe_expired_u32(now_ms, snap->prev_enter,
				 snap->prev_ring_lim)) {
		CHECK(rc == FXS_SAFE_ERR_TIMEOUT);
		CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
		CHECK(g_ctx.fault == FXS_SAFE_FLT_RING_TIMEOUT);
	}
	if (snap->prev == FXS_SAFE_ST_POWER_DOWN &&
	    snap->prev_cal == FXS_SAFE_CAL_RUNNING &&
	    fxs_safe_expired_u32(now_ms, snap->prev_enter,
				 g_ctx.cal_timeout_ms)) {
		CHECK(rc == FXS_SAFE_ERR_TIMEOUT);
		CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
		CHECK(g_ctx.fault == FXS_SAFE_FLT_CAL_TIMEOUT);
	}
}

static void fuzz_verify_post(const struct fuzz_snap *snap,
			     enum fxs_safe_event ev,
			     uint32_t now_ms,
			     enum fxs_safe_rc rc)
{
	check_linefeed_invariant(&g_ctx);
	if (snap->prev == FXS_SAFE_ST_FAULT_LATCHED &&
	    ev != FXS_SAFE_EV_COLD_RESET)
		CHECK(g_ctx.state == FXS_SAFE_ST_FAULT_LATCHED);
	if (snap->prev == FXS_SAFE_ST_POWER_DOWN &&
	    snap->prev_cal != FXS_SAFE_CAL_RUNNING &&
	    ev == FXS_SAFE_EV_CAL_OK) {
		CHECK(rc == FXS_SAFE_ERR_STATE);
		CHECK(g_ctx.state == FXS_SAFE_ST_POWER_DOWN);
	}
	if (ev == FXS_SAFE_EV_TICK)
		fuzz_check_tick(snap, now_ms, rc);
}

static void fuzz_one_step(uint32_t *now_p)
{
	static struct fuzz_snap snap;
	uint32_t r = rng_next();
	enum fxs_safe_event ev;
	uint64_t arg;
	uint32_t now_ms;
	enum fxs_safe_rc rc;

	snap.prev = g_ctx.state;
	snap.prev_cal = g_ctx.cal_state;
	snap.prev_enter = g_ctx.entered_ms;
	snap.prev_ring_lim = g_ctx.ring_limit_ms;
	ev = (enum fxs_safe_event)(r % (unsigned int)FXS_SAFE_EV_COUNT);
	arg = fuzz_arg_ms(rng_next());
	now_ms = fuzz_advance_ms(*now_p, rng_next());

	*now_p = now_ms;
	if ((r & 63U) == 0U) {
		fuzz_bus_step(r, now_ms);
		return;
	}
	rc = fxs_safe_step(&g_ctx, ev, now_ms, arg);
	fuzz_verify_post(&snap, ev, now_ms, rc);
}

static void test_fuzz_200k(void)
{
	static uint32_t now_ms;

	now_ms = U32_WRAP_START;

	g_cfg.max_ring_burst_ms = FXS_SAFE_MAX_RING_BURST_MS;
	g_cfg.cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS;
	g_cfg.test_mode = false;
	CHECK(fxs_safe_init(&g_ctx, &g_cfg, now_ms) == FXS_SAFE_OK);
	for (current_iter = 0U; current_iter < FUZZ_ITERS; current_iter++) {
		if (current_iter == FUZZ_ITERS / 2U) {
			g_cfg.test_mode = true;
			g_cfg.max_ring_burst_ms = FXS_SAFE_TEST_RING_CAP_MS;
			CHECK(fxs_safe_init(&g_ctx, &g_cfg, now_ms) ==
			      FXS_SAFE_OK);
		}
		fuzz_one_step(&now_ms);
	}
	current_iter = 0U;
}

int main(void)
{
	test_config_and_boundaries();
	test_transition_matrix();
	test_bus_wedge_and_corruption();
	test_u32_wraparound_torture();
	test_fuzz_200k();
	printf("PASS fxs_safety_check: matrix=%ux%u wrap=u32 fuzz=%u seed=0x%08x\n",
	       (unsigned int)FXS_SAFE_ST_COUNT,
	       (unsigned int)FXS_SAFE_EV_COUNT, FUZZ_ITERS, FUZZ_SEED);
	return EXIT_SUCCESS;
}
