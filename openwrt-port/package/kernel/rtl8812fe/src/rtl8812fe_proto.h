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

#define RTL8812FE_BW_20MHZ		0U
#define RTL8812FE_BW_40MHZ		1U
#define RTL8812FE_BW_80MHZ		2U

#define RTL8812FE_TXSC_DONT_CARE	0U
#define RTL8812FE_TXSC_20_B_40_A	1U /* 20M upper in 40M / 20_B_40_A in 80M */
#define RTL8812FE_TXSC_20_A_40_B	2U /* 20M lower in 40M / 20_A_40_B in 80M */
#define RTL8812FE_TXSC_20_A_40_A	3U /* 20M upmost in 80M */
#define RTL8812FE_TXSC_20_B_40_B	4U /* 20M lowest in 80M */
#define RTL8812FE_TXSC_40_A		9U /* 40M upper in 80M */
#define RTL8812FE_TXSC_40_B		10U /* 40M lower in 80M */

#define RTL8812FE_TX_RATE_6M		0x04U
#define RTL8812FE_TX_RATE_54M		0x0bU
#define RTL8812FE_TX_RATE_MCS0		0x0cU
#define RTL8812FE_TX_RATE_MCS15		0x1bU
#define RTL8812FE_TX_RATE_VHT1SS_MCS0	0x2cU
#define RTL8812FE_TX_RATE_VHT1SS_MCS9	0x35U
#define RTL8812FE_TX_RATE_VHT2SS_MCS0	0x36U
#define RTL8812FE_TX_RATE_VHT2SS_MCS9	0x3fU

#define RTL8812FE_TX_DW3_USERATE	(1U << 8)
#define RTL8812FE_TX_DW3_DISDATAFB	(1U << 10)
#define RTL8812FE_TX_DW3_RTSEN		(1U << 12)
#define RTL8812FE_TX_DW4_DATA_FB_SH	8U
#define RTL8812FE_TX_DW4_RTS_FB_SH	13U
#define RTL8812FE_TX_DW4_RTY_LMT_EN	(1U << 17)
#define RTL8812FE_TX_DW4_RTSRATE_SH	24U
#define RTL8812FE_TX_DW5_DATA_SHORT	(1U << 4)
#define RTL8812FE_TX_DW5_DATA_BW_SH	5U
#define RTL8812FE_TX_DW5_TX_ANT_SH	24U
#define RTL8812FE_TX_ANT_AB		3U

#define RTL8812FE_TX_RC_MCS		(1U << 0)
#define RTL8812FE_TX_RC_VHT_MCS		(1U << 1)
#define RTL8812FE_TX_RC_SHORT_GI	(1U << 2)
#define RTL8812FE_TX_RC_BW_40		(1U << 3)
#define RTL8812FE_TX_RC_BW_80		(1U << 4)
#define RTL8812FE_TX_RC_USE_RTS		(1U << 5)
#define RTL8812FE_TX_RC_HW_RA		(1U << 6)

#define RTL8812FE_TX_CTX_DATA		(1U << 0)
#define RTL8812FE_TX_CTX_MCAST		(1U << 1)
#define RTL8812FE_TX_CTX_HAS_STA	(1U << 2)
#define RTL8812FE_TX_CTX_CTRL_PORT	(1U << 3)
#define RTL8812FE_TX_CTX_REQ_STATUS	(1U << 4)
#define RTL8812FE_TX_CTX_PROBE		(1U << 5)
#define RTL8812FE_TX_CTX_MINRATE	(1U << 6)
#define RTL8812FE_TX_CTX_NO_ACK		(1U << 7)
#define RTL8812FE_TX_CTX_NO_CCK		(1U << 8)
#define RTL8812FE_TX_CTX_RA_READY	(1U << 9)

#define RTL8812FE_TX_CTX_SPECIAL	(RTL8812FE_TX_CTX_MCAST | \
					 RTL8812FE_TX_CTX_CTRL_PORT | \
					 RTL8812FE_TX_CTX_REQ_STATUS | \
					 RTL8812FE_TX_CTX_PROBE | \
					 RTL8812FE_TX_CTX_MINRATE | \
					 RTL8812FE_TX_CTX_NO_ACK | \
					 RTL8812FE_TX_CTX_NO_CCK)

