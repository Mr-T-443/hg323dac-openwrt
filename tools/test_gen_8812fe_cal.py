#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
"""Synthetic unit tests for tools/gen_8812fe_cal.py with C parser cross-check.

Uses strictly synthetic XML fixtures; never reads or embeds real unit
calibration dumps, MAC addresses, SSIDs, credentials, or firmware blobs.
"""

from __future__ import annotations

import contextlib
import io
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
PROTO_SRC_DIR = REPO_ROOT / "openwrt-port/package/kernel/rtl8812fe/src"
PROTO_C = PROTO_SRC_DIR / "rtl8812fe_proto.c"

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_8812fe_cal as gen  # noqa: E402

C_HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtl8812fe_proto.h"

int main(int argc, char **argv)
{
	struct rtl8812fe_cal cal;
	FILE *fp;
	size_t n;
	u8 val = 0xff;
	unsigned int expect_x0, expect_x1, expect_ther;
	unsigned int ready_a = 0, ready_b = 0;

	if (argc != 5)
		return 2;
	expect_x0 = (unsigned int)strtoul(argv[2], NULL, 10);
	expect_x1 = (unsigned int)strtoul(argv[3], NULL, 10);
	expect_ther = (unsigned int)strtoul(argv[4], NULL, 10);

	fp = fopen(argv[1], "rb");
	if (!fp)
		return 3;
	n = fread(&cal, 1, sizeof(cal), fp);
	if (n != sizeof(cal) || fgetc(fp) != EOF) {
		fclose(fp);
		return 4;
	}
	fclose(fp);

	if (!rtl8812fe_cal_valid(&cal, n))
		return 5;
	if (memcmp(cal.magic, "F12C", 4) != 0 || cal.version != 1)
		return 6;
	if (rtl8812fe_get16(cal.length) != 798)
		return 7;
	if (cal.xcap[0] != expect_x0 || cal.xcap[1] != expect_x1 || cal.ther != expect_ther)
		return 8;

	for (size_t path = 0; path < RTL8812FE_PATHS; path++) {
		for (size_t ch = 1; ch <= RTL8812FE_CHANNELS; ch++) {
			if (rtl8812fe_cal_power(&cal, path, ch, &val)) {
				if (path == 0)
					ready_a++;
				else
					ready_b++;
			}
		}
	}
	if (!ready_a || !ready_b)
		return 9;

	/* Verify single-bit corruption is rejected. */
	((u8 *)&cal)[0] ^= 1;
	if (rtl8812fe_cal_valid(&cal, sizeof(cal)))
		return 10;
	((u8 *)&cal)[0] ^= 1;

	/* Verify CRC tamper is rejected. */
	cal.crc[3] ^= 0x80;
	if (rtl8812fe_cal_valid(&cal, sizeof(cal)))
		return 11;
	cal.crc[3] ^= 0x80;

	/* Verify absent entry with non-zero byte fails even with valid CRC. */
	for (size_t ch = 0; ch < RTL8812FE_CHANNELS; ch++) {
		if (cal.ht40_1s[0][ch].flags == 0) {
			cal.ht40_1s[0][ch].value = 1;
			rtl8812fe_put32(cal.crc, rtl8812fe_cal_crc(&cal));
			if (rtl8812fe_cal_valid(&cal, sizeof(cal)))
				return 12;
			break;
		}
	}

	printf("C_OK ready_a=%u ready_b=%u\n", ready_a, ready_b);
	return 0;
}
"""


def _make_196_csv(active_count: int = 142, base_byte: int = 0x24) -> str:
    entries = [f"{base_byte:02x}"] * active_count + ["00"] * (196 - active_count)
    return ",".join(entries)


def _make_values(
    *,
    wlan_index: int = 0,
    xcap: str = "4e",
    xcap2: str = "7f",
    ther: str = "32",
    pwr_a: str | None = None,
    pwr_b: str | None = None,
) -> dict[str, str]:
    p = f"HW_WLAN{wlan_index}_"
    return {
        p + "11N_XCAP": xcap,
        p + "11N_XCAP_2": xcap2,
        p + "11N_THER": ther,
        p + "TX_POWER_5G_HT40_1S_A": _make_196_csv(142, 0x22) if pwr_a is None else pwr_a,
        p + "TX_POWER_5G_HT40_1S_B": _make_196_csv(142, 0x31) if pwr_b is None else pwr_b,
    }


def _render_xml(entries: list[tuple[str, str]], *, style: str) -> str:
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
    raise AssertionError(f"unknown style: {style}")


class TestGen8812feCal(unittest.TestCase):
    def _write_xml(self, tmpdir: str, text: str, name: str = "test.xml") -> Path:
        path = Path(tmpdir) / name
        path.write_text(text, encoding="utf-8")
        return path

    def _run_cli(self, argv: list[str]) -> tuple[int, str, str]:
        out_buf = io.StringIO()
        err_buf = io.StringIO()
        with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
            rc = gen.main(argv)
        return rc, out_buf.getvalue(), err_buf.getvalue()

    def test_dual_root_identical_output_mode_0600_and_zero_leaks(self) -> None:
        vals = _make_values(xcap="4e", xcap2="7f", ther="32")
        # Include synthetic sensitive entries that must be ignored and never printed.
        entries = list(vals.items()) + [
            ("HW_WLAN0_MAC", "0200000000ab"),
            ("HW_WLAN0_SSID", "SyntheticUnitSSID"),
            ("HW_WLAN0_PSK", "SyntheticSecretPass99"),
            ("HW_WLAN0_COUNTRYSTR", "IN"),
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            luna_xml = self._write_xml(tmpdir, _render_xml(entries, style="luna"), "luna.xml")
            r15_xml = self._write_xml(tmpdir, _render_xml(entries, style="r15"), "r15.xml")
            out_luna = Path(tmpdir) / "luna.bin"
            out_r15 = Path(tmpdir) / "r15.bin"

            # Pre-create permissive file to ensure atomic replace tightens to 0600.
            out_luna.write_bytes(b"stale")
            os.chmod(out_luna, 0o644)

            rc1, out1, err1 = self._run_cli([str(luna_xml), "-o", str(out_luna)])
            rc2, out2, err2 = self._run_cli([str(r15_xml), "-o", str(out_r15)])

            self.assertEqual((rc1, err1), (gen.EXIT_OK, ""))
            self.assertEqual((rc2, err2), (gen.EXIT_OK, ""))
            self.assertEqual(stat.S_IMODE(out_luna.stat().st_mode), 0o600)
            self.assertEqual(stat.S_IMODE(out_r15.stat().st_mode), 0o600)

            b_luna = out_luna.read_bytes()
            b_r15 = out_r15.read_bytes()
            self.assertEqual(b_luna, b_r15)
            self.assertEqual(len(b_luna), 798)

            magic, ver, length, x0, x1, ther = struct.unpack_from(gen.HDR_FMT, b_luna, 0)
            crc_stored = struct.unpack_from(gen.TAIL_FMT, b_luna, 794)[0]
            self.assertEqual((magic, ver, length, x0, x1, ther), (b"F12C", 1, 798, 78, 127, 50))
            self.assertEqual(crc_stored, zlib.crc32(b_luna[:794]) & 0xFFFFFFFF)

            # Verify no raw calibration values or sensitive tokens appear in stdout/stderr.
            combined = out1 + err1 + out2 + err2
            for forbidden in (
                "0200000000ab",
                "SyntheticUnitSSID",
                "SyntheticSecretPass99",
                "22,22",
                "31,31",
                "4e",
                "7f",
                "0x22",
                "0x31",
            ):
                self.assertNotIn(forbidden, combined)

    def test_golden_crc_matches_proto_test_vector(self) -> None:
        # Matches make_cal() in tools/test_rtl8812fe_proto.c:
        # xcap=[78, 127], ther=50, A[0]=(READY, 0), B[195]=(READY, 97) -> CRC 0x7b13d552.
        path_a = [(gen.FLAG_ABSENT, 0)] * gen.CHANNELS
        path_b = [(gen.FLAG_ABSENT, 0)] * gen.CHANNELS
        path_a[0] = (gen.FLAG_READY, 0)
        path_b[195] = (gen.FLAG_READY, 97)
        blob, ra, rb = gen.pack_cal_record(xcap0=78, xcap1=127, ther=50, path_a=path_a, path_b=path_b)
        self.assertEqual((len(blob), ra, rb), (798, 1, 1))
        self.assertEqual(struct.unpack_from("<I", blob, 794)[0], 0x7B13D552)

    def test_xcap_boundaries_hex_and_dec(self) -> None:
        # Hex mode (default): 0x00=0, 0x4e=78, 0x7f=127 accepted; 0x80=128 rejected.
        for ok_tok, expect in (("0", 0), ("00", 0), ("4e", 78), ("7f", 127), ("7F", 127)):
            vals = _make_values(xcap=ok_tok, xcap2=ok_tok)
            blob, _, _ = gen.build_cal_blob(vals, scalar_base="hex")
            self.assertEqual((blob[7], blob[8]), (expect, expect))

        for bad_tok in ("80", "ff", "FF"):
            with tempfile.TemporaryDirectory() as tmpdir:
                xml = self._write_xml(tmpdir, _render_xml(list(_make_values(xcap=bad_tok).items()), style="luna"))
                out = Path(tmpdir) / "bad.bin"
                rc, stdout, stderr = self._run_cli([str(xml), "-o", str(out)])
                self.assertEqual(rc, gen.EXIT_BAD_XCAP)
                self.assertEqual(stdout, "")
                self.assertFalse(out.exists())
                self.assertNotIn(bad_tok, stderr)

        # Decimal mode: 0, 78, 127 accepted; 128 rejected.
        for ok_dec, expect in (("0", 0), ("78", 78), ("127", 127)):
            vals = _make_values(xcap=ok_dec, xcap2=ok_dec, ther="50")
            blob, _, _ = gen.build_cal_blob(vals, scalar_base="dec")
            self.assertEqual((blob[7], blob[8], blob[9]), (expect, expect, 50))

        with tempfile.TemporaryDirectory() as tmpdir:
            xml = self._write_xml(tmpdir, _render_xml(list(_make_values(xcap2="128", ther="50").items()), style="r15"))
            out = Path(tmpdir) / "bad_dec.bin"
            rc, _, stderr = self._run_cli([str(xml), "-o", str(out), "--scalar-base", "dec"])
            self.assertEqual(rc, gen.EXIT_BAD_XCAP)
            self.assertFalse(out.exists())
            self.assertNotIn("128", stderr)

    def test_wrong_vector_lengths_and_holes(self) -> None:
        for bad_len in (195, 197):
            with tempfile.TemporaryDirectory() as tmpdir:
                vals = _make_values(pwr_a=",".join(["1a"] * bad_len))
                xml = self._write_xml(tmpdir, _render_xml(list(vals.items()), style="luna"))
                out = Path(tmpdir) / "bad_len.bin"
                rc, _, stderr = self._run_cli([str(xml), "-o", str(out)])
                self.assertEqual(rc, gen.EXIT_BAD_VECTOR)
                self.assertFalse(out.exists())
                self.assertIn(f"got {bad_len}", stderr)

        hole_vec = ",".join(["1a"] * 98 + [""] + ["1a"] * 97)
        with tempfile.TemporaryDirectory() as tmpdir:
            vals = _make_values(pwr_b=hole_vec)
            xml = self._write_xml(tmpdir, _render_xml(list(vals.items()), style="r15"))
            out = Path(tmpdir) / "hole.bin"
            rc, _, _ = self._run_cli([str(xml), "-o", str(out)])
            self.assertEqual(rc, gen.EXIT_BAD_VECTOR)
            self.assertFalse(out.exists())

    def test_duplicate_keys_and_truncated_or_bad_root_xml(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            # Duplicate allowed key must fail with EXIT_DUPLICATE_KEY without leaking value.
            entries = list(_make_values().items()) + [("HW_WLAN0_11N_XCAP", "4e")]
            dup_xml = self._write_xml(tmpdir, _render_xml(entries, style="luna"), "dup.xml")
            out = Path(tmpdir) / "dup.bin"
            rc, _, stderr = self._run_cli([str(dup_xml), "-o", str(out)])
            self.assertEqual(rc, gen.EXIT_DUPLICATE_KEY)
            self.assertFalse(out.exists())
            self.assertIn("duplicate key", stderr)
            self.assertNotIn("4e", stderr)

            # Truncated / malformed XML must fail with EXIT_MALFORMED_XML.
            trunc_xml = self._write_xml(tmpdir, '<Config Name="ROOT"><Dir Name="HW_MIB_TABLE">', "trunc.xml")
            rc, _, stderr = self._run_cli([str(trunc_xml), "-o", str(out)])
            self.assertEqual(rc, gen.EXIT_MALFORMED_XML)
            self.assertFalse(out.exists())
            self.assertIn("malformed XML", stderr)

            # Unsupported XML root must fail with EXIT_MALFORMED_XML.
            bad_root = self._write_xml(tmpdir, '<Config Name="OTHER"/>', "other.xml")
            rc, _, _ = self._run_cli([str(bad_root), "-o", str(out)])
            self.assertEqual(rc, gen.EXIT_MALFORMED_XML)
            self.assertFalse(out.exists())

    def test_absent_nonzero_and_no_usable_channel(self) -> None:
        # All-zero path B yields zero usable entries -> EXIT_NO_USABLE_CHANNEL.
        with tempfile.TemporaryDirectory() as tmpdir:
            vals = _make_values(pwr_b=",".join(["00"] * 196))
            xml = self._write_xml(tmpdir, _render_xml(list(vals.items()), style="luna"))
            out = Path(tmpdir) / "zero_b.bin"
            rc, _, stderr = self._run_cli([str(xml), "-o", str(out)])
            self.assertEqual(rc, gen.EXIT_NO_USABLE_CHANNEL)
            self.assertFalse(out.exists())
            self.assertIn("no usable entry", stderr)

        # Absent entry with non-zero value must fail.
        bad_a = [(gen.FLAG_READY, 0x20)] + [(gen.FLAG_ABSENT, 0)] * 195
        bad_a[10] = (gen.FLAG_ABSENT, 1)
        ok_b = [(gen.FLAG_READY, 0x20)] + [(gen.FLAG_ABSENT, 0)] * 195
        with self.assertRaises(gen.CalError) as ctx:
            gen.pack_cal_record(xcap0=10, xcap1=20, ther=30, path_a=bad_a, path_b=ok_b)
        self.assertEqual(ctx.exception.exit_code, gen.EXIT_BAD_VECTOR)

        # PRESENT-only entries do not count as usable.
        pres_only = [(gen.FLAG_PRESENT, 0x15)] * 196
        with self.assertRaises(gen.CalError) as ctx2:
            gen.pack_cal_record(xcap0=10, xcap1=20, ther=30, path_a=pres_only, path_b=ok_b)
        self.assertEqual(ctx2.exception.exit_code, gen.EXIT_NO_USABLE_CHANNEL)

    def test_missing_key_and_ther_sentinel_warning(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            vals = _make_values()
            del vals["HW_WLAN0_11N_THER"]
            xml = self._write_xml(tmpdir, _render_xml(list(vals.items()), style="luna"))
            out = Path(tmpdir) / "miss.bin"
            rc, _, _ = self._run_cli([str(xml), "-o", str(out)])
            self.assertEqual(rc, gen.EXIT_MISSING_KEY)
            self.assertFalse(out.exists())

            vals_zero_ther = _make_values(ther="00")
            xml_w = self._write_xml(tmpdir, _render_xml(list(vals_zero_ther.items()), style="luna"), "w.xml")
            out_w = Path(tmpdir) / "w.bin"
            rc, _, stderr = self._run_cli([str(xml_w), "-o", str(out_w)])
            self.assertEqual(rc, gen.EXIT_OK)
            self.assertIn("sentinel", stderr)

    def test_cross_validate_against_c_proto_parser_with_sanitizers(self) -> None:
        gcc = shutil.which("gcc")
        self.assertIsNotNone(gcc, "gcc is required for C parser cross-validation")
        self.assertTrue(PROTO_C.is_file(), f"missing {PROTO_C}")

        vals = _make_values(
            xcap="4e",
            xcap2="7f",
            ther="32",
            pwr_a=",".join([f"{(i % 0x70) + 1:02x}" if i < 142 else "00" for i in range(196)]),
            pwr_b=",".join([f"{(i % 0x60) + 1:02x}" if i >= 54 else "00" for i in range(196)]),
        )
        with tempfile.TemporaryDirectory() as tmpdir:
            tmp = Path(tmpdir)
            xml_path = tmp / "synth.xml"
            cal_path = tmp / "cal.bin"
            harness_c = tmp / "harness.c"
            harness_bin = tmp / "harness"

            xml_path.write_text(_render_xml(list(vals.items()), style="luna"), encoding="utf-8")
            rc, _, err = self._run_cli([str(xml_path), "-o", str(cal_path)])
            self.assertEqual((rc, err), (gen.EXIT_OK, ""))

            harness_c.write_text(C_HARNESS, encoding="utf-8")
            compile_cmd = [
                gcc,
                "-std=c11",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                f"-I{PROTO_SRC_DIR}",
                str(PROTO_C),
                str(harness_c),
                "-o",
                str(harness_bin),
            ]
            comp = subprocess.run(compile_cmd, capture_output=True, text=True, check=False)
            self.assertEqual(comp.returncode, 0, f"gcc failed:\n{comp.stderr}")

            run = subprocess.run(
                [str(harness_bin), str(cal_path), "78", "127", "50"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(run.returncode, 0, f"harness failed (rc={run.returncode}):\n{run.stderr}")
            self.assertIn("C_OK ready_a=142 ready_b=142", run.stdout)


if __name__ == "__main__":
    unittest.main()
