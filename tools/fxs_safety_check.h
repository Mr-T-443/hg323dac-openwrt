/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Freestanding pure-C11 FXS electrical and state-machine safety guard for
 * HG323DAC IC12 (MaxLinear SLLU4 / DUSLIC XS) offline prep and driver reuse.
 *
 * Zero dynamic allocation, zero libc calls, zero proprietary firmware/coeff
 * bytes. Safe to compile in host C11 tests, freestanding objects, or Linux
 * kernel drivers (under __KERNEL__).
 *
 * Proven DUSLIC XS safety invariants incorporated:
 *   - Explicit 5-state FSM (POWER_DOWN, STANDBY, ACTIVE, RINGING,
 *     FAULT_LATCHED); no implicit boolean state machines.
 *   - Hard electrical caps: ring burst <= 10000 ms (test mode <= 3000 ms),
 *     calibration timeout <= 5000 ms.
 *   - Mandatory fail-closed transition to LF_POWER_DOWN + FAULT_LATCHED on
 *     timeout, bus wedge (0xf1f1 / 0xffff), or DC/DC fault.
 *   - Only explicit COLD_RESET exits FAULT_LATCHED (always to POWER_DOWN).
 *   - Overflow-safe u32 modular wraparound and saturating u64 elapsed checks.
 *   - DUSLIC XS DXS_REG_MBX_DATA (0x14) SPI write cap: <= 4 payload bytes.
 */

#ifndef HG323DAC_FXS_SAFETY_CHECK_H
#define HG323DAC_FXS_SAFETY_CHECK_H

#ifdef __KERNEL__
#include <linux/stddef.h>
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

/* Hard electrical and protocol safety ceilings (milliseconds / bytes / u16). */
#define FXS_SAFE_MAX_RING_BURST_MS	10000U
#define FXS_SAFE_TEST_RING_CAP_MS	3000U
#define FXS_SAFE_CAL_TIMEOUT_MS		5000U
#define FXS_SAFE_SPI_MAX_DATA_BYTES	4U
#define FXS_SAFE_BUS_WEDGED_F1		0xf1f1U
#define FXS_SAFE_BUS_WEDGED_FF		0xffffU

_Static_assert(FXS_SAFE_MAX_RING_BURST_MS <= 10000U, "ring burst hard cap");
_Static_assert(FXS_SAFE_TEST_RING_CAP_MS <= 3000U, "test ring cap");
_Static_assert(FXS_SAFE_TEST_RING_CAP_MS <= FXS_SAFE_MAX_RING_BURST_MS,
	       "test cap within hard cap");
_Static_assert(FXS_SAFE_CAL_TIMEOUT_MS <= 5000U, "calibration timeout hard cap");
_Static_assert(FXS_SAFE_SPI_MAX_DATA_BYTES == 4U, "DXS MBX_DATA <= 4 B");

enum fxs_safe_state {
	FXS_SAFE_ST_POWER_DOWN = 0,
	FXS_SAFE_ST_STANDBY = 1,
	FXS_SAFE_ST_ACTIVE = 2,
	FXS_SAFE_ST_RINGING = 3,
	FXS_SAFE_ST_FAULT_LATCHED = 4,
	FXS_SAFE_ST_COUNT = 5,
};

enum fxs_safe_linefeed {
	FXS_SAFE_LF_POWER_DOWN = 0,
	FXS_SAFE_LF_STANDBY = 1,
	FXS_SAFE_LF_ACTIVE = 2,
	FXS_SAFE_LF_RINGING = 3,
};

enum fxs_safe_cal_state {
	FXS_SAFE_CAL_IDLE = 0,
	FXS_SAFE_CAL_RUNNING = 1,
	FXS_SAFE_CAL_DONE = 2,
	FXS_SAFE_CAL_COUNT = 3,
};

enum fxs_safe_fault {
	FXS_SAFE_FLT_NONE = 0,
	FXS_SAFE_FLT_CAL_TIMEOUT = 1,
	FXS_SAFE_FLT_RING_TIMEOUT = 2,
	FXS_SAFE_FLT_BUS_WEDGE = 3,
	FXS_SAFE_FLT_DCDC = 4,
	FXS_SAFE_FLT_TIMEOUT = 5,
	FXS_SAFE_FLT_CORRUPT_STATE = 6,
	FXS_SAFE_FLT_COUNT = 7,
};

