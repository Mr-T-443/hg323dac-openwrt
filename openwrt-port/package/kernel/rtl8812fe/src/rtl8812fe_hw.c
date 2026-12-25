// SPDX-License-Identifier: GPL-2.0-only
#include "rtl8812fe_hw.h"

/* HALMAC V0, GP3000 5090fbcb6ba7. Only PCI and all-interface rows
 * of the 8812F card flows apply. All of those rows match every cut.
 */
enum {
	SYS_FUNC_HI = 0x0003,
	SYS_POWER = 0x0004,
	POWER_REQUEST = 0x0005,
	POWER_STATUS = 0x0006,
	RSV_CTRL = 0x001c,
	RSV_HI = 0x001d,
	PCI_WAKE = 0x0075,
	MCU_CTRL = 0x0080,
	CR = 0x0100,
	PQ_MAP_HI = 0x010d,
	FIFO_HEAD = 0x0204,
	TXDMA_STATUS = 0x0210,
	RQPN_CTRL = 0x022c,
	FIFO_INFO = 0x0230,
	PCIE_HRPWM = 0x03d9,
	TXQ_CTRL_2 = 0x0422,
	BEACON_CTRL = 0x0550,
	CPU_DMEM_CON = 0x1080,
	CPU_DMEM_RESET = 0x1082,
	CR_EXT_HI = 0x1103,
	DDMA_SRC = 0x1200,
	DDMA_DST = 0x1204,
	DDMA_CTRL = 0x1208,
	H2CQ_CSR = 0x1330,
	COEX_CTRL = 0x1700,
	COEX_WRITE = 0x1704,
	COEX_READ = 0x1708,
};

#define MCU_RUNNING	0xc078U
#define POWER_POLLS	20000U
#define POLL_US		50U
#define PAGE_VALID	0x8000U
#define DDMA_OWN	(1U << 31)
#define DDMA_FAULT	(1U << 30)
#define DDMA_CHECK	(1U << 29)
#define DDMA_BAD_SUM	(1U << 27)
#define DDMA_RESET	(1U << 25)
#define DDMA_CONTINUE	(1U << 24)
#define WL_PLATFORM_RST	(1U << 16)
#define DDMA_EN		(1U << 8)
#define TXBUF_BASE	0x18780000U
#define DMEM_BASE	0x00200000U
#define IMEM_BASE	0x00030000U
#define EMEM_BASE	0x00100000U
#define IMEM_OK		0x18U
#define DMEM_OK		0x60U

_Static_assert(RTL8812FE_FW_CHUNK <= 0x3ffffU, "DDMA length");

static bool valid_hw(const struct rtl8812fe_hw *hw)
{
	const struct rtl8812fe_hal *io = hw ? hw->io : NULL;

	if (!io || !io->read8 || !io->write8 || !io->read16 || !io->udelay)
		return false;
	return hw->interface_mask == RTL8812FE_PCI_MASK && hw->cut_mask &&
	       hw->cut_mask <= RTL8812FE_CUT_F && !(hw->cut_mask & (hw->cut_mask - 1));
}

static void update8(const struct rtl8812fe_hal *io, u16 reg, u8 mask, u8 bits)
{
	u8 old = io->read8(io->ctx, reg);

	io->write8(io->ctx, reg, (old & ~mask) | (bits & mask));
}

static bool poll8(const struct rtl8812fe_hal *io, u16 reg, u8 mask, u8 want,
		  u32 attempts, u32 delay)
{
	for (u32 i = 0; i < attempts; i++) {
		if ((io->read8(io->ctx, reg) & mask) == want)
			return true;
		if (i + 1 < attempts)
			(io->udelay)(io->ctx, delay);
	}
	return false;
}

static bool power_poll(const struct rtl8812fe_hal *io, u16 reg, u8 mask, u8 want)
{
	u8 power;

	if (poll8(io, reg, mask, want, POWER_POLLS, POLL_US))
		return true;
	/* One PCIe retry after pulsing SYS_PW_CTRL. */
	power = io->read8(io->ctx, SYS_POWER);
	io->write8(io->ctx, SYS_POWER, power | 8);
	io->write8(io->ctx, SYS_POWER, power & ~8);
	return poll8(io, reg, mask, want, POWER_POLLS, POLL_US);
}

