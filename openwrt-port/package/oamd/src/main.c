/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * oamd -- IEEE 802.3ah EPON OAM daemon for DIGISOL DG-GR6011 (RTL9603CVD).
 *
 * Reuses untouched odi-oss PR #578 protocol modules (pdu.c, disc.c, link.c,
 * status.c, oui/{ctc,tk,kt,pmc,dasan,gcom,cortina,util}.c) over /dev/pon0epon.
 * Reads epon_mac and laser opt-in from /etc/config/gr6011 via UCI.
 *
 *   oamd                run daemon (uses /etc/config/gr6011 + /dev/pon0epon)
 *   oamd -s             print last status written to /var/run/oamd.status
 *   oamd -t             trace non-keepalive OAMPDUs
 *   oamd -c <dir>       override UCI config directory (for testing)
 *   oamd -d <dev>       override EPON device path (for testing)
 */
#include "cfg.h"
#include "drv.h"
#include "link.h"
#include "oui/cortina.h"
#include "oui/ctc.h"
#include "oui/dasan.h"
#include "oui/gcom.h"
#include "oui/kt.h"
#include "oui/pmc.h"
#include "oui/tk.h"
#include "status.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define OAMD_POLL_TIMEOUT_MS	50U
#define OAMD_LINE_POLL_MS	1000U
#define OAMD_STATUS_MS		5000U
#define OAMD_STATUS_MAX_AGE_S	20U
#define OAMD_STALL_LOG_MS	300000U
#define OAMD_ERR_LOG_MS		30000U
#define OAMD_STATUS_PATH	"/var/run/oamd.status"
#define OAMD_STATUS_TMP		"/var/run/oamd.status.tmp"
#define OAMD_BOSA_OK_PATH	"/var/run/hg323dac-bosa.ok"
#define OAMD_LINK_IDX		0U

static struct oam_link g_link;
static struct oam_org g_org_ctc, g_org_tk, g_org_kt;
static struct oam_org g_org_gcom, g_org_cortina, g_org_pmc, g_org_dasan;
static struct ctc g_ctc;
static struct tk g_tk;
static struct kt g_kt;
static struct gcom g_gcom;
static struct cortina g_cortina;
static struct pmc g_pmc;
static struct dasan g_dasan;
static struct ctc_cfg g_ctc_cfg;
static struct oamd_cfg g_cfg;

static int g_trace;
static int g_active = -1;
static int g_status_dirty = 1;
static uint32_t g_now;
static uint32_t g_reg_events;
static uint32_t g_reg_no_oam_streak;
static uint32_t g_last_reg_log_ms;
static uint32_t g_last_lost_links;
static uint32_t g_last_lost_log_ms;
static uint32_t g_last_rx_err_log_ms;
static uint32_t g_last_status_err_ms;
static int g_status_err_logged;
static const char *g_last_reset_reason = "none";
static volatile sig_atomic_t g_stop;
static char g_status_buf[24576];
static uint8_t g_rx_buf[RTL9603D_EPON_HDR_LEN + RTL9603D_EPON_FRAME_MAX];

static uint32_t now_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return g_now;
	return (uint32_t)ts.tv_sec * 1000U + (uint32_t)(ts.tv_nsec / 1000000L);
}

static uint32_t env_uptime(void *ctx)
{
	struct timespec ts;

	(void)ctx;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return g_now / 1000U;
	return (uint32_t)ts.tv_sec;
}

static void say(const char *msg)
{
	fprintf(stdout, "oamd: %s\n", msg);
	fflush(stdout);
	g_status_dirty = 1;
}

static void trace_frame(const char *dir, const uint8_t *frame, uint32_t len)
{
	struct oam_pdu p;
	uint32_t i, n;

	if (!g_trace || oam_parse(frame, len, &p) != 0)
		return;
	if (p.code == OAM_CODE_INFO)
		return;
	n = p.len < 48U ? p.len : 48U;
	fprintf(stdout, "oamd: %s code %02x flags %04x:", dir, p.code, p.flags);
	for (i = 0; i < n; i++)
		fprintf(stdout, " %02x", p.data[i]);
	fputc('\n', stdout);
	fflush(stdout);
}

