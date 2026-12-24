// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_hw.h"

#define SEED 0xf8123081U
#define ITERATIONS 50000U
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

enum fault {
	NORMAL, POWER_WAIT, POWER_START, POWER_STOP, BOTH_STUCK, RETRY,
	COEX_IN, COEX_OUT, SEND_FAIL, NO_PAGE, BUSY_RESET, BUSY_START,
	BUSY_END, DMA_ERROR, DMA_SUM, EMEM_SUM, LOST_SUM, NO_MCU,
};

struct mock {
	u8 reg[0x1710];
	enum fault fault;
	unsigned int reads, writes, delays, pulses, stops, disables;
	unsigned int sent, transfers, resets, releases, restores, polls;
	u32 lengths[3], dest[3], segment, offset, staged;
	size_t cursor, len;
};

/* Offset the synthetic image to exercise unaligned header accesses. */
static u8 storage[1 + 64 + 65536 + 65536 + 131072 + 24];
static u8 *const image = storage + 1;
static struct mock m;
static struct rtl8812fe_hw hw;
static u32 rng = SEED;
static unsigned int iteration;

static void fail(const char *func, int line, const char *expr)
{
	fprintf(stderr, "%s line %d failed %s seed %#x iteration %u fault %d step %d state %d\n",
		func, line, expr, SEED, iteration, m.fault, hw.step, hw.state);
	exit(EXIT_FAILURE);
}

#define CHECK(expr) ((expr) ? (void)0 : fail(__func__, __LINE__, #expr))

