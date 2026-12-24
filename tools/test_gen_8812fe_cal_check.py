#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
"""Synthetic unit tests for tools/gen_8812fe_cal_check.py.

Uses strictly synthetic XML fixtures; never reads or embeds real unit
calibration dumps, MAC addresses, SSIDs, credentials, or firmware blobs.
"""

from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_8812fe_cal_check as chk  # noqa: E402


def _make_196_csv(active_count: int = 142, base_byte: int = 0x1A) -> str:
    entries = [f"{base_byte:02x}"] * active_count + ["00"] * (196 - active_count)
    return ",".join(entries)


def _make_valid_values() -> dict[str, str]:
    vals: dict[str, str] = {}
    for name in chk.EXPECTED_5G_PWR_196:
        if name.endswith(("_A", "_B")):
            vals[name] = _make_196_csv(142, 0x22)
        else:
            vals[name] = ",".join(["00"] * 196)
    for name in chk.EXPECTED_5G_TSSI_196:
        if name.endswith(("_A", "_B")):
            vals[name] = _make_196_csv(142, 0x34)
        else:
            vals[name] = ",".join(["00"] * 196)
    for name in chk.EXPECTED_5G_DIFF_14:
        vals[name] = ",".join(["00"] * 14)
    for name in chk.EXPECTED_LEGACY_2G_14:
        vals[name] = ",".join(["00"] * 14)

    scalar_defaults = {
        "HW_WLAN0_11N_THER": "2a",
        "HW_WLAN0_11N_THER_2": "2c",
        "HW_WLAN0_11N_XCAP": "4e",
        "HW_WLAN0_11N_XCAP_2": "4e",
        "HW_WLAN0_11N_PA_TYPE": "00",
        "HW_WLAN0_11N_TSSI1": "00",
        "HW_WLAN0_11N_TSSI2": "00",
        "HW_WLAN0_11N_TRSWITCH": "00",
        "HW_WLAN0_11N_TRSWPAPE_C9": "00",
        "HW_WLAN0_11N_TRSWPAPE_CC": "00",
        "HW_WLAN0_11N_TARGET_PWR": "12",
        "HW_WLAN0_REG_DOMAIN": "03",
        "HW_WLAN0_COUNTRYCODE": "10",
    }
    vals.update(scalar_defaults)
    vals[chk.COUNTRYSTR_KEY] = "IN"
    return vals


def _render_xml(values: dict[str, str], *, style: str = "luna") -> str:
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


def _render_raw_xml(entries: list[tuple[str, str]], *, style: str = "luna") -> str:
    body = "\n".join(f'    <Value Name="{k}" Value="{v}"/>' for k, v in entries)
    if style == "r15":
        return f"<Config_Information_File_HS>\n{body}\n</Config_Information_File_HS>\n"
    if style == "luna":
        return (
            '<Config Name="ROOT">\n'
            '  <Dir Name="HW_MIB_TABLE">\n'
            f"{body}\n"
            "  </Dir>\n"
            "</Config>\n"
        )
    raise AssertionError(f"unknown style {style}")