enum fxs_safe_event {
	FXS_SAFE_EV_CAL_START = 0,
	FXS_SAFE_EV_CAL_OK = 1,
	FXS_SAFE_EV_OFF_HOOK = 2,
	FXS_SAFE_EV_ON_HOOK = 3,
	FXS_SAFE_EV_RING_START = 4,
	FXS_SAFE_EV_RING_STOP = 5,
	FXS_SAFE_EV_POWER_DOWN = 6,
	FXS_SAFE_EV_TIMEOUT = 7,
	FXS_SAFE_EV_BUS_WEDGE = 8,
	FXS_SAFE_EV_DCDC_FAULT = 9,
	FXS_SAFE_EV_COLD_RESET = 10,
	FXS_SAFE_EV_TICK = 11,
	FXS_SAFE_EV_COUNT = 12,
};

enum fxs_safe_rc {
	FXS_SAFE_OK = 0,
	FXS_SAFE_ERR_INVAL = -22,
	FXS_SAFE_ERR_RANGE = -34,
	FXS_SAFE_ERR_STATE = -1,
	FXS_SAFE_ERR_TIMEOUT = -110,
	FXS_SAFE_ERR_BUS_WEDGE = -5,
};

struct fxs_safe_cfg {
	uint32_t max_ring_burst_ms;
	uint32_t cal_timeout_ms;
	bool test_mode;
};

struct fxs_safe_ctx {
	enum fxs_safe_state state;
	enum fxs_safe_linefeed linefeed;
	enum fxs_safe_cal_state cal_state;
	enum fxs_safe_fault fault;
	uint32_t max_ring_burst_ms;
	uint32_t cal_timeout_ms;
	uint32_t entered_ms;
	uint32_t ring_limit_ms;
	bool test_mode;
};

/* Overflow-safe elapsed-time checks (u32 modular wrap + u64 fail-closed). */
uint32_t fxs_safe_elapsed_u32(uint32_t now_ms, uint32_t start_ms);
bool fxs_safe_expired_u32(uint32_t now_ms, uint32_t start_ms,
			  uint32_t limit_ms);
bool fxs_safe_elapsed_u64(uint64_t now_ms, uint64_t start_ms,
			  uint64_t *delta_out);
bool fxs_safe_expired_u64(uint64_t now_ms, uint64_t start_ms,
			  uint64_t limit_ms);

/* Electrical cap and bus-level guards. */
uint32_t fxs_safe_ring_ceiling_ms(bool test_mode);
bool fxs_safe_ring_ms_valid(uint64_t duration_ms, bool test_mode);
bool fxs_safe_cal_ms_valid(uint64_t timeout_ms);
bool fxs_safe_reg_is_wedged(uint16_t word);
bool fxs_safe_spi_mbx_len_valid(size_t payload_bytes);
bool fxs_safe_cfg_valid(const struct fxs_safe_cfg *cfg);

/* State-machine initialization, inspection, transition validation, stepping. */
enum fxs_safe_rc fxs_safe_init(struct fxs_safe_ctx *ctx,
			       const struct fxs_safe_cfg *cfg,
			       uint32_t now_ms);
bool fxs_safe_ctx_valid(const struct fxs_safe_ctx *ctx);
bool fxs_safe_validate_transition(enum fxs_safe_state from,
				  enum fxs_safe_event ev,
				  enum fxs_safe_state *to_out);
bool fxs_safe_edge_allowed(enum fxs_safe_state from, enum fxs_safe_state to);
enum fxs_safe_rc fxs_safe_step(struct fxs_safe_ctx *ctx,
			       enum fxs_safe_event ev,
			       uint32_t now_ms,
			       uint64_t arg_ms);
enum fxs_safe_rc fxs_safe_check_bus_word(struct fxs_safe_ctx *ctx,
					 uint16_t word,
					 uint32_t now_ms);
const char *fxs_safe_state_name(enum fxs_safe_state st);
const char *fxs_safe_fault_name(enum fxs_safe_fault flt);
const char *fxs_safe_event_name(enum fxs_safe_event ev);

#endif /* HG323DAC_FXS_SAFETY_CHECK_H */
