// SPDX-License-Identifier: GPL-2.0-only
/*
 * hg323dac-tidy: threshold-gated RAM, conntrack & /tmp hygiene for HG323DAC v4.1.
 * Zero external libs, zero popen(), RAM-only cooldown state (zero flash wear).
 */
#define _GNU_SOURCE
#include "hg323dac_tidy.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

static int parse_kb_line(const char *line, const char *key, uint64_t *dst)
{
	size_t klen = strlen(key);
	unsigned long long v = 0;

	if (strncmp(line, key, klen) != 0)
		return 0;
	if (sscanf(line + klen, " %llu", &v) != 1)
		return 0;
	*dst = (uint64_t)v;
	return 1;
}

int tidy_parse_meminfo(const char *path, struct tidy_meminfo *out)
{
	FILE *fp;
	char line[160];

	memset(out, 0, sizeof(*out));
	fp = fopen(path, "r");
	if (!fp)
		return -1;
	while (fgets(line, sizeof(line), fp)) {
		if (parse_kb_line(line, "MemTotal:", &out->total_kb))
			continue;
		if (parse_kb_line(line, "MemFree:", &out->free_kb))
			continue;
		if (parse_kb_line(line, "MemAvailable:", &out->avail_kb))
			continue;
		if (parse_kb_line(line, "Buffers:", &out->buffers_kb))
			continue;
		if (parse_kb_line(line, "Cached:", &out->cached_kb))
			continue;
		if (parse_kb_line(line, "SReclaimable:", &out->sreclaim_kb))
			continue;
		(void)parse_kb_line(line, "Dirty:", &out->dirty_kb);
	}
	fclose(fp);
	return out->total_kb > 0 ? 0 : -1;
}

int tidy_read_u64(const char *path, uint64_t *out)
{
	FILE *fp = fopen(path, "r");
	unsigned long long v = 0;

	if (!fp)
		return -1;
	if (fscanf(fp, "%llu", &v) != 1) {
		fclose(fp);
		return -1;
	}
	fclose(fp);
	*out = (uint64_t)v;
	return 0;
}

int tidy_decide_drop(const struct tidy_meminfo *mi, const struct tidy_opts *opt, int after_lvl1)
{
	if (!after_lvl1) {
		if (!opt->force && mi->avail_kb >= opt->low_avail_kb)
			return 0;
		if (mi->cached_kb >= opt->min_cached_kb)
			return 1;
		if (mi->avail_kb < opt->crit_avail_kb && mi->sreclaim_kb >= opt->min_sreclaim_kb)
			return 3;
		return opt->force ? 1 : 0;
	}
	if (mi->avail_kb < opt->crit_avail_kb && mi->sreclaim_kb >= opt->min_sreclaim_kb)
		return 3;
	return 0;
}

int tidy_is_stale_name(const char *name)
{
	size_t n = strlen(name);

	if (n >= 5 && strncmp(name, "tmp.", 4) == 0)
		return 1;
	if (n > 8 && strcmp(name + n - 8, ".log.old") == 0)
		return 1;
	return 0;
}