static u32 random_word(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static void check_access(const void *ctx, u16 reg, size_t width)
{
	CHECK(ctx == &m);
	CHECK(reg <= sizeof(m.reg) - width);
	CHECK(!(reg % width));
	CHECK(reg != 0x86 && reg != 0x4a && reg != 0 && reg != 7);
	CHECK(m.reads + m.writes < 100000);
}

static u8 read8(void *ctx, u16 reg)
{
	struct mock *dev = ctx;

	check_access(ctx, reg, 1);
	dev->reads++;
	if (reg == 0x1703) {
		enum fault blocked = dev->reg[reg] ? COEX_OUT : COEX_IN;

		if (dev->fault == NO_MCU)
			CHECK(!(dev->reg[3] & 4));
		return dev->fault == blocked ? 0 : 0x20;
	}
	if (reg == 6 && (dev->fault == POWER_WAIT || (dev->fault == RETRY && !dev->pulses)))
		return dev->reg[reg] & ~2;
	return dev->reg[reg];
}

static void power_request(struct mock *dev, u8 value)
{
	if (value & 2) {
		if (!(dev->reg[5] & 2))
			dev->stops++;
		if (dev->fault != POWER_STOP && dev->fault != BOTH_STUCK)
			value &= ~3;
	} else if (value & 1) {
		if (dev->fault != POWER_START && dev->fault != BOTH_STUCK) {
			value &= ~1;
			dev->reg[0x100] = 0;
		}
	}
	if ((value & 4) && dev->stops) {
		dev->disables++;
		dev->reg[0x100] = 0xea;
	}
	dev->reg[5] = value;
}

static void write8(void *ctx, u16 reg, u8 value)
{
	struct mock *dev = ctx;

	check_access(ctx, reg, 1);
	dev->writes++;
	if (reg == 5) {
		power_request(dev, value);
		return;
	}
	if (reg == 4 && (value & 8))
		dev->pulses++;
	if (reg == 3 && (value & 4)) {
		CHECK(dev->reg[0x1d] & 1);
		CHECK(rtl8812fe_get16(dev->reg + 0x80) == 0x4078);
		CHECK(dev->cursor == dev->len);
		dev->releases++;
		if (dev->fault != NO_MCU)
			dev->reg[0x81] = 0xc0;
	}
	dev->reg[reg] = value;
}

static u16 read16(void *ctx, u16 reg)
{
	struct mock *dev = ctx;

	check_access(ctx, reg, 2);
	dev->reads++;
	if (reg == 0x80 && dev->fault == LOST_SUM && dev->reg[0x210])
		return 0x39;
	return rtl8812fe_get16(dev->reg + reg);
}

static void write16(void *ctx, u16 reg, u16 value)
{
	struct mock *dev = ctx;

	check_access(ctx, reg, 2);
	dev->writes++;
	if (reg == 0x204) {
		CHECK(value & 0x8000);
		value &= 0xfff;
	}
	rtl8812fe_put16(dev->reg + reg, value);
}

static u32 read32(void *ctx, u16 reg)
{
	struct mock *dev = ctx;

	check_access(ctx, reg, 4);
	dev->reads++;
	if (reg == 0x1208) {
		dev->polls++;
		if (dev->fault == BUSY_RESET || (dev->fault == BUSY_START && dev->sent))
			return 1U << 31;
	}
	return rtl8812fe_get32(dev->reg + reg);
}

static u32 ddma(struct mock *dev, u32 command)
{
	if (command & (1U << 25)) {
		CHECK(!dev->offset && !(command & (1U << 31)));
		dev->resets++;
		return 0;
	}
	CHECK(dev->staged);
	CHECK(dev->segment < 3);
	CHECK(dev->resets == dev->segment + 1);
	CHECK(rtl8812fe_get32(dev->reg + 0x1200) == 0x18780030);
	CHECK(rtl8812fe_get32(dev->reg + 0x1204) == dev->dest[dev->segment] + dev->offset);
	CHECK(command == ((dev->offset ? 0xa1000000U : 0xa0000000U) | dev->staged));
	dev->transfers++;
	dev->offset += dev->staged;
	dev->cursor += dev->staged;
	dev->staged = 0;
	if (dev->offset == dev->lengths[dev->segment]) {
		dev->segment++;
		dev->offset = 0;
	}
	if (dev->fault == BUSY_END)
		return command;
	if (dev->fault == DMA_ERROR)
		return 1U << 30;
	if (dev->fault == EMEM_SUM && dev->segment == 3)
		return 1U << 27;
	return dev->fault == DMA_SUM ? 1U << 27 : 0;
}

static void write32(void *ctx, u16 reg, u32 value)
{
	struct mock *dev = ctx;

	check_access(ctx, reg, 4);
	dev->writes++;
	if (reg == 0x1208)
		value = ddma(dev, value);
	if (reg == 0x1700 && value == 0xc00f0038) {
		CHECK(rtl8812fe_get32(dev->reg + 0x1704) == 0x55aa1234);
		dev->restores++;
	}
	rtl8812fe_put32(dev->reg + reg, value);
}

static bool send_page(void *ctx, const u8 *data, u32 len)
{
	struct mock *dev = ctx;

	CHECK(ctx == &m);
	CHECK(!dev->staged);
	CHECK(dev->segment < 3);
	CHECK(dev->reg[0x100] == 5 && (dev->reg[0x101] & 1));
	CHECK((dev->reg[0x550] & 0x18) == 0x10 && !(dev->reg[0x422] & 0x40));
	CHECK(!rtl8812fe_get16(dev->reg + 0x204));
	CHECK(dev->reg[0x80] & 1);
	CHECK(!(dev->reg[3] & 4) && !(dev->reg[0x1d] & 1));
	CHECK(len && len <= 8192 && len <= dev->lengths[dev->segment] - dev->offset);
	CHECK(len <= dev->len - dev->cursor && !memcmp(data, image + dev->cursor, len));
	dev->sent++;
	if (dev->fault == SEND_FAIL)
		return false;
	dev->staged = len;
	if (dev->fault != NO_PAGE)
		dev->reg[0x205] |= 0x80;
	return true;
}

static void delay_us(void *ctx, u32 us)
{
	struct mock *dev = ctx;

	CHECK(ctx == &m && (us == 50 || us == 10));
	dev->delays++;
}

static const struct rtl8812fe_hal hal = {
	.ctx = &m, .read8 = read8, .write8 = write8, .read16 = read16,
	.write16 = write16, .read32 = read32, .write32 = write32, .udelay = delay_us,
};

static void reset_mock(enum fault fault)
{
	memset(&m, 0, sizeof(m));
	m.fault = fault;
	m.reg[5] = 4;
	m.reg[6] = 2;
	m.reg[0x100] = 0xea;
	m.reg[0x101] = 0x52;
	m.reg[0x10d] = 0x31;
	m.reg[0x422] = 0x41;
	m.reg[0x550] = 0x0a;
	rtl8812fe_put16(m.reg + 0x204, 0x8132);
	rtl8812fe_put16(m.reg + 0x230, 0x102);
	rtl8812fe_put32(m.reg + 0x1708, 0x55aa1234);
	hw = (struct rtl8812fe_hw){
		.io = &hal, .send_page = send_page,
		.interface_mask = RTL8812FE_PCI_MASK, .cut_mask = RTL8812FE_CUT_A,
	};
}

static void build_image(u32 dmem, u32 imem, u32 emem)
{
	static const u8 size_field[] = { 36, 48, 52 };
	static const u8 addr_field[] = { 32, 60, 56 };
	static const u32 bases[] = { 0x200000, 0x030000, 0x100000 };

	m.lengths[0] = dmem;
	m.lengths[1] = imem;
	m.lengths[2] = emem;
	memset(image, 0, 64);
	rtl8812fe_put16(image, 0x8812);
	image[24] = emem ? 0x10 : 0;
	m.cursor = m.len = 64;
	for (unsigned int i = 0; i < 3 && m.lengths[i]; i++) {
		u32 size = m.lengths[i];
		u16 sum = 0;
		u8 *p = image + m.len;

		m.lengths[i] = size + 8;
		m.dest[i] = bases[i];
		rtl8812fe_put32(image + size_field[i], size);
		rtl8812fe_put32(image + addr_field[i], bases[i] | 0x80000000U);
		CHECK(m.lengths[i] <= sizeof(storage) - 1 - m.len);
		for (u32 j = 0; j < size; j += 2) {
			u16 word = (u16)(13 + j + 311 * i);

			rtl8812fe_put16(p + j, word);
			sum ^= word;
		}
		memset(p + size, 0, 8);
		rtl8812fe_put16(p + size + 6, sum);
		m.len += m.lengths[i];
	}
}

static void check_disabled(void)
{
	CHECK(hw.state == RTL8812FE_DISABLED);
	CHECK(m.stops == 1 && m.disables == 1);
	CHECK((m.reg[5] & 7) == 4 && !(m.reg[0x75] & 1));
	CHECK(!m.reg[0x1f] && !m.reg[0xef] && !(m.reg[0x1045] & 0x10));
	CHECK(!(m.reg[0x67] & 0x20) && !(m.reg[0x90] & 2));
}

static void check_restore(void)
{
	CHECK(m.reg[0x101] == 0x52 && m.reg[0x10d] == 0x31);
	CHECK(m.reg[0x422] == 0x41 && m.reg[0x550] == 0x0a);
	CHECK(rtl8812fe_get16(m.reg + 0x230) == 0x102);
	CHECK((rtl8812fe_get16(m.reg + 0x204) & 0xfff) == 0x132);
	CHECK(m.restores == (unsigned int)(m.fault != COEX_IN && m.fault != COEX_OUT));
}

static void success(u32 dmem, u32 imem, u32 emem, unsigned int packets)
{
	reset_mock(NORMAL);
	build_image(dmem, imem, emem);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_OK);
	CHECK(m.reg[0x74] == 0x20 && m.reg[0x62] == 0xe0);
	CHECK(m.reg[0x1f] == 0x80 && m.reg[0xef] == 0x80);
	CHECK(rtl8812fe_fw_load(&hw, image, m.len) == RTL8812FE_OK);
	CHECK(hw.state == RTL8812FE_READY && hw.step == RTL8812FE_IDLE);
	CHECK(m.segment == (emem ? 3U : 2U));
	CHECK(m.releases == 1 && m.transfers == packets && m.sent == packets);
	check_restore();
	CHECK(rtl8812fe_fw_load(&hw, image, m.len) == RTL8812FE_BAD_STATE);
	CHECK(rtl8812fe_pwr_off(&hw) == RTL8812FE_OK);
	CHECK(m.reg[0x3d9] == 0x80);
	check_disabled();
}

