// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit test for Semtech GN25L95 SFF-8472 DDM RX power math,
 * integer rounding, and luci-app-onu fixed-point/float cross-checks.
 *
 * Mirrors the exact integer scaling formulas from:
 *   openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c
 *   luci-app-onu/src/sfp.c (Q30 log2_q30 / uw10_to_mdbm)
 *
 * Build & run:
 *   gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       tools/test_gn25l95_ddm_math.c -lm -o /tmp/test_gn25l95_ddm_math
 *   /tmp/test_gn25l95_ddm_math
 */

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum gn25l95_ddm {
	GN25L95_TEMP,
	GN25L95_VCC,
	GN25L95_BIAS,
	GN25L95_TX,
	GN25L95_RX,
};

/* Mirrors Linux kernel DIV_ROUND_CLOSEST(x, divisor) for positive divisor. */
static long div_round_closest(long x, long divisor)
{
	assert(divisor > 0);
	if (x >= 0)
		return (x + (divisor / 2)) / divisor;
	return (x - (divisor / 2)) / divisor;
}

/* Mirrors gn25l95_hwmon_scale() in drivers/net/pon/gn25l95.c. */
static long gn25l95_hwmon_scale(enum gn25l95_ddm ddm, uint16_t raw)
{
	switch (ddm) {
	case GN25L95_TEMP:
		return div_round_closest((long)(int16_t)raw * 1000L, 256L);
	case GN25L95_BIAS:
		return div_round_closest((long)raw, 500L);
	case GN25L95_VCC:
	default:
		return div_round_closest((long)raw, 10L);
	}
}

static int highest_bit32(uint32_t x)
{
	int n = -1;

	while (x) {
		n++;
		x >>= 1;
	}
	return n;
}

/* Mirrors log2_q30() in luci-app-onu/src/sfp.c. */
static int64_t onud_log2_q30(uint32_t x)
{
	int e = highest_bit32(x);
	uint32_t m = x << (31 - e);
	int64_t r = (int64_t)e << 30;
	int i;

	for (i = 0; i < 30; i++) {
		uint64_t sq = ((uint64_t)m * (uint64_t)m) >> 31;

		if (sq >> 32) {
			sq >>= 1;
			r += (uint32_t)1U << (29 - i);
		}
		m = (uint32_t)sq;
	}
	return r;
}

/* Mirrors uw10_to_mdbm() in luci-app-onu/src/sfp.c (returns -99000 for 0). */
static int32_t onud_uw10_to_mdbm(uint32_t raw_uw10)
{
	int64_t l2, l10_q30;

	if (raw_uw10 == 0)
		return -99000;
	l2 = onud_log2_q30(raw_uw10);
	l10_q30 = ((l2 * 323228497LL + (1LL << 29)) >> 30) - ((int64_t)4 << 30);
	return (int32_t)((l10_q30 * 10000LL + (1LL << 29)) >> 30);
}

static double uw10_to_dbm_exact(double raw_uw10)
{
	if (!(raw_uw10 > 0.0) || !isfinite(raw_uw10))
		return NAN;
	return 10.0 * log10(raw_uw10 / 10000.0);
}

static double uw_to_dbm_exact(long uw)
{
	if (uw <= 0)
		return NAN;
	return 10.0 * log10((double)uw / 1000.0);
}

static uint16_t apply_ext_cal_clamped(uint16_t raw, double slope, double offset)
{
	double cal = (double)raw * slope + offset;

	if (!(cal > 0.0) || !isfinite(cal))
		return 0;
	if (cal >= 65535.0)
		return 65535;
	return (uint16_t)llround(cal);
}