int tidy_clean_tmp(const char *dir_path, int ttl_sec, int dry_run, int64_t now_sec)
{
	DIR *dir = opendir(dir_path);
	struct dirent *de;
	int removed = 0;

	if (!dir)
		return 0;
	while ((de = readdir(dir)) != NULL) {
		char full[512];
		struct stat st;
		int len;

		if (!tidy_is_stale_name(de->d_name))
			continue;
		len = snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
		if (len <= 0 || (size_t)len >= sizeof(full))
			continue;
		if (lstat(full, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		if (now_sec - (int64_t)st.st_mtime < (int64_t)ttl_sec)
			continue;
		if (dry_run || unlink(full) == 0)
			removed++;
	}
	closedir(dir);
	return removed;
}

#ifndef HG323DAC_TIDY_NO_MAIN
static int read_state(const char *path, int64_t *last_ts, int64_t *last_delta_kb)
{
	FILE *fp = fopen(path, "r");
	long long ts = 0, dk = 0;

	*last_ts = 0;
	*last_delta_kb = 0;
	if (!fp)
		return -1;
	if (fscanf(fp, "%lld %lld", &ts, &dk) >= 1) {
		*last_ts = (int64_t)ts;
		*last_delta_kb = (int64_t)dk;
	}
	fclose(fp);
	return 0;
}

static void write_state(const char *path, int64_t ts, int64_t delta_kb)
{
	FILE *fp = fopen(path, "w");

	if (!fp)
		return;
	fprintf(fp, "%lld %lld\n", (long long)ts, (long long)delta_kb);
	fclose(fp);
}

static int write_drop_caches(const char *proc_dir, int lvl)
{
	char path[256];
	FILE *fp;
	int rc;

	snprintf(path, sizeof(path), "%s/sys/vm/drop_caches", proc_dir);
	fp = fopen(path, "w");
	if (!fp)
		return -1;
	rc = fprintf(fp, "%d\n", lvl) > 0 ? 0 : -1;
	if (fclose(fp) != 0)
		rc = -1;
	return rc;
}

static int tmp_used_pct(const char *tmp_dir)
{
	struct statvfs sv;
	uint64_t total, used;

	if (statvfs(tmp_dir, &sv) != 0 || sv.f_blocks == 0)
		return -1;
	total = (uint64_t)sv.f_blocks;
	used = total - (uint64_t)sv.f_bfree;
	return (int)((used * 100ULL) / total);
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s [-s] [-q] [-f] [--dry-run] [-l KB] [-c KB] [-m SEC] [-t PCT]\n"
		"  -s  status snapshot only\n"
		"  -q  quiet mode (cron; syslog on reclaim/warn)\n"
		"  -f  force one reclaim pass (bypass threshold & cooldown)\n",
		prog);
}

static int parse_args(int argc, char **argv, struct tidy_opts *opt)
{
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--status") == 0) {
			opt->status_only = 1;
		} else if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
			opt->quiet = 1;
		} else if (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "--force") == 0) {
			opt->force = 1;
		} else if (strcmp(argv[i], "--dry-run") == 0) {
			opt->dry_run = 1;
		} else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
			opt->low_avail_kb = strtoull(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
			opt->crit_avail_kb = strtoull(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
			opt->cooldown_sec = atoi(argv[++i]);
		} else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
			opt->tmp_warn_pct = atoi(argv[++i]);
		} else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			usage(argv[0]);
			return 1;
		} else {
			usage(argv[0]);
			return -1;
		}
	}
	return 0;
}

static void print_status(const struct tidy_meminfo *mi, int tmp_pct,
			 int has_ct, uint64_t ct_cnt, uint64_t ct_max,
			 int64_t last_ts, int64_t last_delta_kb)
{
	printf("MemTotal        : %llu kB\n", (unsigned long long)mi->total_kb);
	printf("MemFree         : %llu kB\n", (unsigned long long)mi->free_kb);
	printf("MemAvailable    : %llu kB\n", (unsigned long long)mi->avail_kb);
	printf("Cached / SRecl  : %llu / %llu kB (Dirty %llu kB)\n",
	       (unsigned long long)mi->cached_kb,
	       (unsigned long long)mi->sreclaim_kb,
	       (unsigned long long)mi->dirty_kb);
	printf("/tmp Usage      : %d%%\n", tmp_pct);
	if (has_ct)
		printf("Conntrack       : %llu / %llu\n",
		       (unsigned long long)ct_cnt, (unsigned long long)ct_max);
	else
		printf("Conntrack       : n/a (bridge or disabled)\n");
	if (last_ts > 0)
		printf("Last Reclaim    : epoch %lld (%+lld kB MemAvailable)\n",
		       (long long)last_ts, (long long)last_delta_kb);
	else
		printf("Last Reclaim    : never (since boot)\n");
}