static int hw_send(void *ctx, unsigned idx, const uint8_t *frame, uint32_t len)
{
	(void)ctx;
	trace_frame("tx", frame, len);
	return drv_send_oam(idx, frame, len);
}

static int hw_reg_start(void *ctx, unsigned idx, const uint8_t m[6])
{
	(void)ctx;
	g_status_dirty = 1;
	return drv_register(idx, m);
}

static int hw_reg_drop(void *ctx, unsigned idx)
{
	(void)ctx;
	g_status_dirty = 1;
	return drv_llid_drop(idx);
}

static int is_pow2_u32(uint32_t v)
{
	return v != 0U && (v & (v - 1U)) == 0U;
}

static void say_rc(const char *what, int rc)
{
	char msg[128];

	snprintf(msg, sizeof(msg), "%s: %s", what, strerror(rc < 0 ? -rc : rc));
	say(msg);
}

static int hw_loopback(void *ctx, unsigned idx, int on)
{
	int rc;

	(void)ctx;
	rc = drv_oam(idx, on ? RTL9603D_EPON_OAM_LOOPBACK_ON :
			       RTL9603D_EPON_OAM_LOOPBACK_OFF);
	if (rc < 0) {
		say_rc(on ? "loopback-on ioctl failed" : "loopback-off ioctl failed", rc);
		return rc;
	}
	say(on ? "OLT started remote loopback" : "remote loopback ended");
	return 0;
}

static int hw_oam_up(void *ctx, unsigned idx, int up)
{
	int rc;

	(void)ctx;
	rc = drv_oam(idx, up ? RTL9603D_EPON_OAM_UP : RTL9603D_EPON_OAM_DOWN);
	if (rc < 0) {
		say_rc(up ? "OAM_UP ioctl failed" : "OAM_DOWN ioctl failed", rc);
		return rc;
	}
	if (up)
		g_reg_no_oam_streak = 0;
	say(up ? "OAM discovery complete: OLT manages this ONU" : "OAM link down");
	return 0;
}

static const struct oam_hw g_hw_ops = {
	.send = hw_send,
	.reg_start = hw_reg_start,
	.reg_drop = hw_reg_drop,
	.loopback = hw_loopback,
	.oam_up = hw_oam_up,
};

static int env_fec_get(void *ctx, unsigned idx)
{
	int us = 0, ds = 0;

	(void)ctx; (void)idx;
	return drv_fec_get(&us, &ds) ? -1 : us;
}

static int env_fec_set(void *ctx, unsigned idx, int on)
{
	(void)ctx; (void)idx;
	return drv_fec_us_set(on);
}

static int env_churn_key(void *ctx, unsigned idx, unsigned key_idx,
			 const uint8_t key[3])
{
	(void)ctx;
	return drv_churn_key(idx, key_idx, key);
}

static int env_tx_power(void *ctx, uint32_t seconds)
{
	(void)ctx;
	return drv_tx_power(seconds);
}

static int env_optics(void *ctx, uint8_t v[10])
{
	(void)ctx;
	return drv_optics(v);
}

static void env_traffic(void *ctx, int on)
{
	int rc;

	(void)ctx;
	rc = drv_oam(OAMD_LINK_IDX, on ? RTL9603D_EPON_OAM_DATA_OPEN :
					 RTL9603D_EPON_OAM_DATA_HOLD);
	if (rc < 0) {
		say_rc(on ? "DATA_OPEN ioctl failed" : "DATA_HOLD ioctl failed", rc);
		return;
	}
	say(on ? "OLT enabled user traffic: opening upstream flows" :
		 "OLT held user traffic: closing upstream flows");
}

static int env_uni_link(void *ctx)
{
	struct rtl9603d_epon_status s;

	(void)ctx;
	return drv_status(&s) ? -1 : (int)s.uni_link;
}

