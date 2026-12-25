// SPDX-License-Identifier: GPL-2.0-only
/*
 * Freestanding pure-C11 FXS electrical and state-machine safety guard for
 * HG323DAC IC12 (MaxLinear SLLU4 / DUSLIC XS).
 *
 * Table encoding: 0 = rejected/illegal, (target_state + 1U) = permitted.
 */

#include "fxs_safety_check.h"

#define FXS_SAFE_T(st)		((uint8_t)((st) + 1U))
#define FXS_SAFE_U64_MAX	(~((uint64_t)0U))

static const uint8_t fxs_safe_trans[FXS_SAFE_ST_COUNT][FXS_SAFE_EV_COUNT] = {
	[FXS_SAFE_ST_POWER_DOWN] = {
		[FXS_SAFE_EV_CAL_START]  = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
		[FXS_SAFE_EV_CAL_OK]     = FXS_SAFE_T(FXS_SAFE_ST_STANDBY),
		[FXS_SAFE_EV_POWER_DOWN] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
		[FXS_SAFE_EV_TIMEOUT]    = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_BUS_WEDGE]  = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_DCDC_FAULT] = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_COLD_RESET] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
	},
	[FXS_SAFE_ST_STANDBY] = {
		[FXS_SAFE_EV_OFF_HOOK]   = FXS_SAFE_T(FXS_SAFE_ST_ACTIVE),
		[FXS_SAFE_EV_RING_START] = FXS_SAFE_T(FXS_SAFE_ST_RINGING),
		[FXS_SAFE_EV_POWER_DOWN] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
		[FXS_SAFE_EV_TIMEOUT]    = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_BUS_WEDGE]  = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_DCDC_FAULT] = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_COLD_RESET] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
	},
	[FXS_SAFE_ST_ACTIVE] = {
		[FXS_SAFE_EV_ON_HOOK]    = FXS_SAFE_T(FXS_SAFE_ST_STANDBY),
		[FXS_SAFE_EV_POWER_DOWN] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
		[FXS_SAFE_EV_TIMEOUT]    = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_BUS_WEDGE]  = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_DCDC_FAULT] = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_COLD_RESET] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
	},
	[FXS_SAFE_ST_RINGING] = {
		/* Instant ring-trip on handset lift before deadline expires. */
		[FXS_SAFE_EV_OFF_HOOK]   = FXS_SAFE_T(FXS_SAFE_ST_ACTIVE),
		[FXS_SAFE_EV_RING_STOP]  = FXS_SAFE_T(FXS_SAFE_ST_STANDBY),
		[FXS_SAFE_EV_POWER_DOWN] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
		[FXS_SAFE_EV_TIMEOUT]    = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_BUS_WEDGE]  = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_DCDC_FAULT] = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_COLD_RESET] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
	},
	[FXS_SAFE_ST_FAULT_LATCHED] = {
		/* Only explicit COLD_RESET clears a latched fault. */
		[FXS_SAFE_EV_TIMEOUT]    = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_BUS_WEDGE]  = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_DCDC_FAULT] = FXS_SAFE_T(FXS_SAFE_ST_FAULT_LATCHED),
		[FXS_SAFE_EV_COLD_RESET] = FXS_SAFE_T(FXS_SAFE_ST_POWER_DOWN),
	},
};

static const enum fxs_safe_linefeed fxs_safe_lf_map[FXS_SAFE_ST_COUNT] = {
	[FXS_SAFE_ST_POWER_DOWN]    = FXS_SAFE_LF_POWER_DOWN,
	[FXS_SAFE_ST_STANDBY]       = FXS_SAFE_LF_STANDBY,
	[FXS_SAFE_ST_ACTIVE]        = FXS_SAFE_LF_ACTIVE,
	[FXS_SAFE_ST_RINGING]       = FXS_SAFE_LF_RINGING,
	[FXS_SAFE_ST_FAULT_LATCHED] = FXS_SAFE_LF_POWER_DOWN,
};

uint32_t fxs_safe_elapsed_u32(uint32_t now_ms, uint32_t start_ms)
{
	return (uint32_t)(now_ms - start_ms);
}

