// SPDX-License-Identifier: GPL-2.0-only
/*
 * pon-track: ultra-lightweight chronyc-tracking-style EPON telemetry CLI.
 * Zero libm, zero popen(), single-pass reads from sysfs/debugfs/procfs.
 */
#define _POSIX_C_SOURCE 200809L
#include "pon_track.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* 100 * log10(1 + i/16) rounded, i=0..16 for integer-only dBm*10 conversion. */
static const int16_t log16_x100[17] = {
	0, 26, 51, 75, 97, 118, 138, 158, 176, 194, 211, 227, 243, 258, 273, 287, 301
};

/* Returns 10 * dBm (e.g. -228 for -22.8 dBm), or -999 for <= 0 uW. */
int pt_uw_to_dbm_x10(int32_t uw)
{
	int64_t val = uw;
	int exp10 = -3; /* uW / 1000 = mW */
	int rem;
	int base;
	int frac;
	int dbm_x100;

	if (uw <= 0)
		return -999;

	/* Scale val into [100000, 1000000) while tracking power of 10. */
	while (val < 100000) {
		val *= 10;
		exp10--;
	}
	while (val >= 1000000) {
		val /= 10;
		exp10++;
	}
	exp10 += 5; /* normalized against 1e5 */

	/* Coarse factor 2 steps so m in [100000, 200000). */
	dbm_x100 = exp10 * 1000;
	while (val >= 200000) {
		val /= 2;
		dbm_x100 += 301;
	}
	/* Linear interp in log16_x100 over [1.0, 2.0) -> 16 bins of 6250. */
	rem = (int)(val - 100000);
	base = rem / 6250;
	if (base > 15)
		base = 15;
	frac = rem - base * 6250;
	dbm_x100 += log16_x100[base] +
		    ((log16_x100[base + 1] - log16_x100[base]) * frac) / 6250;

	if (dbm_x100 >= 0)
		return (dbm_x100 + 5) / 10;
	return (dbm_x100 - 5) / 10;
}

