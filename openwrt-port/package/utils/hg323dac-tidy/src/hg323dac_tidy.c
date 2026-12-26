// SPDX-License-Identifier: GPL-2.0-only
/*
 * hg323dac-tidy: threshold-gated RAM, conntrack & /tmp hygiene for HG323DAC v4.1.
 * Zero external libs, zero popen(), RAM-only cooldown state (zero flash wear).
 */
#define _GNU_SOURCE
#include "hg323dac_tidy.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
	int have_avail = 0;

	memset(out, 0, sizeof(*out));
	fp = fopen(path, "r");
	if (!fp)
		return -1;
	while (fgets(line, sizeof(line), fp)) {
		if (parse_kb_line(line, "MemTotal:", &out->total_kb))
			continue;
		if (parse_kb_line(line, "MemFree:", &out->free_kb))
			continue;
		if (parse_kb_line(line, "MemAvailable:", &out->avail_kb)) {
			have_avail = 1;
			continue;
		}
		(void)parse_kb_line(line, "Buffers:", &out->buffers_kb);
		if (parse_kb_line(line, "Cached:", &out->cached_kb))
			continue;
		(void)parse_kb_line(line, "SReclaimable:", &out->sreclaim_kb);
		(void)parse_kb_line(line, "Dirty:", &out->dirty_kb);
	}
	if (ferror(fp))
		have_avail = 0;
	fclose(fp);
	return out->total_kb > 0 && have_avail ? 0 : -1;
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
		return -1;
	while ((de = readdir(dir)) != NULL) {
		struct stat st;

		if (!tidy_is_stale_name(de->d_name))
			continue;
		if (fstatat(dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
		    !S_ISREG(st.st_mode))
			continue;
		if (now_sec - (int64_t)st.st_mtime < (int64_t)ttl_sec)
			continue;
		if (!dry_run && unlinkat(dirfd(dir), de->d_name, 0) != 0) {
			closedir(dir);
			return -1;
		}
		removed++;
	}
	closedir(dir);
	return removed;
}

#ifndef HG323DAC_TIDY_NO_MAIN
static int read_state(const char *path, int64_t now, int64_t *last_ts, int64_t *last_delta_kb)
{
	FILE *fp = fopen(path, "r");
	long long ts = 0, dk = 0;

	*last_ts = 0;
	*last_delta_kb = 0;
	if (!fp)
		return errno == ENOENT ? 0 : -1;
	/* Ignore legacy wall-clock timestamps and malformed future samples. */
	if (fscanf(fp, "%lld %lld", &ts, &dk) == 2 && ts > 0 && ts <= now) {
		*last_ts = (int64_t)ts;
		*last_delta_kb = (int64_t)dk;
	}
	fclose(fp);
	return 0;
}

static int write_state(const char *path, int64_t ts, int64_t delta_kb)
{
	char tmp[256];
	int fd, rc;
	int len = snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);

	if (len < 0 || (size_t)len >= sizeof(tmp))
		return -1;
	fd = mkstemp(tmp);
	if (fd < 0)
		return -1;
	rc = dprintf(fd, "%lld %lld\n", (long long)ts, (long long)delta_kb);
	if (close(fd) == 0 && rc > 0 && rename(tmp, path) == 0)
		return 0;
	unlink(tmp);
	return -1;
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

static int parse_limit(const char *arg, const char *value, struct tidy_opts *opt)
{
	char *end;
	unsigned long long n;

	if (!isdigit((unsigned char)*value))
		return -1;
	errno = 0;
	n = strtoull(value, &end, 10);
	if (errno || *end)
		return -1;
	if (strcmp(arg, "-l") == 0)
		opt->low_avail_kb = n;
	else if (strcmp(arg, "-c") == 0)
		opt->crit_avail_kb = n;
	else if (strcmp(arg, "-m") == 0 && n <= INT_MAX)
		opt->cooldown_sec = (int)n;
	else if (strcmp(arg, "-t") == 0 && n <= 100)
		opt->tmp_warn_pct = (int)n;
	else
		return -1;
	return 0;
}

