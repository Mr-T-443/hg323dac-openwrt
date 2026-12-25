// SPDX-License-Identifier: GPL-2.0-only
/*
 * Freestanding pure-C11 explicit FXS line state machine for HG323DAC IC12
 * (MaxLinear SLLU4 / DUSLIC XS).
 *
 * Table encoding: 0 = rejected/illegal, (target_state + 1U) = permitted.
 */

#include "fxs_line_fsm.h"

#define FXS_T(st)	((uint8_t)((st) + 1U))

static const uint8_t fxs_fsm_trans[FXS_STATE_COUNT][FXS_EVENT_COUNT] = {
	[FXS_POWER_DOWN] = {
		[INIT_OK]     = FXS_T(FXS_POWER_DOWN),
		[CAL_START]   = FXS_T(FXS_CALIBRATING),
		[TICK]        = FXS_T(FXS_POWER_DOWN),
		[FAULT]       = FXS_T(FXS_FAULT_LATCHED),
	},
	[FXS_CALIBRATING] = {
		[CAL_DONE]    = FXS_T(FXS_STANDBY),
		[CAL_FAIL]    = FXS_T(FXS_FAULT_LATCHED),
		[TICK]        = FXS_T(FXS_CALIBRATING),
		[FAULT]       = FXS_T(FXS_FAULT_LATCHED),
	},
	[FXS_STANDBY] = {
		[CAL_START]   = FXS_T(FXS_CALIBRATING),
		[OFF_HOOK]    = FXS_T(FXS_ACTIVE),
		[RING_START]  = FXS_T(FXS_RINGING),
		[TICK]        = FXS_T(FXS_STANDBY),
		[FAULT]       = FXS_T(FXS_FAULT_LATCHED),
	},
	[FXS_ACTIVE] = {
		[ON_HOOK]     = FXS_T(FXS_STANDBY),
		[TICK]        = FXS_T(FXS_ACTIVE),
		[FAULT]       = FXS_T(FXS_FAULT_LATCHED),
	},
	[FXS_RINGING] = {
		[RING_STOP]   = FXS_T(FXS_STANDBY),
		[RING_TRIP]   = FXS_T(FXS_ACTIVE),
		[TICK]        = FXS_T(FXS_RINGING),
		[FAULT]       = FXS_T(FXS_FAULT_LATCHED),
	},
	[FXS_FAULT_LATCHED] = {
		[TICK]        = FXS_T(FXS_FAULT_LATCHED),
		[FAULT]       = FXS_T(FXS_FAULT_LATCHED),
		[CLEAR_FAULT] = FXS_T(FXS_POWER_DOWN),
	},
};

static const enum fxs_line_output fxs_fsm_out_map[FXS_STATE_COUNT] = {
	[FXS_POWER_DOWN]    = FXS_OUT_POWER_DOWN,
	[FXS_CALIBRATING]   = FXS_OUT_CALIBRATING,
	[FXS_STANDBY]       = FXS_OUT_STANDBY,
	[FXS_ACTIVE]        = FXS_OUT_ACTIVE,
	[FXS_RINGING]       = FXS_OUT_RINGING,
	[FXS_FAULT_LATCHED] = FXS_OUT_POWER_DOWN,
};

uint32_t fxs_fsm_elapsed_u32(uint32_t now_ms, uint32_t start_ms)
{
	return (uint32_t)(now_ms - start_ms);
}

bool fxs_fsm_expired_u32(uint32_t now_ms, uint32_t start_ms, uint32_t limit_ms)
{
	return fxs_fsm_elapsed_u32(now_ms, start_ms) >= limit_ms;
}

void fxs_fsm_default_cfg(struct fxs_fsm_cfg *cfg)
{
	if (!cfg)
		return;
	cfg->cal_timeout_ms = FXS_FSM_CAL_TIMEOUT_MS;
	cfg->max_ring_ms = FXS_FSM_MAX_RING_MS;
	cfg->hook_debounce_ms = FXS_FSM_DEFAULT_HOOK_DEB_MS;
	cfg->ring_trip_debounce_ms = FXS_FSM_DEFAULT_RING_TRIP_DEB_MS;
}

bool fxs_fsm_cfg_valid(const struct fxs_fsm_cfg *cfg)
{
	if (!cfg)
		return false;
	if (cfg->cal_timeout_ms == 0U ||
	    cfg->cal_timeout_ms > FXS_FSM_CAL_TIMEOUT_MS)
		return false;
	if (cfg->max_ring_ms == 0U ||
	    cfg->max_ring_ms > FXS_FSM_MAX_RING_MS)
		return false;
	if (cfg->hook_debounce_ms > FXS_FSM_MAX_DEBOUNCE_MS ||
	    cfg->ring_trip_debounce_ms > FXS_FSM_MAX_DEBOUNCE_MS)
		return false;
	return true;
}

