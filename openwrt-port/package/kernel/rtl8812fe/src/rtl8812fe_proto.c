// SPDX-License-Identifier: GPL-2.0-only
#include "rtl8812fe_proto.h"

#define TX_LENGTH_MAX	0xffffU
#define CRC32_POLY	0xedb88320U

bool rtl8812fe_txdesc_init(struct rtl8812fe_txdesc *desc, size_t payload)
{
	if (!desc || !payload || payload > TX_LENGTH_MAX)
		return false;

	*desc = (struct rtl8812fe_txdesc){ 0 };
	rtl8812fe_put16(desc->dw[0], (u16)payload);
	desc->dw[0][2] = sizeof(*desc);
	return true;
}

/* Slot zero starts with TXDESC. Leave beacon ownership with the host. */
bool rtl8812fe_txbd_pack(struct rtl8812fe_txbd *bd,
			 const struct rtl8812fe_buffer *buffers, size_t count)
{
	struct rtl8812fe_txbd packed = { 0 };
	u32 total = 0;

	if (!bd || !buffers || !count || count > RTL8812FE_TXBD_SLOTS)
		return false;
	if (buffers[0].length < sizeof(struct rtl8812fe_txdesc))
		return false;

	for (size_t i = 0; i < count; i++) {
		if (!rtl8812fe_bd_init(&packed.slot[i], buffers[i], TX_LENGTH_MAX))
			return false;
		/* At most four 16-bit lengths, hence at most 2048 pages. */
		total += buffers[i].length;
	}
	rtl8812fe_put16(packed.slot[0].control + 2, (u16)rtl8812fe_tx_pages(total));
	*bd = packed;
	return true;
}

bool rtl8812fe_rxbd_init(struct rtl8812fe_rxbd *bd, u32 address, u32 length)
{
	struct rtl8812fe_buffer buf = { .address = address, .length = length };

	return bd && rtl8812fe_bd_init(&bd->buffer, buf, RTL8812FE_RX_LEN_MASK);
}

static bool fw_sizes_valid(const struct rtl8812fe_fw_info *fw, bool has_emem)
{
	if (!fw->dmem || fw->dmem > RTL8812FE_DMEM_MAX)
		return false;
	if (!fw->imem || fw->imem > RTL8812FE_IMEM_MAX)
		return false;
	if (has_emem != (fw->emem != 0) || fw->emem > RTL8812FE_EMEM_MAX)
		return false;

	return ((fw->dmem | fw->imem | fw->emem) & 1U) == 0;
}

/* XOR of LE halfwords over the payload and all eight trailer bytes. */
static bool fw_segment_valid(const u8 *segment, size_t bytes)
{
	u16 residue = 0;

	for (size_t i = 0; i < bytes; i += 2)
		residue ^= rtl8812fe_get16(segment + i);
	return residue == 0;
}

static bool fw_segments_valid(const u8 *data, size_t len,
			      const struct rtl8812fe_fw_info *fw)
{
	/* Sizes are capped before adding trailers or constructing pointers. */
	size_t dmem = fw->dmem + RTL8812FE_FW_TRAILER;
	size_t imem = fw->imem + RTL8812FE_FW_TRAILER;
	size_t emem = fw->emem ? fw->emem + RTL8812FE_FW_TRAILER : 0;

	if (len != dmem + imem + emem)
		return false;
	if (!fw_segment_valid(data, dmem) || !fw_segment_valid(data + dmem, imem))
		return false;
	return !emem || fw_segment_valid(data + dmem + imem, emem);
}

bool rtl8812fe_fw_parse(const u8 *image, size_t len, struct rtl8812fe_fw_info *info)
{
	struct rtl8812fe_fw_info fw = { 0 };

	if (!info || !rtl8812fe_fw_header(image, len, &fw))
		return false;
	if (!fw_sizes_valid(&fw, image[RTL8812FE_FW_MEM_USAGE] & RTL8812FE_FW_HAS_EMEM))
		return false;
	if (!fw_segments_valid(image + RTL8812FE_FW_HEADER,
			       len - RTL8812FE_FW_HEADER, &fw))
		return false;

	*info = fw;
	return true;
}

u32 rtl8812fe_cal_crc(const struct rtl8812fe_cal *cal)
{
	const u8 *data = (const u8 *)cal;
	u32 crc = ~(u32)0;

	for (size_t i = 0; i < sizeof(*cal) - sizeof(cal->crc); i++) {
		crc ^= data[i];
		for (unsigned int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1U) ? CRC32_POLY : 0);
	}
	return ~crc;
}

static bool cal_path_valid(const struct rtl8812fe_power *path)
{
	bool usable = false;

	for (size_t i = 0; i < RTL8812FE_CHANNELS; i++) {
		switch (path[i].flags) {
		case 0:
			if (path[i].value)
				return false;
			break;
		case RTL8812FE_PRESENT:
			break;
		case RTL8812FE_POWER_READY:
			usable = true;
			break;
		default:
			return false;
		}
	}
	return usable;
}

static bool cal_fields_valid(const struct rtl8812fe_cal *cal)
{
	return cal->xcap[0] <= RTL8812FE_XCAP_MAX &&
	       cal->xcap[1] <= RTL8812FE_XCAP_MAX &&
	       cal_path_valid(cal->ht40_1s[0]) &&
	       cal_path_valid(cal->ht40_1s[1]);
}

bool rtl8812fe_cal_seal(struct rtl8812fe_cal *cal)
{
	if (!cal || !cal_fields_valid(cal))
		return false;

	rtl8812fe_put32(cal->magic, RTL8812FE_CAL_MAGIC);
	cal->version = RTL8812FE_CAL_VERSION;
	rtl8812fe_put16(cal->length, sizeof(*cal));
	rtl8812fe_put32(cal->crc, rtl8812fe_cal_crc(cal));
	return true;
}

bool rtl8812fe_cal_valid(const struct rtl8812fe_cal *cal, size_t len)
{
	if (!cal || len != sizeof(*cal))
		return false;
	if (rtl8812fe_get32(cal->magic) != RTL8812FE_CAL_MAGIC ||
	    cal->version != RTL8812FE_CAL_VERSION ||
	    rtl8812fe_get16(cal->length) != len)
		return false;
	return cal_fields_valid(cal) && rtl8812fe_get32(cal->crc) == rtl8812fe_cal_crc(cal);
}