static void check_hwmon_scale_channels(void)
{
	assert(gn25l95_hwmon_scale(GN25L95_TEMP, 0x0000) == 0);
	assert(gn25l95_hwmon_scale(GN25L95_TEMP, 0x1900) == 25000);
	assert(gn25l95_hwmon_scale(GN25L95_TEMP, 0xd800) == -40000);
	assert(gn25l95_hwmon_scale(GN25L95_TEMP, 0x5500) == 85000);
	assert(gn25l95_hwmon_scale(GN25L95_TEMP, 0x8000) == -128000);

	assert(gn25l95_hwmon_scale(GN25L95_VCC, 33000) == 3300);
	assert(gn25l95_hwmon_scale(GN25L95_VCC, 32995) == 3300);
	assert(gn25l95_hwmon_scale(GN25L95_VCC, 32994) == 3299);

	assert(gn25l95_hwmon_scale(GN25L95_BIAS, 6000) == 12);
	assert(gn25l95_hwmon_scale(GN25L95_BIAS, 6250) == 13);
	assert(gn25l95_hwmon_scale(GN25L95_BIAS, 6249) == 12);

	assert(gn25l95_hwmon_scale(GN25L95_RX, 0) == 0);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 4) == 0);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 5) == 1);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 40) == 4);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 54) == 5);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 55) == 6);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 63) == 6);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 65535) == 6554);
}

static void record_max_abs(double *dst, double val)
{
	double a = fabs(val);

	if (a > *dst)
		*dst = a;
}

static bool is_highlight_raw(uint16_t raw)
{
	static const uint16_t pts[] = { 35, 39, 40, 45, 54, 55, 63, 65, 68 };
	size_t i;

	for (i = 0; i < sizeof(pts) / sizeof(pts[0]); i++) {
		if (raw == pts[i])
			return true;
	}
	return false;
}

static void check_operating_point_sweep(void)
{
	double max_lsb_err = 0.0;
	double max_hwmon_err = 0.0;
	double max_floor_err = 0.0;
	double max_q30_err = 0.0;
	uint16_t raw;

	printf("raw  uW    exact_dBm  hwmon_uW  hwmon_err  floor_err  q30_dBm    q30_err   lsb_half_dB\n");
	for (raw = 35; raw <= 68; raw++) {
		double exact = uw10_to_dbm_exact((double)raw);
		double lsb_lo = uw10_to_dbm_exact((double)raw - 0.5);
		double lsb_hi = uw10_to_dbm_exact((double)raw + 0.5);
		double lsb_half = fmax(fabs(exact - lsb_lo), fabs(lsb_hi - exact));
		long hw_uw = gn25l95_hwmon_scale(GN25L95_RX, raw);
		long fl_uw = (long)(raw / 10U);
		double hw_err = uw_to_dbm_exact(hw_uw) - exact;
		double fl_err = uw_to_dbm_exact(fl_uw) - exact;
		double q30_dbm = (double)onud_uw10_to_mdbm(raw) / 1000.0;
		double q30_err = q30_dbm - exact;

		record_max_abs(&max_lsb_err, lsb_half);
		record_max_abs(&max_hwmon_err, hw_err);
		record_max_abs(&max_floor_err, fl_err);
		record_max_abs(&max_q30_err, q30_err);

		if (is_highlight_raw(raw)) {
			printf("%3u  %4.1f  %9.4f  %8ld  %+9.4f  %+9.4f  %9.4f  %+8.4f  %11.4f\n",
			       raw, (double)raw / 10.0, exact, hw_uw,
			       hw_err, fl_err, q30_dbm, q30_err, lsb_half);
		}
	}

	printf("\nMax |err| across raw 35..68 (3.5..6.8 uW, -24.56..-21.67 dBm):\n");
	printf("  SFF-8472 0.5-LSB (0.05 uW): %.4f dB\n", max_lsb_err);
	printf("  gn25l95 hwmon DIV_ROUND_CLOSEST: %.4f dB\n", max_hwmon_err);
	printf("  hypothetical floor (raw/10): %.4f dB\n", max_floor_err);
	printf("  onud Q30 uw10_to_mdbm: %.4f dB\n", max_q30_err);

	assert(max_lsb_err < 0.07);
	assert(max_hwmon_err < 0.60);
	assert(max_floor_err < 1.20);
	assert(max_q30_err < 0.002);
	/* Even worst-case integer rounding cannot explain a 1.3-2.0 dB offset. */
	assert(max_hwmon_err < 1.30);
	assert(max_floor_err < 1.30);
}