struct rtl8812fe_vht_peer_cap {
	u8 max_nss;		/* 1..2 */
	u8 max_mcs_1ss;		/* 0..9, or 0xff if unsupported */
	u8 max_mcs_2ss;		/* 0..9, or 0xff if unsupported */
	bool allow_2ss;		/* calibrated 2-path TX ready */
};

struct rtl8812fe_tx_rate_spec {
	int idx;
	u8 vht_mcs;
	u8 vht_nss;
	u32 flags;
};

struct rtl8812fe_tx_dw345 {
	u32 dw3;
	u32 dw4;
	u32 dw5;
};

static inline u8 rtl8812fe_tx_data_sc_byte(u8 pri20, u8 pri40)
{
	return (u8)((pri20 & 0x0fU) | ((pri40 & 0x0fU) << 4));
}

static inline bool rtl8812fe_tx_pri80(u32 adiff, bool above, u8 *pri20, u8 *pri40)
{
	if (adiff == 30U) {
		*pri20 = above ? RTL8812FE_TXSC_20_A_40_A : RTL8812FE_TXSC_20_B_40_B;
		*pri40 = above ? RTL8812FE_TXSC_40_A : RTL8812FE_TXSC_40_B;
		return true;
	}
	if (adiff == 10U) {
		*pri20 = above ? RTL8812FE_TXSC_20_B_40_A : RTL8812FE_TXSC_20_A_40_B;
		*pri40 = above ? RTL8812FE_TXSC_40_A : RTL8812FE_TXSC_40_B;
		return true;
	}
	return false;
}

static inline bool rtl8812fe_tx_pri_wide(u8 hw_bw, u32 pri_freq, u32 center_freq,
					 u8 *pri20, u8 *pri40)
{
	bool above = pri_freq > center_freq;
	u32 adiff = above ? pri_freq - center_freq : center_freq - pri_freq;

	if (hw_bw == RTL8812FE_BW_40MHZ) {
		if (adiff != 10U)
			return false;
		*pri20 = above ? RTL8812FE_TXSC_20_B_40_A : RTL8812FE_TXSC_20_A_40_B;
		return true;
	}
	if (hw_bw == RTL8812FE_BW_80MHZ)
		return rtl8812fe_tx_pri80(adiff, above, pri20, pri40);
	return false;
}

static inline bool rtl8812fe_tx_pri_idx(u8 hw_bw, u32 pri_freq, u32 center_freq,
					u8 *pri20, u8 *pri40)
{
	if (!pri20 || !pri40)
		return false;
	*pri20 = RTL8812FE_TXSC_DONT_CARE;
	*pri40 = RTL8812FE_TXSC_DONT_CARE;
	if (hw_bw == RTL8812FE_BW_20MHZ)
		return !center_freq || pri_freq == center_freq;
	if (!pri_freq || !center_freq)
		return false;
	return rtl8812fe_tx_pri_wide(hw_bw, pri_freq, center_freq, pri20, pri40);
}

static inline u8 rtl8812fe_tx_hw_rate(const struct rtl8812fe_tx_rate_spec *r)
{
	u8 idx;

	if (!r || r->idx < 0)
		return RTL8812FE_TX_RATE_6M;
	if (r->flags & RTL8812FE_TX_RC_VHT_MCS) {
		u8 mcs = r->vht_mcs > 9U ? 9U : r->vht_mcs;

		return (u8)((r->vht_nss >= 2U ? RTL8812FE_TX_RATE_VHT2SS_MCS0 :
						RTL8812FE_TX_RATE_VHT1SS_MCS0) + mcs);
	}
	idx = (u8)(r->idx > 15 ? 15 : r->idx);
	if (r->flags & RTL8812FE_TX_RC_MCS)
		return (u8)(RTL8812FE_TX_RATE_MCS0 + idx);
	return (u8)(RTL8812FE_TX_RATE_6M + (idx > 7U ? 7U : idx));
}