class TestGen8812feCalCheck(unittest.TestCase):
    def _write_xml(self, tmpdir: str, content: str, name: str = "synthetic.xml") -> Path:
        path = Path(tmpdir) / name
        path.write_text(content, encoding="utf-8")
        return path

    def _run_main(self, xml_path: Path) -> tuple[int, str, str]:
        out = io.StringIO()
        err = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = chk.main([str(xml_path)])
        return rc, out.getvalue(), err.getvalue()

    def test_valid_dual_root_schemas_pass_identically(self) -> None:
        vals = _make_valid_values()
        expected_checked = (
            len(chk.EXPECTED_5G_PWR_196)
            + len(chk.EXPECTED_5G_TSSI_196)
            + len(chk.EXPECTED_5G_DIFF_14)
            + len(chk.EXPECTED_LEGACY_2G_14)
            + len(chk.EXPECTED_SCALARS)
            + 1
        )
        with tempfile.TemporaryDirectory() as tmpdir:
            luna_path = self._write_xml(tmpdir, _render_xml(vals, style="luna"), "luna.xml")
            r15_path = self._write_xml(tmpdir, _render_xml(vals, style="r15"), "r15.xml")

            rc_luna, out_luna, err_luna = self._run_main(luna_path)
            rc_r15, out_r15, err_r15 = self._run_main(r15_path)

        self.assertEqual((rc_luna, err_luna), (0, ""))
        self.assertEqual((rc_r15, err_r15), (0, ""))
        self.assertEqual(out_luna, out_r15)
        self.assertIn(
            f"total_parsed={expected_checked} checked={expected_checked} "
            f"OK={expected_checked} WARN=0 MISSING=0 FAIL=0",
            out_luna,
        )

    def test_dual_7bit_xcap_boundaries(self) -> None:
        for key, warn_zero in (("HW_WLAN0_11N_XCAP", True), ("HW_WLAN0_11N_XCAP_2", False)):
            # 0 (0x00)
            st, msg = chk.check_scalar_key({key: "00"}, key, 2, 0x00, 0x7F, warn_zero)
            self.assertEqual(st, "WARN" if warn_zero else "OK", f"{key}=00 -> {msg}")
            self.assertIn("zero=True", msg)
            st_single, _ = chk.check_scalar_key({key: "0"}, key, 2, 0x00, 0x7F, warn_zero)
            self.assertEqual(st_single, "WARN" if warn_zero else "OK")

            # 78 decimal (0x4e / 0x4E) and hex 0x78 (120)
            for valid_mid in ("4e", "4E", "78"):
                st, msg = chk.check_scalar_key({key: valid_mid}, key, 2, 0x00, 0x7F, warn_zero)
                self.assertEqual(st, "OK", f"{key}={valid_mid} -> {msg}")
                self.assertIn("in_bounds=True", msg)

            # 127 (0x7f / 0x7F)
            for valid_max in ("7f", "7F"):
                st, msg = chk.check_scalar_key({key: valid_max}, key, 2, 0x00, 0x7F, warn_zero)
                self.assertEqual(st, "OK", f"{key}={valid_max} -> {msg}")
                self.assertIn("in_bounds=True", msg)

            # 128 (0x80) and above / invalid formats
            for oob in ("80", "ff", "FF"):
                st, msg = chk.check_scalar_key({key: oob}, key, 2, 0x00, 0x7F, warn_zero)
                self.assertEqual(st, "FAIL", f"{key}={oob} -> {msg}")
                self.assertIn("out_of_bounds(0x00..0x7f)", msg)
            for bad in ("100", "0x4e", "-1", "zz", ""):
                st, msg = chk.check_scalar_key({key: bad}, key, 2, 0x00, 0x7F, warn_zero)
                self.assertEqual(st, "FAIL", f"{key}={bad!r} -> {msg}")
                self.assertIn("bad_format", msg)

        # CLI must return non-zero when XCAP=0x80 (128).
        vals = _make_valid_values()
        vals["HW_WLAN0_11N_XCAP"] = "80"
        with tempfile.TemporaryDirectory() as tmpdir:
            path = self._write_xml(tmpdir, _render_xml(vals, style="luna"))
            rc, out, _ = self._run_main(path)
        self.assertEqual(rc, 1)
        self.assertIn("FAIL=1", out)
        self.assertIn("HW_WLAN0_11N_XCAP: hex[2] out_of_bounds(0x00..0x7f)", out)

    def test_ther_scalar_checks(self) -> None:
        for key in ("HW_WLAN0_11N_THER", "HW_WLAN0_11N_THER_2"):
            for ok_val in ("01", "2a", "7f", "fe"):
                st, msg = chk.check_scalar_key({key: ok_val}, key, 2, 0x00, 0xFF, True)
                self.assertEqual(st, "OK", f"{key}={ok_val} -> {msg}")
            for zero_val in ("00", "0"):
                st, msg = chk.check_scalar_key({key: zero_val}, key, 2, 0x00, 0xFF, True)
                self.assertEqual(st, "WARN", f"{key}={zero_val} -> {msg}")
                self.assertIn("zero=True", msg)
            for ff_val in ("ff", "FF"):
                st, msg = chk.check_scalar_key({key: ff_val}, key, 2, 0x00, 0xFF, True)
                self.assertEqual(st, "WARN", f"{key}={ff_val} -> {msg}")
                self.assertIn("unset_ff=True", msg)
            for bad_val in ("100", "0x2a", "-5", "gg", ""):
                st, msg = chk.check_scalar_key({key: bad_val}, key, 2, 0x00, 0xFF, True)
                self.assertEqual(st, "FAIL", f"{key}={bad_val!r} -> {msg}")

    def test_5g_ht40_196_vectors_holes_zeros_and_wrong_lengths(self) -> None:
        for path_letter in ("A", "B"):
            key = f"HW_WLAN0_TX_POWER_5G_HT40_1S_{path_letter}"

            # Valid mixed zeros (142 non-zero + 54 zeros).
            st, msg = chk.check_csv_key({key: _make_196_csv(142, 0x24)}, key, 196, 0x00, 0x7F, True)
            self.assertEqual(st, "OK")
            self.assertIn("len=196 nz=142", msg)

            # All zeros on active path warns.
            st, msg = chk.check_csv_key({key: ",".join(["00"] * 196)}, key, 196, 0x00, 0x7F, True)
            self.assertEqual(st, "WARN")
            self.assertIn("all-zero on active path", msg)

            # Holes (empty tokens) must fail instead of being silently skipped.
            with_mid_hole = ["1a"] * 98 + [""] + ["1a"] * 97
            with_ws_hole = ["1a"] * 98 + ["   "] + ["1a"] * 97
            with_lead_hole = [""] + ["1a"] * 196
            with_trail_hole = ["1a"] * 196 + [""]
            for hole_vec in (with_mid_hole, with_ws_hole, with_lead_hole, with_trail_hole):
                st, msg = chk.check_csv_key({key: ",".join(hole_vec)}, key, 196, 0x00, 0x7F, True)
                self.assertEqual(st, "FAIL", f"{key} hole -> {msg}")
                self.assertIn("non-hex-element", msg)

            # Wrong lengths (195 and 197).
            for bad_len in (195, 197):
                st, msg = chk.check_csv_key({key: ",".join(["1a"] * bad_len)}, key, 196, 0x00, 0x7F, True)
                self.assertEqual(st, "FAIL")
                self.assertIn(f"len={bad_len} (expected 196)", msg)

            # Out-of-bounds value (> 0x7F) and empty value.
            st, msg = chk.check_csv_key({key: ",".join(["80"] * 196)}, key, 196, 0x00, 0x7F, True)
            self.assertEqual(st, "FAIL")
            self.assertIn("out_of_bounds(0x00..0x7f)", msg)
            st, msg = chk.check_csv_key({key: "   "}, key, 196, 0x00, 0x7F, True)
            self.assertEqual(st, "FAIL")
            self.assertIn("empty", msg)

        # Inactive paths C/D allow all-zero 196-element vectors without warning.
        for path_letter in ("C", "D"):
            key = f"HW_WLAN0_TX_POWER_5G_HT40_1S_{path_letter}"
            st, msg = chk.check_csv_key({key: ",".join(["00"] * 196)}, key, 196, 0x00, 0x7F, False)
            self.assertEqual(st, "OK")
            self.assertIn("len=196 nz=0", msg)

        # End-to-end CLI rejects 195-length and hole vectors on A/B.
        for label, bad_vec in (
            ("len195", ",".join(["1c"] * 195)),
            ("hole", ",".join(["1c"] * 194 + ["", "1c"])),
        ):
            vals = _make_valid_values()
            vals["HW_WLAN0_TX_POWER_5G_HT40_1S_A"] = bad_vec
            with tempfile.TemporaryDirectory() as tmpdir:
                path = self._write_xml(tmpdir, _render_xml(vals, style="r15"), f"{label}.xml")
                rc, out, _ = self._run_main(path)
            self.assertEqual(rc, 1)
            self.assertIn("FAIL=1", out)

    def test_5g_diff_14_vectors(self) -> None:
        self.assertEqual(len(chk.EXPECTED_5G_DIFF_14), 36)
        for key in chk.EXPECTED_5G_DIFF_14:
            st, msg = chk.check_csv_key({key: ",".join(["00"] * 14)}, key, 14, 0x00, 0xFF, False)
            self.assertEqual(st, "OK", f"{key} zeros -> {msg}")
            self.assertIn("len=14 nz=0", msg)

            st, msg = chk.check_csv_key({key: ",".join(["fe"] * 14)}, key, 14, 0x00, 0xFF, False)
            self.assertEqual(st, "OK", f"{key} non-zero -> {msg}")
            self.assertIn("len=14 nz=14", msg)

        sample_key = chk.EXPECTED_5G_DIFF_14[0]
        for bad_len in (13, 15):
            st, msg = chk.check_csv_key({sample_key: ",".join(["01"] * bad_len)}, sample_key, 14, 0x00, 0xFF, False)
            self.assertEqual(st, "FAIL")
            self.assertIn(f"len={bad_len} (expected 14)", msg)

        hole_diff = ",".join(["01"] * 7 + [""] + ["01"] * 6)
        st, msg = chk.check_csv_key({sample_key: hole_diff}, sample_key, 14, 0x00, 0xFF, False)
        self.assertEqual(st, "FAIL")
        self.assertIn("non-hex-element", msg)

        st, msg = chk.check_csv_key({sample_key: ",".join(["100"] * 14)}, sample_key, 14, 0x00, 0xFF, False)
        self.assertEqual(st, "FAIL")
        self.assertIn("out_of_bounds(0x00..0xff)", msg)

    def test_duplicate_and_missing_keys(self) -> None:
        # Duplicate allowed key (even with conflicting values) must be rejected.
        vals = _make_valid_values()
        entries = list(vals.items()) + [("HW_WLAN0_11N_XCAP", "80")]
        with tempfile.TemporaryDirectory() as tmpdir:
            dup_path = self._write_xml(tmpdir, _render_raw_xml(entries, style="luna"), "dup.xml")
            with self.assertRaisesRegex(ValueError, "duplicate key: HW_WLAN0_11N_XCAP"):
                chk.load_hw_wlan0_keys(dup_path)
            rc, out, err = self._run_main(dup_path)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "")
        self.assertIn("duplicate key: HW_WLAN0_11N_XCAP", err)
        self.assertNotIn("80", err)

        # Duplicate sensitive keys are filtered out and must neither fail nor leak.
        sens_entries = list(vals.items()) + [
            ("HW_WLAN0_MAC", "020000000001"),
            ("HW_WLAN0_MAC", "020000000002"),
            ("HW_WLAN0_PSK", "SyntheticSecretA"),
            ("HW_WLAN0_PSK", "SyntheticSecretB"),
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            sens_path = self._write_xml(tmpdir, _render_raw_xml(sens_entries, style="r15"), "sens.xml")
            rc, out, err = self._run_main(sens_path)
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("MISSING=0 FAIL=0", out)
        for token in ("HW_WLAN0_MAC", "020000000001", "HW_WLAN0_PSK", "SyntheticSecretA"):
            self.assertNotIn(token, out)

        # Missing keys are reported explicitly as [MISSING].
        missing_vals = _make_valid_values()
        for drop in (
            "HW_WLAN0_11N_THER",
            "HW_WLAN0_TX_POWER_5G_HT40_1S_B",
            chk.EXPECTED_5G_DIFF_14[0],
            chk.COUNTRYSTR_KEY,
        ):
            del missing_vals[drop]
        with tempfile.TemporaryDirectory() as tmpdir:
            miss_path = self._write_xml(tmpdir, _render_xml(missing_vals, style="luna"), "miss.xml")
            rc, out, err = self._run_main(miss_path)
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("MISSING=4 FAIL=0", out)
        for drop in (
            "HW_WLAN0_11N_THER",
            "HW_WLAN0_TX_POWER_5G_HT40_1S_B",
            chk.EXPECTED_5G_DIFF_14[0],
            chk.COUNTRYSTR_KEY,
        ):
            self.assertIn(f"[MISSING] {drop}: absent", out)

    def test_malformed_truncated_and_wrong_root_xml_rejected(self) -> None:
        bad_docs = {
            "truncated_root": '<Config Name="ROOT"><Value Name="HW_WLAN0_11N_XCAP" Value="4e"/>',
            "truncated_tag": '<Config_Information_File_HS><Value Name="HW_WLAN0_11N_THER" Value="2a"',
            "mismatched_tag": '<Config Name="ROOT"><Dir Name="HW_MIB_TABLE"></Config>',
            "trailing_garbage": '<Config_Information_File_HS></Config_Information_File_HS>garbage',
            "empty_file": "",
            "broken_with_secret": (
                '<Config Name="ROOT">'
                '<Value Name="HW_WLAN0_PSK" Value="LeakGuardSecret99"/>'
                '<Value Name="HW_WLAN0_TX_POWER_5G_HT40_1S_A" Value="13,27,3b,4f"/>'
            ),
            "wrong_root_name": '<Config Name="OTHER"><Value Name="HW_WLAN0_11N_THER" Value="2a"/></Config>',
            "wrong_root_tag": '<WrongRoot><Value Name="HW_WLAN0_11N_THER" Value="2a"/></WrongRoot>',
        }
        with tempfile.TemporaryDirectory() as tmpdir:
            for name, content in bad_docs.items():
                path = self._write_xml(tmpdir, content, f"{name}.xml")
                with self.assertRaises(ValueError, msg=name):
                    chk.load_hw_wlan0_keys(path)
                rc, out, err = self._run_main(path)
                self.assertEqual(rc, 1, f"{name} should fail")
                self.assertEqual(out, "", f"{name} must not print summary")
                self.assertTrue(err.startswith("ERROR: "), f"{name} -> {err!r}")
                self.assertNotIn("LeakGuardSecret99", err)
                self.assertNotIn("13,27,3b,4f", err)

    def test_countrystr_and_allowed_key_filter(self) -> None:
        self.assertEqual(chk.check_countrystr({chk.COUNTRYSTR_KEY: "IN"})[0], "OK")
        self.assertEqual(chk.check_countrystr({chk.COUNTRYSTR_KEY: "00"})[0], "WARN")
        self.assertEqual(chk.check_countrystr({chk.COUNTRYSTR_KEY: "IND"})[0], "WARN")
        self.assertEqual(chk.check_countrystr({chk.COUNTRYSTR_KEY: ""})[0], "WARN")
        self.assertEqual(chk.check_countrystr({})[0], "MISSING")

        self.assertTrue(chk.is_allowed_key("HW_WLAN0_11N_XCAP"))
        self.assertFalse(chk.is_allowed_key("HW_WLAN1_11N_XCAP"))
        for sensitive in (
            "HW_WLAN0_MAC",
            "HW_WLAN0_ADDR",
            "HW_WLAN0_SSID",
            "HW_WLAN0_PSK",
            "HW_WLAN0_WEP_KEY",
            "HW_WLAN0_PASSWD",
            "HW_WLAN0_LOID",
            "HW_WLAN0_SECRET",
        ):
            self.assertFalse(chk.is_allowed_key(sensitive), sensitive)

    def test_output_never_leaks_raw_calibration_arrays_or_secrets(self) -> None:
        pattern_a = ["11"] + [f"{b:02x}" for b in (0x23, 0x37, 0x4B, 0x59, 0x65)] * 28 + ["6d"] + ["00"] * 54
        pattern_b = ["15"] + [f"{b:02x}" for b in (0x29, 0x3D, 0x43, 0x57, 0x61)] * 28 + ["6f"] + ["00"] * 54
        self.assertEqual(len(pattern_a), 196)
        self.assertEqual(len(pattern_b), 196)

        vals = _make_valid_values()
        vals["HW_WLAN0_TX_POWER_5G_HT40_1S_A"] = ",".join(pattern_a)
        vals["HW_WLAN0_TX_POWER_5G_HT40_1S_B"] = ",".join(pattern_b)
        vals["HW_WLAN0_TX_POWER_TSSI_5G_HT40_1S_A"] = ",".join(pattern_a)
        vals["HW_WLAN0_TX_POWER_TSSI_5G_HT40_1S_B"] = ",".join(pattern_b)
        vals["HW_WLAN0_11N_THER"] = "5a"
        vals["HW_WLAN0_11N_THER_2"] = "3c"
        vals["HW_WLAN0_11N_XCAP"] = "6e"
        vals["HW_WLAN0_11N_XCAP_2"] = "4f"
        vals["HW_WLAN0_COUNTRYSTR"] = "ZZ"
        synthetic_mac = ":".join(("02", "00", "00", "00", "00", "99"))
        vals["HW_WLAN0_MAC"] = synthetic_mac
        vals["HW_WLAN0_SSID"] = "SyntheticPrivateSSID"
        vals["HW_WLAN0_PSK"] = "SyntheticPrivatePass123"
        vals["HW_WLAN0_LOID"] = "SyntheticPrivateLOID"
        vals["HW_WLAN0_SECRET"] = "SyntheticPrivateSecret"

        forbidden = (
            "23,37,4b",
            "29,3d,43",
            "4b,59,65",
            "43,57,61",
            "23",
            "37",
            "4b",
            "59",
            "65",
            "29",
            "3d",
            "43",
            "57",
            "61",
            "5a",
            "3c",
            "6e",
            "4f",
            "ZZ",
            synthetic_mac,
            "SyntheticPrivateSSID",
            "SyntheticPrivatePass123",
            "SyntheticPrivateLOID",
            "SyntheticPrivateSecret",
            "HW_WLAN0_MAC",
            "HW_WLAN0_SSID",
            "HW_WLAN0_PSK",
            "HW_WLAN0_LOID",
            "HW_WLAN0_SECRET",
        )

        with tempfile.TemporaryDirectory() as tmpdir:
            path = self._write_xml(tmpdir, _render_xml(vals, style="luna"), "privacy.xml")
            rc, out, err = self._run_main(path)
        self.assertEqual((rc, err), (0, ""))
        combined = out + err
        for needle in forbidden:
            self.assertNotIn(needle, combined, f"leaked {needle!r}")
        for needle in ("5a", "3c", "6e", "4f"):
            self.assertNotIn(needle.upper(), combined, f"leaked {needle.upper()!r}")

    def test_missing_file_returns_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            missing = Path(tmpdir) / "does_not_exist.xml"
            rc, out, err = self._run_main(missing)
        self.assertEqual(rc, 2)
        self.assertEqual(out, "")
        self.assertIn("file not found", err)


if __name__ == "__main__":
    unittest.main()