static int env_llid(void *ctx)
{
	struct rtl9603d_epon_llid_arg a;

	(void)ctx;
	if (drv_llid_get(OAMD_LINK_IDX, &a) || !a.valid)
		return 0;
	return (int)(a.llid & 0xffffU);
}

/* Read RTL9603CVD switch MIB counters (TX 0x00..0x7c, RX 0x600..0x67c) */
static int env_stats(void *ctx, int pon, struct port_stats *s)
{
	unsigned port = pon ? 4U : 3U;
	static const struct { uint32_t off; uint8_t is64; } map[] = {
		{ 0x028, 1 }, { 0x05c, 0 }, { 0x060, 0 }, { 0x064, 0 }, { 0x048, 0 },
		{ 0x010, 0 }, { 0x014, 0 }, { 0x018, 0 }, { 0x01c, 0 }, { 0x020, 0 },
		{ 0x024, 0 }, { 0x050, 0 }, { 0x030, 0 }, { 0x03c, 0 }, { 0x044, 0 },
		{ 0x600, 1 }, { 0x620, 0 }, { 0x628, 0 }, { 0x62c, 0 }, { 0x610, 0 },
		{ 0x640, 0 }, { 0x644, 0 }, { 0x648, 0 }, { 0x64c, 0 }, { 0x650, 0 },
		{ 0x654, 0 }, { 0x630, 0 }, { 0x608, 0 }, { 0x638, 0 }, { 0x63c, 0 },
	};
	uint64_t v[sizeof(map) / sizeof(map[0])];
	unsigned i;

	(void)ctx;
	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		if (drv_mib_read(port, map[i].off, map[i].is64, &v[i]) != 0)
			return -1;
	}
	s->tx_octets = v[0];
	s->tx_uc = v[1];
	s->tx_mc = v[2];
	s->tx_bc = v[3];
	s->tx_pause = v[4];
	for (i = 0; i < 7U; i++) {
		s->tx_size[i] = v[5U + i];
		s->rx_size[i] = v[20U + i];
	}
	s->tx_coll_single = v[12];
	s->tx_coll_late = v[13];
	s->tx_coll_excess = v[14];
	s->rx_octets = v[15];
	s->rx_uc = v[16];
	s->rx_mc = v[17];
	s->rx_bc = v[18];
	s->rx_pause = v[19];
	s->rx_fcs = v[27];
	s->rx_undersize = v[28];
	s->rx_oversize = v[29];
	return 0;
}

static uint32_t env_random(void *ctx)
{
	uint8_t b[4];
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

	(void)ctx;
	if (fd >= 0) {
		ssize_t n = read(fd, b, sizeof(b));

		close(fd);
		if (n == (ssize_t)sizeof(b))
			return oam_get32(b);
	}
	return g_now ^ 0x2545f491U;
}

static void env_reboot(void *ctx)
{
	(void)ctx;
	fflush(stdout);
	(void)kill(1, SIGTERM);
}

static void env_note(void *ctx, const char *what)
{
	(void)ctx;
	say(what);
}

static void env_olt_set(void *ctx, const char *line)
{
	(void)ctx;
	say(line);
}

static const struct ctc_env g_env_ops = {
	.fec_get = env_fec_get,
	.fec_set = env_fec_set,
	.churn_key = env_churn_key,
	.tx_power = env_tx_power,
	.optics = env_optics,
	.uni_link = env_uni_link,
	.random = env_random,
	.reboot = env_reboot,
	.note = env_note,
};

static const char *state_name(void)
{
	if (g_active != 1)
		return "inactive";
	if (g_link.los)
		return "no-signal";
	if (oam_disc_done(&g_link.disc) && g_link.up)
		return "up";
	if (g_link.silent)
		return "refused";
	if (g_link.disc.state == OAM_DISC_PASSIVE_WAIT)
		return "registering";
	return "discovery";
}

static int write_all(int fd, const char *buf, size_t n)
{
	size_t off = 0;

	while (off < n) {
		ssize_t w = write(fd, buf + off, n - off);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (w == 0)
			return -1;
		off += (size_t)w;
	}
	return 0;
}

