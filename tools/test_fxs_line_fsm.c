// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-side exhaustive & fuzz verification for tools/fxs_line_fsm.{h,c}.
 *
 * Covers:
 *   - Full Cartesian table of all (state, event) pairs (valid & invalid).
 *   - Invalid inputs, config bounds, corrupt context fail-closed handling.
 *   - Unsigned u32 wraparound around UINT32_MAX - 5.
 *   - Exact 5000 ms calibration timeout boundaries (-1, 0, +1).
 *   - Exact 10000 ms ring burst auto-stop boundaries (-1, 0, +1).
 *   - Hook and ring-trip debounce windows + rapid toggle storms.
 *   - CLEAR_FAULT bus-wedge / safety interlock guard.
 *   - 250,000 deterministic seeded state-machine fuzz steps (prints seed).
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "fxs_line_fsm.h"

#define FUZZ_STEPS	250000U
#define FUZZ_SEED	0x5a7f31c9ULL

static unsigned int g_checks;
static unsigned int g_failures;

static void check_true(int cond, const char *msg)
{
	g_checks++;
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", msg);
		g_failures++;
	}
}

static uint64_t xorshift64(uint64_t *state)
{
	uint64_t x = *state;

	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}

static void reach_state(struct fxs_line_ctx *ctx,
			const struct fxs_fsm_cfg *cfg,
			enum fxs_line_state target,
			uint32_t t0)
{
	check_true(fxs_fsm_init(ctx, cfg, t0) == FXS_FSM_OK, "init ok");
	if (target == FXS_POWER_DOWN)
		return;
	if (target == FXS_FAULT_LATCHED) {
		check_true(fxs_fsm_step(ctx, FAULT, t0) == FXS_FSM_OK,
			   "reach fault");
		return;
	}
	check_true(fxs_fsm_step(ctx, CAL_START, t0) == FXS_FSM_OK,
		   "reach cal");
	if (target == FXS_CALIBRATING)
		return;
	check_true(fxs_fsm_step(ctx, CAL_DONE, t0 + 10U) == FXS_FSM_OK,
		   "reach standby");
	if (target == FXS_STANDBY)
		return;
	if (target == FXS_RINGING) {
		check_true(fxs_fsm_step(ctx, RING_START, t0 + 20U) ==
			   FXS_FSM_OK, "reach ringing");
		return;
	}
	check_true(fxs_fsm_step(ctx, OFF_HOOK, t0 + 20U) == FXS_FSM_OK,
		   "reach active");
	if (ctx->state != FXS_ACTIVE)
		check_true(fxs_fsm_step(ctx, TICK,
					t0 + 20U + cfg->hook_debounce_ms) ==
			   FXS_FSM_OK, "active tick");
}

static __attribute__((noinline)) void test_cartesian_table(void)
{
	static const uint8_t expect[FXS_STATE_COUNT][FXS_EVENT_COUNT] = {
		[FXS_POWER_DOWN] = {
			[INIT_OK] = 1, [CAL_START] = 1,
			[TICK] = 1, [FAULT] = 1,
		},
		[FXS_CALIBRATING] = {
			[CAL_DONE] = 1, [CAL_FAIL] = 1,
			[TICK] = 1, [FAULT] = 1,
		},
		[FXS_STANDBY] = {
			[CAL_START] = 1, [OFF_HOOK] = 1, [RING_START] = 1,
			[TICK] = 1, [FAULT] = 1,
		},
		[FXS_ACTIVE] = {
			[ON_HOOK] = 1, [TICK] = 1, [FAULT] = 1,
		},
		[FXS_RINGING] = {
			[RING_STOP] = 1, [RING_TRIP] = 1,
			[TICK] = 1, [FAULT] = 1,
		},
		[FXS_FAULT_LATCHED] = {
			[TICK] = 1, [FAULT] = 1, [CLEAR_FAULT] = 1,
		},
	};
	static const struct fxs_fsm_cfg cfg = {
		.cal_timeout_ms = FXS_FSM_CAL_TIMEOUT_MS,
		.max_ring_ms = FXS_FSM_MAX_RING_MS,
		.hook_debounce_ms = 0U,
		.ring_trip_debounce_ms = 0U,
	};
	static struct fxs_line_ctx ctx;
	unsigned int s;
	unsigned int e;

	for (s = 0U; s < FXS_STATE_COUNT; s++) {
		for (e = 0U; e < FXS_EVENT_COUNT; e++) {
			enum fxs_line_state to = FXS_POWER_DOWN;
			bool ok;
			enum fxs_fsm_rc rc;

			reach_state(&ctx, &cfg, (enum fxs_line_state)s, 100U);
			ok = fxs_fsm_validate_transition(
				(enum fxs_line_state)s,
				(enum fxs_line_event)e, &to);
			check_true(ok == (expect[s][e] != 0U),
				   "cartesian validate match");
			rc = fxs_fsm_step(&ctx, (enum fxs_line_event)e, 150U);
			if (expect[s][e]) {
				check_true(rc == FXS_FSM_OK, "valid rc ok");
				check_true(ctx.state == to, "valid dst match");
			} else {
				check_true(rc == FXS_FSM_ERR_STATE,
					   "invalid rc ERR_STATE");
				check_true(ctx.state == (enum fxs_line_state)s,
					   "invalid leaves state intact");
			}
			check_true(fxs_fsm_ctx_valid(&ctx),
				   "ctx valid after cartesian step");
		}
	}
}