static void wake_firmware(const struct rtl8812fe_hal *io)
{
	u8 rpwm = io->read8(io->ctx, PCIE_HRPWM);

	if (io->read16(io->ctx, MCU_CTRL) == MCU_RUNNING)
		io->write8(io->ctx, PCIE_HRPWM, (rpwm ^ 0x80) & 0x80);
}

static void enter_emulation(const struct rtl8812fe_hal *io)
{
	update8(io, 0x002e, 0x04, 0x04);
	update8(io, 0x002d, 0x01, 0);
	update8(io, 0x007f, 0x80, 0);
	update8(io, POWER_REQUEST, 0x98, 0);
}

static bool activate(const struct rtl8812fe_hal *io)
{
	bool ready;

	update8(io, POWER_REQUEST, 0x1c, 0);
	update8(io, PCI_WAKE, 1, 1);
	ready = power_poll(io, POWER_STATUS, 2, 2);
	update8(io, PCI_WAKE, 1, 0);
	if (!ready)
		return false;
	update8(io, 0x002e, 8, 0);
	update8(io, POWER_STATUS, 1, 1);
	update8(io, POWER_REQUEST, 0x80, 0);
	update8(io, POWER_REQUEST, 0x18, 0);
	update8(io, 0x1018, 4, 4);
	update8(io, POWER_REQUEST, 1, 1);
	if (!power_poll(io, POWER_REQUEST, 1, 0))
		return false;
	update8(io, 0x0074, 0x20, 0x20);
	update8(io, 0x0071, 0x10, 0);
	update8(io, 0x0062, 0xe0, 0xe0);
	update8(io, 0x0061, 0xe0, 0);
	update8(io, 0x001f, 0xc0, 0x80);
	update8(io, 0x00ef, 0xc0, 0x80);
	update8(io, 0x1045, 0x10, 0x10);
	update8(io, 0x0010, 4, 4);
	return true;
}

static bool deactivate(const struct rtl8812fe_hal *io)
{
	update8(io, 0x0093, 8, 0);
	io->write8(io->ctx, 0x001f, 0);
	io->write8(io->ctx, 0x00ef, 0);
	update8(io, 0x1045, 0x10, 0);
	update8(io, 0x0049, 2, 0);
	update8(io, POWER_STATUS, 1, 1);
	update8(io, 0x0002, 2, 0);
	update8(io, POWER_REQUEST, 2, 2);
	return power_poll(io, POWER_REQUEST, 2, 0);
}

static enum rtl8812fe_result shutdown_card(struct rtl8812fe_hw *hw,
					  enum rtl8812fe_result cause)
{
	const struct rtl8812fe_hal *io = hw->io;
	enum rtl8812fe_step failed = hw->step;
	bool stopped;

	hw->step = cause ? RTL8812FE_ROLLBACK : RTL8812FE_POWER_DISABLE;
	stopped = deactivate(io);
	if (stopped)
		hw->state = RTL8812FE_EMULATION;
	/* Attempt PCI disable even if the reverse handshake stalled. */
	update8(io, 0x0067, 0x20, 0);
	update8(io, 0x0081, 0xc0, 0);
	update8(io, 0x0090, 2, 0);
	update8(io, POWER_REQUEST, 4, 4);
	hw->state = stopped ? RTL8812FE_DISABLED : RTL8812FE_FAULT;
	if (!stopped)
		return cause ? RTL8812FE_ROLLBACK_FAILED : RTL8812FE_TIMEOUT;
	hw->step = cause ? failed : RTL8812FE_IDLE;
	return cause;
}

enum rtl8812fe_result rtl8812fe_pwr_on(struct rtl8812fe_hw *hw)
{
	if (!valid_hw(hw))
		return RTL8812FE_BAD_ARG;
	if (hw->state != RTL8812FE_DISABLED)
		return RTL8812FE_BAD_STATE;
	hw->step = RTL8812FE_POWER_ENABLE;
	wake_firmware(hw->io);
	if (hw->io->read8(hw->io->ctx, CR) != 0xea)
		return RTL8812FE_BAD_STATE;
	enter_emulation(hw->io);
	hw->state = RTL8812FE_EMULATION;
	if (!activate(hw->io))
		return shutdown_card(hw, RTL8812FE_TIMEOUT);
	hw->state = RTL8812FE_ACTIVE;
	hw->step = RTL8812FE_IDLE;
	return RTL8812FE_OK;
}