bool fxs_safe_expired_u32(uint32_t now_ms, uint32_t start_ms,
			  uint32_t limit_ms)
{
	return fxs_safe_elapsed_u32(now_ms, start_ms) >= limit_ms;
}

bool fxs_safe_elapsed_u64(uint64_t now_ms, uint64_t start_ms,
			  uint64_t *delta_out)
{
	if (!delta_out)
		return false;
	if (now_ms < start_ms) {
		*delta_out = FXS_SAFE_U64_MAX;
		return false;
	}
	*delta_out = now_ms - start_ms;
	return true;
}

bool fxs_safe_expired_u64(uint64_t now_ms, uint64_t start_ms,
			  uint64_t limit_ms)
{
	uint64_t delta = 0U;

	if (!fxs_safe_elapsed_u64(now_ms, start_ms, &delta))
		return true;
	return delta >= limit_ms;
}

uint32_t fxs_safe_ring_ceiling_ms(bool test_mode)
{
	return test_mode ? FXS_SAFE_TEST_RING_CAP_MS :
			   FXS_SAFE_MAX_RING_BURST_MS;
}

bool fxs_safe_ring_ms_valid(uint64_t duration_ms, bool test_mode)
{
	return duration_ms > 0U &&
	       duration_ms <= (uint64_t)fxs_safe_ring_ceiling_ms(test_mode);
}

bool fxs_safe_cal_ms_valid(uint64_t timeout_ms)
{
	return timeout_ms > 0U &&
	       timeout_ms <= (uint64_t)FXS_SAFE_CAL_TIMEOUT_MS;
}

bool fxs_safe_reg_is_wedged(uint16_t word)
{
	return word == FXS_SAFE_BUS_WEDGED_F1 || word == FXS_SAFE_BUS_WEDGED_FF;
}

bool fxs_safe_spi_mbx_len_valid(size_t payload_bytes)
{
	return payload_bytes <= (size_t)FXS_SAFE_SPI_MAX_DATA_BYTES;
}

bool fxs_safe_cfg_valid(const struct fxs_safe_cfg *cfg)
{
	if (!cfg)
		return false;
	return fxs_safe_ring_ms_valid((uint64_t)cfg->max_ring_burst_ms,
				      cfg->test_mode) &&
	       fxs_safe_cal_ms_valid((uint64_t)cfg->cal_timeout_ms);
}

static void fxs_safe_force_power_down(struct fxs_safe_ctx *ctx, uint32_t now_ms)
{
	ctx->state = FXS_SAFE_ST_POWER_DOWN;
	ctx->linefeed = FXS_SAFE_LF_POWER_DOWN;
	ctx->cal_state = FXS_SAFE_CAL_IDLE;
	ctx->fault = FXS_SAFE_FLT_NONE;
	ctx->entered_ms = now_ms;
	ctx->ring_limit_ms = 0U;
}

static void fxs_safe_latch_fault(struct fxs_safe_ctx *ctx,
				 enum fxs_safe_fault flt,
				 uint32_t now_ms)
{
	if (ctx->state != FXS_SAFE_ST_FAULT_LATCHED ||
	    ctx->fault == FXS_SAFE_FLT_NONE)
		ctx->fault = flt;
	ctx->state = FXS_SAFE_ST_FAULT_LATCHED;
	ctx->linefeed = FXS_SAFE_LF_POWER_DOWN;
	ctx->cal_state = FXS_SAFE_CAL_IDLE;
	ctx->ring_limit_ms = 0U;
	ctx->entered_ms = now_ms;
}

static enum fxs_safe_fault fxs_safe_event_fault(enum fxs_safe_event ev)
{
	if (ev == FXS_SAFE_EV_BUS_WEDGE)
		return FXS_SAFE_FLT_BUS_WEDGE;
	if (ev == FXS_SAFE_EV_DCDC_FAULT)
		return FXS_SAFE_FLT_DCDC;
	return FXS_SAFE_FLT_TIMEOUT;
}

static bool fxs_safe_cal_is_expired(const struct fxs_safe_ctx *ctx,
				    uint32_t now_ms)
{
	return ctx->state == FXS_SAFE_ST_POWER_DOWN &&
	       ctx->cal_state == FXS_SAFE_CAL_RUNNING &&
	       fxs_safe_expired_u32(now_ms, ctx->entered_ms,
				    ctx->cal_timeout_ms);
}

