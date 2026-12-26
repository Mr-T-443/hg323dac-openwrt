/* SPDX-FileCopyrightText: 2026 The odi-oss contributors */
/* SPDX-License-Identifier: GPL-2.0-or-later */

/* The status of oamd as text: what `oamd -s` prints, a key and its value a
 * line. The daemon writes it to its status file whenever something
 * changes; this is the half of that which makes the text, apart from the
 * half that asks the kernel and writes the file (main.c), so that the
 * keys and what stands behind them can be held to on the host
 * (test/epon_status_test.c). No syscall, no clock.
 */
#ifndef ODI_EPON_STATUS_H
#define ODI_EPON_STATUS_H

#include "link.h"
#include "oui/ctc.h"
#include "oui/tk.h"
#include "oui/kt.h"
#include "oui/pmc.h"
#include "oui/dasan.h"
#include "oui/gcom.h"
#include "oui/cortina.h"

struct status_in {
	const char *state;              /* "up", "no-signal", ... */
	const uint8_t *mac;             /* of the link */
	/* What the kernel says of the line, and of the link, when it could
	 * be asked. */
	int line_known;
	uint32_t signal, laser, host_link;
	int llid_known;
	uint32_t registered, llid;
	uint32_t reg_events, reg_no_oam_streak;
	uint32_t sample_mono_s, sample_mono_ms, writer_pid;
	const char *last_reset_reason;
	const struct oam_link *link;
	const struct ctc *ctc;
	const struct tk *tk;
	const struct kt *kt;
	const struct pmc *pmc;
	const struct dasan *dasan;
	const struct gcom *gcom;
	const struct cortina *cortina;
};

/* The text into buf (max bytes, NUL ended, cut when it does not fit): its
 * length. */
unsigned status_text(const struct status_in *in, char *buf, unsigned max);

/* Validate snapshot monotonic timestamp and writer PID (no syscalls).
 * Returns 0 if fresh, -1 if missing/malformed, -2 if stale or future. */
int status_validate(const char *text, uint32_t now_s, uint32_t max_age_s,
		    uint32_t *out_pid);

#endif
