/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RTL8812FE_PROTO_H
#define RTL8812FE_PROTO_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#endif

#define RTL8812FE_VENDOR_ID	0x10ec
#define RTL8812FE_DEVICE_ID	0xf812
#define RTL8812FE_BAR		2
#define RTL8812FE_BAR_SIZE	0x10000
#define RTL8812FE_BCN_BASE	0x0308
#define RTL8812FE_BE_BASE	0x0328
#define RTL8812FE_RX_BASE	0x0338
#define RTL8812FE_H2C_BASE	0x1320
#define RTL8812FE_H2C_COUNT	0x1328
#define RTL8812FE_H2C_INDEX	0x132c

/* Wire fields can be unaligned, including on big-endian hosts. */
static inline u16 rtl8812fe_get16(const u8 *p)
{
	return (u16)p[0] | ((u16)p[1] << 8);
}

static inline u32 rtl8812fe_get32(const u8 *p)
{
	return rtl8812fe_get16(p) | ((u32)rtl8812fe_get16(p + 2) << 16);
}

static inline void rtl8812fe_put16(u8 *p, u16 value)
{
	p[0] = (u8)value;
	p[1] = (u8)(value >> 8);
}

static inline void rtl8812fe_put32(u8 *p, u32 value)
{
	rtl8812fe_put16(p, (u16)value);
	rtl8812fe_put16(p + 2, (u16)(value >> 16));
}

#define RTL8812FE_TX_PAGE	128U
#define RTL8812FE_BCN_STRIDE	128U
#define RTL8812FE_TXBD_SLOTS	4
#define RTL8812FE_BCN_OWN	(1U << 31)
#define RTL8812FE_RX_LEN_MASK	0x3fffU
#define RTL8812FE_RXBD_LS	(1U << 14)
#define RTL8812FE_RXBD_FS	(1U << 15)
#define RTL8812FE_RX_TAG_MASK	0x1fffU

struct rtl8812fe_txdesc {
	u8 dw[12][4];
};

struct rtl8812fe_rxdesc {
	u8 dw[6][4];
};

struct rtl8812fe_bd {
	u8 control[4];
	u8 address[4];
};

struct rtl8812fe_txbd {
	struct rtl8812fe_bd slot[RTL8812FE_TXBD_SLOTS];
};

struct rtl8812fe_rxbd {
	struct rtl8812fe_bd buffer;
};

struct rtl8812fe_buffer {
	u32 address;
	u32 length;
};

_Static_assert(sizeof(struct rtl8812fe_txdesc) == 48, "TXDESC V1");
_Static_assert(sizeof(struct rtl8812fe_rxdesc) == 24, "RXDESC V1");
_Static_assert(sizeof(struct rtl8812fe_txbd) == 32, "TXBD V1");
_Static_assert(sizeof(struct rtl8812fe_rxbd) == 8, "RXBD V1");

static inline bool rtl8812fe_bd_init(struct rtl8812fe_bd *bd,
				     struct rtl8812fe_buffer buf, u32 limit)
{
	if (!bd || !buf.length || buf.length > limit || limit > 0xffffU)
		return false;
	if (buf.length - 1 > ~(u32)0 - buf.address)
		return false;
	rtl8812fe_put32(bd->control, buf.length);
	rtl8812fe_put32(bd->address, buf.address);
	return true;
}

/* Total bytes include TXDESC and all fragments. */
static inline size_t rtl8812fe_tx_pages(size_t bytes)
{
	return bytes / RTL8812FE_TX_PAGE + (bytes % RTL8812FE_TX_PAGE != 0);
}

static inline u16 rtl8812fe_rx_tag(const struct rtl8812fe_rxbd *bd)
{
	return (rtl8812fe_get32(bd->buffer.control) >> 16) & RTL8812FE_RX_TAG_MASK;
}

static inline u16 rtl8812fe_rx_length(const struct rtl8812fe_rxdesc *desc)
{
	return rtl8812fe_get32(desc->dw[0]) & RTL8812FE_RX_LEN_MASK;
}

bool rtl8812fe_txdesc_init(struct rtl8812fe_txdesc *desc, size_t payload);
bool rtl8812fe_txbd_pack(struct rtl8812fe_txbd *bd,
			 const struct rtl8812fe_buffer *buffers, size_t count);
bool rtl8812fe_rxbd_init(struct rtl8812fe_rxbd *bd, u32 address, u32 length);

#define RTL8812FE_FW_SIGNATURE	0x8812
#define RTL8812FE_FW_HEADER	64U
#define RTL8812FE_FW_TRAILER	8U
#define RTL8812FE_FW_HAS_EMEM	(1U << 4)
#define RTL8812FE_DMEM_MAX	65536U
#define RTL8812FE_IMEM_MAX	65536U
#define RTL8812FE_EMEM_MAX	131072U