static void check_key_points_and_offset(void)
{
	static const double targets_dbm[3] = { -22.01, -22.67, -24.00 };
	static const uint16_t raw_pts[3] = { 63, 54, 40 };
	double ratio_1p3 = pow(10.0, -1.3 / 10.0);
	double ratio_2p0 = pow(10.0, -2.0 / 10.0);
	int i;

	for (i = 0; i < 3; i++) {
		double exact_uw = 1000.0 * pow(10.0, targets_dbm[i] / 10.0);
		double raw_uw = (double)raw_pts[i] * 0.1;
		double quant_err = uw10_to_dbm_exact(raw_pts[i]) - targets_dbm[i];
		double shift_1p3_uw = exact_uw * ratio_1p3;
		double shift_2p0_uw = exact_uw * ratio_2p0;

		assert(fabs(raw_uw - exact_uw) <= 0.05);
		assert(fabs(quant_err) < 0.06);
		assert(fabs((10.0 * log10(shift_1p3_uw / exact_uw)) + 1.3) < 1e-12);
		assert(fabs((10.0 * log10(shift_2p0_uw / exact_uw)) + 2.0) < 1e-12);
	}
	assert(fabs(ratio_1p3 - 0.74131) < 0.0001);
	assert(fabs(ratio_2p0 - 0.63096) < 0.0001);
}

static void check_edge_cases(void)
{
	assert(onud_uw10_to_mdbm(0) == -99000);
	assert(isnan(uw10_to_dbm_exact(0.0)));
	assert(isnan(uw10_to_dbm_exact(-10.0)));
	assert(isnan(uw_to_dbm_exact(0)));
	assert(isnan(uw_to_dbm_exact(-5)));

	/* 1 LSB = 0.1 uW = -40.000 dBm; gn25l95 hwmon rounds <0.5 uW to 0 uW. */
	assert(onud_uw10_to_mdbm(1) == -40000);
	assert(gn25l95_hwmon_scale(GN25L95_RX, 1) == 0);
	assert(fabs(uw10_to_dbm_exact(1.0) - (-40.0)) < 1e-12);

	/* 5 LSB = 0.5 uW = -33.010 dBm -> rounds to 1 uW = -30.000 dBm (+3.01 dB). */
	assert(gn25l95_hwmon_scale(GN25L95_RX, 5) == 1);
	assert(fabs((uw_to_dbm_exact(1) - uw10_to_dbm_exact(5.0)) - 3.0103) < 0.001);

	/* Full scale: 65535 = 6553.5 uW = +8.1647 dBm. */
	assert(gn25l95_hwmon_scale(GN25L95_RX, 65535) == 6554);
	assert(fabs(((double)onud_uw10_to_mdbm(65535) / 1000.0) -
		    uw10_to_dbm_exact(65535.0)) < 0.002);

	/* Internal cal (slope=1.0, offset=0.0) is identity; out-of-range clamps. */
	assert(apply_ext_cal_clamped(54, 1.0, 0.0) == 54);
	assert(apply_ext_cal_clamped(54, 1.0, -100.0) == 0);
	assert(apply_ext_cal_clamped(50000, 2.0, 0.0) == 65535);
	assert(apply_ext_cal_clamped(54, NAN, 0.0) == 0);
}

int main(void)
{
	check_hwmon_scale_channels();
	check_operating_point_sweep();
	check_key_points_and_offset();
	check_edge_cases();
	printf("PASS: test_gn25l95_ddm_math\n");
	return 0;
}