static void power_failure(enum fault fault)
{
	reset_mock(fault);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_TIMEOUT);
	CHECK(hw.step == RTL8812FE_POWER_ENABLE);
	CHECK(m.pulses == 1 && m.delays == 39998);
	check_disabled();
}

static void test_power(void)
{
	power_failure(POWER_WAIT);
	power_failure(POWER_START);
	reset_mock(RETRY);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_OK);
	CHECK(m.pulses == 1 && m.delays == 19999);
	m.fault = POWER_STOP;
	CHECK(rtl8812fe_pwr_off(&hw) == RTL8812FE_TIMEOUT);
	CHECK(hw.step == RTL8812FE_POWER_DISABLE && hw.state == RTL8812FE_FAULT);
	CHECK(m.pulses == 2 && m.disables == 1);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_BAD_STATE);

	reset_mock(BOTH_STUCK);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_ROLLBACK_FAILED);
	CHECK(hw.step == RTL8812FE_ROLLBACK && hw.state == RTL8812FE_FAULT);
	CHECK(m.pulses == 2 && m.disables == 1);
}

static const struct fault_case {
	enum fault fault;
	enum rtl8812fe_result result;
	enum rtl8812fe_step step;
	unsigned int delays;
} faults[] = {
	{ COEX_IN, RTL8812FE_TIMEOUT, RTL8812FE_COEX_SAVE, 10000 },
	{ COEX_OUT, RTL8812FE_TIMEOUT, RTL8812FE_COEX_RESTORE, 10000 },
	{ SEND_FAIL, RTL8812FE_PAGE_FAILED, RTL8812FE_RESERVED_PAGE, 0 },
	{ NO_PAGE, RTL8812FE_TIMEOUT, RTL8812FE_RESERVED_PAGE, 999 },
	{ BUSY_RESET, RTL8812FE_TIMEOUT, RTL8812FE_DDMA_IDLE, 0 },
	{ BUSY_START, RTL8812FE_TIMEOUT, RTL8812FE_DDMA_IDLE, 0 },
	{ BUSY_END, RTL8812FE_TIMEOUT, RTL8812FE_DDMA_TRANSFER, 0 },
	{ DMA_ERROR, RTL8812FE_DDMA_ERROR, RTL8812FE_DDMA_TRANSFER, 0 },
	{ DMA_SUM, RTL8812FE_CHECKSUM, RTL8812FE_DDMA_TRANSFER, 0 },
	{ LOST_SUM, RTL8812FE_CHECKSUM, RTL8812FE_DDMA_TRANSFER, 0 },
	{ NO_MCU, RTL8812FE_TIMEOUT, RTL8812FE_MCU_READY, 5000 },
};