enum rtl8812fe_result rtl8812fe_pwr_off(struct rtl8812fe_hw *hw)
{
	if (!valid_hw(hw))
		return RTL8812FE_BAD_ARG;
	if (hw->state == RTL8812FE_DISABLED)
		return RTL8812FE_OK;
	if (hw->state != RTL8812FE_ACTIVE && hw->state != RTL8812FE_READY &&
	    hw->state != RTL8812FE_FAULT)
		return RTL8812FE_BAD_STATE;
	wake_firmware(hw->io);
	return shutdown_card(hw, RTL8812FE_OK);
}

struct fw_segment {
	u32 dest;
	u32 bytes;
};

static bool segment_valid(struct fw_segment *seg, const u8 *addr, u32 size,
			  u32 base, u32 limit)
{
	/* The parser capped size before adding the checksum trailer. */
	seg->dest = rtl8812fe_get32(addr) & 0x7fffffffU;
	seg->bytes = size + RTL8812FE_FW_TRAILER;
	return !(seg->dest & 1) && seg->dest >= base && seg->bytes <= limit &&
	       seg->dest - base <= limit - seg->bytes;
}

/* Keep parser and queue temporaries in separate frames under ASan. */
static __attribute__((__noinline__)) enum rtl8812fe_result
prepare_segments(const u8 *image, size_t len, struct fw_segment *segments)
{
	struct rtl8812fe_fw_info fw = { 0 };

	if (!rtl8812fe_fw_parse(image, len, &fw))
		return RTL8812FE_BAD_IMAGE;
	if (!segment_valid(&segments[0], image + 32, fw.dmem,
			   DMEM_BASE, RTL8812FE_DMEM_MAX) ||
	    !segment_valid(&segments[1], image + 60, fw.imem,
			   IMEM_BASE, RTL8812FE_IMEM_MAX))
		return RTL8812FE_BOUNDS;
	if (fw.emem && !segment_valid(&segments[2], image + 56, fw.emem,
				     EMEM_BASE, RTL8812FE_EMEM_MAX))
		return RTL8812FE_BOUNDS;
	return RTL8812FE_OK;
}

struct queue_backup {
	u32 rqpn;
	u16 pages;
	u8 map;
	u8 cr;
	u8 beacon;
};

static void hold_cpu(const struct rtl8812fe_hal *io)
{
	update8(io, SYS_FUNC_HI, 4, 0);
	update8(io, RSV_HI, 1, 0);
}

static void start_download(const struct rtl8812fe_hal *io, struct queue_backup *q)
{
	void *ctx = io->ctx;

	/* Match HALMAC pre_init_system_cfg_8812f + init_system_cfg_8812f so
	 * DDMA (0x1200..0x12ff) exits 0xeaeaeaea power-gated state on silicon.
	 */
	io->write8(ctx, RSV_CTRL, 0);
	hold_cpu(io);
	io->write32(ctx, CPU_DMEM_CON,
		    io->read32(ctx, CPU_DMEM_CON) | WL_PLATFORM_RST | DDMA_EN);
	update8(io, CR_EXT_HI, 0x0f, 0x0c);
	q->map = io->read8(ctx, PQ_MAP_HI);
	io->write8(ctx, PQ_MAP_HI, 0xc0);
	q->cr = io->read8(ctx, CR);
	io->write8(ctx, CR, 0x05);
	io->write32(ctx, H2CQ_CSR, 1U << 31);
	q->pages = io->read16(ctx, FIFO_INFO);
	q->rqpn = io->read32(ctx, RQPN_CTRL) | (1U << 31);
	io->write16(ctx, FIFO_INFO, 0x200);
	io->write32(ctx, RQPN_CTRL, q->rqpn);
	q->beacon = io->read8(ctx, BEACON_CTRL);
	io->write8(ctx, BEACON_CTRL, (q->beacon & ~8) | 0x10);
	update8(io, CPU_DMEM_RESET, 1, 0);
	update8(io, CPU_DMEM_RESET, 1, 1);
	io->write16(ctx, MCU_CTRL, (io->read16(ctx, MCU_CTRL) & 0x3800) | 1);
}