bool fxs_fsm_word_is_wedged(uint16_t word)
{
	return word == FXS_FSM_BUS_WEDGED_F1 || word == FXS_FSM_BUS_WEDGED_FF;
}

static void fxs_fsm_enter_state(struct fxs_line_ctx *ctx,
				enum fxs_line_state st,
				uint32_t now_ms)
{
	ctx->state = st;
	ctx->output = fxs_fsm_out_map[st];
	ctx->state_entered_ms = now_ms;
	ctx->pending = FXS_PEND_NONE;
	ctx->pending_since_ms = now_ms;
}

static void fxs_fsm_latch_fault(struct fxs_line_ctx *ctx,
				enum fxs_line_fault flt,
				uint32_t now_ms)
{
	if (ctx->state != FXS_FAULT_LATCHED || ctx->fault == FXS_FLT_NONE)
		ctx->fault = flt;
	fxs_fsm_enter_state(ctx, FXS_FAULT_LATCHED, now_ms);
}

static enum fxs_fsm_rc fxs_fsm_handle_corrupt(struct fxs_line_ctx *ctx,
					      uint32_t now_ms)
{
	fxs_fsm_default_cfg(&ctx->cfg);
	ctx->safety_interlock_ok = false;
	fxs_fsm_latch_fault(ctx, FXS_FLT_CORRUPT_STATE, now_ms);
	return FXS_FSM_ERR_INVAL;
}

static bool fxs_fsm_pending_valid(const struct fxs_line_ctx *ctx)
{
	if (ctx->pending == FXS_PEND_NONE)
		return true;
	if (ctx->pending == FXS_PEND_OFF_HOOK)
		return ctx->state == FXS_STANDBY;
	if (ctx->pending == FXS_PEND_ON_HOOK)
		return ctx->state == FXS_ACTIVE;
	if (ctx->pending == FXS_PEND_RING_TRIP)
		return ctx->state == FXS_RINGING;
	return false;
}

bool fxs_fsm_ctx_valid(const struct fxs_line_ctx *ctx)
{
	if (!ctx)
		return false;
	if ((unsigned int)ctx->state >= (unsigned int)FXS_STATE_COUNT)
		return false;
	if ((unsigned int)ctx->fault >= (unsigned int)FXS_FLT_COUNT)
		return false;
	if (ctx->output != fxs_fsm_out_map[ctx->state])
		return false;
	if (ctx->state == FXS_FAULT_LATCHED && ctx->fault == FXS_FLT_NONE)
		return false;
	if (!fxs_fsm_cfg_valid(&ctx->cfg))
		return false;
	return fxs_fsm_pending_valid(ctx);
}

enum fxs_fsm_rc fxs_fsm_init(struct fxs_line_ctx *ctx,
			     const struct fxs_fsm_cfg *cfg,
			     uint32_t now_ms)
{
	if (!ctx)
		return FXS_FSM_ERR_INVAL;
	fxs_fsm_default_cfg(&ctx->cfg);
	ctx->ring_auto_stops = 0U;
	ctx->init_ok = false;
	ctx->bus_wedged = false;
	ctx->safety_interlock_ok = true;
	ctx->fault = FXS_FLT_NONE;
	if (cfg && !fxs_fsm_cfg_valid(cfg)) {
		ctx->safety_interlock_ok = false;
		fxs_fsm_latch_fault(ctx, FXS_FLT_CORRUPT_STATE, now_ms);
		return FXS_FSM_ERR_INVAL;
	}
	if (cfg)
		ctx->cfg = *cfg;
	fxs_fsm_enter_state(ctx, FXS_POWER_DOWN, now_ms);
	return FXS_FSM_OK;
}

bool fxs_fsm_validate_transition(enum fxs_line_state from,
				 enum fxs_line_event ev,
				 enum fxs_line_state *to_out)
{
	uint8_t enc;

	if ((unsigned int)from >= (unsigned int)FXS_STATE_COUNT ||
	    (unsigned int)ev >= (unsigned int)FXS_EVENT_COUNT)
		return false;
	enc = fxs_fsm_trans[from][ev];
	if (enc == 0U)
		return false;
	if (to_out)
		*to_out = (enum fxs_line_state)(enc - 1U);
	return true;
}