static void load_failure(const struct fault_case *test)
{
	m.fault = test->fault;
	CHECK(rtl8812fe_fw_load(&hw, image, m.len) == test->result);
	CHECK(hw.step == test->step && m.delays == test->delays);
	CHECK(!(m.reg[3] & 4) && !(m.reg[0x1d] & 1));
	CHECK(!(rtl8812fe_get16(m.reg + 0x80) & 0xc079));
	CHECK(m.releases == (unsigned int)(m.fault == COEX_OUT || m.fault == NO_MCU));
	check_restore();
	check_disabled();
}

static void test_late_failure(void)
{
	static const struct fault_case late = {
		EMEM_SUM, RTL8812FE_CHECKSUM, RTL8812FE_DDMA_TRANSFER, 0
	};

	reset_mock(NORMAL);
	build_image(24, 24, 8192);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_OK);
	load_failure(&late);
	CHECK(m.segment == 3 && m.transfers == 4 && !m.releases);
}

static void test_timeouts(void)
{
	for (size_t i = 0; i < COUNT(faults); i++) {
		reset_mock(NORMAL);
		build_image(12, 24, 32);
		CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_OK);
		load_failure(&faults[i]);
		if (m.fault == BUSY_RESET)
			CHECK(m.polls == 1000 && !m.sent);
		if (m.fault == BUSY_START)
			CHECK(m.polls == 1001 && !m.transfers);
		if (m.fault == BUSY_END)
			CHECK(m.polls == 1002 && m.transfers == 1);
	}
}

static void reject(size_t len, enum rtl8812fe_result expected)
{
	unsigned int writes = m.writes;
	unsigned int reads = m.reads;

	CHECK(rtl8812fe_fw_load(&hw, image, len) == expected);
	CHECK(m.writes == writes && m.reads == reads);
	CHECK(hw.state == RTL8812FE_ACTIVE && !m.sent);
}

static void test_reject(void)
{
	static const u8 fields[] = { 0, 24, 36, 48, 52, 64, 75, 76, 91, 92, 109 };
	static const u8 addresses[] = { 32, 60, 56 };

	reset_mock(NORMAL);
	build_image(4, 8, 10);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_OK);
	for (size_t len = 0; len < m.len; len++)
		reject(len, RTL8812FE_BAD_IMAGE);
	reject(m.len + 1, RTL8812FE_BAD_IMAGE);
	reject(SIZE_MAX, RTL8812FE_BAD_IMAGE);
	for (size_t i = 0; i < COUNT(fields); i++) {
		image[fields[i]] ^= 0x10;
		reject(m.len, RTL8812FE_BAD_IMAGE);
		image[fields[i]] ^= 0x10;
	}
	for (size_t i = 0; i < COUNT(addresses); i++) {
		u8 *p = image + addresses[i];

		rtl8812fe_put32(p, 0xfffffffeU);
		reject(m.len, RTL8812FE_BOUNDS);
		rtl8812fe_put32(p, m.dest[i] + 1);
		reject(m.len, RTL8812FE_BOUNDS);
		rtl8812fe_put32(p, m.dest[i]);
	}
	rtl8812fe_put32(image + 36, UINT32_MAX);
	reject(m.len, RTL8812FE_BAD_IMAGE);
	build_image(65536, 8, 0);
	reject(m.len, RTL8812FE_BOUNDS);
}