static void restore_queues(const struct rtl8812fe_hal *io,
			   const struct queue_backup *q)
{
	void *ctx = io->ctx;

	io->write8(ctx, PQ_MAP_HI, q->map);
	io->write8(ctx, CR, q->cr);
	io->write32(ctx, H2CQ_CSR, 1U << 31);
	io->write16(ctx, FIFO_INFO, q->pages);
	io->write32(ctx, RQPN_CTRL, q->rqpn);
	io->write8(ctx, BEACON_CTRL, q->beacon);
}

static enum rtl8812fe_result stage_page(struct rtl8812fe_hw *hw,
				       const u8 *data, u32 bytes)
{
	const struct rtl8812fe_hal *io = hw->io;
	void *ctx = io->ctx;
	enum rtl8812fe_result result = RTL8812FE_OK;
	u16 head = io->read16(ctx, FIFO_HEAD) & 0xfff;
	u8 cr, queue;

	hw->step = RTL8812FE_RESERVED_PAGE;
	/* Write one to clear stale beacon completion, select page zero. */
	io->write16(ctx, FIFO_HEAD, PAGE_VALID);
	cr = io->read8(ctx, CR + 1);
	io->write8(ctx, CR + 1, cr | 1);
	queue = io->read8(ctx, TXQ_CTRL_2);
	io->write8(ctx, TXQ_CTRL_2, queue & ~0x40);
	if (!hw->send_page(ctx, data, bytes))
		result = RTL8812FE_PAGE_FAILED;
	else if (!poll8(io, FIFO_HEAD + 1, 0x80, 0x80, 1000, 10))
		result = RTL8812FE_TIMEOUT;
	io->write16(ctx, FIFO_HEAD, head | PAGE_VALID);
	io->write8(ctx, TXQ_CTRL_2, queue);
	io->write8(ctx, CR + 1, cr);
	return result;
}

static enum rtl8812fe_result wait_ddma(struct rtl8812fe_hw *hw,
				      enum rtl8812fe_step step, bool reset)
{
	const struct rtl8812fe_hal *io = hw->io;

	hw->step = step;
	for (unsigned int i = 0; i < 1000; i++) {
		u32 ctrl = io->read32(io->ctx, DDMA_CTRL);

		if (ctrl & DDMA_OWN)
			continue;
		if (ctrl & DDMA_FAULT)
			return RTL8812FE_DDMA_ERROR;
		if (reset)
			io->write32(io->ctx, DDMA_CTRL, ctrl | DDMA_RESET);
		return RTL8812FE_OK;
	}
	return RTL8812FE_TIMEOUT;
}

static enum rtl8812fe_result transfer(struct rtl8812fe_hw *hw, u32 dest,
				     u32 count, bool first)
{
	const struct rtl8812fe_hal *io = hw->io;
	u32 command = DDMA_OWN | DDMA_CHECK | count;
	enum rtl8812fe_result result = wait_ddma(hw, RTL8812FE_DDMA_IDLE, false);

	if (result)
		return result;
	if (!first)
		command |= DDMA_CONTINUE;
	io->write32(io->ctx, DDMA_SRC, TXBUF_BASE + sizeof(struct rtl8812fe_txdesc));
	io->write32(io->ctx, DDMA_DST, dest);
	io->write32(io->ctx, DDMA_CTRL, command);
	return wait_ddma(hw, RTL8812FE_DDMA_TRANSFER, false);
}

static __attribute__((__noinline__)) enum rtl8812fe_result
download_segment(struct rtl8812fe_hw *hw,
		 const struct fw_segment *seg,
		 const u8 *data)
{
	const struct rtl8812fe_hal *io = hw->io;
	u8 ok = seg->dest < DMEM_BASE ? IMEM_OK : DMEM_OK;
	u32 status;
	enum rtl8812fe_result result = wait_ddma(hw, RTL8812FE_DDMA_IDLE, true);

	if (result)
		return result;
	for (u32 offset = 0; offset < seg->bytes;) {
		u32 count = seg->bytes - offset;

		if (count > RTL8812FE_FW_CHUNK)
			count = RTL8812FE_FW_CHUNK;
		result = stage_page(hw, data + offset, count);
		if (result)
			return result;
		result = transfer(hw, seg->dest + offset, count, !offset);
		if (result)
			return result;
		offset += count;
	}
	/* Continuation packets share one checksum across the entire segment. */
	status = io->read32(io->ctx, DDMA_CTRL);
	if (status & (DDMA_FAULT | DDMA_OWN))
		return RTL8812FE_DDMA_ERROR;
	if (status & DDMA_BAD_SUM)
		return RTL8812FE_CHECKSUM;
	update8(io, MCU_CTRL, ok, ok);
	return RTL8812FE_OK;
}