static __attribute__((noinline)) void test_timeouts_and_wraparound(void)
{
	const uint32_t t0 = UINT32_MAX - 5U;
	struct fxs_fsm_cfg cfg;
	struct fxs_line_ctx ctx;

	fxs_fsm_default_cfg(&cfg);
	check_true(fxs_fsm_elapsed_u32(t0 + 10U, t0) == 10U, "u32 wrap delta");
	check_true(!fxs_fsm_expired_u32(t0 + 4999U, t0, 5000U), "cal -1");
	check_true(fxs_fsm_expired_u32(t0 + 5000U, t0, 5000U), "cal 0");
	check_true(fxs_fsm_expired_u32(t0 + 5001U, t0, 5000U), "cal +1");

	/* Calibration timeout boundary: -1 ok, 0 latches fault. */
	reach_state(&ctx, &cfg, FXS_CALIBRATING, t0);
	check_true(fxs_fsm_step(&ctx, TICK, t0 + 4999U) == FXS_FSM_OK,
		   "cal tick -1 ok");
	check_true(ctx.state == FXS_CALIBRATING, "still calibrating at -1");
	check_true(fxs_fsm_step(&ctx, TICK, t0 + 5000U) == FXS_FSM_ERR_TIMEOUT,
		   "cal tick 0 timeout");
	check_true(ctx.state == FXS_FAULT_LATCHED &&
		   ctx.output == FXS_OUT_POWER_DOWN &&
		   ctx.fault == FXS_FLT_CAL_TIMEOUT,
		   "cal timeout latches POWER_DOWN");

	/* Calibration timeout +1 via CAL_DONE. */
	reach_state(&ctx, &cfg, FXS_CALIBRATING, t0);
	check_true(fxs_fsm_step(&ctx, CAL_DONE, t0 + 5001U) ==
		   FXS_FSM_ERR_TIMEOUT, "cal done +1 timeout");
	check_true(ctx.state == FXS_FAULT_LATCHED, "cal done +1 faulted");

	/* Ring burst cap: -1 stays ringing, 0 auto-stops to STANDBY. */
	reach_state(&ctx, &cfg, FXS_RINGING, t0);
	check_true(fxs_fsm_step(&ctx, TICK, ctx.state_entered_ms + 9999U) ==
		   FXS_FSM_OK, "ring tick -1 ok");
	check_true(ctx.state == FXS_RINGING, "still ringing at -1");
	check_true(fxs_fsm_step(&ctx, TICK, ctx.state_entered_ms + 10000U) ==
		   FXS_FSM_OK, "ring tick 0 auto-stop ok");
	check_true(ctx.state == FXS_STANDBY &&
		   ctx.output == FXS_OUT_STANDBY &&
		   ctx.ring_auto_stops == 1U, "ring cap -> STANDBY");

	/* Ring burst cap +1. */
	reach_state(&ctx, &cfg, FXS_RINGING, t0);
	check_true(fxs_fsm_step(&ctx, TICK, ctx.state_entered_ms + 10001U) ==
		   FXS_FSM_OK, "ring tick +1 auto-stop ok");
	check_true(ctx.state == FXS_STANDBY && ctx.ring_auto_stops == 1U,
		   "ring cap +1 -> STANDBY");
}