static enum fxs_fsm_rc fxs_fsm_handle_tick_pending(struct fxs_line_ctx *ctx,
						   uint32_t now_ms)
{
	uint32_t deb_ms;

	if (ctx->pending == FXS_PEND_NONE)
		return FXS_FSM_OK;
	deb_ms = (ctx->pending == FXS_PEND_RING_TRIP) ?
			 ctx->cfg.ring_trip_debounce_ms :
			 ctx->cfg.hook_debounce_ms;
	if (!fxs_fsm_expired_u32(now_ms, ctx->pending_since_ms, deb_ms))
		return FXS_FSM_OK;
	if (ctx->pending == FXS_PEND_ON_HOOK)
		fxs_fsm_enter_state(ctx, FXS_STANDBY, now_ms);
	else
		fxs_fsm_enter_state(ctx, FXS_ACTIVE, now_ms);
	return FXS_FSM_OK;
}

static enum fxs_fsm_rc fxs_fsm_handle_tick(struct fxs_line_ctx *ctx,
					   uint32_t now_ms)
{
	if (ctx->state == FXS_CALIBRATING &&
	    fxs_fsm_expired_u32(now_ms, ctx->state_entered_ms,
				ctx->cfg.cal_timeout_ms)) {
		fxs_fsm_latch_fault(ctx, FXS_FLT_CAL_TIMEOUT, now_ms);
		return FXS_FSM_ERR_TIMEOUT;
	}
	if (ctx->state == FXS_RINGING &&
	    fxs_fsm_expired_u32(now_ms, ctx->state_entered_ms,
				ctx->cfg.max_ring_ms)) {
		ctx->ring_auto_stops++;
		fxs_fsm_enter_state(ctx, FXS_STANDBY, now_ms);
		return FXS_FSM_OK;
	}
	return fxs_fsm_handle_tick_pending(ctx, now_ms);
}

static enum fxs_fsm_rc fxs_fsm_request_debounced(struct fxs_line_ctx *ctx,
						 enum fxs_pending_kind kind,
						 enum fxs_line_state target,
						 uint32_t deb_ms,
						 uint32_t now_ms)
{
	if (deb_ms == 0U) {
		fxs_fsm_enter_state(ctx, target, now_ms);
		return FXS_FSM_OK;
	}
	if (ctx->pending != kind) {
		ctx->pending = kind;
		ctx->pending_since_ms = now_ms;
	}
	return FXS_FSM_OK;
}

static enum fxs_fsm_rc fxs_fsm_handle_clear_fault(struct fxs_line_ctx *ctx,
						  uint32_t now_ms)
{
	if (ctx->bus_wedged || !ctx->safety_interlock_ok)
		return FXS_FSM_ERR_INTERLOCK;
	ctx->fault = FXS_FLT_NONE;
	fxs_fsm_enter_state(ctx, FXS_POWER_DOWN, now_ms);
	return FXS_FSM_OK;
}

static enum fxs_fsm_rc fxs_fsm_apply_cal(struct fxs_line_ctx *ctx,
					 enum fxs_line_event ev,
					 uint32_t now_ms)
{
	if (ev == CAL_START) {
		fxs_fsm_enter_state(ctx, FXS_CALIBRATING, now_ms);
		return FXS_FSM_OK;
	}
	if (ev == CAL_FAIL) {
		fxs_fsm_latch_fault(ctx, FXS_FLT_CAL_FAIL, now_ms);
		return FXS_FSM_OK;
	}
	if (fxs_fsm_expired_u32(now_ms, ctx->state_entered_ms,
				ctx->cfg.cal_timeout_ms)) {
		fxs_fsm_latch_fault(ctx, FXS_FLT_CAL_TIMEOUT, now_ms);
		return FXS_FSM_ERR_TIMEOUT;
	}
	fxs_fsm_enter_state(ctx, FXS_STANDBY, now_ms);
	return FXS_FSM_OK;
}

static enum fxs_fsm_rc fxs_fsm_apply_event(struct fxs_line_ctx *ctx,
					   enum fxs_line_event ev,
					   enum fxs_line_state next,
					   uint32_t now_ms)
{
	if (ev == INIT_OK) {
		ctx->init_ok = true;
		return FXS_FSM_OK;
	}
	if (ev == CAL_START || ev == CAL_DONE || ev == CAL_FAIL)
		return fxs_fsm_apply_cal(ctx, ev, now_ms);
	if (ev == OFF_HOOK)
		return fxs_fsm_request_debounced(ctx, FXS_PEND_OFF_HOOK,
						 FXS_ACTIVE,
						 ctx->cfg.hook_debounce_ms,
						 now_ms);
	if (ev == ON_HOOK)
		return fxs_fsm_request_debounced(ctx, FXS_PEND_ON_HOOK,
						 FXS_STANDBY,
						 ctx->cfg.hook_debounce_ms,
						 now_ms);
	if (ev == RING_TRIP)
		return fxs_fsm_request_debounced(ctx, FXS_PEND_RING_TRIP,
						 FXS_ACTIVE,
						 ctx->cfg.ring_trip_debounce_ms,
						 now_ms);
	fxs_fsm_enter_state(ctx, next, now_ms);
	return FXS_FSM_OK;
}