static int run_reclaim(const struct tidy_opts *opt, struct tidy_meminfo *before,
		       int64_t now_sec, int64_t last_ts)
{
	char mem_path[256];
	struct tidy_meminfo after;
	int lvl;
	int64_t delta_kb;

	if (!opt->force && last_ts > 0 && (now_sec - last_ts) < opt->cooldown_sec)
		return 0;
	lvl = tidy_decide_drop(before, opt, 0);
	if (lvl == 0)
		return 0;

	snprintf(mem_path, sizeof(mem_path), "%s/meminfo", opt->proc_dir);
	if (opt->dry_run) {
		if (!opt->quiet)
			printf("DRY-RUN: would drop_caches=%d (avail=%llu kB)\n",
			       lvl, (unsigned long long)before->avail_kb);
		return 0;
	}

	if (before->dirty_kb > 0)
		sync();
	if (write_drop_caches(opt->proc_dir, lvl) != 0) {
		syslog(LOG_WARNING, "hg323dac-tidy: drop_caches=%d failed: %s",
		       lvl, strerror(errno));
		return -1;
	}
	if (tidy_parse_meminfo(mem_path, &after) == 0 && lvl == 1) {
		int lvl2 = tidy_decide_drop(&after, opt, 1);

		if (lvl2 > 0) {
			(void)write_drop_caches(opt->proc_dir, lvl2);
			lvl = lvl2;
			(void)tidy_parse_meminfo(mem_path, &after);
		}
	}
	delta_kb = (int64_t)after.avail_kb - (int64_t)before->avail_kb;
	write_state(opt->state_file, now_sec, delta_kb);
	syslog(LOG_INFO, "reclaimed drop_caches=%d avail %llu->%llu kB (%+lld kB)",
	       lvl, (unsigned long long)before->avail_kb,
	       (unsigned long long)after.avail_kb, (long long)delta_kb);
	if (!opt->quiet)
		printf("Reclaimed (drop_caches=%d): MemAvailable %llu -> %llu kB (%+lld kB)\n",
		       lvl, (unsigned long long)before->avail_kb,
		       (unsigned long long)after.avail_kb, (long long)delta_kb);
	return 0;
}

int main(int argc, char **argv)
{
	struct tidy_opts opt = {
		.low_avail_kb = 8192,
		.crit_avail_kb = 5120,
		.min_cached_kb = 4096,
		.min_sreclaim_kb = 2048,
		.cooldown_sec = 300,
		.tmp_warn_pct = 80,
		.tmp_ttl_sec = 21600,
		.proc_dir = "/proc",
		.tmp_dir = "/tmp",
		.state_file = "/var/run/hg323dac-tidy.state",
	};
	struct tidy_meminfo mi;
	char mem_path[256], ct_c_path[256], ct_m_path[256];
	uint64_t ct_cnt = 0, ct_max = 0;
	int has_ct, tmp_pct, removed = 0, rc;
	int64_t now_sec = (int64_t)time(NULL), last_ts = 0, last_delta = 0;

	rc = parse_args(argc, argv, &opt);
	if (rc != 0)
		return rc > 0 ? 0 : 1;

	openlog("hg323dac-tidy", LOG_PID, LOG_DAEMON);
	snprintf(mem_path, sizeof(mem_path), "%s/meminfo", opt.proc_dir);
	snprintf(ct_c_path, sizeof(ct_c_path), "%s/sys/net/netfilter/nf_conntrack_count", opt.proc_dir);
	snprintf(ct_m_path, sizeof(ct_m_path), "%s/sys/net/netfilter/nf_conntrack_max", opt.proc_dir);

	if (tidy_parse_meminfo(mem_path, &mi) != 0) {
		fprintf(stderr, "hg323dac-tidy: failed to read %s\n", mem_path);
		closelog();
		return 1;
	}
	has_ct = (tidy_read_u64(ct_c_path, &ct_cnt) == 0 &&
		  tidy_read_u64(ct_m_path, &ct_max) == 0 && ct_max > 0);
	tmp_pct = tmp_used_pct(opt.tmp_dir);
	(void)read_state(opt.state_file, &last_ts, &last_delta);

	if (opt.status_only) {
		print_status(&mi, tmp_pct, has_ct, ct_cnt, ct_max, last_ts, last_delta);
		closelog();
		return 0;
	}

	removed = tidy_clean_tmp(opt.tmp_dir, opt.tmp_ttl_sec, opt.dry_run, now_sec);
	if (removed > 0)
		syslog(LOG_INFO, "pruned %d stale scratch file(s) from %s", removed, opt.tmp_dir);
	if (tmp_pct >= opt.tmp_warn_pct)
		syslog(LOG_WARNING, "%s usage high: %d%%", opt.tmp_dir, tmp_pct);
	if (has_ct && (ct_cnt * 100ULL) / ct_max >= 85ULL)
		syslog(LOG_WARNING, "conntrack high: %llu/%llu",
		       (unsigned long long)ct_cnt, (unsigned long long)ct_max);

	rc = run_reclaim(&opt, &mi, now_sec, last_ts);
	if (!opt.quiet && opt.force == 0 && mi.avail_kb >= opt.low_avail_kb)
		printf("OK: MemAvailable=%llu kB (/tmp=%d%%, stale_pruned=%d)\n",
		       (unsigned long long)mi.avail_kb, tmp_pct, removed);
	closelog();
	return rc == 0 ? 0 : 1;
}
#endif
