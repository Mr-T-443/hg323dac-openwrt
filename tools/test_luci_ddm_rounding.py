#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Cross-check SFF-8472 DDM RX power scaling, gn25l95 hwmon rounding, and
luci-app-onu dBm conversion (JS Math.log/LN10 and C Q30 fixed-point).

Quantifies exact LSB / integer-rounding error around:
  -22.01 dBm (~6.30 uW, raw 63)
  -22.67 dBm (~5.41 uW, raw 54)
  -24.00 dBm (~3.98 uW, raw 40)
and compares against a hypothetical 1.3-2.0 dB analog/calibration offset.
"""

import math
import sys


def div_round_closest(x: int, divisor: int) -> int:
    """Mirror Linux DIV_ROUND_CLOSEST(x, divisor) for positive divisor."""
    assert divisor > 0
    if x >= 0:
        return (x + (divisor // 2)) // divisor
    return -((-x + (divisor // 2)) // divisor)


def gn25l95_hwmon_uw(raw_uw10: int) -> int:
    """Mirror gn25l95_hwmon_scale(GN25L95_RX, raw)."""
    return div_round_closest(raw_uw10, 10)


def js_uw_to_dbm_num(uw):
    """Mirror uwToDbmNum() in luci-app-onu JS views."""
    if not isinstance(uw, (int, float)) or isinstance(uw, bool):
        return None
    if not math.isfinite(uw) or uw <= 0:
        return None
    val = 10.0 * math.log(uw / 1000.0) / math.log(10.0)
    return val if math.isfinite(val) else None


def onud_log2_q30(x: int) -> int:
    """Mirror log2_q30() in luci-app-onu/src/sfp.c."""
    e = x.bit_length() - 1
    m = (x << (31 - e)) & 0xFFFFFFFF
    r = e << 30
    for i in range(30):
        sq = (m * m) >> 31
        if sq >> 32:
            sq >>= 1
            r += 1 << (29 - i)
        m = sq & 0xFFFFFFFF
    return r


def onud_uw10_to_mdbm(raw_uw10: int) -> int:
    """Mirror uw10_to_mdbm() in luci-app-onu/src/sfp.c."""
    if raw_uw10 <= 0:
        return -99000
    l2 = onud_log2_q30(raw_uw10)
    l10_q30 = ((l2 * 323228497 + (1 << 29)) >> 30) - (4 << 30)
    return (l10_q30 * 10000 + (1 << 29)) >> 30


def print_operating_point_table() -> tuple[float, float, float, float]:
    """Print comparison table for raw 35..68 and return max abs errors."""
    max_lsb = 0.0
    max_hwmon = 0.0
    max_floor = 0.0
    max_q30 = 0.0
    highlights = {35, 39, 40, 45, 54, 55, 63, 65, 68}

    print(
        "raw  uW    exact_dBm  js_dBm     hw_uW  hw_err     "
        "fl_err     q30_err   lsb_half"
    )
    for raw in range(35, 69):
        exact = 10.0 * math.log10(raw / 10000.0)
        js_val = js_uw_to_dbm_num(raw / 10.0)
        assert js_val is not None and math.isfinite(js_val)
        assert abs(js_val - exact) < 1e-12

        lsb_lo = 10.0 * math.log10((raw - 0.5) / 10000.0)
        lsb_hi = 10.0 * math.log10((raw + 0.5) / 10000.0)
        lsb_half = max(abs(exact - lsb_lo), abs(lsb_hi - exact))

        hw_uw = gn25l95_hwmon_uw(raw)
        hw_dbm = js_uw_to_dbm_num(hw_uw)
        fl_uw = raw // 10
        fl_dbm = js_uw_to_dbm_num(fl_uw)
        assert hw_dbm is not None and fl_dbm is not None

        hw_err = hw_dbm - exact
        fl_err = fl_dbm - exact
        q30_err = (onud_uw10_to_mdbm(raw) / 1000.0) - exact

        max_lsb = max(max_lsb, lsb_half)
        max_hwmon = max(max_hwmon, abs(hw_err))
        max_floor = max(max_floor, abs(fl_err))
        max_q30 = max(max_q30, abs(q30_err))

        if raw in highlights:
            print(
                f"{raw:3d}  {raw/10:4.1f}  {exact:9.4f}  {js_val:9.4f}  "
                f"{hw_uw:5d}  {hw_err:+9.4f}  {fl_err:+9.4f}  "
                f"{q30_err:+8.4f}  {lsb_half:9.4f}"
            )

    return max_lsb, max_hwmon, max_floor, max_q30


def check_key_targets() -> None:
    """Verify exact power and offset equivalence at -22.01, -22.67, -24.00 dBm."""
    targets = [(-22.01, 63), (-22.67, 54), (-24.00, 40)]
    print("\nTarget dBm  exact_uW  raw  raw_dBm    1.3dB_low_uW  2.0dB_low_uW")
    for dbm, raw in targets:
        uw = 1000.0 * (10.0 ** (dbm / 10.0))
        raw_dbm = 10.0 * math.log10(raw / 10000.0)
        uw_1p3 = uw * (10.0 ** (-1.3 / 10.0))
        uw_2p0 = uw * (10.0 ** (-2.0 / 10.0))
        assert abs((raw / 10.0) - uw) <= 0.05
        assert abs(raw_dbm - dbm) < 0.06
        print(
            f"{dbm:10.2f}  {uw:8.3f}  {raw:3d}  {raw_dbm:9.4f}  "
            f"{uw_1p3:12.3f}  {uw_2p0:12.3f}"
        )


def check_safe_boundaries() -> None:
    """Verify zero/negative/non-finite inputs are safe and 1..65535 are finite."""
    for bad in (0, -1, -100, None, float("nan"), float("inf"), float("-inf")):
        assert js_uw_to_dbm_num(bad) is None
    assert onud_uw10_to_mdbm(0) == -99000

    for raw in (1, 2, 4, 5, 10, 40, 54, 63, 1000, 65535):
        val = js_uw_to_dbm_num(raw / 10.0)
        assert val is not None and math.isfinite(val)
        q30 = onud_uw10_to_mdbm(raw) / 1000.0
        assert math.isfinite(q30)
        assert abs(q30 - val) < 0.002


def main() -> int:
    max_lsb, max_hwmon, max_floor, max_q30 = print_operating_point_table()
    check_key_targets()
    check_safe_boundaries()

    print("\nMax |error| across raw 35..68:")
    print(f"  SFF-8472 0.5-LSB (0.05 uW):      {max_lsb:.4f} dB")
    print(f"  gn25l95 hwmon DIV_ROUND_CLOSEST: {max_hwmon:.4f} dB")
    print(f"  hypothetical floor (raw // 10):  {max_floor:.4f} dB")
    print(f"  onud Q30 uw10_to_mdbm:           {max_q30:.4f} dB")

    assert max_lsb < 0.07
    assert max_hwmon < 0.60
    assert max_floor < 1.20
    assert max_q30 < 0.002
    assert max_hwmon < 1.30
    print("PASS: test_luci_ddm_rounding")
    return 0


if __name__ == "__main__":
    sys.exit(main())