static inline u8 rtl8812fe_tx_req_bw(const struct rtl8812fe_tx_rate_spec *r)
{
	u32 flags;

	if (!r || r->idx < 0)
		return RTL8812FE_BW_20MHZ;
	flags = r->flags;
	if ((flags & RTL8812FE_TX_RC_VHT_MCS) && (flags & RTL8812FE_TX_RC_BW_80))
		return RTL8812FE_BW_80MHZ;
	if ((flags & (RTL8812FE_TX_RC_MCS | RTL8812FE_TX_RC_VHT_MCS)) &&
	    (flags & (RTL8812FE_TX_RC_BW_40 | RTL8812FE_TX_RC_BW_80)))
		return RTL8812FE_BW_40MHZ;
	return RTL8812FE_BW_20MHZ;
}

static inline void rtl8812fe_tx_data_bw_sc(u8 ch_bw, u8 pri20, u8 pri40,
					   const struct rtl8812fe_tx_rate_spec *r,
					   u8 *data_bw, u8 *data_sc)
{
	u8 cap = ch_bw > RTL8812FE_BW_80MHZ ? RTL8812FE_BW_20MHZ : ch_bw;
	u8 bw = rtl8812fe_tx_req_bw(r);

	if (bw > cap)
		bw = cap;
	*data_bw = bw;
	if (bw == cap)
		*data_sc = RTL8812FE_TXSC_DONT_CARE;
	else if (bw == RTL8812FE_BW_40MHZ)
		*data_sc = pri40 & 0x0fU;
	else
		*data_sc = pri20 & 0x0fU;
}

static inline void rtl8812fe_tx_bcn_dw345(u8 ch_bw, u8 pri20,
					  struct rtl8812fe_tx_dw345 *out)
{
	u8 sc = ch_bw == RTL8812FE_BW_20MHZ ? RTL8812FE_TXSC_DONT_CARE :
					      (u8)(pri20 & 0x0fU);

	if (!out)
		return;
	out->dw3 = RTL8812FE_TX_DW3_USERATE | RTL8812FE_TX_DW3_DISDATAFB;
	out->dw4 = RTL8812FE_TX_RATE_6M |
		   (RTL8812FE_TX_RATE_6M << RTL8812FE_TX_DW4_RTS_FB_SH) |
		   (RTL8812FE_TX_RATE_6M << RTL8812FE_TX_DW4_RTSRATE_SH);
	out->dw5 = (u32)sc | (RTL8812FE_TX_ANT_AB << RTL8812FE_TX_DW5_TX_ANT_SH);
}

static inline void rtl8812fe_tx_mgmt_dw345(u8 ch_bw, u8 pri20, bool is_bmc_data,
					   struct rtl8812fe_tx_dw345 *out)
{
	if (!out)
		return;
	rtl8812fe_tx_bcn_dw345(ch_bw, pri20, out);
	if (is_bmc_data)
		out->dw4 |= RTL8812FE_TX_DW4_RTY_LMT_EN;
}

static inline bool rtl8812fe_tx_can_hw_ra(bool enable_hw_ra, u8 macid, u32 ctx_flags)
{
	const u32 req = RTL8812FE_TX_CTX_DATA | RTL8812FE_TX_CTX_HAS_STA |
			RTL8812FE_TX_CTX_RA_READY;

	if (!enable_hw_ra || !macid || macid > 127U)
		return false;
	if ((ctx_flags & req) != req)
		return false;
	return !(ctx_flags & RTL8812FE_TX_CTX_SPECIAL);
}

static inline bool rtl8812fe_tx_can_seed_vht(bool use_hw_ra, int seed_mcs,
					     u32 ctx_flags,
					     const struct rtl8812fe_tx_rate_spec *r)
{
	const u32 req = RTL8812FE_TX_CTX_DATA | RTL8812FE_TX_CTX_HAS_STA;

	if (use_hw_ra || seed_mcs <= 0 || !r || r->idx < 0)
		return false;
	if ((ctx_flags & req) != req || (ctx_flags & RTL8812FE_TX_CTX_SPECIAL))
		return false;
	return (r->flags & RTL8812FE_TX_RC_VHT_MCS) && r->vht_mcs == 0U;
}