static void copy_str(char *dst, size_t n, const char *src)
{
	size_t i = 0;

	while (i + 1 < n && src[i] != '\0' && src[i] != '\n' && src[i] != '\r') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static int read_str(const char *path, char *buf, size_t n)
{
	FILE *fp = fopen(path, "r");

	if (!fp)
		return 0;
	if (!fgets(buf, (int)n, fp)) {
		fclose(fp);
		return 0;
	}
	fclose(fp);
	buf[strcspn(buf, "\r\n")] = '\0';
	return 1;
}

static int parse_i32(const char *buf, int32_t *out)
{
	char *end;
	long n;

	errno = 0;
	n = strtol(buf, &end, 10);
	if (errno || end == buf || *end || n < INT32_MIN || n > INT32_MAX)
		return 0;
	*out = (int32_t)n;
	return 1;
}

static int read_i32(const char *dir, const char *leaf, int32_t *out)
{
	char path[160];
	char buf[48];

	if (snprintf(path, sizeof(path), "%s/%s", dir, leaf) >= (int)sizeof(path))
		return 0;
	if (!read_str(path, buf, sizeof(buf)))
		return 0;
	return parse_i32(buf, out);
}

static void read_u64_file(const char *dir, const char *leaf, uint64_t *out)
{
	char path[160];
	char buf[48];

	if (snprintf(path, sizeof(path), "%s/%s", dir, leaf) >= (int)sizeof(path))
		return;
	if (read_str(path, buf, sizeof(buf)))
		*out = (uint64_t)strtoull(buf, NULL, 10);
}

static int kv_u32(const char *line, const char *key, uint32_t *out)
{
	const char *hit = strstr(line, key);

	if (!hit)
		return 0;
	hit += strlen(key);
	*out = (uint32_t)strtoul(hit, NULL, 10);
	return 1;
}

static int parse_epon_counters(const char *line, struct pt_data *d)
{
	if (strncmp(line, "cnt_032e80 ", 11) == 0) {
		(void)kv_u32(line, "disc=", &d->disc);
		(void)kv_u32(line, "fec_corr=", &d->fec_corr);
		(void)kv_u32(line, "fec_uncorr=", &d->fec_uncorr);
		(void)kv_u32(line, "crc8=", &d->crc8);
		return 1;
	}
	if (strncmp(line, "oam_rx=", 7) == 0) {
		(void)kv_u32(line, "oam_rx=", &d->oam_rx);
		(void)kv_u32(line, "oam_rx_drop=", &d->oam_rx_drop);
		(void)kv_u32(line, "oam_tx=", &d->oam_tx);
		(void)kv_u32(line, "oam_tx_drop=", &d->oam_tx_drop);
		return 1;
	}
	if (strncmp(line, "pbo_sidvalid0 ", 14) == 0) {
		(void)sscanf(line + 14, "%15s", d->sidvalid);
		return 1;
	}
	return 0;
}

static void parse_epon_line(const char *line, struct pt_data *d)
{
	if (parse_epon_counters(line, d))
		return;
	if (strncmp(line, "mode ", 5) == 0)
		copy_str(d->mode, sizeof(d->mode), line + 5);
	else if (strncmp(line, "sds_cfg ", 8) == 0)
		(void)sscanf(line + 8, "%15s", d->sds_cfg);
	else if (strncmp(line, "laser ", 6) == 0)
		d->laser = (int)strtol(line + 6, NULL, 10);
	else if (strncmp(line, "signal_detect ", 14) == 0)
		d->sig_det = (int)strtol(line + 14, NULL, 10);
	else if (strncmp(line, "rx_sync ", 8) == 0)
		d->rx_sync = (int)strtol(line + 8, NULL, 10);
	else if (strncmp(line, "rx_state ", 9) == 0)
		(void)sscanf(line + 9, "%15s", d->rx_state);
	else if (strncmp(line, "oam_up ", 7) == 0)
		d->oam_up = (int)strtol(line + 7, NULL, 10);
	else if (strncmp(line, "llid 0 valid 1 llid ", 20) == 0)
		(void)sscanf(line + 20, "%15s", d->llid0);
}

static void parse_oamd_line(const char *line, struct pt_data *d)
{
	if (strncmp(line, "state ", 6) == 0)
		copy_str(d->oamd_state, sizeof(d->oamd_state), line + 6);
	else if (strncmp(line, "ctc_version ", 12) == 0)
		sscanf(line + 12, "%15s", d->ctc_ver);
	else if (strncmp(line, "auth ", 5) == 0)
		copy_str(d->auth, sizeof(d->auth), line + 5);
	else if (strncmp(line, "reg_events ", 11) == 0)
		d->reg = (uint32_t)strtoul(line + 11, NULL, 10);
	else if (strncmp(line, "deregistered ", 13) == 0)
		d->dereg = (uint32_t)strtoul(line + 13, NULL, 10);
	else if (strncmp(line, "los ", 4) == 0)
		d->los = (uint32_t)strtoul(line + 4, NULL, 10);
	else if (strncmp(line, "oam_lost ", 9) == 0)
		d->oam_lost = (uint32_t)strtoul(line + 9, NULL, 10);
	else if (strncmp(line, "driver_errors ", 14) == 0)
		d->drv_err = (uint32_t)strtoul(line + 14, NULL, 10);
}

static int read_file_lines(const char *path, void (*cb)(const char *, struct pt_data *),
			    struct pt_data *d)
{
	FILE *fp = fopen(path, "r");
	char line[256];
	int ok;

	if (!fp)
		return 0;
	while (fgets(line, (int)sizeof(line), fp)) {
		line[strcspn(line, "\r\n")] = '\0';
		cb(line, d);
	}
	ok = !ferror(fp);
	fclose(fp);
	return ok;
}

static void parse_irqs(const char *path, struct pt_data *d)
{
	FILE *fp = fopen(path, "r");
	char line[256];

	if (!fp)
		return;
	while (fgets(line, (int)sizeof(line), fp)) {
		if (strstr(line, "eth0")) {
			int irq = 0;
			unsigned long long c0 = 0, c1 = 0;

			if (sscanf(line, " %d: %llu %llu", &irq, &c0, &c1) == 3) {
				d->eth_irq = irq;
				d->eth_c0 = (uint64_t)c0;
				d->eth_c1 = (uint64_t)c1;
			}
		} else if (strncmp(line, "ERR:", 4) == 0) {
			d->irq_err = (uint64_t)strtoull(line + 4, NULL, 10);
		}
	}
	fclose(fp);
}

static void parse_mem(const char *path, struct pt_data *d)
{
	FILE *fp = fopen(path, "r");
	char line[128];

	if (!fp)
		return;
	while (fgets(line, (int)sizeof(line), fp)) {
		if (strncmp(line, "MemFree:", 8) == 0)
			d->mem_free_kb = (uint32_t)strtoul(line + 8, NULL, 10);
		else if (strncmp(line, "MemAvailable:", 13) == 0)
			d->mem_avail_kb = (uint32_t)strtoul(line + 13, NULL, 10);
	}
	fclose(fp);
}

static void read_net_if(const struct pt_paths *p, struct pt_data *d)
{
	char path[160];
	int32_t spd = 0;

	if (snprintf(path, sizeof(path), "%s/operstate", p->pon_dir) < (int)sizeof(path))
		(void)read_str(path, d->pon_state, sizeof(d->pon_state));
	if (read_i32(p->pon_dir, "speed", &spd))
		d->pon_speed = spd;
	if (snprintf(path, sizeof(path), "%s/duplex", p->pon_dir) < (int)sizeof(path))
		(void)read_str(path, d->pon_duplex, sizeof(d->pon_duplex));
	read_u64_file(p->pon_dir, "statistics/rx_packets", &d->pon_rx_pkt);
	read_u64_file(p->pon_dir, "statistics/tx_packets", &d->pon_tx_pkt);
	read_u64_file(p->pon_dir, "statistics/rx_dropped", &d->pon_rx_drop);
	read_u64_file(p->pon_dir, "statistics/tx_dropped", &d->pon_tx_drop);
	if (read_i32(p->lan_dir, "speed", &spd))
		d->lan_speed = spd;
	if (snprintf(path, sizeof(path), "%s/duplex", p->lan_dir) < (int)sizeof(path))
		(void)read_str(path, d->lan_duplex, sizeof(d->lan_duplex));
}

static int read_ddm(const char *dir, struct pt_data *d)
{
	return dir &&
	       read_i32(dir, "temp1_input", &d->temp_mc) &&
	       read_i32(dir, "in0_input", &d->vcc_mv) &&
	       read_i32(dir, "curr1_input", &d->bias_ma) &&
	       read_i32(dir, "power1_input", &d->tx_uw) &&
	       read_i32(dir, "power2_input", &d->rx_uw);
}

void pt_collect(const struct pt_paths *p, struct pt_data *d)
{
	char buf[32];

	memset(d, 0, sizeof(*d));
	copy_str(d->mode, sizeof(d->mode), "unknown");
	copy_str(d->oamd_state, sizeof(d->oamd_state), "stopped");
	copy_str(d->auth, sizeof(d->auth), "n/a");
	copy_str(d->ctc_ver, sizeof(d->ctc_ver), "-");
	copy_str(d->llid0, sizeof(d->llid0), "-");
	copy_str(d->pon_state, sizeof(d->pon_state), "down");
	copy_str(d->pon_duplex, sizeof(d->pon_duplex), "-");
	copy_str(d->lan_duplex, sizeof(d->lan_duplex), "-");
	d->eth_irq = -1;
	d->laser = -1;
	d->oam_up = -1;

	read_file_lines(p->epon_status, parse_epon_line, d);
	d->oamd_present = read_file_lines(p->oamd_status, parse_oamd_line, d);
	d->has_ddm = read_ddm(p->hwmon_dir, d);
	d->has_soc_temp = read_str(p->thermal_temp, buf, sizeof(buf)) &&
			  parse_i32(buf, &d->soc_mc);
	read_net_if(p, d);
	parse_irqs(p->interrupts, d);
	parse_mem(p->meminfo, d);
}

static void fmt_dbm(int32_t uw, char *buf, size_t n)
{
	int x10 = pt_uw_to_dbm_x10(uw);
	int neg = x10 < 0;
	int mag = neg ? -x10 : x10;

	if (x10 <= -999)
		snprintf(buf, n, "no-signal");
	else
		snprintf(buf, n, "%s%d.%d dBm", neg ? "-" : "+", mag / 10, mag % 10);
}

static void fmt_temp(int32_t mc, int valid, char *buf, size_t n)
{
	if (!valid) {
		copy_str(buf, n, "n/a");
		return;
	}
	snprintf(buf, n, "%s%ld.%ld", mc < 0 ? "-" : "",
		 labs((long)(mc / 1000)), labs((long)(mc % 1000)) / 100);
}

static const char *flag_text(int flag, const char *on, const char *off)
{
	return flag < 0 ? "unknown" : (flag ? on : off);
}

void pt_render_full(const struct pt_data *d, FILE *out)
{
	char txdb[20], rxdb[20], temp[16], soc[16];
	const char *st = flag_text(d->oam_up, "OPERATIONAL", d->rx_sync ? "SIGNAL LOCK" : "DOWN");
	const char *laser = flag_text(d->laser, "ON", "OFF");

	fprintf(out, "Link ID         : %s LLID0 (%s)\n", d->mode, d->llid0);
	fprintf(out, "State           : %s (oamd snapshot %s, CTC %s, auth %s)\n",
		st, d->oamd_state, d->ctc_ver, d->auth);
	if (d->has_ddm) {
		fmt_dbm(d->tx_uw, txdb, sizeof(txdb));
		fmt_dbm(d->rx_uw, rxdb, sizeof(rxdb));
		fmt_temp(d->temp_mc, 1, temp, sizeof(temp));
		fmt_temp(d->soc_mc, d->has_soc_temp, soc, sizeof(soc));
		fprintf(out, "Optical TX      : %s (%s, %ld uW, %ld mA)\n",
			laser, txdb, (long)d->tx_uw, (long)d->bias_ma);
		fprintf(out, "Optical RX      : %s (%ld uW, sig=%d sync=%d %s)\n",
			rxdb, (long)d->rx_uw, d->sig_det, d->rx_sync, d->rx_state);
		fprintf(out, "Temp / Supply   : %s C / %ld.%02ld V (SoC %s C)\n",
			temp, (long)(d->vcc_mv / 1000), (long)(abs(d->vcc_mv % 1000) / 10), soc);
	} else {
		fprintf(out, "Optical TX      : %s (DDM unavailable)\n", laser);
		fprintf(out, "Optical RX      : n/a (sig=%d sync=%d %s)\n",
			d->sig_det, d->rx_sync, d->rx_state);
	}
	fprintf(out, "SerDes / PBO    : sds_cfg %s | sidvalid %s\n",
		d->sds_cfg[0] ? d->sds_cfg : "-", d->sidvalid[0] ? d->sidvalid : "-");
	fprintf(out, "OAM Counters    : reg %u | dereg %u | los %u | lost %u | err %u\n",
		d->reg, d->dereg, d->los, d->oam_lost, d->drv_err);
	fprintf(out, "FEC / CRC8      : corr %u | uncorr %u | crc8 %u | disc %u\n",
		d->fec_corr, d->fec_uncorr, d->crc8, d->disc);
	fprintf(out, "OAM PDUs        : rx %u (drop %u) | tx %u (drop %u)\n",
		d->oam_rx, d->oam_rx_drop, d->oam_tx, d->oam_tx_drop);
	fprintf(out, "pon0 Traffic    : %s %dM/%s | rx %llu (drop %llu) | tx %llu (drop %llu)\n",
		d->pon_state, d->pon_speed, d->pon_duplex,
		(unsigned long long)d->pon_rx_pkt, (unsigned long long)d->pon_rx_drop,
		(unsigned long long)d->pon_tx_pkt, (unsigned long long)d->pon_tx_drop);
	fprintf(out, "LAN1 / IRQ      : %dM/%s | eth0 IRQ %d (C0:%llu C1:%llu ERR:%llu)\n",
		d->lan_speed, d->lan_duplex, d->eth_irq,
		(unsigned long long)d->eth_c0, (unsigned long long)d->eth_c1,
		(unsigned long long)d->irq_err);
	fprintf(out, "Memory          : Free %u.%u MiB | Avail %u.%u MiB\n",
		d->mem_free_kb / 1024U, ((d->mem_free_kb % 1024U) * 10U) / 1024U,
		d->mem_avail_kb / 1024U, ((d->mem_avail_kb % 1024U) * 10U) / 1024U);
}

void pt_render_compact(const struct pt_data *d, FILE *out)
{
	char txdb[20] = "n/a", rxdb[20] = "n/a", temp[16];

	if (d->has_ddm) {
		fmt_dbm(d->tx_uw, txdb, sizeof(txdb));
		fmt_dbm(d->rx_uw, rxdb, sizeof(rxdb));
	}
	fmt_temp(d->temp_mc, d->has_ddm, temp, sizeof(temp));
	fprintf(out, "%s oam=%s tx=%s(%s) rx=%s temp=%s%s fec=%u/%u dereg=%u mem=%u.%uM\n",
		d->mode, flag_text(d->oam_up, "up", "down"),
		flag_text(d->laser, "on", "off"), txdb, rxdb, temp, d->has_ddm ? "C" : "",
		d->fec_corr, d->fec_uncorr, d->dereg,
		d->mem_avail_kb / 1024U, ((d->mem_avail_kb % 1024U) * 10U) / 1024U);
}

#ifndef PON_TRACK_NO_MAIN
static int parse_args(int argc, char **argv, int *watch_sec, int *compact)
{
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-w") == 0) {
			*watch_sec = 2;
			if (i + 1 < argc && isdigit((unsigned char)argv[i + 1][0])) {
				int32_t seconds;
				if (!parse_i32(argv[++i], &seconds) || seconds < 1) {
					fprintf(stderr, "Invalid watch interval\n");
					return -1;
				}
				*watch_sec = seconds;
			}
		} else if (strcmp(argv[i], "-c") == 0) {
			*compact = 1;
		} else {
			fprintf(stderr, "Usage: pon-track [-w [SEC]] [-c]\n");
			return strcmp(argv[i], "-h") == 0 ? 1 : -1;
		}
	}
	return 0;
}

