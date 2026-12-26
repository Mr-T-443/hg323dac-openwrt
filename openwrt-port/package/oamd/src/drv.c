/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * POSIX /dev/pon0epon transport for DIGISOL DG-GR6011 oamd.
 * Reads SFF-8472 DDM live from /sys/class/hwmon/hwmon* (name == "gn25l95").
 */
#include "drv.h"
#include "oam.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int drv_fd = -1;
static int drv_timeout_ms = 50;

int drv_open(const char *dev_path, unsigned timeout_ms)
{
	const char *path = dev_path ? dev_path : RTL9603D_EPON_DEV_PATH;

	if (drv_fd >= 0)
		return 0;
	drv_fd = open(path, O_RDWR | O_CLOEXEC);
	if (drv_fd < 0)
		return -errno;
	drv_timeout_ms = (int)timeout_ms;
	return 0;
}

void drv_close(void)
{
	if (drv_fd >= 0) {
		close(drv_fd);
		drv_fd = -1;
	}
}

int drv_recv(unsigned *idx, unsigned *event, uint8_t *buf, uint32_t buf_sz,
	     uint32_t *len)
{
	struct pollfd pfd;
	ssize_t n;
	int pr;

	if (drv_fd < 0)
		return -EBADF;
	if (!idx || !event || !len || !buf || buf_sz < RTL9603D_EPON_HDR_LEN)
		return -EINVAL;

	pfd.fd = drv_fd;
	pfd.events = POLLIN;
	pfd.revents = 0;
	pr = poll(&pfd, 1, drv_timeout_ms);
	if (pr <= 0)
		return (pr == 0 || errno == EINTR) ? 0 : -errno;

	n = read(drv_fd, buf, buf_sz);
	if (n < (ssize_t)RTL9603D_EPON_HDR_LEN)
		return (n < 0 && (errno == EAGAIN || errno == EINTR)) ? 0 : -EIO;
	if (buf[0] != RTL9603D_EPON_MSG_OAM_RX &&
	    buf[0] != RTL9603D_EPON_MSG_EVENT)
		return 0;

	*idx = buf[1];
	*event = buf[2];
	*len = (uint32_t)n - RTL9603D_EPON_HDR_LEN;
	return (int)buf[0];
}

int drv_send_oam(unsigned idx, const uint8_t *frame, uint32_t len)
{
	uint8_t tx[RTL9603D_EPON_HDR_LEN + RTL9603D_EPON_FRAME_MAX];
	ssize_t n;

	if (drv_fd < 0 || !frame || idx >= RTL9603D_EPON_LLIDS)
		return -EINVAL;
	if (len < RTL9603D_EPON_FRAME_MIN || len > RTL9603D_EPON_FRAME_MAX)
		return -EINVAL;

	tx[0] = RTL9603D_EPON_MSG_OAM_TX;
	tx[1] = (uint8_t)idx;
	tx[2] = 0;
	tx[3] = 0;
	memcpy(tx + RTL9603D_EPON_HDR_LEN, frame, len);

	n = write(drv_fd, tx, RTL9603D_EPON_HDR_LEN + len);
	if (n != (ssize_t)(RTL9603D_EPON_HDR_LEN + len))
		return n < 0 ? -errno : -EIO;
	return 0;
}

static int drv_ioc(unsigned long req, void *arg)
{
	if (drv_fd < 0)
		return -EBADF;
	if (ioctl(drv_fd, req, arg) < 0)
		return -errno;
	return 0;
}

int drv_status(struct rtl9603d_epon_status *s)
{
	return drv_ioc(RTL9603D_EPON_IOC_STATUS, s);
}

int drv_llid_get(unsigned idx, struct rtl9603d_epon_llid_arg *a)
{
	memset(a, 0, sizeof(*a));
	a->idx = idx;
	return drv_ioc(RTL9603D_EPON_IOC_LLID_GET, a);
}

int drv_llid_drop(unsigned idx)
{
	struct rtl9603d_epon_llid_arg a;
	int rc = drv_llid_get(idx, &a);

	if (rc)
		return rc;
	a.valid = 0;
	a.llid = RTL9603D_EPON_LLID_NONE;
	return drv_ioc(RTL9603D_EPON_IOC_LLID_SET, &a);
}

int drv_register(unsigned idx, const uint8_t mac[6])
{
	struct rtl9603d_epon_register_arg a;

	memset(&a, 0, sizeof(a));
	a.idx = idx;
	memcpy(a.mac, mac, 6);
	return drv_ioc(RTL9603D_EPON_IOC_REGISTER, &a);
}

int drv_fec_get(int *us, int *ds)
{
	struct rtl9603d_epon_fec_arg a = { 0 };
	int rc = drv_ioc(RTL9603D_EPON_IOC_FEC_GET, &a);

	if (rc)
		return rc;
	*us = (int)a.us;
	*ds = (int)a.ds;
	return 0;
}

int drv_fec_us_set(int on)
{
	struct rtl9603d_epon_fec_arg a = { 0 };
	int us = 0, ds = 0, rc = drv_fec_get(&us, &ds);

	if (rc)
		return rc;
	a.us = on ? 1U : 0U;
	a.ds = (uint32_t)ds;
	return drv_ioc(RTL9603D_EPON_IOC_FEC_SET, &a);
}