static bool fxs_safe_ring_is_expired(const struct fxs_safe_ctx *ctx,
				     uint32_t now_ms)
{
	return ctx->state == FXS_SAFE_ST_RINGING &&
	       fxs_safe_expired_u32(now_ms, ctx->entered_ms,
				    ctx->ring_limit_ms);
}

static enum fxs_safe_rc fxs_safe_check_deadline(struct fxs_safe_ctx *ctx,
						uint32_t now_ms)
{
	if (fxs_safe_cal_is_expired(ctx, now_ms)) {
		fxs_safe_latch_fault(ctx, FXS_SAFE_FLT_CAL_TIMEOUT, now_ms);
		return FXS_SAFE_ERR_TIMEOUT;
	}
	if (fxs_safe_ring_is_expired(ctx, now_ms)) {
		fxs_safe_latch_fault(ctx, FXS_SAFE_FLT_RING_TIMEOUT, now_ms);
		return FXS_SAFE_ERR_TIMEOUT;
	}
	return FXS_SAFE_OK;
}

enum fxs_safe_rc fxs_safe_init(struct fxs_safe_ctx *ctx,
			       const struct fxs_safe_cfg *cfg,
			       uint32_t now_ms)
{
	if (!ctx)
		return FXS_SAFE_ERR_INVAL;
	if (cfg && !fxs_safe_cfg_valid(cfg)) {
		ctx->max_ring_burst_ms = FXS_SAFE_TEST_RING_CAP_MS;
		ctx->cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS;
		ctx->test_mode = true;
		fxs_safe_latch_fault(ctx, FXS_SAFE_FLT_CORRUPT_STATE, now_ms);
		return FXS_SAFE_ERR_INVAL;
	}
	ctx->max_ring_burst_ms = cfg ? cfg->max_ring_burst_ms :
				       FXS_SAFE_MAX_RING_BURST_MS;
	ctx->cal_timeout_ms = cfg ? cfg->cal_timeout_ms :
				    FXS_SAFE_CAL_TIMEOUT_MS;
	ctx->test_mode = cfg ? cfg->test_mode : false;
	fxs_safe_force_power_down(ctx, now_ms);
	return FXS_SAFE_OK;
}

static bool fxs_safe_limits_valid(const struct fxs_safe_ctx *ctx)
{
	uint32_t ceil_ms = fxs_safe_ring_ceiling_ms(ctx->test_mode);

	if (ctx->max_ring_burst_ms == 0U || ctx->max_ring_burst_ms > ceil_ms)
		return false;
	if (!fxs_safe_cal_ms_valid((uint64_t)ctx->cal_timeout_ms))
		return false;
	if (ctx->state == FXS_SAFE_ST_RINGING)
		return ctx->ring_limit_ms > 0U &&
		       ctx->ring_limit_ms <= ctx->max_ring_burst_ms;
	return ctx->ring_limit_ms == 0U;
}

bool fxs_safe_ctx_valid(const struct fxs_safe_ctx *ctx)
{
	if (!ctx)
		return false;
	if ((unsigned int)ctx->state >= (unsigned int)FXS_SAFE_ST_COUNT)
		return false;
	if ((unsigned int)ctx->cal_state >= (unsigned int)FXS_SAFE_CAL_COUNT)
		return false;
	if ((unsigned int)ctx->fault >= (unsigned int)FXS_SAFE_FLT_COUNT)
		return false;
	if (ctx->linefeed != fxs_safe_lf_map[ctx->state])
		return false;
	if (ctx->state == FXS_SAFE_ST_FAULT_LATCHED &&
	    ctx->fault == FXS_SAFE_FLT_NONE)
		return false;
	return fxs_safe_limits_valid(ctx);
}

bool fxs_safe_validate_transition(enum fxs_safe_state from,
				  enum fxs_safe_event ev,
				  enum fxs_safe_state *to_out)
{
	uint8_t encoded;