static void fill_status_meta(struct status_in *in)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
		uint64_t sec = (uint64_t)ts.tv_sec;
		uint32_t sub_ms = (uint32_t)(ts.tv_nsec / 1000000L);

		in->sample_mono_s = (uint32_t)sec;
		in->sample_mono_ms = (uint32_t)(sec * 1000ULL + sub_ms);
	} else {
		in->sample_mono_s = g_now / 1000U;
		in->sample_mono_ms = g_now;
	}
	in->writer_pid = (uint32_t)getpid();
}

static void warn_status_write_err(int err)
{
	if (g_status_err_logged && g_now - g_last_status_err_ms < OAMD_ERR_LOG_MS)
		return;
	g_status_err_logged = 1;
	g_last_status_err_ms = g_now;
	fprintf(stderr, "oamd: status write failed: %s\n", strerror(err));
	fflush(stderr);
}

static int errno_or_eio(void)
{
	return errno ? errno : EIO;
}

static int status_write_atomic(unsigned n)
{
	int fd, err = 0;

	fd = open(OAMD_STATUS_TMP, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return errno_or_eio();
	if (write_all(fd, g_status_buf, n) != 0)
		err = errno_or_eio();
	if (close(fd) != 0 && !err)
		err = errno_or_eio();
	if (!err && rename(OAMD_STATUS_TMP, OAMD_STATUS_PATH) != 0)
		err = errno_or_eio();
	if (err)
		unlink(OAMD_STATUS_TMP);
	return err;
}

static void status_write(void)
{
	struct status_in in;
	struct rtl9603d_epon_llid_arg e;
	struct rtl9603d_epon_status st;
	unsigned n;
	int err;

	memset(&in, 0, sizeof(in));
	in.state = state_name();
	in.mac = g_cfg.mac;
	fill_status_meta(&in);
	in.reg_events = g_reg_events;
	in.reg_no_oam_streak = g_reg_no_oam_streak;
	in.last_reset_reason = g_last_reset_reason;
	in.link = &g_link;
	in.ctc = &g_ctc;
	in.tk = &g_tk;
	in.kt = &g_kt;
	in.pmc = &g_pmc;
	in.dasan = &g_dasan;
	in.gcom = &g_gcom;
	in.cortina = &g_cortina;

	if (g_active == 1 && drv_status(&st) == 0) {
		in.line_known = 1;
		in.signal = !st.los;
		in.laser = st.laser;
		in.host_link = st.uni_link;
	}
	if (g_active == 1 && drv_llid_get(OAMD_LINK_IDX, &e) == 0) {
		in.llid_known = 1;
		in.registered = e.valid;
		in.llid = e.llid;
	}

	n = status_text(&in, g_status_buf, (unsigned)sizeof(g_status_buf));
	err = status_write_atomic(n);
	if (err)
		warn_status_write_err(err);
}

static int read_fd_bounded(int fd, char *buf, size_t max_len, size_t *out_len)
{
	size_t off = 0;

	while (off + 1U < max_len) {
		ssize_t n = read(fd, buf + off, max_len - 1U - off);

		if (n == 0)
			break;
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		off += (size_t)n;
	}
	buf[off] = '\0';
	*out_len = off;
	return 0;
}

static int read_status_file(char *buf, size_t max_len, size_t *out_len)
{
	int fd = open(OAMD_STATUS_PATH, O_RDONLY | O_CLOEXEC);
	int rc;

	if (fd < 0)
		return -errno;
	rc = read_fd_bounded(fd, buf, max_len, out_len);
	if (rc == 0 && *out_len + 1U == max_len) {
		char extra;

		if (read(fd, &extra, 1) != 0)
			rc = -EFBIG;
	}
	close(fd);
	return rc;
}

static int pid_is_zombie(uint32_t pid)
{
	char path[64], buf[256], *p;
	FILE *fp;

	snprintf(path, sizeof(path), "/proc/%u/stat", pid);
	fp = fopen(path, "r");
	if (!fp)
		return 0;
	if (!fgets(buf, sizeof(buf), fp)) {
		fclose(fp);
		return 0;
	}
	fclose(fp);
	p = strrchr(buf, ')');
	return p && p[1] == ' ' && p[2] == 'Z';
}

static int writer_pid_alive(uint32_t pid)
{
	if (pid == 0U)
		return 0;
	if (kill((pid_t)pid, 0) != 0 && errno != EPERM)
		return 0;
	return !pid_is_zombie(pid);
}

static int status_print(void)
{
	struct timespec ts;
	size_t n = 0;
	uint32_t pid = 0;
	int rc;

	rc = read_status_file(g_status_buf, sizeof(g_status_buf), &n);
	if (rc < 0) {
		fprintf(stderr, "oamd is not running (no %s: %s)\n",
			OAMD_STATUS_PATH, strerror(-rc));
		return 1;
	}
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		fprintf(stderr, "oamd: CLOCK_MONOTONIC unavailable\n");
		return 1;
	}
	rc = status_validate(g_status_buf, (uint32_t)ts.tv_sec,
			     OAMD_STATUS_MAX_AGE_S, &pid);
	if (rc != 0 || !writer_pid_alive(pid)) {
		fprintf(stderr, "oamd status stale or writer dead (rc=%d pid=%u)\n",
			rc, pid);
		return 1;
	}
	return fwrite(g_status_buf, 1, n, stdout) == n ? 0 : 1;
}

