/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HG323DAC_TIDY_H
#define HG323DAC_TIDY_H

#include <stdint.h>

struct tidy_meminfo {
	uint64_t total_kb;
	uint64_t free_kb;
	uint64_t avail_kb;
	uint64_t buffers_kb;
	uint64_t cached_kb;
	uint64_t sreclaim_kb;
	uint64_t dirty_kb;
};

struct tidy_opts {
	uint64_t low_avail_kb;
	uint64_t crit_avail_kb;
	uint64_t min_cached_kb;
	uint64_t min_sreclaim_kb;
	int cooldown_sec;
	int tmp_warn_pct;
	int tmp_ttl_sec;
	int quiet;
	int status_only;
	int force;
	int dry_run;
	const char *proc_dir;
	const char *tmp_dir;
	const char *state_file;
};

int tidy_parse_meminfo(const char *path, struct tidy_meminfo *out);
int tidy_read_u64(const char *path, uint64_t *out);
int tidy_decide_drop(const struct tidy_meminfo *mi, const struct tidy_opts *opt, int after_lvl1);
int tidy_is_stale_name(const char *name);
int tidy_clean_tmp(const char *dir_path, int ttl_sec, int dry_run, int64_t now_sec);

#endif
