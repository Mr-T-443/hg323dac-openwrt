#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic unit tests for tools/verify_rtl8812f_fw.py.

Uses exclusively synthetic in-memory/temp firmware fixtures; never reads,
embeds, or commits any real vendor firmware bytes.
"""

from __future__ import annotations

import contextlib
import io
import shutil
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_rtl8812f_fw as vf  # noqa: E402


def _make_segment(payload: bytes) -> bytes:
    assert (len(payload) & 1) == 0
    xor_val = 0
    for (word,) in struct.iter_unpack("<H", payload):
        xor_val ^= word
    trailer = b"\x00\x00\x00\x00\x00\x00" + struct.pack("<H", xor_val)
    return payload + trailer


def _pattern(length: int, seed_word: int) -> bytes:
    words = [((seed_word + i * 0x0103) & 0xFFFF) for i in range(length // 2)]
    return struct.pack(f"<{len(words)}H", *words)


def _build_synthetic_fw(
    *,
    sig: int = vf.FW_SIGNATURE,
    version: int = 0x0403,
    subversion: int = 0,
    subindex: int = 2,
    year: int = 2026,
    month: int = 12,
    day: int = 25,
    hour: int = 4,
    minute: int = 30,
    dmem_len: int = 16,
    imem_len: int = 24,
    emem_len: int = 32,
    mem_usage: int | None = None,
    dmem_dest: int = vf.DMEM_BASE | 0x80000000,
    imem_dest: int = vf.IMEM_BASE | 0x80000000,
    emem_dest: int = vf.EMEM_BASE | 0x80000000,
    dmem_bytes: bytes | None = None,
    imem_bytes: bytes | None = None,
    emem_bytes: bytes | None = None,
) -> bytes:
    hdr = bytearray(vf.FW_HEADER_LEN)
    struct.pack_into("<H", hdr, vf.OFF_SIG, sig)
    struct.pack_into("<H", hdr, vf.OFF_VERSION, version)
    hdr[vf.OFF_SUBVERSION] = subversion
    hdr[vf.OFF_SUBINDEX] = subindex
    hdr[vf.OFF_MONTH] = month
    hdr[vf.OFF_DAY] = day
    hdr[vf.OFF_HOUR] = hour
    hdr[vf.OFF_MINUTE] = minute
    struct.pack_into("<H", hdr, vf.OFF_YEAR, year)
    if mem_usage is None:
        mem_usage = vf.FW_HAS_EMEM if emem_len > 0 else 0
    hdr[vf.OFF_MEM_USAGE] = mem_usage
    struct.pack_into("<I", hdr, vf.OFF_DMEM_ADDR, dmem_dest)
    struct.pack_into("<I", hdr, vf.OFF_DMEM_SIZE, dmem_len)
    struct.pack_into("<I", hdr, vf.OFF_IMEM_SIZE, imem_len)
    struct.pack_into("<I", hdr, vf.OFF_EMEM_SIZE, emem_len)
    struct.pack_into("<I", hdr, vf.OFF_EMEM_ADDR, emem_dest)
    struct.pack_into("<I", hdr, vf.OFF_IMEM_ADDR, imem_dest)

    d_seg = _make_segment(dmem_bytes if dmem_bytes is not None else _pattern(dmem_len, 0x1357))
    i_seg = _make_segment(imem_bytes if imem_bytes is not None else _pattern(imem_len, 0x2468))
    out = bytes(hdr) + d_seg + i_seg
    if emem_len > 0:
        out += _make_segment(emem_bytes if emem_bytes is not None else _pattern(emem_len, 0x3579))
    return out


class TestVerifyRtl8812fFw(unittest.TestCase):
    def _run_cli(self, args: list[str]) -> tuple[int, str, str]:
        out = io.StringIO()
        err = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = vf.main(args)
        return rc, out.getvalue(), err.getvalue()

    def test_valid_with_and_without_emem(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            fw_with = Path(tmpdir) / "with_emem.bin"
            fw_without = Path(tmpdir) / "no_emem.bin"
            fw_with.write_bytes(_build_synthetic_fw(emem_len=32))
            fw_without.write_bytes(_build_synthetic_fw(emem_len=0, month=0))

            rc1, out1, err1 = self._run_cli([str(fw_with)])
            rc2, out2, err2 = self._run_cli([str(fw_without)])

        self.assertEqual((rc1, err1), (0, ""))
        self.assertIn("PASS", out1)
        self.assertIn("has_emem=True", out1)
        self.assertIn("version=0x0403 sub=0.2 build=2026-12-25 04:30", out1)
        self.assertIn("segment EMEM: PASS", out1)

        self.assertEqual((rc2, err2), (0, ""))
        self.assertIn("PASS", out2)
        self.assertIn("has_emem=False", out2)
        self.assertIn("build=2026-00-25 04:30", out2)
        self.assertNotIn("segment EMEM:", out2)

    def test_bad_signature_rejected(self) -> None:
        rep = vf.verify_fw_bytes(_build_synthetic_fw(sig=0x8822))
        self.assertFalse(rep.ok)
        self.assertFalse(rep.signature_ok)
        self.assertIn("bad_signature", rep.errors)

    def test_odd_destination_addresses_rejected(self) -> None:
        for field, dest in (
            ("dmem_dest", vf.DMEM_BASE + 1),
            ("imem_dest", vf.IMEM_BASE + 3),
            ("emem_dest", vf.EMEM_BASE + 5),
        ):
            rep = vf.verify_fw_bytes(_build_synthetic_fw(**{field: dest | 0x80000000}))
            self.assertFalse(rep.ok, field)
            self.assertTrue(any("dest_odd" in s.errors for s in rep.segments), field)

    def test_out_of_window_destination_and_limit_overflow_rejected(self) -> None:
        cases = (
            ("dmem_dest", vf.DMEM_BASE - 2),
            ("dmem_dest", vf.DMEM_BASE + vf.DMEM_MAX - 16),
            ("imem_dest", vf.IMEM_BASE + vf.IMEM_MAX - 24),
            ("emem_dest", vf.EMEM_BASE + vf.EMEM_MAX - 32),
            ("emem_dest", 0xFFFFFFFE),
        )
        for field, dest in cases:
            rep = vf.verify_fw_bytes(_build_synthetic_fw(**{field: dest}))
            self.assertFalse(rep.ok, f"{field}=0x{dest:x}")
            self.assertTrue(any("dest_out_of_window" in s.errors for s in rep.segments))

        # Payload == 65536 passes size<=max, fails window because payload+8 > 65536.
        max_plus_trailer = _build_synthetic_fw(
            dmem_len=65536,
            imem_len=8,
            emem_len=0,
            dmem_bytes=_pattern(65536, 0x0101),
        )
        rep = vf.verify_fw_bytes(max_plus_trailer)
        self.assertFalse(rep.ok)
        self.assertIn("dest_out_of_window", rep.segments[0].errors)

    def test_xor16_corruption_rejected_per_segment(self) -> None:
        base = bytearray(_build_synthetic_fw(dmem_len=16, imem_len=24, emem_len=32))
        offsets = (
            ("DMEM", 64 + 4),
            ("IMEM", 64 + 24 + 6),
            ("EMEM", 64 + 24 + 32 + 8),
        )
        for seg_name, off in offsets:
            corrupted = bytearray(base)
            corrupted[off] ^= 0x0080
            rep = vf.verify_fw_bytes(bytes(corrupted))
            self.assertFalse(rep.ok, seg_name)
            matched = [s for s in rep.segments if s.name == seg_name]
            self.assertEqual(len(matched), 1)
            self.assertFalse(matched[0].ok)
            self.assertIn("xor16_mismatch", matched[0].errors)

    def test_truncated_and_oversized_files_rejected(self) -> None:
        valid = _build_synthetic_fw(emem_len=16)
        self.assertFalse(vf.verify_fw_bytes(valid[:32]).ok)
        self.assertIn("truncated_header", vf.verify_fw_bytes(valid[:32]).errors)
        self.assertFalse(vf.verify_fw_bytes(valid[:-1]).ok)
        self.assertIn("file_length_mismatch", vf.verify_fw_bytes(valid[:-1]).errors)
        self.assertFalse(vf.verify_fw_bytes(valid + b"\x00").ok)
        self.assertIn("file_length_mismatch", vf.verify_fw_bytes(valid + b"\x00").errors)

        over = vf.verify_fw_bytes(b"", actual_size=vf.MAX_FILE_BYTES + 1)
        self.assertFalse(over.ok)
        self.assertIn("file_exceeds_max_size", over.errors)

        # EMEM flag mismatch must fail.
        mismatch = _build_synthetic_fw(emem_len=0, mem_usage=vf.FW_HAS_EMEM)
        self.assertFalse(vf.verify_fw_bytes(mismatch).ok)
        self.assertIn("emem_flag_size_mismatch", vf.verify_fw_bytes(mismatch).errors)

    def test_zero_payload_leak_on_pass_and_fail(self) -> None:
        sentinel_d = b"\xde\xad\xbe\xef\xca\xfe\xba\xbe\x13\x37\x73\x31\x42\x24\x99\x66"
        sentinel_i = b"\xfe\xed\xfa\xce\x51\x15\x88\x44\xaa\x55\x77\x33\x11\x22\x66\x99"
        sentinel_e = b"\x12\x34\x56\x78\x9a\xbc\xde\xf0\x0f\xed\xcb\xa9\x87\x65\x43\x21"
        fw_ok = _build_synthetic_fw(
            dmem_len=16,
            imem_len=16,
            emem_len=16,
            dmem_bytes=sentinel_d,
            imem_bytes=sentinel_i,
            emem_bytes=sentinel_e,
        )
        fw_bad = bytearray(fw_ok)
        fw_bad[64] ^= 0x01

        forbidden = (
            "deadbeef",
            "cafebabe",
            "feedface",
            "12345678",
            "9abcdef0",
            "13377331",
            "de ad",
            "fe ed",
            "0xdead",
            "0xfeed",
            "0x1234",
            "0xbeef",
            "0xface",
            "0xcafe",
            "0xbabe",
        )
        with tempfile.TemporaryDirectory() as tmpdir:
            p_ok = Path(tmpdir) / "ok.bin"
            p_bad = Path(tmpdir) / "bad.bin"
            p_ok.write_bytes(fw_ok)
            p_bad.write_bytes(bytes(fw_bad))
            rc_ok, out_ok, err_ok = self._run_cli([str(p_ok)])
            rc_bad, out_bad, err_bad = self._run_cli([str(p_bad)])

        self.assertEqual((rc_ok, err_ok), (0, ""))
        self.assertEqual((rc_bad, err_bad), (1, ""))
        combined = (out_ok + err_ok + out_bad + err_bad).lower()
        for needle in forbidden:
            self.assertNotIn(needle, combined, f"leaked {needle!r}")
        self.assertIn("xor16=FAIL", out_bad)

    def test_cross_check_c_flag(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            p_ok = Path(tmpdir) / "ok.bin"
            p_bad = Path(tmpdir) / "bad.bin"
            good = _build_synthetic_fw(emem_len=32)
            bad = bytearray(good)
            bad[64] ^= 0x40
            p_ok.write_bytes(good)
            p_bad.write_bytes(bytes(bad))

            if shutil.which("gcc") is not None:
                rc_ok, out_ok, err_ok = self._run_cli([str(p_ok), "--cross-check-c"])
                rc_bad, out_bad, err_bad = self._run_cli([str(p_bad), "--cross-check-c"])
                self.assertEqual((rc_ok, err_ok), (0, ""))
                self.assertIn("cross_check_c: PASS", out_ok)
                self.assertEqual((rc_bad, err_bad), (1, ""))
                self.assertIn("cross_check_c: FAIL", out_bad)

            # Verify graceful skip when gcc is absent.
            with mock.patch.object(vf.shutil, "which", return_value=None):
                rc_skip, out_skip, _ = self._run_cli([str(p_ok), "--cross-check-c"])
            self.assertEqual(rc_skip, 0)
            self.assertIn("cross_check_c: SKIP", out_skip)

    def test_missing_file_returns_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            rc, out, err = self._run_cli([str(Path(tmpdir) / "missing.bin")])
        self.assertEqual(rc, 2)
        self.assertEqual(out, "")
        self.assertIn("ERROR:", err)


if __name__ == "__main__":
    unittest.main()
