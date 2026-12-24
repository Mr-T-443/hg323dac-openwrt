#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
"""Unit tests for tools/gen_8192fe_cal.py using strictly synthetic XML fixtures."""

from __future__ import annotations

import contextlib
import io
import os
import stat
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_8192fe_cal as gen  # noqa: E402


def _make_values(
    *,
    wlan_index: int = 1,
    ther: str = "28",
    xcap: str = "24",
    pa_type: str = "0",
    tssi1: str = "0",
    cck_a: str = ",".join(["1a"] * 14),
    cck_b: str = ",".join(["1c"] * 14),
    ht40_a: str = ",".join(["22"] * 14),
    ht40_b: str = ",".join(["24"] * 14),
    diff_2s: str = ",".join(["00"] * 14),
    diff_ht20: str = ",".join(["00"] * 14),
    diff_ofdm: str = ",".join(["00"] * 14),
) -> dict[str, str]:
    p = f"HW_WLAN{wlan_index}_"
    return {
        p + "11N_THER": ther,
        p + "11N_XCAP": xcap,
        p + "11N_PA_TYPE": pa_type,
        p + "11N_TSSI1": tssi1,
        p + "TX_POWER_CCK_A": cck_a,
        p + "TX_POWER_CCK_B": cck_b,
        p + "TX_POWER_HT40_1S_A": ht40_a,
        p + "TX_POWER_HT40_1S_B": ht40_b,
        p + "TX_POWER_DIFF_HT40_2S": diff_2s,
        p + "TX_POWER_DIFF_HT20": diff_ht20,
        p + "TX_POWER_DIFF_OFDM": diff_ofdm,
    }


def _render_xml(values: dict[str, str], *, style: str) -> str:
    entries = "\n".join(
        f'    <Value Name="{k}" Value="{v}"/>' for k, v in values.items()
    )
    if style == "r15":
        return f"<Config_Information_File_HS>\n{entries}\n</Config_Information_File_HS>\n"
    if style == "luna":
        return (
            '<Config Name="ROOT">\n'
            '  <Dir Name="HW_MIB_TABLE">\n'
            f"{entries}\n"
            "  </Dir>\n"
            "</Config>\n"
        )
    raise AssertionError(f"unknown style {style}")