static void test_arguments(void)
{
	reset_mock(NORMAL);
	CHECK(rtl8812fe_pwr_on(NULL) == RTL8812FE_BAD_ARG);
	CHECK(rtl8812fe_pwr_off(NULL) == RTL8812FE_BAD_ARG);
	CHECK(rtl8812fe_fw_load(NULL, image, 0) == RTL8812FE_BAD_ARG);
	CHECK(rtl8812fe_fw_load(&hw, image, 0) == RTL8812FE_BAD_STATE);
	hw.interface_mask = 2;
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_BAD_ARG);
	hw.interface_mask = 4;
	for (unsigned int i = 0; i < 256; i++) {
		if (i && i <= 64 && !(i & (i - 1)))
			continue;
		hw.cut_mask = (u8)i;
		CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_BAD_ARG);
	}
	hw.cut_mask = RTL8812FE_CUT_TEST;
	hw.send_page = NULL;
	CHECK(rtl8812fe_fw_load(&hw, image, 0) == RTL8812FE_BAD_ARG);
	m.reg[0x100] = 0;
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_BAD_STATE);
	CHECK(!m.writes);
}

static void random_load(void)
{
	u32 which = random_word() % 8;

	if (which < 3) {
		load_failure(&faults[random_word() % COUNT(faults)]);
		return;
	}
	if (which == 3) {
		image[64 + random_word() % (m.len - 64)] ^= 1U << (random_word() % 8);
		reject(m.len, RTL8812FE_BAD_IMAGE);
	} else if (which == 4) {
		reject(random_word() % m.len, RTL8812FE_BAD_IMAGE);
	} else {
		CHECK(rtl8812fe_fw_load(&hw, image, m.len) == RTL8812FE_OK);
		CHECK(hw.state == RTL8812FE_READY && m.releases == 1);
		check_restore();
	}
	CHECK(rtl8812fe_pwr_off(&hw) == RTL8812FE_OK);
	check_disabled();
}

static void fuzz_one(void)
{
	u32 choice = random_word();
	u8 initial = (u8)random_word();

	reset_mock(NORMAL);
	hw.cut_mask = 1U << (choice % 7);
	m.reg[0x1f] = initial;
	m.reg[0x62] = initial;
	m.reg[0x61] = initial;
	m.reg[0x67] = initial;
	m.reg[0x90] = initial;
	if (!(choice & 63)) {
		m.fault = (choice & 64) ? POWER_START : POWER_WAIT;
		CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_TIMEOUT);
		check_disabled();
		return;
	}
	if (choice & 1)
		CHECK(rtl8812fe_fw_load(&hw, image, 0) == RTL8812FE_BAD_STATE);
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_OK);
	CHECK(m.reg[0x1f] == ((initial & 0x3f) | 0x80));
	CHECK(m.reg[0x62] == (initial | 0xe0) && m.reg[0x61] == (initial & 0x1f));
	CHECK(rtl8812fe_pwr_on(&hw) == RTL8812FE_BAD_STATE);
	build_image(2 + (choice & 126), 2 + ((choice >> 8) & 126), (choice >> 16) & 126);
	m.dest[1] = 0x00030000U | (random_word() & 0x7f00U);
	rtl8812fe_put32(image + 60, m.dest[1]);
	random_load();
	CHECK(rtl8812fe_pwr_off(&hw) == RTL8812FE_OK);
	CHECK(m.disables == 1);
}

int main(void)
{
	test_arguments();
	test_power();
	success(4, 20, 0, 2);
	success(8184, 8186, 16384, 6);
	success(65528, 65528, 131064, 32);
	test_reject();
	test_timeouts();
	test_late_failure();
	for (iteration = 1; iteration <= ITERATIONS; iteration++)
		fuzz_one();
	printf("rtl8812fe M2 passed %u iterations seed %#x\n", ITERATIONS, SEED);
	return 0;
}