enum fxs_fsm_rc fxs_fsm_step(struct fxs_line_ctx *ctx,
			     enum fxs_line_event ev,
			     uint32_t now_ms)
{
	enum fxs_line_state next = FXS_FAULT_LATCHED;

	if (!ctx)
		return FXS_FSM_ERR_INVAL;
	if (!fxs_fsm_ctx_valid(ctx))
		return fxs_fsm_handle_corrupt(ctx, now_ms);
	if ((unsigned int)ev >= (unsigned int)FXS_EVENT_COUNT)
		return FXS_FSM_ERR_INVAL;
	if (!fxs_fsm_validate_transition(ctx->state, ev, &next))
		return FXS_FSM_ERR_STATE;
	if (ev == TICK)
		return fxs_fsm_handle_tick(ctx, now_ms);
	if (ev == FAULT) {
		fxs_fsm_latch_fault(ctx, FXS_FLT_EXTERNAL, now_ms);
		return FXS_FSM_OK;
	}
	if (ev == CLEAR_FAULT)
		return fxs_fsm_handle_clear_fault(ctx, now_ms);
	return fxs_fsm_apply_event(ctx, ev, next, now_ms);
}

enum fxs_fsm_rc fxs_fsm_set_interlock(struct fxs_line_ctx *ctx,
				      bool bus_wedged,
				      bool safety_interlock_ok)
{
	if (!ctx)
		return FXS_FSM_ERR_INVAL;
	ctx->bus_wedged = bus_wedged;
	ctx->safety_interlock_ok = safety_interlock_ok;
	return FXS_FSM_OK;
}

enum fxs_fsm_rc fxs_fsm_cancel_debounce(struct fxs_line_ctx *ctx)
{
	if (!ctx)
		return FXS_FSM_ERR_INVAL;
	ctx->pending = FXS_PEND_NONE;
	return FXS_FSM_OK;
}

enum fxs_fsm_rc fxs_fsm_check_bus_word(struct fxs_line_ctx *ctx,
				       uint16_t word,
				       uint32_t now_ms)
{
	if (!ctx)
		return FXS_FSM_ERR_INVAL;
	if (!fxs_fsm_ctx_valid(ctx))
		return fxs_fsm_handle_corrupt(ctx, now_ms);
	if (!fxs_fsm_word_is_wedged(word))
		return FXS_FSM_OK;
	ctx->bus_wedged = true;
	fxs_fsm_latch_fault(ctx, FXS_FLT_BUS_WEDGE, now_ms);
	return FXS_FSM_ERR_BUS_WEDGE;
}

const char *fxs_fsm_state_name(enum fxs_line_state st)
{
	static const char *const names[FXS_STATE_COUNT] = {
		"POWER_DOWN", "CALIBRATING", "STANDBY",
		"ACTIVE", "RINGING", "FAULT_LATCHED",
	};

	if ((unsigned int)st >= (unsigned int)FXS_STATE_COUNT)
		return "INVALID";
	return names[st];
}

const char *fxs_fsm_event_name(enum fxs_line_event ev)
{
	static const char *const names[FXS_EVENT_COUNT] = {
		"INIT_OK", "CAL_START", "CAL_DONE", "CAL_FAIL",
		"OFF_HOOK", "ON_HOOK", "RING_START", "RING_STOP",
		"RING_TRIP", "TICK", "FAULT", "CLEAR_FAULT",
	};

	if ((unsigned int)ev >= (unsigned int)FXS_EVENT_COUNT)
		return "INVALID";
	return names[ev];
}

const char *fxs_fsm_output_name(enum fxs_line_output out)
{
	static const char *const names[5] = {
		"POWER_DOWN", "CALIBRATING", "STANDBY", "ACTIVE", "RINGING",
	};

	if ((unsigned int)out >= 5U)
		return "INVALID";
	return names[out];
}

const char *fxs_fsm_fault_name(enum fxs_line_fault flt)
{
	static const char *const names[FXS_FLT_COUNT] = {
		"NONE", "CAL_TIMEOUT", "CAL_FAIL",
		"BUS_WEDGE", "EXTERNAL", "CORRUPT_STATE",
	};

	if ((unsigned int)flt >= (unsigned int)FXS_FLT_COUNT)
		return "INVALID";
	return names[flt];
}
