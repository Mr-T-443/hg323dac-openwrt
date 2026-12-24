/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * UCI configuration reader for /etc/config/gr6011 (section gr6011.pon).
 * No hardcoded MAC address: epon_mac must be provided in UCI.
 */
#ifndef GR6011_EPON_CFG_H
#define GR6011_EPON_CFG_H

#include <stdint.h>

struct oamd_cfg {
	uint8_t mac[6];
	uint8_t ctc_oui[3];
	char mode[16];
	char vendor_id[5];
	char model[5];
	char hw_ver[9];
	char ext_model[17];
	char loid[25];
	char loid_passwd[13];
	int laser;		/* explicit opt-in: 1 ONLY if gr6011.pon.laser='1' */
	int silent_mode;	/* default 1 */
	int accept_reboot;	/* default 0 */
	int swdl_reject;	/* default 0 */
	int data_hold;		/* default 0 */
	int oam_oui_set;
	uint8_t oam_oui[3];
	int oam_vendor_set;
	uint8_t oam_vendor[4];
	int oam_cfg_set;
	uint8_t oam_cfg;
	int tk_fw_set;
	uint8_t tk_fw[2];
	char tk_name[64];
};

int cfg_parse_mac(const char *s, uint8_t out[6]);
int cfg_parse_hex(const char *s, uint8_t *out, int n);
int cfg_load(struct oamd_cfg *c, const char *conf_dir);

#endif