static inline bool rtl8812fe_vht_pick_nss(const struct rtl8812fe_vht_peer_cap *cap,
					  u8 req_nss, u8 *nss_out, u8 *mcs_cap_out)
{
	u8 nss = req_nss >= 2U ? 2U : 1U;

	if (nss == 2U && (cap->max_nss < 2U || !cap->allow_2ss || cap->max_mcs_2ss > 9U))
		nss = 1U;
	if (nss == 2U) {
		*nss_out = 2U;
		*mcs_cap_out = cap->max_mcs_2ss;
		return true;
	}
	if (cap->max_mcs_1ss > 9U)
		return false;
	*nss_out = 1U;
	*mcs_cap_out = cap->max_mcs_1ss;
	return true;
}

static inline bool rtl8812fe_tx_apply_vht_seed(u8 ch_bw, int seed_mcs, int vht_cap_mcs,
					       const struct rtl8812fe_vht_peer_cap *cap,
					       struct rtl8812fe_tx_rate_spec *r)
{
	u8 max_bw = ch_bw > RTL8812FE_BW_80MHZ ? RTL8812FE_BW_20MHZ : ch_bw;
	u8 nss, peer_mcs, target, req_bw, eff_bw;

	if (!cap || !r || seed_mcs <= 0 || r->idx < 0 ||
	    !(r->flags & RTL8812FE_TX_RC_VHT_MCS) || r->vht_mcs != 0U)
		return false;
	if (!rtl8812fe_vht_pick_nss(cap, r->vht_nss, &nss, &peer_mcs))
		return false;
	target = seed_mcs > 9 ? 9U : (u8)seed_mcs;
	if (target > peer_mcs)
		target = peer_mcs;
	if (vht_cap_mcs >= 0 && vht_cap_mcs <= 9 && target > (u8)vht_cap_mcs)
		target = (u8)vht_cap_mcs;
	req_bw = rtl8812fe_tx_req_bw(r);
	eff_bw = req_bw > max_bw ? max_bw : req_bw;
	if (eff_bw == RTL8812FE_BW_20MHZ && target > 8U)
		target = 8U;
	if (target == 0U && nss == (r->vht_nss >= 2U ? 2U : 1U))
		return false;
	r->vht_mcs = target;
	r->vht_nss = nss;
	r->flags &= ~RTL8812FE_TX_RC_SHORT_GI;
	return true;
}

static inline void rtl8812fe_tx_data_dw345(u8 ch_bw, u8 pri20, u8 pri40,
					   const struct rtl8812fe_tx_rate_spec *r,
					   struct rtl8812fe_tx_dw345 *out)
{
	u8 data_bw = RTL8812FE_BW_20MHZ;
	u8 data_sc = RTL8812FE_TXSC_DONT_CARE;
	u32 flags = r ? r->flags : 0U;
	bool use_hw_ra = r && r->idx >= 0 && (flags & RTL8812FE_TX_RC_HW_RA);

	if (!out)
		return;
	rtl8812fe_tx_data_bw_sc(ch_bw, pri20, pri40, r, &data_bw, &data_sc);
	out->dw3 = use_hw_ra ? 0U : RTL8812FE_TX_DW3_USERATE;
	if (flags & RTL8812FE_TX_RC_USE_RTS)
		out->dw3 |= RTL8812FE_TX_DW3_RTSEN;
	out->dw4 = (u32)rtl8812fe_tx_hw_rate(r) |
		   (RTL8812FE_TX_RATE_6M << RTL8812FE_TX_DW4_DATA_FB_SH) |
		   (RTL8812FE_TX_RATE_6M << RTL8812FE_TX_DW4_RTS_FB_SH) |
		   (RTL8812FE_TX_RATE_6M << RTL8812FE_TX_DW4_RTSRATE_SH);
	out->dw5 = (u32)(data_sc & 0x0fU) |
		   ((u32)(data_bw & 0x03U) << RTL8812FE_TX_DW5_DATA_BW_SH) |
		   (RTL8812FE_TX_ANT_AB << RTL8812FE_TX_DW5_TX_ANT_SH);
	if ((flags & RTL8812FE_TX_RC_SHORT_GI) &&
	    (flags & (RTL8812FE_TX_RC_MCS | RTL8812FE_TX_RC_VHT_MCS)))
		out->dw5 |= RTL8812FE_TX_DW5_DATA_SHORT;
}

#endif
