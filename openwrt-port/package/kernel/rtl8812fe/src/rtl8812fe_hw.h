/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RTL8812FE_HW_H
#define RTL8812FE_HW_H

#include "rtl8812fe_proto.h"

/* Ordered BAR accesses, host-endian values. */
struct rtl8812fe_hal {
	void *ctx;
	u8 (*read8)(void *ctx, u16 reg);
	void (*write8)(void *ctx, u16 reg, u8 value);
	u16 (*read16)(void *ctx, u16 reg);
	void (*write16)(void *ctx, u16 reg, u16 value);
	u32 (*read32)(void *ctx, u16 reg);
	void (*write32)(void *ctx, u16 reg, u32 value);
	void (*udelay)(void *ctx, u32 us);
};

enum rtl8812fe_result {
	RTL8812FE_OK,
	RTL8812FE_BAD_ARG,
	RTL8812FE_BAD_STATE,
	RTL8812FE_BAD_IMAGE, /* Includes software checksum rejection. */
	RTL8812FE_BOUNDS,
	RTL8812FE_TIMEOUT,
	RTL8812FE_PAGE_FAILED,
	RTL8812FE_DDMA_ERROR,
	RTL8812FE_CHECKSUM,
	RTL8812FE_ROLLBACK_FAILED,
};

enum rtl8812fe_state {
	RTL8812FE_DISABLED,
	RTL8812FE_EMULATION,
	RTL8812FE_ACTIVE,
	RTL8812FE_READY,
	RTL8812FE_FAULT,
};

enum rtl8812fe_step {
	RTL8812FE_IDLE,
	RTL8812FE_POWER_ENABLE,
	RTL8812FE_POWER_DISABLE,
	RTL8812FE_ROLLBACK,
	RTL8812FE_VALIDATE,
	RTL8812FE_COEX_SAVE,
	RTL8812FE_RESERVED_PAGE,
	RTL8812FE_DDMA_IDLE,
	RTL8812FE_DDMA_TRANSFER,
	RTL8812FE_MCU_READY,
	RTL8812FE_COEX_RESTORE,
};

#define RTL8812FE_PCI_MASK	0x04U
#define RTL8812FE_CUT_TEST	0x01U
#define RTL8812FE_CUT_A		0x02U
#define RTL8812FE_CUT_F		0x40U
#define RTL8812FE_FW_CHUNK	8192U

/* Zero-initialize, select one cut (test or A through F), serialize calls.
 * step retains the failure site after a successful unwind.
 */
struct rtl8812fe_hw {
	const struct rtl8812fe_hal *io;
	/* Submit page zero with a 48-byte TXDESC. Copy data before returning.
	 * The transport owns DMA storage and fencing through completion/reset.
	 */
	bool (*send_page)(void *ctx, const u8 *data, u32 len);
	u8 interface_mask;
	u8 cut_mask;
	enum rtl8812fe_state state;
	enum rtl8812fe_step step;
};

enum rtl8812fe_result rtl8812fe_pwr_on(struct rtl8812fe_hw *hw);
enum rtl8812fe_result rtl8812fe_pwr_off(struct rtl8812fe_hw *hw);
/* The caller keeps the entire image immutable until return. */
enum rtl8812fe_result rtl8812fe_fw_load(struct rtl8812fe_hw *hw,
				       const u8 *image, size_t len);

#endif
