/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/*
 * DIGISOL DG-GR6011 (RTL9603CVD / RTL9601D-VD) EPON character device ABI.
 *
 * Device node: /dev/pon0epon (misc char device, single-open per fd).
 *
 * Stream framing on read() and write():
 *   4-byte header followed by payload bytes (host endian; MIPS32 BE on SoC):
 *     hdr[0] = kind   (RTL9603D_EPON_MSG_*)
 *     hdr[1] = idx    (LLID table index, 0..RTL9603D_EPON_LLIDS-1)
 *     hdr[2] = event  (RTL9603D_EPON_EV_* for MSG_EVENT; 0 for OAM frames)
 *     hdr[3] = 0      (reserved, must be 0 on write)
 *   For MSG_OAM_RX / MSG_OAM_TX: payload is raw Ethernet frame without FCS
 *   (DA first, 18..1514 bytes, EtherType 0x8809, subtype 0x03).
 *   For MSG_EVENT: payload length is 0.
 *
 * Control operations use ioctl() with magic 'E'.
 * Laser safety: RTL9603D_EPON_IOC_LASER_SET with enable=1 requires
 * confirm_magic == RTL9603D_EPON_LASER_MAGIC; default at boot is OFF.
 */
#ifndef _UAPI_LINUX_RTL9603D_EPON_H
#define _UAPI_LINUX_RTL9603D_EPON_H

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <stdint.h>
#include <sys/ioctl.h>
#endif

#define RTL9603D_EPON_DEV_NAME		"pon0epon"
#define RTL9603D_EPON_DEV_PATH		"/dev/pon0epon"
#define RTL9603D_EPON_LLIDS		8U
#define RTL9603D_EPON_LLID_NONE		0x7fffU
#define RTL9603D_EPON_FRAME_MAX		1514U
#define RTL9603D_EPON_FRAME_MIN		18U
#define RTL9603D_EPON_HDR_LEN		4U

/* Stream message kinds */
#define RTL9603D_EPON_MSG_OAM_RX	1U
#define RTL9603D_EPON_MSG_EVENT		2U
#define RTL9603D_EPON_MSG_OAM_TX	1U

/* Link event codes (hdr[2] when hdr[0] == RTL9603D_EPON_MSG_EVENT) */
#define RTL9603D_EPON_EV_LOS		1U
#define RTL9603D_EPON_EV_SIGNAL		2U
#define RTL9603D_EPON_EV_REGISTERED	3U
#define RTL9603D_EPON_EV_DEREGISTERED	4U
#define RTL9603D_EPON_EV_REFUSED	5U

/* OAM control actions */
#define RTL9603D_EPON_OAM_UP		1U
#define RTL9603D_EPON_OAM_DOWN		2U
#define RTL9603D_EPON_OAM_LOOPBACK_ON	3U
#define RTL9603D_EPON_OAM_LOOPBACK_OFF	4U
#define RTL9603D_EPON_OAM_DATA_HOLD	5U
#define RTL9603D_EPON_OAM_DATA_OPEN	6U

/* Explicit opt-in magic required to enable optical laser TX ("LASR") */
#define RTL9603D_EPON_LASER_MAGIC	0x4c415352U

#define RTL9603D_EPON_IOC_MAGIC		'E'

struct rtl9603d_epon_status {
	uint32_t active;	/* 1: EPON mode active */
	uint32_t los;		/* 1: no RX sync / loss of signal */
	uint32_t laser;		/* 1: optical TX currently enabled */
	uint32_t laser_auth;	/* 1: explicit opt-in granted */
	uint32_t chip_id;	/* switch reg 0x010000 */
	uint32_t chip_rev;	/* switch reg 0x010004 rev byte */
	uint32_t uni_link;	/* 1: lan1 (port 3) link up */
	uint32_t rx_state;	/* SDS_EXT_REG29 (0x040a74) low 10 bits */
};

struct rtl9603d_epon_llid_arg {
	uint32_t idx;
	uint32_t valid;
	uint32_t llid;
	uint8_t  mac[6];
	uint8_t  pad[2];
};

struct rtl9603d_epon_register_arg {
	uint32_t idx;
	uint8_t  mac[6];
	uint8_t  pad[2];
};

struct rtl9603d_epon_fec_arg {
	uint32_t us;
	uint32_t ds;
};

struct rtl9603d_epon_churn_arg {
	uint32_t idx;
	uint32_t key_idx;	/* 0 or 1 */
	uint8_t  key[3];
	uint8_t  pad;
};

struct rtl9603d_epon_oam_arg {
	uint32_t idx;
	uint32_t what;		/* RTL9603D_EPON_OAM_* */
};

struct rtl9603d_epon_tx_power_arg {
	uint32_t seconds;	/* 0=on (if auth), 0xffff=off until 0, else timer */
};

struct rtl9603d_epon_laser_arg {
	uint32_t enable;	/* 0=off, 1=on (requires confirm_magic) */
	uint32_t confirm_magic;	/* RTL9603D_EPON_LASER_MAGIC */
};

struct rtl9603d_epon_mib_arg {
	uint32_t port;		/* 3=lan1, 4=pon0, 5=cpu */
	uint32_t offset;	/* byte offset relative to 0x032000 + 0x80*port */
	uint32_t is_64bit;	/* 1=read 64-bit counter (low+high) */
	uint32_t pad;
	uint64_t value;
};

#define RTL9603D_EPON_IOC_STATUS	_IOR(RTL9603D_EPON_IOC_MAGIC, 0x00, struct rtl9603d_epon_status)
#define RTL9603D_EPON_IOC_LLID_GET	_IOWR(RTL9603D_EPON_IOC_MAGIC, 0x01, struct rtl9603d_epon_llid_arg)
#define RTL9603D_EPON_IOC_LLID_SET	_IOW(RTL9603D_EPON_IOC_MAGIC, 0x02, struct rtl9603d_epon_llid_arg)
#define RTL9603D_EPON_IOC_REGISTER	_IOW(RTL9603D_EPON_IOC_MAGIC, 0x03, struct rtl9603d_epon_register_arg)
#define RTL9603D_EPON_IOC_FEC_GET	_IOR(RTL9603D_EPON_IOC_MAGIC, 0x04, struct rtl9603d_epon_fec_arg)
#define RTL9603D_EPON_IOC_FEC_SET	_IOW(RTL9603D_EPON_IOC_MAGIC, 0x05, struct rtl9603d_epon_fec_arg)
#define RTL9603D_EPON_IOC_CHURN_KEY	_IOW(RTL9603D_EPON_IOC_MAGIC, 0x06, struct rtl9603d_epon_churn_arg)
#define RTL9603D_EPON_IOC_OAM_CTRL	_IOW(RTL9603D_EPON_IOC_MAGIC, 0x07, struct rtl9603d_epon_oam_arg)
#define RTL9603D_EPON_IOC_TX_POWER	_IOW(RTL9603D_EPON_IOC_MAGIC, 0x08, struct rtl9603d_epon_tx_power_arg)
#define RTL9603D_EPON_IOC_LASER_SET	_IOW(RTL9603D_EPON_IOC_MAGIC, 0x09, struct rtl9603d_epon_laser_arg)
#define RTL9603D_EPON_IOC_PORT_MIB	_IOWR(RTL9603D_EPON_IOC_MAGIC, 0x0a, struct rtl9603d_epon_mib_arg)

#endif /* _UAPI_LINUX_RTL9603D_EPON_H */