static enum rtl8812fe_result release_cpu(struct rtl8812fe_hw *hw)
{
	const struct rtl8812fe_hal *io = hw->io;
	u16 fw;

	io->write32(io->ctx, TXDMA_STATUS, 4);
	fw = io->read16(io->ctx, MCU_CTRL);
	if ((fw & 0x50) != 0x50)
		return RTL8812FE_CHECKSUM;
	hw->step = RTL8812FE_MCU_READY;
	io->write16(io->ctx, MCU_CTRL, (fw | 0x4000) & ~1);
	update8(io, RSV_HI, 1, 1);
	update8(io, SYS_FUNC_HI, 4, 4);
	for (unsigned int i = 0; i <= 5000; i++) {
		if (io->read16(io->ctx, MCU_CTRL) == MCU_RUNNING)
			return RTL8812FE_OK;
		if (i < 5000)
			(io->udelay)(io->ctx, POLL_US);
	}
	return RTL8812FE_TIMEOUT;
}

static __attribute__((__noinline__)) enum rtl8812fe_result
download(struct rtl8812fe_hw *hw, const u8 *data, const struct fw_segment *segments)
{
	struct queue_backup q = { 0 };
	enum rtl8812fe_result result = RTL8812FE_OK;

	start_download(hw->io, &q);
	for (unsigned int i = 0; i < 3 && segments[i].bytes; i++) {
		result = download_segment(hw, &segments[i], data);
		if (result)
			break;
		data += segments[i].bytes;
	}
	restore_queues(hw->io, &q);
	return result ? result : release_cpu(hw);
}

static enum rtl8812fe_result load_validated(struct rtl8812fe_hw *hw, const u8 *data,
					   const struct fw_segment *segments)
{
	const struct rtl8812fe_hal *io = hw->io;
	enum rtl8812fe_result result;
	u32 coex;

	hw->step = RTL8812FE_COEX_SAVE;
	if (!poll8(io, COEX_CTRL + 3, 0x20, 0x20, 10001, POLL_US))
		return RTL8812FE_TIMEOUT;
	io->write32(io->ctx, COEX_CTRL, 0x800f0038);
	coex = io->read32(io->ctx, COEX_READ);
	result = download(hw, data, segments);
	/* Reassert reset immediately if the released CPU never became ready. */
	if (result && hw->step == RTL8812FE_MCU_READY)
		hold_cpu(io);
	if (!poll8(io, COEX_CTRL + 3, 0x20, 0x20, 10001, POLL_US)) {
		hw->step = RTL8812FE_COEX_RESTORE;
		return RTL8812FE_TIMEOUT;
	}
	io->write32(io->ctx, COEX_WRITE, coex);
	io->write32(io->ctx, COEX_CTRL, 0xc00f0038);
	return result;
}

enum rtl8812fe_result rtl8812fe_fw_load(struct rtl8812fe_hw *hw,
				       const u8 *image, size_t len)
{
	struct fw_segment segments[3] = { 0 };
	enum rtl8812fe_result result;

	if (!valid_hw(hw) || !image || !hw->send_page || !hw->io->write16 ||
	    !hw->io->read32 || !hw->io->write32)
		return RTL8812FE_BAD_ARG;
	if (hw->state != RTL8812FE_ACTIVE)
		return RTL8812FE_BAD_STATE;
	hw->step = RTL8812FE_VALIDATE;
	result = prepare_segments(image, len, segments);
	if (result)
		return result;
	result = load_validated(hw, image + RTL8812FE_FW_HEADER, segments);
	if (result) {
		hold_cpu(hw->io);
		hw->io->write16(hw->io->ctx, MCU_CTRL,
				hw->io->read16(hw->io->ctx, MCU_CTRL) & 0x3800);
		return shutdown_card(hw, result);
	}
	hw->state = RTL8812FE_READY;
	hw->step = RTL8812FE_IDLE;
	return RTL8812FE_OK;
}