static int bosa_cal_verified(void)
{
	char buf[32];
	int fd = open(OAMD_BOSA_OK_PATH, O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return 0;
	n = read(fd, buf, sizeof(buf) - 1U);
	close(fd);
	if (n < 2)
		return 0;
	buf[n] = '\0';
	return buf[0] == 'o' && buf[1] == 'k' &&
	       (buf[2] == '\0' || buf[2] == ' ' || buf[2] == '\n');
}

static void apply_laser_policy(void)
{
	int lrc;

	if (g_cfg.laser && !bosa_cal_verified()) {
		lrc = drv_laser_set(0);
		g_cfg.laser = 0;
		if (lrc < 0)
			say_rc("optical laser BLOCKED (unverified BOSA cal); laser-off failed", lrc);
		else
			say("optical laser BLOCKED (unverified BOSA cal); kept OFF");
		return;
	}
	if (g_cfg.laser) {
		if (drv_laser_set(1) == 0)
			say("optical laser ENABLED (hg323dac.pon.laser=1, BOSA cal verified)");
		else
			say("failed to enable optical laser");
		return;
	}
	lrc = drv_laser_set(0);
	if (lrc < 0)
		say_rc("warning: failed to confirm optical laser OFF", lrc);
	else
		say("optical laser kept OFF (hg323dac.pon.laser!=1)");
}

static void line_poll(void)
{
	struct rtl9603d_epon_status s;
	int rc = drv_status(&s);
	int act = (rc == 0 && s.active);

	if (act != g_active) {
		say(act ? "EPON port active" : "EPON port inactive: waiting");
		g_active = act;
	}
	if (!act) {
		oam_link_los(&g_link, 1, g_now);
		return;
	}
	if ((int)s.los != g_link.los) {
		say(s.los ? "no signal" : "signal");
		oam_link_los(&g_link, (int)s.los, g_now);
	}
}

static void log_reg_event(void)
{
	g_reg_events++;
	g_status_dirty = 1;
	if (!g_link.up)
		g_reg_no_oam_streak++;
	if (g_reg_no_oam_streak <= 3U) {
		g_last_reg_log_ms = g_now;
		say("registered with OLT");
		return;
	}
	if (is_pow2_u32(g_reg_no_oam_streak) ||
	    g_now - g_last_reg_log_ms >= OAMD_STALL_LOG_MS) {
		char msg[192];

		g_last_reg_log_ms = g_now;
		snprintf(msg, sizeof(msg),
			 "STALL: registered %u times with oam_up=0 (reg=%u reason=%s rx=%u tx=%u lost=%u dereg=%u)",
			 g_reg_no_oam_streak, g_reg_events, g_last_reset_reason,
			 g_link.cnt.rx, g_link.cnt.tx, g_link.cnt.lost_links,
			 g_link.cnt.deregistered);
		say(msg);
	}
}

static void check_lost_links(void)
{
	char msg[160];
	uint32_t lost = g_link.cnt.lost_links;

	if (lost == g_last_lost_links)
		return;
	g_last_lost_links = lost;
	g_last_reset_reason = "oam_lost";
	g_status_dirty = 1;
	if (lost <= 3U || is_pow2_u32(lost) ||
	    g_now - g_last_lost_log_ms >= OAMD_STALL_LOG_MS) {
		g_last_lost_log_ms = g_now;
		snprintf(msg, sizeof(msg),
			 "OAM lost-link timeout (lost=%u rx=%u tx=%u reg=%u)",
			 lost, g_link.cnt.rx, g_link.cnt.tx, g_reg_events);
		say(msg);
	}
}

static void handle_refused(void)
{
	g_last_reset_reason = "refused";
	if (g_cfg.silent_mode) {
		say("registration refused: silent for 60s");
		oam_link_refused(&g_link, g_now);
	} else {
		say("registration refused by OLT");
	}
}

static void line_event(unsigned idx, unsigned ev)
{
	if (idx != OAMD_LINK_IDX)
		return;
	switch (ev) {
	case RTL9603D_EPON_EV_LOS:
		g_last_reset_reason = "los";
		if (!g_link.los)
			say("no signal");
		oam_link_los(&g_link, 1, g_now);
		break;
	case RTL9603D_EPON_EV_SIGNAL:
		if (g_active == 1) {
			if (g_link.los)
				say("signal");
			oam_link_los(&g_link, 0, g_now);
		}
		break;
	case RTL9603D_EPON_EV_REGISTERED:
		log_reg_event();
		break;
	case RTL9603D_EPON_EV_DEREGISTERED:
		g_last_reset_reason = "deregistered";
		say("deregistered by OLT");
		oam_link_deregistered(&g_link, g_now);
		break;
	case RTL9603D_EPON_EV_REFUSED:
		handle_refused();
		break;
	}
}

static void add_org_checked(const struct oam_org *o)
{
	if (oam_link_org_add(&g_link, o) != 0)
		say("failed to register org handler (OAM_ORG_MAX exceeded)");
}

static void sleep_poll_ms(void)
{
	struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };

	(void)nanosleep(&ts, NULL);
}