static __attribute__((noinline)) void test_debounce_and_toggle_storm(void)
{
	struct fxs_fsm_cfg cfg = {
		.cal_timeout_ms = FXS_FSM_CAL_TIMEOUT_MS,
		.max_ring_ms = FXS_FSM_MAX_RING_MS,
		.hook_debounce_ms = 25U,
		.ring_trip_debounce_ms = 12U,
	};
	struct fxs_line_ctx ctx;
	uint32_t t = UINT32_MAX - 5U;
	unsigned int i;

	reach_state(&ctx, &cfg, FXS_STANDBY, t);
	t = ctx.state_entered_ms;
	/* Rapid toggle storm: OFF_HOOK -> cancel before debounce completes. */
	for (i = 0U; i < 50U; i++) {
		check_true(fxs_fsm_step(&ctx, OFF_HOOK, t) == FXS_FSM_OK,
			   "storm off-hook");
		check_true(fxs_fsm_step(&ctx, TICK, t + 24U) == FXS_FSM_OK,
			   "storm tick -1");
		check_true(ctx.state == FXS_STANDBY, "storm stays standby");
		check_true(fxs_fsm_cancel_debounce(&ctx) == FXS_FSM_OK,
			   "storm cancel");
		t += 30U;
	}
	/* Sustained OFF_HOOK transitions at exact debounce boundary. */
	check_true(fxs_fsm_step(&ctx, OFF_HOOK, t) == FXS_FSM_OK,
		   "off-hook start");
	check_true(fxs_fsm_step(&ctx, OFF_HOOK, t + 10U) == FXS_FSM_OK,
		   "off-hook repeat keeps original start");
	check_true(fxs_fsm_step(&ctx, TICK, t + 24U) == FXS_FSM_OK,
		   "off-hook tick -1");
	check_true(ctx.state == FXS_STANDBY, "off-hook still pending");
	check_true(fxs_fsm_step(&ctx, TICK, t + 25U) == FXS_FSM_OK,
		   "off-hook tick 0");
	check_true(ctx.state == FXS_ACTIVE, "off-hook committed");

	/* Sustained ON_HOOK debounce. */
	t += 50U;
	check_true(fxs_fsm_step(&ctx, ON_HOOK, t) == FXS_FSM_OK,
		   "on-hook start");
	check_true(fxs_fsm_step(&ctx, TICK, t + 24U) == FXS_FSM_OK,
		   "on-hook tick -1");
	check_true(ctx.state == FXS_ACTIVE, "on-hook still pending");
	check_true(fxs_fsm_step(&ctx, TICK, t + 25U) == FXS_FSM_OK,
		   "on-hook tick 0");
	check_true(ctx.state == FXS_STANDBY, "on-hook committed");

	/* Ring-trip debounce across wraparound. */
	check_true(fxs_fsm_step(&ctx, RING_START, t + 30U) == FXS_FSM_OK,
		   "ring start");
	check_true(fxs_fsm_step(&ctx, RING_TRIP, t + 40U) == FXS_FSM_OK,
		   "ring trip start");
	check_true(fxs_fsm_step(&ctx, TICK, t + 51U) == FXS_FSM_OK,
		   "ring trip -1");
	check_true(ctx.state == FXS_RINGING, "ring trip pending");
	check_true(fxs_fsm_step(&ctx, TICK, t + 52U) == FXS_FSM_OK,
		   "ring trip 0");
	check_true(ctx.state == FXS_ACTIVE, "ring trip committed");
}

