#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pure synthetic matrix tests for the RTL8812FE/FR (F12C v1) cal record."""

from __future__ import annotations

import struct
import sys
import unittest
import zlib
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))

import gen_8812fe_cal as cal  # noqa: E402

UNII1_CHANNELS = (36, 40, 44, 48)
UNII3_CHANNELS = (149, 153, 157, 161, 165)
ALL_5G_TEST_CHANNELS = UNII1_CHANNELS + UNII3_CHANNELS


def _synthetic_entries(base: int = 0x20, step: int = 1) -> list[tuple[int, int]]:
    entries: list[tuple[int, int]] = [(cal.FLAG_ABSENT, 0)] * cal.CHANNELS
    val = base
    for ch in ALL_5G_TEST_CHANNELS:
        clamped = min(cal.PWR_MAX, max(cal.PWR_MIN, val))
        entries[ch - 1] = (cal.FLAG_READY, clamped)
        val += step
    return entries


def _validate_wire_blob(blob: bytes) -> bool:
    if len(blob) != cal.CAL_LEN:
        return False
    magic, version, length, xcap0, xcap1, ther = struct.unpack_from(cal.HDR_FMT, blob, 0)
    if magic != cal.CAL_MAGIC or version != cal.CAL_VERSION or length != cal.CAL_LEN:
        return False
    if xcap0 > cal.XCAP_MAX or xcap1 > cal.XCAP_MAX or ther > cal.THER_MAX:
        return False
    expected_crc = zlib.crc32(blob[:-4]) & 0xFFFFFFFF
    (stored_crc,) = struct.unpack_from(cal.TAIL_FMT, blob, cal.CAL_LEN - 4)
    if stored_crc != expected_crc:
        return False
    off = struct.calcsize(cal.HDR_FMT)
    for _path in range(cal.PATHS):
        for _ch in range(cal.CHANNELS):
            flags = blob[off]
            value = blob[off + 1]
            off += 2
            if flags == cal.FLAG_ABSENT and value != 0:
                return False
            if flags not in (cal.FLAG_ABSENT, cal.FLAG_PRESENT, cal.FLAG_READY):
                return False
    return True


def _lookup_channel(blob: bytes, path: int, channel: int) -> tuple[int, int]:
    assert path in (0, 1)
    assert 1 <= channel <= cal.CHANNELS
    hdr_sz = struct.calcsize(cal.HDR_FMT)
    off = hdr_sz + (path * cal.CHANNELS + (channel - 1)) * 2
    return blob[off], blob[off + 1]


class TestRtl8812feCalMatrix(unittest.TestCase):
    def test_struct_layout_size_and_offsets(self) -> None:
        self.assertEqual(struct.calcsize(cal.HDR_FMT), 10)
        self.assertEqual(cal.PATHS * cal.CHANNELS * 2, 784)
        self.assertEqual(struct.calcsize(cal.TAIL_FMT), 4)
        self.assertEqual(10 + 784 + 4, cal.CAL_LEN)
        blob, ua, ub = cal.pack_cal_record(
            xcap0=0x20,
            xcap1=0x21,
            ther=0x30,
            path_a=_synthetic_entries(0x20, 2),
            path_b=_synthetic_entries(0x24, 1),
        )
        self.assertEqual(len(blob), 798)
        self.assertEqual(ua, len(ALL_5G_TEST_CHANNELS))
        self.assertEqual(ub, len(ALL_5G_TEST_CHANNELS))
        self.assertTrue(_validate_wire_blob(blob))

    def test_single_bit_flip_rejected_at_every_region(self) -> None:
        blob, _, _ = cal.pack_cal_record(
            xcap0=0x10,
            xcap1=0x11,
            ther=0x40,
            path_a=_synthetic_entries(0x22, 1),
            path_b=_synthetic_entries(0x26, 1),
        )
        for offset in (0, 4, 5, 7, 8, 9, 10, 100, 400, 793, 794, 797):
            corrupted = bytearray(blob)
            corrupted[offset] ^= 0x01
            self.assertFalse(_validate_wire_blob(bytes(corrupted)), f"flip at {offset} not rejected")

    def test_truncation_at_every_offset_rejected(self) -> None:
        blob, _, _ = cal.pack_cal_record(
            xcap0=0x20,
            xcap1=0x20,
            ther=0x20,
            path_a=_synthetic_entries(),
            path_b=_synthetic_entries(),
        )
        for cut in range(len(blob)):
            self.assertFalse(_validate_wire_blob(blob[:cut]), f"truncated len {cut} accepted")

    def test_unii1_and_unii3_channel_power_monotonicity_both_paths(self) -> None:
        blob, _, _ = cal.pack_cal_record(
            xcap0=0x20,
            xcap1=0x20,
            ther=0x20,
            path_a=_synthetic_entries(0x18, 2),
            path_b=_synthetic_entries(0x1C, 3),
        )
        for path in (0, 1):
            prev = -1
            for ch in ALL_5G_TEST_CHANNELS:
                flags, val = _lookup_channel(blob, path, ch)
                self.assertEqual(flags, cal.FLAG_READY, f"path={path} ch={ch}")
                self.assertGreaterEqual(val, prev, f"non-monotonic at path={path} ch={ch}")
                self.assertLessEqual(val, cal.PWR_MAX)
                prev = val

    def test_xcap_and_ther_boundary_clamping(self) -> None:
        pa = _synthetic_entries()
        pb = _synthetic_entries()
        # Valid boundaries: xcap in 0..0x7f, ther in 0..0xff
        blob, _, _ = cal.pack_cal_record(xcap0=0, xcap1=0x7F, ther=0xFF, path_a=pa, path_b=pb)
        self.assertTrue(_validate_wire_blob(blob))
        blob0, _, _ = cal.pack_cal_record(xcap0=0x7F, xcap1=0, ther=0, path_a=pa, path_b=pb)
        self.assertTrue(_validate_wire_blob(blob0))
        # Invalid boundaries: xcap=0xff, ther=0x100
        with self.assertRaises(cal.CalError):
            cal.pack_cal_record(xcap0=0xFF, xcap1=0, ther=0, path_a=pa, path_b=pb)
        with self.assertRaises(cal.CalError):
            cal.pack_cal_record(xcap0=0, xcap1=0x80, ther=0, path_a=pa, path_b=pb)
        with self.assertRaises(cal.CalError):
            cal.pack_cal_record(xcap0=0, xcap1=0, ther=0x100, path_a=pa, path_b=pb)


if __name__ == "__main__":
    unittest.main()