class TestGen8192feCal(unittest.TestCase):
    def _write_temp_xml(self, tmpdir: str, content: str, name: str = "test.xml") -> Path:
        path = Path(tmpdir) / name
        path.write_text(content, encoding="utf-8")
        return path

    def test_both_xml_roots_produce_identical_blob_and_mode_0600(self) -> None:
        vals = _make_values(
            diff_2s=",".join(["01"] * 14),
            diff_ht20=",".join(["fe"] * 14),
            diff_ofdm=",".join(["12"] * 14),
        )
        with tempfile.TemporaryDirectory() as tmpdir:
            r15_xml = self._write_temp_xml(tmpdir, _render_xml(vals, style="r15"), "r15.xml")
            luna_xml = self._write_temp_xml(tmpdir, _render_xml(vals, style="luna"), "luna.xml")
            out_r15 = Path(tmpdir) / "r15.bin"
            out_luna = Path(tmpdir) / "luna.bin"

            # Pre-create with permissive mode to verify fchmod tightens to 0600.
            out_luna.write_bytes(b"stale")
            os.chmod(out_luna, 0o644)

            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(gen.main([str(r15_xml), "-o", str(out_r15)]), 0)
                self.assertEqual(gen.main([str(luna_xml), "-o", str(out_luna)]), 0)

            b1 = out_r15.read_bytes()
            b2 = out_luna.read_bytes()
            self.assertEqual(b1, b2)
            self.assertEqual(len(b1), 124)
            self.assertEqual(stat.S_IMODE(out_r15.stat().st_mode), 0o600)
            self.assertEqual(stat.S_IMODE(out_luna.stat().st_mode), 0o600)

            magic, ver, rfe, flags, tlen, ther, xcap, kfree, pa, tssi, tx2, etsi, rsvd = (
                struct.unpack_from(gen.HDR_FMT, b1, 0)
            )
            rsvd2, crc_stored = struct.unpack_from(gen.TAIL_FMT, b1, 118)
            crc_calc = zlib.crc32(b1[:120]) & 0xFFFFFFFF

            self.assertEqual(magic, b"R15C")
            self.assertEqual((ver, rfe, flags, tlen), (1, 3, 0, 124))
            self.assertEqual((ther, xcap, kfree, pa, tssi, tx2, etsi, rsvd), (28, 24, 0, 0, 0, 1, 1, 0))
            self.assertEqual(b1[20:34], bytes([0x1A] * 14))
            self.assertEqual(b1[34:48], bytes([0x1C] * 14))
            self.assertEqual(b1[48:62], bytes([0x22] * 14))
            self.assertEqual(b1[62:76], bytes([0x24] * 14))
            self.assertEqual(b1[76:90], bytes([0x01] * 14))
            self.assertEqual(b1[90:104], bytes([0xFE] * 14))
            self.assertEqual(b1[104:118], bytes([0x12] * 14))
            self.assertEqual(rsvd2, 0)
            self.assertEqual(crc_stored, crc_calc)

    def test_reject_unsupported_xml_roots(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            for bad in ('<Config Name="OTHER"/>', "<WrongRoot/>"):
                xml_path = self._write_temp_xml(tmpdir, bad)
                with self.assertRaises(gen.CalError):
                    gen.parse_xml_values(xml_path)

    def test_ther_and_xcap_boundaries(self) -> None:
        for ok_ther in ("7", "50", "0x20"):
            blob, warns = gen.build_cal_blob(_make_values(ther=ok_ther))
            self.assertEqual(len(blob), 124)
            self.assertEqual(warns, [])
        for bad_ther in ("6", "51", "-1", "zz"):
            with self.assertRaises(gen.CalError):
                gen.build_cal_blob(_make_values(ther=bad_ther))

        for ok_xcap in ("1", "62", "0x08"):
            blob, _ = gen.build_cal_blob(_make_values(xcap=ok_xcap))
            self.assertEqual(len(blob), 124)
        for bad_xcap in ("0", "63", "64"):
            with self.assertRaises(gen.CalError):
                gen.build_cal_blob(_make_values(xcap=bad_xcap))

    def test_rfe_bounds_and_warnings(self) -> None:
        blob_min, warns_min = gen.build_cal_blob(_make_values(), rfe_type=0)
        self.assertEqual(struct.unpack_from("<H", blob_min, 6)[0], 0)
        self.assertTrue(any("rfe_type=0" in w for w in warns_min))

        blob_max, warns_max = gen.build_cal_blob(_make_values(), rfe_type=65535)
        self.assertEqual(struct.unpack_from("<H", blob_max, 6)[0], 65535)
        self.assertTrue(any("rfe_type=65535" in w for w in warns_max))

        for bad_rfe in (-1, 65536):
            with self.assertRaises(gen.CalError):
                gen.build_cal_blob(_make_values(), rfe_type=bad_rfe)

    def test_csv_length_and_power_limits(self) -> None:
        for count in (13, 15):
            with self.assertRaises(gen.CalError):
                gen.build_cal_blob(_make_values(cck_a=",".join(["10"] * count)))

        for field in ("cck_a", "cck_b", "ht40_a", "ht40_b"):
            with self.assertRaises(gen.CalError):
                gen.build_cal_blob(_make_values(**{field: ",".join(["40"] * 14)}))

        with self.assertRaises(gen.CalError):
            gen.build_cal_blob(_make_values(diff_ht20=",".join(["100"] * 14)))

        with self.assertRaises(gen.CalError):
            gen.build_cal_blob(_make_values(ht40_a=",".join(["gg"] * 14)))

    def test_wlan0_index_and_metadata_warnings(self) -> None:
        vals = _make_values(wlan_index=0, pa_type="1", tssi1="1")
        blob, warns = gen.build_cal_blob(vals, wlan_index=0, kfree_en=1)
        self.assertEqual(blob[14:17], bytes([1, 1, 1]))
        self.assertTrue(any("KFREE/PA/TSSI" in w for w in warns))

    def test_missing_required_key_fails(self) -> None:
        vals = _make_values()
        del vals["HW_WLAN1_TX_POWER_CCK_B"]
        with self.assertRaises(gen.CalError):
            gen.build_cal_blob(vals)

    def test_cli_error_returns_nonzero_without_writing_output(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            bad_xml = self._write_temp_xml(tmpdir, "<Invalid/>")
            out = Path(tmpdir) / "should_not_exist.bin"
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                rc = gen.main([str(bad_xml), "-o", str(out)])
            self.assertEqual(rc, 1)
            self.assertFalse(out.exists())
            self.assertIn("unsupported XML root", err.getvalue())


if __name__ == "__main__":
    unittest.main()