struct rtl8812fe_fw_info {
	u16 version;
	u8 subversion;
	u8 subindex;
	u8 month;
	u8 day;
	u8 hour;
	u8 minute;
	u16 year;
	/* Payload sizes exclude each segment's checksum trailer. */
	u32 dmem;
	u32 imem;
	u32 emem;
};

enum rtl8812fe_halmac_offset {
	RTL8812FE_FW_VERSION = 4,
	RTL8812FE_FW_SUBVERSION = 6,
	RTL8812FE_FW_SUBINDEX = 7,
	RTL8812FE_FW_MONTH = 16,
	RTL8812FE_FW_DAY = 17,
	RTL8812FE_FW_HOUR = 18,
	RTL8812FE_FW_MINUTE = 19,
	RTL8812FE_FW_YEAR = 20,
	RTL8812FE_FW_MEM_USAGE = 24,
	RTL8812FE_FW_DMEM_SIZE = 36,
	RTL8812FE_FW_IMEM_SIZE = 48,
	RTL8812FE_FW_EMEM_SIZE = 52,
};

/* Decode only the header. Use rtl8812fe_fw_parse to validate an image. */
static inline bool rtl8812fe_fw_header(const u8 *image, size_t len,
				       struct rtl8812fe_fw_info *fw)
{
	if (!image || !fw || len < RTL8812FE_FW_HEADER)
		return false;
	if (rtl8812fe_get16(image) != RTL8812FE_FW_SIGNATURE)
		return false;

	fw->version = rtl8812fe_get16(image + RTL8812FE_FW_VERSION);
	fw->subversion = image[RTL8812FE_FW_SUBVERSION];
	fw->subindex = image[RTL8812FE_FW_SUBINDEX];
	/* Preserve raw build metadata, including month zero on older images. */
	fw->month = image[RTL8812FE_FW_MONTH];
	fw->day = image[RTL8812FE_FW_DAY];
	fw->hour = image[RTL8812FE_FW_HOUR];
	fw->minute = image[RTL8812FE_FW_MINUTE];
	fw->year = rtl8812fe_get16(image + RTL8812FE_FW_YEAR);
	fw->dmem = rtl8812fe_get32(image + RTL8812FE_FW_DMEM_SIZE);
	fw->imem = rtl8812fe_get32(image + RTL8812FE_FW_IMEM_SIZE);
	fw->emem = rtl8812fe_get32(image + RTL8812FE_FW_EMEM_SIZE);
	return true;
}

bool rtl8812fe_fw_parse(const u8 *image, size_t len, struct rtl8812fe_fw_info *info);

#define RTL8812FE_CAL_MAGIC	0x43323146U /* F12C */
#define RTL8812FE_CAL_VERSION	1
#define RTL8812FE_XCAP_MAX	127
#define RTL8812FE_CHANNELS	196
#define RTL8812FE_PATHS		2

/* A valid zero has both flags set. Missing entries keep their positions. */
#define RTL8812FE_PRESENT	1U
#define RTL8812FE_VALID		2U
#define RTL8812FE_POWER_READY	(RTL8812FE_PRESENT | RTL8812FE_VALID)

struct rtl8812fe_power {
	u8 flags;
	u8 value;
};

/* Unit-local v1 wire record. CRC-32/IEEE covers all preceding bytes. */
struct rtl8812fe_cal {
	u8 magic[4];
	u8 version;
	u8 length[2];
	u8 xcap[2];
	u8 ther;
	struct rtl8812fe_power ht40_1s[RTL8812FE_PATHS][RTL8812FE_CHANNELS];
	u8 crc[4];
};

_Static_assert(sizeof(struct rtl8812fe_cal) == 798, "calibration v1");

u32 rtl8812fe_cal_crc(const struct rtl8812fe_cal *cal);
bool rtl8812fe_cal_valid(const struct rtl8812fe_cal *cal, size_t len);
bool rtl8812fe_cal_seal(struct rtl8812fe_cal *cal);

/* For a validated record, path A/B = 0/1, channel = 1..196. */
static inline bool rtl8812fe_cal_power(const struct rtl8812fe_cal *cal, size_t path,
				       size_t channel, u8 *value)
{
	const struct rtl8812fe_power *entry;

	if (!cal || !value || path >= RTL8812FE_PATHS ||
	    !channel || channel > RTL8812FE_CHANNELS)
		return false;
	entry = &cal->ht40_1s[path][channel - 1];
	if (entry->flags != RTL8812FE_POWER_READY)
		return false;
	*value = entry->value;
	return true;
}

#endif