	if ((unsigned int)from >= (unsigned int)FXS_SAFE_ST_COUNT ||
	    (unsigned int)ev >= (unsigned int)FXS_SAFE_EV_COUNT)
		return false;
	if (ev == FXS_SAFE_EV_TICK) {
		if (to_out)
			*to_out = from;
		return true;
	}
	encoded = fxs_safe_trans[from][ev];
	if (encoded == 0U)
		return false;
	if (to_out)
		*to_out = (enum fxs_safe_state)(encoded - 1U);
	return true;
}

bool fxs_safe_edge_allowed(enum fxs_safe_state from, enum fxs_safe_state to)
{
	unsigned int ev;

	if ((unsigned int)from >= (unsigned int)FXS_SAFE_ST_COUNT ||
	    (unsigned int)to >= (unsigned int)FXS_SAFE_ST_COUNT)
		return false;
	for (ev = 0U; ev < (unsigned int)FXS_SAFE_EV_COUNT; ev++) {
		uint8_t enc = fxs_safe_trans[from][ev];

		if (enc != 0U && (enum fxs_safe_state)(enc - 1U) == to)
			return true;
	}
	return false;
}

static bool fxs_safe_is_fault_event(enum fxs_safe_event ev)
{
	return ev == FXS_SAFE_EV_TIMEOUT ||
	       ev == FXS_SAFE_EV_BUS_WEDGE ||
	       ev == FXS_SAFE_EV_DCDC_FAULT;
}

static enum fxs_safe_rc fxs_safe_apply_cal(struct fxs_safe_ctx *ctx,
					   enum fxs_safe_event ev,
					   uint32_t now_ms)
{
	if (ev == FXS_SAFE_EV_CAL_START) {
		if (ctx->cal_state == FXS_SAFE_CAL_RUNNING)
			return FXS_SAFE_ERR_STATE;
		ctx->cal_state = FXS_SAFE_CAL_RUNNING;
		ctx->entered_ms = now_ms;
		return FXS_SAFE_OK;
	}
	if (ctx->cal_state != FXS_SAFE_CAL_RUNNING)
		return FXS_SAFE_ERR_STATE;
	if (fxs_safe_cal_is_expired(ctx, now_ms)) {
		fxs_safe_latch_fault(ctx, FXS_SAFE_FLT_CAL_TIMEOUT, now_ms);
		return FXS_SAFE_ERR_TIMEOUT;
	}
	ctx->state = FXS_SAFE_ST_STANDBY;
	ctx->linefeed = FXS_SAFE_LF_STANDBY;
	ctx->cal_state = FXS_SAFE_CAL_DONE;
	ctx->entered_ms = now_ms;
	return FXS_SAFE_OK;
}

static enum fxs_safe_rc fxs_safe_apply_ring_start(struct fxs_safe_ctx *ctx,
						  uint32_t now_ms,
						  uint64_t arg_ms)
{
	if (arg_ms == 0U || arg_ms > (uint64_t)ctx->max_ring_burst_ms)
		return FXS_SAFE_ERR_RANGE;
	ctx->state = FXS_SAFE_ST_RINGING;
	ctx->linefeed = FXS_SAFE_LF_RINGING;
	ctx->entered_ms = now_ms;
	ctx->ring_limit_ms = (uint32_t)arg_ms;
	return FXS_SAFE_OK;
}

static enum fxs_safe_rc fxs_safe_apply_normal(struct fxs_safe_ctx *ctx,
					      enum fxs_safe_state next,
					      enum fxs_safe_event ev,
					      uint32_t now_ms,
					      uint64_t arg_ms)
{
	if (ev == FXS_SAFE_EV_CAL_START || ev == FXS_SAFE_EV_CAL_OK)
		return fxs_safe_apply_cal(ctx, ev, now_ms);
	if (ev == FXS_SAFE_EV_RING_START)
		return fxs_safe_apply_ring_start(ctx, now_ms, arg_ms);
	if (ev == FXS_SAFE_EV_POWER_DOWN || ev == FXS_SAFE_EV_COLD_RESET) {
		fxs_safe_force_power_down(ctx, now_ms);
		return FXS_SAFE_OK;
	}
	if (fxs_safe_ring_is_expired(ctx, now_ms)) {
		fxs_safe_latch_fault(ctx, FXS_SAFE_FLT_RING_TIMEOUT, now_ms);
		return FXS_SAFE_ERR_TIMEOUT;
	}
	ctx->state = next;
	ctx->linefeed = fxs_safe_lf_map[next];
	ctx->entered_ms = now_ms;
	ctx->ring_limit_ms = 0U;
	return FXS_SAFE_OK;
}

