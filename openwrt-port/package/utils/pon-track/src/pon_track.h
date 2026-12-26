/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_TRACK_H
#define PON_TRACK_H

#include <stdint.h>
#include <stdio.h>

struct pt_paths {
	const char *epon_status;
	const char *oamd_status;
	const char *hwmon_dir;
	const char *thermal_temp;
	const char *pon_dir;
	const char *lan_dir;
	const char *interrupts;
	const char *meminfo;
};

struct pt_data {
	char mode[16];
	char sds_cfg[16];
	char rx_state[16];
	char llid0[16];
	char sidvalid[16];
	int laser;
	int sig_det;
	int rx_sync;
	int oam_up;
	uint32_t fec_corr;
	uint32_t fec_uncorr;
	uint32_t crc8;
	uint32_t disc;
	uint32_t oam_rx;
	uint32_t oam_rx_drop;
	uint32_t oam_tx;
	uint32_t oam_tx_drop;

	int oamd_present;
	char oamd_state[16];
	char ctc_ver[16];
	char auth[16];
	uint32_t reg;
	uint32_t dereg;
	uint32_t los;
	uint32_t oam_lost;
	uint32_t drv_err;

	int has_ddm;
	int32_t temp_mc;
	int32_t vcc_mv;
	int32_t bias_ma;
	int32_t tx_uw;
	int32_t rx_uw;
	int has_soc_temp;
	int32_t soc_mc;

	char pon_state[16];
	int pon_speed;
	char pon_duplex[12];
	uint64_t pon_rx_pkt;
	uint64_t pon_tx_pkt;
	uint64_t pon_rx_drop;
	uint64_t pon_tx_drop;

	int lan_speed;
	char lan_duplex[12];
	int eth_irq;
	uint64_t eth_c0;
	uint64_t eth_c1;
	uint64_t irq_err;
	uint32_t mem_free_kb;
	uint32_t mem_avail_kb;
};

int pt_uw_to_dbm_x10(int32_t uw);
void pt_collect(const struct pt_paths *p, struct pt_data *d);
void pt_render_full(const struct pt_data *d, FILE *out);
void pt_render_compact(const struct pt_data *d, FILE *out);

#endif