static void on_sig(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void report_unanswered(void)
{
	char line[3 * UTIL_KEEP + 64];

	if (util_unanswered_line(&g_tk.u, line, sizeof(line)))
		say(line);
	if (util_unanswered_line(&g_kt.u, line, sizeof(line)))
		say(line);
	if (g_link.unknown_fresh) {
		g_link.unknown_fresh = 0;
		fprintf(stdout, "oamd: unhandled org OUI %02x:%02x:%02x\n",
			g_link.unknown_oui[0], g_link.unknown_oui[1],
			g_link.unknown_oui[2]);
		fflush(stdout);
	}
}

int main(int argc, char **argv)
{
	struct oam_info local = {
		.revision = 1,
		.pdu_size = OAM_MAX_PDU_SIZE,
		.version = 0x01,
		.config = OAM_CFG_LOOPBACK | OAM_CFG_VARS,
	};
	struct rtl9603d_epon_status st;
	const char *conf_dir = NULL;
	const char *dev_path = RTL9603D_EPON_DEV_PATH;
	uint32_t last_tick = 0, last_poll = 0, last_status = 0;
	int i, first = 1;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-s") == 0)
			return status_print();
		else if (strcmp(argv[i], "-t") == 0)
			g_trace = 1;
		else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
			conf_dir = argv[++i];
		else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc)
			dev_path = argv[++i];
		else {
			fprintf(stderr, "usage: oamd [-s] [-t] [-c confdir] [-d dev]\n");
			return 2;
		}
	}

	if (cfg_load(&g_cfg, conf_dir) != 0) {
		fprintf(stderr, "oamd: missing or invalid hg323dac.pon.epon_mac in UCI\n");
		return 1;
	}
	if (strcmp(g_cfg.mode, "epon") != 0) {
		fprintf(stderr, "oamd: hg323dac.pon.mode='%s' is not epon; exiting\n",
			g_cfg.mode);
		return 0;
	}
	if (drv_open(dev_path, OAMD_POLL_TIMEOUT_MS) != 0) {
		fprintf(stderr, "oamd: failed to open %s: %s\n", dev_path, strerror(errno));
		return 1;
	}

	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);

	/* Explicit UCI laser opt-in + verified per-boot BOSA calibration ONLY. */
	apply_laser_policy();

	if (g_cfg.data_hold) {
		int hrc = drv_oam(OAMD_LINK_IDX, RTL9603D_EPON_OAM_DATA_HOLD);

		if (hrc < 0)
			say_rc("warning: initial DATA_HOLD failed", hrc);
	}

	for (i = 0; i < 3; i++)
		local.oui[i] = g_cfg.oam_oui_set ? g_cfg.oam_oui[i] : g_cfg.mac[i];
	for (i = 0; i < 4; i++)
		local.vendor[i] = g_cfg.oam_vendor_set ? g_cfg.oam_vendor[i] :
							 g_cfg.mac[2 + i];
	if (g_cfg.oam_cfg_set)
		local.config = (uint8_t)(g_cfg.oam_cfg & ~OAM_CFG_ACTIVE);

	memset(&g_ctc_cfg, 0, sizeof(g_ctc_cfg));
	memcpy(g_ctc_cfg.oui, g_cfg.ctc_oui, 3);
	memcpy(g_ctc_cfg.vendor_id, g_cfg.vendor_id, sizeof(g_ctc_cfg.vendor_id));
	memcpy(g_ctc_cfg.model, g_cfg.model, sizeof(g_ctc_cfg.model));
	memcpy(g_ctc_cfg.hw_ver, g_cfg.hw_ver, sizeof(g_ctc_cfg.hw_ver));
	memcpy(g_ctc_cfg.ext_model, g_cfg.ext_model, sizeof(g_ctc_cfg.ext_model));
	memcpy(g_ctc_cfg.loid, g_cfg.loid, sizeof(g_ctc_cfg.loid));
	memcpy(g_ctc_cfg.passwd, g_cfg.loid_passwd, sizeof(g_ctc_cfg.passwd));
	snprintf(g_ctc_cfg.sw_ver, sizeof(g_ctc_cfg.sw_ver), "v24");
	snprintf(g_ctc_cfg.fw_ver, sizeof(g_ctc_cfg.fw_ver), "hg323dac v24");
	g_ctc_cfg.accept_reboot = (uint8_t)g_cfg.accept_reboot;
	g_ctc_cfg.swdl_reject = (uint8_t)g_cfg.swdl_reject;
	if (drv_status(&st) == 0)
		g_ctc_cfg.chip_rev = (uint8_t)st.chip_rev;

	g_now = now_ms();
	last_tick = g_now;
	last_poll = g_now;
	last_status = g_now;
	g_last_reg_log_ms = g_now;
	g_last_lost_log_ms = g_now;
	g_last_rx_err_log_ms = g_now;
	oam_link_init(&g_link, OAMD_LINK_IDX, g_cfg.mac, &local, &g_hw_ops);

	ctc_init(&g_ctc, OAMD_LINK_IDX, g_cfg.mac, &g_ctc_cfg, &g_env_ops);
	util_note(&g_ctc.u, env_olt_set, NULL);
	ctc_org(&g_org_ctc, &g_ctc);
	add_org_checked(&g_org_ctc);

	tk_init(&g_tk, g_cfg.mac, g_cfg.tk_fw_set ? g_cfg.tk_fw : NULL,
		g_cfg.tk_name[0] ? g_cfg.tk_name : NULL);
	if (g_cfg.data_hold)
		tk_traffic(&g_tk, env_traffic, NULL);
	util_note(&g_tk.u, env_olt_set, NULL);
	util_hw(&g_tk.u, env_stats, env_uni_link, NULL);
	tk_org(&g_org_tk, &g_tk);
	add_org_checked(&g_org_tk);

	kt_init(&g_kt);
	kt_optics(&g_kt, env_optics, NULL);
	kt_uptime(&g_kt, env_uptime, NULL);
	util_note(&g_kt.u, env_olt_set, NULL);
	util_hw(&g_kt.u, env_stats, env_uni_link, NULL);
	kt_org(&g_org_kt, &g_kt);
	add_org_checked(&g_org_kt);

	gcom_org(&g_org_gcom, &g_gcom);
	add_org_checked(&g_org_gcom);

	cortina_init(&g_cortina);
	util_note(&g_cortina.u, env_olt_set, NULL);
	cortina_org(&g_org_cortina, &g_cortina);
	add_org_checked(&g_org_cortina);

	pmc_init(&g_pmc);
	util_note(&g_pmc.u, env_olt_set, NULL);
	pmc_org(&g_org_pmc, &g_pmc);
	add_org_checked(&g_org_pmc);

	dasan_init(&g_dasan, g_cfg.tk_fw_set ? g_cfg.tk_fw : NULL,
		   g_cfg.tk_name[0] ? g_cfg.tk_name : "GR6011",
		   g_cfg.swdl_reject);
	util_note(&g_dasan.u, env_olt_set, NULL);
	util_hw(&g_dasan.u, env_stats, env_uni_link, NULL);
	dasan_llid(&g_dasan, env_llid, NULL);
	dasan_org(&g_org_dasan, &g_dasan);
	add_org_checked(&g_org_dasan);

	fprintf(stdout,
		"oamd: started link 0 mac %02x:%02x:%02x:%02x:%02x:%02x ctc_oui %02x:%02x:%02x laser=%d\n",
		g_cfg.mac[0], g_cfg.mac[1], g_cfg.mac[2],
		g_cfg.mac[3], g_cfg.mac[4], g_cfg.mac[5],
		g_cfg.ctc_oui[0], g_cfg.ctc_oui[1], g_cfg.ctc_oui[2],
		g_cfg.laser);
	fflush(stdout);

	while (!g_stop) {
		unsigned idx = 0, ev = 0;
		uint32_t len = 0;
		int kind = drv_recv(&idx, &ev, g_rx_buf,
				    (uint32_t)sizeof(g_rx_buf), &len);

		g_now = now_ms();
		if (kind < 0) {
			if (first || g_now - g_last_rx_err_log_ms >= OAMD_ERR_LOG_MS) {
				g_last_rx_err_log_ms = g_now;
				say_rc("drv_recv failed", kind);
			}
			sleep_poll_ms();
		}
		if (first || g_now - last_poll >= OAMD_LINE_POLL_MS) {
			last_poll = g_now;
			line_poll();
		}
		if (kind == RTL9603D_EPON_MSG_EVENT) {
			line_event(idx, ev);
		} else if (kind == RTL9603D_EPON_MSG_OAM_RX &&
			   idx == OAMD_LINK_IDX && g_active == 1) {
			const uint8_t *frame = g_rx_buf + RTL9603D_EPON_HDR_LEN;

			trace_frame("rx", frame, len);
			oam_link_rx(&g_link, frame, len, g_now);
			report_unanswered();
		}
		if (first || g_now - last_tick >= 50U) {
			int was = g_link.up;

			last_tick = g_now;
			oam_link_tick(&g_link, g_now);
			check_lost_links();
			if (was != g_link.up)
				g_status_dirty = 1;
		}
		if (g_status_dirty || g_now - last_status >= OAMD_STATUS_MS) {
			g_status_dirty = 0;
			last_status = g_now;
			status_write();
		}
		first = 0;
	}

	say("stopping: dropping LLID0 registration");
	if (g_active == 1) {
		int drc = drv_llid_drop(OAMD_LINK_IDX);

		if (drc < 0)
			say_rc("warning: LLID0 drop on stop failed", drc);
	}
	drv_close();
	unlink(OAMD_STATUS_PATH);
	return 0;
}