static __attribute__((noinline)) void test_interlock_and_guards(void)
{
	struct fxs_fsm_cfg bad = { 5001U, 10000U, 20U, 10U };
	struct fxs_line_ctx ctx;

	check_true(!fxs_fsm_cfg_valid(&bad), "bad cal timeout rejected");
	check_true(fxs_fsm_init(&ctx, &bad, 0U) == FXS_FSM_ERR_INVAL,
		   "init bad cfg fails closed");
	check_true(ctx.state == FXS_FAULT_LATCHED &&
		   ctx.output == FXS_OUT_POWER_DOWN, "bad cfg POWER_DOWN");
	check_true(fxs_fsm_step(&ctx, CLEAR_FAULT, 1U) == FXS_FSM_ERR_INTERLOCK,
		   "clear blocked while interlock bad");

	/* Bus wedge latches fault and blocks CLEAR_FAULT. */
	check_true(fxs_fsm_init(&ctx, NULL, 10U) == FXS_FSM_OK, "default init");
	check_true(fxs_fsm_check_bus_word(&ctx, 0x1234U, 11U) == FXS_FSM_OK,
		   "good bus word ok");
	check_true(fxs_fsm_check_bus_word(&ctx, 0xf1f1U, 12U) ==
		   FXS_FSM_ERR_BUS_WEDGE, "0xf1f1 wedged");
	check_true(ctx.state == FXS_FAULT_LATCHED && ctx.bus_wedged,
		   "wedge latched");
	check_true(fxs_fsm_step(&ctx, CLEAR_FAULT, 13U) ==
		   FXS_FSM_ERR_INTERLOCK, "clear blocked while wedged");
	check_true(fxs_fsm_set_interlock(&ctx, false, true) == FXS_FSM_OK,
		   "interlock cleared");
	check_true(fxs_fsm_step(&ctx, CLEAR_FAULT, 14U) == FXS_FSM_OK,
		   "clear allowed");
	check_true(ctx.state == FXS_POWER_DOWN && ctx.fault == FXS_FLT_NONE,
		   "cleared to POWER_DOWN");

	/* Null and invalid event checks + corrupt state fail-closed. */
	check_true(fxs_fsm_init(NULL, NULL, 0U) == FXS_FSM_ERR_INVAL, "null");
	check_true(fxs_fsm_step(&ctx, (enum fxs_line_event)99, 15U) ==
		   FXS_FSM_ERR_INVAL, "bad event");
	check_true(fxs_fsm_check_bus_word(&ctx, 0xffffU, 16U) ==
		   FXS_FSM_ERR_BUS_WEDGE, "0xffff wedged");
	ctx.state = (enum fxs_line_state)99;
	check_true(fxs_fsm_step(&ctx, TICK, 17U) == FXS_FSM_ERR_INVAL,
		   "corrupt state fails closed");
	check_true(ctx.state == FXS_FAULT_LATCHED &&
		   ctx.output == FXS_OUT_POWER_DOWN, "corrupt -> POWER_DOWN");

	/* Smoke-check name tables (including invalid values). */
	check_true(fxs_fsm_state_name(FXS_RINGING)[0] == 'R', "state name");
	check_true(fxs_fsm_event_name(CLEAR_FAULT)[0] == 'C', "event name");
	check_true(fxs_fsm_output_name(FXS_OUT_ACTIVE)[0] == 'A', "out name");
	check_true(fxs_fsm_fault_name(FXS_FLT_BUS_WEDGE)[0] == 'B', "flt name");
	check_true(fxs_fsm_state_name(FXS_STATE_COUNT)[0] == 'I', "bad st");
	check_true(fxs_fsm_event_name(FXS_EVENT_COUNT)[0] == 'I', "bad ev");
	check_true(fxs_fsm_output_name((enum fxs_line_output)9)[0] == 'I',
		   "bad out");
	check_true(fxs_fsm_fault_name(FXS_FLT_COUNT)[0] == 'I', "bad flt");
}

static __attribute__((noinline)) void test_fuzz_250k(void)
{
	uint64_t rng = FUZZ_SEED;
	static struct fxs_fsm_cfg cfg;
	static struct fxs_line_ctx ctx;
	uint32_t now = UINT32_MAX - 100U;
	unsigned int i;

	fxs_fsm_default_cfg(&cfg);
	check_true(fxs_fsm_init(&ctx, &cfg, now) == FXS_FSM_OK, "fuzz init");

	for (i = 0U; i < FUZZ_STEPS; i++) {
		uint64_t r = xorshift64(&rng);
		enum fxs_line_state prev = ctx.state;
		enum fxs_line_event ev = (enum fxs_line_event)(r % 12ULL);
		uint32_t step_ms = (uint32_t)((r >> 8) % 6000ULL);
		enum fxs_fsm_rc rc;

		if ((r & 0x3fULL) == 0ULL)
			fxs_fsm_set_interlock(&ctx,
					      ((r >> 20) & 1ULL) != 0ULL,
					      ((r >> 21) & 1ULL) != 0ULL);
		now += step_ms;
		rc = fxs_fsm_step(&ctx, ev, now);

		if (!fxs_fsm_ctx_valid(&ctx) ||
		    (ctx.state == FXS_FAULT_LATCHED &&
		     ctx.output != FXS_OUT_POWER_DOWN) ||
		    (rc == FXS_FSM_ERR_STATE && ctx.state != prev) ||
		    (rc == FXS_FSM_ERR_INTERLOCK &&
		     ctx.state != FXS_FAULT_LATCHED)) {
			fprintf(stderr,
				"FAIL: fuzz invariant broken seed=0x%" PRIx64
				" step=%u state=%s ev=%s rc=%d\n",
				(uint64_t)FUZZ_SEED, i,
				fxs_fsm_state_name(ctx.state),
				fxs_fsm_event_name(ev), (int)rc);
			g_failures++;
			return;
		}
	}
	g_checks++;
}

int main(void)
{
	test_cartesian_table();
	test_timeouts_and_wraparound();
	test_debounce_and_toggle_storm();
	test_interlock_and_guards();
	test_fuzz_250k();

	if (g_failures != 0U) {
		fprintf(stderr, "FAILED: %u / %u checks failed\n",
			g_failures, g_checks);
		return EXIT_FAILURE;
	}
	printf("PASS: %u checks (including %u fuzz steps, seed=0x%" PRIx64
	       ")\n", g_checks, FUZZ_STEPS, (uint64_t)FUZZ_SEED);
	return EXIT_SUCCESS;
}
