/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Freestanding pure-C11 explicit FXS line state machine for HG323DAC IC12
 * (MaxLinear SLLU4 / DUSLIC XS) offline prep and future driver reuse.
 *
 * Zero dynamic allocation, zero libc calls, zero proprietary firmware or
 * coefficient bytes. Safe to compile in host C11 tests, freestanding objects
 * (-ffreestanding -fno-builtin), or Linux kernel drivers (under __KERNEL__).
 *
 * Key safety invariants:
 *   - Explicit 6-state FSM: FXS_POWER_DOWN, FXS_CALIBRATING, FXS_STANDBY,
 *     FXS_ACTIVE, FXS_RINGING, FXS_FAULT_LATCHED.
 *   - Explicit 12-event vocabulary with static transition table; zero
 *     illegal transitions (invalid event returns an explicit error code and
 *     leaves the current safe state intact).
 *   - Unsigned u32 wraparound-safe monotonic millisecond elapsed checks.
 *   - Hard 5000 ms calibration timeout -> FXS_FAULT_LATCHED (output
 *     FXS_OUT_POWER_DOWN).
 *   - Hard 10000 ms ring burst cap -> auto-stop to FXS_STANDBY.
 *   - Configurable hook and ring-trip debounce windows (ms).
 *   - CLEAR_FAULT requires explicit bus-wedge clear AND safety interlock ok.
 */

#ifndef HG323DAC_FXS_LINE_FSM_H
#define HG323DAC_FXS_LINE_FSM_H

#ifdef __KERNEL__
#include <linux/stddef.h>
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

/* Hard electrical and timing ceilings (milliseconds). */
#define FXS_FSM_CAL_TIMEOUT_MS		5000U
#define FXS_FSM_MAX_RING_MS		10000U
#define FXS_FSM_MAX_DEBOUNCE_MS		500U
#define FXS_FSM_DEFAULT_HOOK_DEB_MS	20U
#define FXS_FSM_DEFAULT_RING_TRIP_DEB_MS	10U

/* DUSLIC XS SPI bus-wedge sentinel readback words. */
#define FXS_FSM_BUS_WEDGED_F1		0xf1f1U
#define FXS_FSM_BUS_WEDGED_FF		0xffffU

_Static_assert(FXS_FSM_CAL_TIMEOUT_MS == 5000U, "calibration timeout = 5000 ms");
_Static_assert(FXS_FSM_MAX_RING_MS == 10000U, "ring burst cap = 10000 ms");
_Static_assert(FXS_FSM_DEFAULT_HOOK_DEB_MS <= FXS_FSM_MAX_DEBOUNCE_MS,
	       "default hook debounce within ceiling");
_Static_assert(FXS_FSM_DEFAULT_RING_TRIP_DEB_MS <= FXS_FSM_MAX_DEBOUNCE_MS,
	       "default ring-trip debounce within ceiling");

enum fxs_line_state {
	FXS_POWER_DOWN = 0,
	FXS_CALIBRATING = 1,
	FXS_STANDBY = 2,
	FXS_ACTIVE = 3,
	FXS_RINGING = 4,
	FXS_FAULT_LATCHED = 5,
	FXS_STATE_COUNT = 6,
};

enum fxs_line_event {
	INIT_OK = 0,
	CAL_START = 1,
	CAL_DONE = 2,
	CAL_FAIL = 3,
	OFF_HOOK = 4,
	ON_HOOK = 5,
	RING_START = 6,
	RING_STOP = 7,
	RING_TRIP = 8,
	TICK = 9,
	FAULT = 10,
	CLEAR_FAULT = 11,
	FXS_EVENT_COUNT = 12,
};

enum fxs_line_output {
	FXS_OUT_POWER_DOWN = 0,
	FXS_OUT_CALIBRATING = 1,
	FXS_OUT_STANDBY = 2,
	FXS_OUT_ACTIVE = 3,
	FXS_OUT_RINGING = 4,
};