static void render_once(const struct pt_paths *paths, int clear, int compact)
{
	struct pt_data d;

	pt_collect(paths, &d);
	if (clear)
		fputs("\033[H\033[2J", stdout);
	if (compact)
		pt_render_compact(&d, stdout);
	else
		pt_render_full(&d, stdout);
	fflush(stdout);
}

static int find_gn25l95_hwmon(char *out, size_t sz)
{
	DIR *d = opendir("/sys/class/hwmon");
	struct dirent *de;

	if (!d)
		return -1;
	while ((de = readdir(d)) != NULL) {
		char path[128], name[64];

		if (strncmp(de->d_name, "hwmon", 5) != 0)
			continue;
		if (snprintf(path, sizeof(path), "/sys/class/hwmon/%s/name",
			     de->d_name) >= (int)sizeof(path))
			continue;
		if (strlen(de->d_name) > 31)
			continue;
		if (read_str(path, name, sizeof(name)) &&
		    strcmp(name, "gn25l95") == 0) {
			int n = snprintf(out, sz, "/sys/class/hwmon/%.31s",
					 de->d_name);
			closedir(d);
			return (n > 0 && (size_t)n < sz) ? 0 : -1;
		}
	}
	closedir(d);
	return -1;
}

int main(int argc, char **argv)
{
	char hwmon_buf[64];
	struct pt_paths paths = {
		.epon_status = "/sys/kernel/debug/rtl9603d-pon/epon_status",
		.oamd_status = "/var/run/oamd.status",
		.hwmon_dir = hwmon_buf,
		.thermal_temp = "/sys/class/thermal/thermal_zone0/temp",
		.pon_dir = "/sys/class/net/pon0",
		.lan_dir = "/sys/class/net/lan1",
		.interrupts = "/proc/interrupts",
		.meminfo = "/proc/meminfo",
	};
	int watch_sec = 0;
	int compact = 0;
	int rc = parse_args(argc, argv, &watch_sec, &compact);
	int clear;

	if (rc != 0)
		return rc > 0 ? 0 : 2;
	if (find_gn25l95_hwmon(hwmon_buf, sizeof(hwmon_buf)) != 0)
		paths.hwmon_dir = NULL;
	clear = watch_sec > 0 && isatty(STDOUT_FILENO) && !compact;
	do {
		render_once(&paths, clear, compact);
		if (watch_sec > 0)
			sleep((unsigned int)watch_sec);
	} while (watch_sec > 0);
	return 0;
}
#endif
