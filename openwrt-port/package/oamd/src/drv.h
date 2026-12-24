/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Transport layer between oamd and /dev/pon0epon (rtl9603d_pon.c).
 */
#ifndef GR6011_EPON_DRV_H
#define GR6011_EPON_DRV_H

#include <stdint.h>
#include "rtl9603d_epon.h"

int drv_open(const char *dev_path, unsigned timeout_ms);
void drv_close(void);
int drv_recv(unsigned *idx, unsigned *event, uint8_t *buf, uint32_t buf_sz,
	     uint32_t *len);
int drv_send_oam(unsigned idx, const uint8_t *frame, uint32_t len);

int drv_status(struct rtl9603d_epon_status *s);
int drv_llid_get(unsigned idx, struct rtl9603d_epon_llid_arg *a);
int drv_llid_drop(unsigned idx);
int drv_register(unsigned idx, const uint8_t mac[6]);
int drv_fec_get(int *us, int *ds);
int drv_fec_us_set(int on);
int drv_churn_key(unsigned idx, unsigned key_idx, const uint8_t key[3]);
int drv_oam(unsigned idx, unsigned what);
int drv_tx_power(uint32_t seconds);
int drv_laser_set(int enable);
int drv_optics(uint8_t out[10]);
int drv_mib_read(unsigned port, uint32_t offset, int is_64bit, uint64_t *val);

#endif