enum fxs_line_fault {
	FXS_FLT_NONE = 0,
	FXS_FLT_CAL_TIMEOUT = 1,
	FXS_FLT_CAL_FAIL = 2,
	FXS_FLT_BUS_WEDGE = 3,
	FXS_FLT_EXTERNAL = 4,
	FXS_FLT_CORRUPT_STATE = 5,
	FXS_FLT_COUNT = 6,
};

enum fxs_pending_kind {
	FXS_PEND_NONE = 0,
	FXS_PEND_OFF_HOOK = 1,
	FXS_PEND_ON_HOOK = 2,
	FXS_PEND_RING_TRIP = 3,
	FXS_PEND_COUNT = 4,
};

enum fxs_fsm_rc {
	FXS_FSM_OK = 0,
	FXS_FSM_ERR_INVAL = -22,
	FXS_FSM_ERR_STATE = -1,
	FXS_FSM_ERR_TIMEOUT = -110,
	FXS_FSM_ERR_INTERLOCK = -16,
	FXS_FSM_ERR_BUS_WEDGE = -5,
};

struct fxs_fsm_cfg {
	uint32_t cal_timeout_ms;
	uint32_t max_ring_ms;
	uint32_t hook_debounce_ms;
	uint32_t ring_trip_debounce_ms;
};

struct fxs_line_ctx {
	enum fxs_line_state state;
	enum fxs_line_output output;
	enum fxs_line_fault fault;
	enum fxs_pending_kind pending;
	struct fxs_fsm_cfg cfg;
	uint32_t state_entered_ms;
	uint32_t pending_since_ms;
	uint32_t ring_auto_stops;
	bool init_ok;
	bool bus_wedged;
	bool safety_interlock_ok;
};

/* Unsigned 32-bit wraparound-safe monotonic millisecond helpers. */
uint32_t fxs_fsm_elapsed_u32(uint32_t now_ms, uint32_t start_ms);
bool fxs_fsm_expired_u32(uint32_t now_ms, uint32_t start_ms, uint32_t limit_ms);

/* Configuration, bus-wedge guard, and context validation. */
void fxs_fsm_default_cfg(struct fxs_fsm_cfg *cfg);
bool fxs_fsm_cfg_valid(const struct fxs_fsm_cfg *cfg);
bool fxs_fsm_word_is_wedged(uint16_t word);
bool fxs_fsm_ctx_valid(const struct fxs_line_ctx *ctx);

/* State-machine lifecycle and stepping. */
enum fxs_fsm_rc fxs_fsm_init(struct fxs_line_ctx *ctx,
			     const struct fxs_fsm_cfg *cfg,
			     uint32_t now_ms);
bool fxs_fsm_validate_transition(enum fxs_line_state from,
				 enum fxs_line_event ev,
				 enum fxs_line_state *to_out);
enum fxs_fsm_rc fxs_fsm_step(struct fxs_line_ctx *ctx,
			     enum fxs_line_event ev,
			     uint32_t now_ms);
enum fxs_fsm_rc fxs_fsm_set_interlock(struct fxs_line_ctx *ctx,
				      bool bus_wedged,
				      bool safety_interlock_ok);
enum fxs_fsm_rc fxs_fsm_cancel_debounce(struct fxs_line_ctx *ctx);
enum fxs_fsm_rc fxs_fsm_check_bus_word(struct fxs_line_ctx *ctx,
				       uint16_t word,
				       uint32_t now_ms);

/* Diagnostic enum-to-string helpers. */
const char *fxs_fsm_state_name(enum fxs_line_state st);
const char *fxs_fsm_event_name(enum fxs_line_event ev);
const char *fxs_fsm_output_name(enum fxs_line_output out);
const char *fxs_fsm_fault_name(enum fxs_line_fault flt);

#endif /* HG323DAC_FXS_LINE_FSM_H */