static int matches(const char *arg, const char *short_name, const char *long_name)
{
	return strcmp(arg, short_name) == 0 || strcmp(arg, long_name) == 0;
}

static int parse_args(int argc, char **argv, struct tidy_opts *opt)
{
	int i;

	for (i = 1; i < argc; i++) {
		if (matches(argv[i], "-s", "--status")) {
			opt->status_only = 1;
		} else if (matches(argv[i], "-q", "--quiet")) {
			opt->quiet = 1;
		} else if (matches(argv[i], "-f", "--force")) {
			opt->force = 1;
		} else if (strcmp(argv[i], "--dry-run") == 0) {
			opt->dry_run = 1;
		} else if (matches(argv[i], "-h", "--help")) {
			usage(argv[0]);
			return 1;
		} else if (i + 1 < argc && parse_limit(argv[i], argv[i + 1], opt) == 0) {
			i++;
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
		printf("Last Reclaim    : uptime %lld s (%+lld kB MemAvailable)\n",
		       (long long)last_ts, (long long)last_delta_kb);
	else
		printf("Last Reclaim    : never (since boot)\n");
}

static int drop_and_measure(const struct tidy_opts *opt, int lvl,
			    struct tidy_meminfo *after)
{
	char path[256];

	/* Reclaim clean pages only. A global sync would force dirty data to flash. */
	if (write_drop_caches(opt->proc_dir, lvl) != 0) {
		syslog(LOG_WARNING, "drop_caches=%d failed: %s", lvl, strerror(errno));
		return -1;
	}
	snprintf(path, sizeof(path), "%s/meminfo", opt->proc_dir);
	if (tidy_parse_meminfo(path, after) != 0) {
		syslog(LOG_WARNING, "failed to read %s after drop_caches=%d", path, lvl);
		return -1;
	}
	return 0;
}

static int reclaim_level(const struct tidy_opts *opt, int lvl, struct tidy_meminfo *after)
{
	if (drop_and_measure(opt, lvl, after) != 0)
		return -1;
	if (lvl == 1 && tidy_decide_drop(after, opt, 1) == 3) {
		lvl = 3;
		if (drop_and_measure(opt, lvl, after) != 0)
			return -1;
	}
	return lvl;
}

static int run_reclaim(const struct tidy_opts *opt, struct tidy_meminfo *before,
		       int64_t now_sec, int64_t last_ts)
{
	struct tidy_meminfo after;
	int lvl;
	int64_t delta_kb;

	if (!opt->force && last_ts > 0 && (now_sec - last_ts) < opt->cooldown_sec)
		return 0;
	lvl = tidy_decide_drop(before, opt, 0);
	if (lvl == 0)
		return 0;

	if (opt->dry_run) {
		if (!opt->quiet)
			printf("DRY-RUN: would drop_caches=%d (avail=%llu kB)\n",
			       lvl, (unsigned long long)before->avail_kb);
		return 0;
	}

	lvl = reclaim_level(opt, lvl, &after);
	if (lvl < 0)
		return -1;
	delta_kb = (int64_t)after.avail_kb - (int64_t)before->avail_kb;
	if (write_state(opt->state_file, now_sec, delta_kb) != 0) {
		syslog(LOG_WARNING, "failed to save cooldown to %s", opt->state_file);
		return -1;
	}
	syslog(LOG_INFO, "reclaimed drop_caches=%d avail %llu->%llu kB (%+lld kB)",
	       lvl, (unsigned long long)before->avail_kb,
	       (unsigned long long)after.avail_kb, (long long)delta_kb);
	if (!opt->quiet)
		printf("Reclaimed (drop_caches=%d): MemAvailable %llu -> %llu kB (%+lld kB)\n",
		       lvl, (unsigned long long)before->avail_kb,
		       (unsigned long long)after.avail_kb, (long long)delta_kb);
	return 0;
}

static int read_conntrack(const char *proc_dir, uint64_t *count, uint64_t *max)
{
	char ct_c_path[256], ct_m_path[256];

	snprintf(ct_c_path, sizeof(ct_c_path), "%s/sys/net/netfilter/nf_conntrack_count", proc_dir);
	snprintf(ct_m_path, sizeof(ct_m_path), "%s/sys/net/netfilter/nf_conntrack_max", proc_dir);
	return tidy_read_u64(ct_c_path, count) == 0 &&
	       tidy_read_u64(ct_m_path, max) == 0 && *max > 0;
}

static int clean_tmp(const struct tidy_opts *opt, int tmp_pct)
{
	int removed = tidy_clean_tmp(opt->tmp_dir, opt->tmp_ttl_sec, opt->dry_run, time(NULL));

	if (removed < 0)
		syslog(LOG_WARNING, "failed to clean %s", opt->tmp_dir);
	if (removed > 0)
		syslog(LOG_INFO, "%s %d stale scratch file(s) from %s",
		       opt->dry_run ? "would prune" : "pruned", removed, opt->tmp_dir);
	if (tmp_pct >= opt->tmp_warn_pct)
		syslog(LOG_WARNING, "%s usage high: %d%%", opt->tmp_dir, tmp_pct);
	return removed;
}

static void report_idle(const struct tidy_opts *opt, const struct tidy_meminfo *mi,
			int tmp_pct, int removed)
{
	if (!opt->quiet && !opt->force && mi->avail_kb >= opt->low_avail_kb)
		printf("OK: MemAvailable=%llu kB (/tmp=%d%%, %s=%d)\n",
		       (unsigned long long)mi->avail_kb, tmp_pct,
		       opt->dry_run ? "would_prune" : "stale_pruned", removed);
}

static int run_tidy(struct tidy_opts opt)
{
	struct tidy_meminfo mi;
	char mem_path[256];
	uint64_t ct_cnt = 0, ct_max = 0;
	int has_ct, tmp_pct, removed = 0, rc;
	struct timespec now;
	int64_t last_ts = 0, last_delta = 0;

	snprintf(mem_path, sizeof(mem_path), "%s/meminfo", opt.proc_dir);

	if (tidy_parse_meminfo(mem_path, &mi) != 0) {
		fprintf(stderr, "hg323dac-tidy: failed to read %s\n", mem_path);
		return 1;
	}
	has_ct = read_conntrack(opt.proc_dir, &ct_cnt, &ct_max);
	tmp_pct = tmp_used_pct(opt.tmp_dir);
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
		perror("clock_gettime");
		return 1;
	}
	if (read_state(opt.state_file, now.tv_sec, &last_ts, &last_delta) != 0) {
		syslog(LOG_WARNING, "failed to read %s", opt.state_file);
		return 1;
	}
	if (opt.status_only) {
		print_status(&mi, tmp_pct, has_ct, ct_cnt, ct_max, last_ts, last_delta);
		return 0;
	}

	removed = clean_tmp(&opt, tmp_pct);
	if (has_ct && (ct_cnt * 100ULL) / ct_max >= 85ULL)
		syslog(LOG_WARNING, "conntrack high: %llu/%llu",
		       (unsigned long long)ct_cnt, (unsigned long long)ct_max);

	rc = run_reclaim(&opt, &mi, now.tv_sec, last_ts);
	if (rc != 0 || removed < 0)
		return 1;
	report_idle(&opt, &mi, tmp_pct, removed);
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
	int rc = parse_args(argc, argv, &opt);

	if (rc != 0)
		return rc > 0 ? 0 : 1;
	openlog("hg323dac-tidy", LOG_PID, LOG_DAEMON);
	rc = run_tidy(opt);
	closelog();
	return rc;
}
#endif