int drv_churn_key(unsigned idx, unsigned key_idx, const uint8_t key[3])
{
	struct rtl9603d_epon_churn_arg a;

	memset(&a, 0, sizeof(a));
	a.idx = idx;
	a.key_idx = key_idx;
	memcpy(a.key, key, 3);
	return drv_ioc(RTL9603D_EPON_IOC_CHURN_KEY, &a);
}

int drv_oam(unsigned idx, unsigned what)
{
	struct rtl9603d_epon_oam_arg a = { .idx = idx, .what = what };

	return drv_ioc(RTL9603D_EPON_IOC_OAM_CTRL, &a);
}

int drv_tx_power(uint32_t seconds)
{
	struct rtl9603d_epon_tx_power_arg a = { .seconds = seconds };

	return drv_ioc(RTL9603D_EPON_IOC_TX_POWER, &a);
}

int drv_laser_set(int enable)
{
	struct rtl9603d_epon_laser_arg a = {
		.enable = enable ? 1U : 0U,
		.confirm_magic = enable ? RTL9603D_EPON_LASER_MAGIC : 0U,
	};

	return drv_ioc(RTL9603D_EPON_IOC_LASER_SET, &a);
}

int drv_mib_read(unsigned port, uint32_t offset, int is_64bit, uint64_t *val)
{
	struct rtl9603d_epon_mib_arg a;
	int rc;

	memset(&a, 0, sizeof(a));
	a.port = port;
	a.offset = offset;
	a.is_64bit = is_64bit ? 1U : 0U;
	rc = drv_ioc(RTL9603D_EPON_IOC_PORT_MIB, &a);
	if (!rc)
		*val = a.value;
	return rc;
}

static int read_sysfs_long(const char *dir, const char *attr, long *out)
{
	char path[320], buf[64], *end = NULL;
	FILE *fp;
	long val;

	if (snprintf(path, sizeof(path), "%s/%s", dir, attr) >= (int)sizeof(path))
		return -1;
	fp = fopen(path, "r");
	if (!fp)
		return -1;
	if (!fgets(buf, sizeof(buf), fp)) {
		fclose(fp);
		return -1;
	}
	fclose(fp);
	errno = 0;
	val = strtol(buf, &end, 10);
	if (errno != 0 || end == buf)
		return -1;
	*out = val;
	return 0;
}

static uint16_t clamp_mul_u16(long v, long mul)
{
	if (v <= 0 || mul <= 0)
		return 0;
	if (v > 65535L / mul)
		return 65535;
	return (uint16_t)(v * mul);
}

static uint16_t clamp_temp_sff(long temp_mc)
{
	long min_mc = (-32768L * 1000L) / 256L;
	long max_mc = (32767L * 1000L) / 256L;

	if (temp_mc < min_mc)
		temp_mc = min_mc;
	else if (temp_mc > max_mc)
		temp_mc = max_mc;
	return (uint16_t)(int16_t)((temp_mc * 256L) / 1000L);
}

static int find_gn25l95_hwmon(char *out, size_t sz)
{
	DIR *d = opendir("/sys/class/hwmon");
	struct dirent *de;

	if (!d)
		return -1;
	while ((de = readdir(d)) != NULL) {
		char path[320], name[64];
		FILE *fp;

		if (de->d_name[0] == '.')
			continue;
		if (snprintf(path, sizeof(path), "/sys/class/hwmon/%s/name",
			     de->d_name) >= (int)sizeof(path))
			continue;
		fp = fopen(path, "r");
		if (!fp)
			continue;
		name[0] = '\0';
		if (fgets(name, sizeof(name), fp)) {
			name[strcspn(name, "\r\n")] = '\0';
			if (strcmp(name, "gn25l95") == 0) {
				int n = snprintf(out, sz, "/sys/class/hwmon/%s", de->d_name);

				fclose(fp);
				closedir(d);
				return (n > 0 && n < (int)sz) ? 0 : -1;
			}
		}
		fclose(fp);
	}
	closedir(d);
	return -1;
}

/* Convert Linux hwmon readings (mC, mV, mA, uW) to SFF-8472 A2h 16-bit BE. */
int drv_optics(uint8_t out[10])
{
	char hdir[288];
	long temp_mc = 0, vcc_mv = 0, bias_ma = 0, tx_uw = 0, rx_uw = 0;

	if (!out)
		return -EINVAL;
	if (find_gn25l95_hwmon(hdir, sizeof(hdir)) != 0)
		return -ENODEV;
	if (read_sysfs_long(hdir, "temp1_input", &temp_mc) != 0 ||
	    read_sysfs_long(hdir, "in0_input", &vcc_mv) != 0 ||
	    read_sysfs_long(hdir, "curr1_input", &bias_ma) != 0 ||
	    read_sysfs_long(hdir, "power1_input", &tx_uw) != 0 ||
	    read_sysfs_long(hdir, "power2_input", &rx_uw) != 0)
		return -EIO;

	oam_put16(out + 0, clamp_temp_sff(temp_mc));
	oam_put16(out + 2, clamp_mul_u16(vcc_mv, 10L));
	oam_put16(out + 4, clamp_mul_u16(bias_ma, 500L));
	oam_put16(out + 6, clamp_mul_u16(tx_uw, 10L));
	oam_put16(out + 8, clamp_mul_u16(rx_uw, 10L));
	return 0;
}