static enum fxs_safe_rc fxs_safe_handle_corrupt(struct fxs_safe_ctx *ctx,
						uint32_t now_ms)
{
	ctx->max_ring_burst_ms = FXS_SAFE_TEST_RING_CAP_MS;
	ctx->cal_timeout_ms = FXS_SAFE_CAL_TIMEOUT_MS;
	ctx->test_mode = true;
	fxs_safe_latch_fault(ctx, FXS_SAFE_FLT_CORRUPT_STATE, now_ms);
	return FXS_SAFE_ERR_INVAL;
}

enum fxs_safe_rc fxs_safe_step(struct fxs_safe_ctx *ctx,
			       enum fxs_safe_event ev,
			       uint32_t now_ms,
			       uint64_t arg_ms)
{
	enum fxs_safe_state next = FXS_SAFE_ST_FAULT_LATCHED;

	if (!ctx)
		return FXS_SAFE_ERR_INVAL;
	if (!fxs_safe_ctx_valid(ctx))
		return fxs_safe_handle_corrupt(ctx, now_ms);
	if ((unsigned int)ev >= (unsigned int)FXS_SAFE_EV_COUNT)
		return FXS_SAFE_ERR_INVAL;
	if (ev == FXS_SAFE_EV_TICK)
		return fxs_safe_check_deadline(ctx, now_ms);
	if (!fxs_safe_validate_transition(ctx->state, ev, &next))
		return FXS_SAFE_ERR_STATE;
	if (fxs_safe_is_fault_event(ev)) {
		fxs_safe_latch_fault(ctx, fxs_safe_event_fault(ev), now_ms);
		return FXS_SAFE_OK;
	}
	return fxs_safe_apply_normal(ctx, next, ev, now_ms, arg_ms);
}

enum fxs_safe_rc fxs_safe_check_bus_word(struct fxs_safe_ctx *ctx,
					 uint16_t word,
					 uint32_t now_ms)
{
	if (!ctx)
		return FXS_SAFE_ERR_INVAL;
	if (!fxs_safe_ctx_valid(ctx))
		return fxs_safe_handle_corrupt(ctx, now_ms);
	if (!fxs_safe_reg_is_wedged(word))
		return FXS_SAFE_OK;
	fxs_safe_latch_fault(ctx, FXS_SAFE_FLT_BUS_WEDGE, now_ms);
	return FXS_SAFE_ERR_BUS_WEDGE;
}

const char *fxs_safe_state_name(enum fxs_safe_state st)
{
	static const char *const names[FXS_SAFE_ST_COUNT] = {
		"POWER_DOWN", "STANDBY", "ACTIVE", "RINGING", "FAULT_LATCHED",
	};

	if ((unsigned int)st >= (unsigned int)FXS_SAFE_ST_COUNT)
		return "INVALID";
	return names[st];
}

const char *fxs_safe_fault_name(enum fxs_safe_fault flt)
{
	static const char *const names[FXS_SAFE_FLT_COUNT] = {
		"NONE", "CAL_TIMEOUT", "RING_TIMEOUT", "BUS_WEDGE",
		"DCDC", "TIMEOUT", "CORRUPT_STATE",
	};

	if ((unsigned int)flt >= (unsigned int)FXS_SAFE_FLT_COUNT)
		return "INVALID";
	return names[flt];
}

const char *fxs_safe_event_name(enum fxs_safe_event ev)
{
	static const char *const names[FXS_SAFE_EV_COUNT] = {
		"CAL_START", "CAL_OK", "OFF_HOOK", "ON_HOOK",
		"RING_START", "RING_STOP", "POWER_DOWN", "TIMEOUT",
		"BUS_WEDGE", "DCDC_FAULT", "COLD_RESET", "TICK",
	};

	if ((unsigned int)ev >= (unsigned int)FXS_SAFE_EV_COUNT)
		return "INVALID";
	return names[ev];
}
