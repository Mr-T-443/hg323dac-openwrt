#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read-only structural validator for user-staged rtl8812Ffw.bin images.

Matches the 64-byte HALMAC MIPS FW header, memory window bounds, and per-segment
XOR16 rules enforced by rtl8812fe_proto.c and rtl8812fe_hw.c.

Privacy rule: prints structural metadata and PASS/FAIL only; never prints or
dumps firmware header bytes, payload bytes, or corrupted checksum words.
"""

from __future__ import annotations

import argparse
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional, Tuple

FW_SIGNATURE = 0x8812
FW_HEADER_LEN = 64
FW_TRAILER_LEN = 8
FW_HAS_EMEM = 1 << 4

DMEM_BASE = 0x00200000
DMEM_MAX = 65536
IMEM_BASE = 0x00030000
IMEM_MAX = 65536
EMEM_BASE = 0x00100000
EMEM_MAX = 131072
MAX_FILE_BYTES = FW_HEADER_LEN + DMEM_MAX + IMEM_MAX + EMEM_MAX + (3 * FW_TRAILER_LEN)

OFF_SIG = 0
OFF_VERSION = 4
OFF_SUBVERSION = 6
OFF_SUBINDEX = 7
OFF_MONTH = 16
OFF_DAY = 17
OFF_HOUR = 18
OFF_MINUTE = 19
OFF_YEAR = 20
OFF_MEM_USAGE = 24
OFF_DMEM_ADDR = 32
OFF_DMEM_SIZE = 36
OFF_IMEM_SIZE = 48
OFF_EMEM_SIZE = 52
OFF_EMEM_ADDR = 56
OFF_IMEM_ADDR = 60

DEFAULT_PROTO_DIR = (
    Path(__file__).resolve().parent.parent
    / "openwrt-port"
    / "package"
    / "kernel"
    / "rtl8812fe"
    / "src"
)


@dataclass(frozen=True)
class SegmentCheck:
    name: str
    payload_bytes: int
    total_bytes: int
    dest_masked: int
    bit31_set: bool
    base: int
    limit: int
    size_ok: bool
    dest_even: bool
    in_window: bool
    xor16_ok: Optional[bool]
    errors: Tuple[str, ...]

    @property
    def ok(self) -> bool:
        return not self.errors


@dataclass(frozen=True)
class FwReport:
    ok: bool
    file_bytes: int
    expected_bytes: Optional[int]
    signature_ok: bool
    version: Optional[int]
    subversion: Optional[int]
    subindex: Optional[int]
    year: Optional[int]
    month: Optional[int]
    day: Optional[int]
    hour: Optional[int]
    minute: Optional[int]
    has_emem: Optional[bool]
    segments: Tuple[SegmentCheck, ...]
    errors: Tuple[str, ...]


def _u16_le(buf: bytes, off: int) -> int:
    return struct.unpack_from("<H", buf, off)[0]


def _u32_le(buf: bytes, off: int) -> int:
    return struct.unpack_from("<I", buf, off)[0]


def _xor16_zero(segment: bytes) -> bool:
    residue = 0
    for (word,) in struct.iter_unpack("<H", segment):
        residue ^= word
    return residue == 0


def _check_segment(
    name: str,
    raw_dest: int,
    payload_size: int,
    base: int,
    limit: int,
    seg_bytes: Optional[bytes],
    *,
    required: bool,
) -> SegmentCheck:
    errs: List[str] = []
    bit31_set = bool(raw_dest & 0x80000000)
    dest = raw_dest & 0x7FFFFFFF
    total_bytes = payload_size + FW_TRAILER_LEN

    if required and payload_size == 0:
        errs.append("size_zero")
    if payload_size > limit:
        errs.append("size_exceeds_max")
    if payload_size & 1:
        errs.append("size_odd")
    size_ok = not errs

    dest_even = (dest & 1) == 0
    if not dest_even:
        errs.append("dest_odd")

    in_window = dest >= base and total_bytes <= limit and (dest - base) <= (limit - total_bytes)
    if not in_window:
        errs.append("dest_out_of_window")

    xor_ok: Optional[bool] = None
    if seg_bytes is None:
        errs.append("missing_segment_bytes")
    elif len(seg_bytes) != total_bytes or (len(seg_bytes) & 1):
        errs.append("segment_len_mismatch")
    else:
        xor_ok = _xor16_zero(seg_bytes)
        if not xor_ok:
            errs.append("xor16_mismatch")

    return SegmentCheck(
        name=name,
        payload_bytes=payload_size,
        total_bytes=total_bytes,
        dest_masked=dest,
        bit31_set=bit31_set,
        base=base,
        limit=limit,
        size_ok=size_ok,
        dest_even=dest_even,
        in_window=in_window,
        xor16_ok=xor_ok,
        errors=tuple(errs),
    )


def verify_fw_bytes(image: bytes, *, actual_size: Optional[int] = None) -> FwReport:
    file_bytes = len(image) if actual_size is None else actual_size
    errors: List[str] = []

    if file_bytes > MAX_FILE_BYTES:
        return FwReport(
            ok=False,
            file_bytes=file_bytes,
            expected_bytes=None,
            signature_ok=False,
            version=None,
            subversion=None,
            subindex=None,
            year=None,
            month=None,
            day=None,
            hour=None,
            minute=None,
            has_emem=None,
            segments=(),
            errors=("file_exceeds_max_size",),
        )

    if len(image) < FW_HEADER_LEN:
        return FwReport(
            ok=False,
            file_bytes=file_bytes,
            expected_bytes=None,
            signature_ok=False,
            version=None,
            subversion=None,
            subindex=None,
            year=None,
            month=None,
            day=None,
            hour=None,
            minute=None,
            has_emem=None,
            segments=(),
            errors=("truncated_header",),
        )

    sig = _u16_le(image, OFF_SIG)
    sig_ok = sig == FW_SIGNATURE
    if not sig_ok:
        errors.append("bad_signature")

    version = _u16_le(image, OFF_VERSION)
    subversion = image[OFF_SUBVERSION]
    subindex = image[OFF_SUBINDEX]
    month = image[OFF_MONTH]
    day = image[OFF_DAY]
    hour = image[OFF_HOUR]
    minute = image[OFF_MINUTE]
    year = _u16_le(image, OFF_YEAR)
    has_emem = bool(image[OFF_MEM_USAGE] & FW_HAS_EMEM)

    dmem_sz = _u32_le(image, OFF_DMEM_SIZE)
    imem_sz = _u32_le(image, OFF_IMEM_SIZE)
    emem_sz = _u32_le(image, OFF_EMEM_SIZE)
    dmem_addr = _u32_le(image, OFF_DMEM_ADDR)
    imem_addr = _u32_le(image, OFF_IMEM_ADDR)
    emem_addr = _u32_le(image, OFF_EMEM_ADDR)

    if has_emem != (emem_sz != 0):
        errors.append("emem_flag_size_mismatch")

    expected_bytes = FW_HEADER_LEN + (dmem_sz + FW_TRAILER_LEN) + (imem_sz + FW_TRAILER_LEN)
    if emem_sz:
        expected_bytes += emem_sz + FW_TRAILER_LEN

    if file_bytes != expected_bytes:
        errors.append("file_length_mismatch")

    def slice_seg(offset: int, total: int) -> Optional[bytes]:
        if total < FW_TRAILER_LEN or offset < FW_HEADER_LEN or offset + total > len(image):
            return None
        return image[offset : offset + total]

    cursor = FW_HEADER_LEN
    dmem_total = dmem_sz + FW_TRAILER_LEN
    imem_total = imem_sz + FW_TRAILER_LEN
    emem_total = emem_sz + FW_TRAILER_LEN if emem_sz else 0

    seg_list: List[SegmentCheck] = [
        _check_segment(
            "DMEM",
            dmem_addr,
            dmem_sz,
            DMEM_BASE,
            DMEM_MAX,
            slice_seg(cursor, dmem_total) if dmem_sz <= DMEM_MAX else None,
            required=True,
        )
    ]
    cursor += dmem_total

    seg_list.append(
        _check_segment(
            "IMEM",
            imem_addr,
            imem_sz,
            IMEM_BASE,
            IMEM_MAX,
            slice_seg(cursor, imem_total) if imem_sz <= IMEM_MAX else None,
            required=True,
        )
    )
    cursor += imem_total

    if has_emem or emem_sz:
        seg_list.append(
            _check_segment(
                "EMEM",
                emem_addr,
                emem_sz,
                EMEM_BASE,
                EMEM_MAX,
                slice_seg(cursor, emem_total) if (emem_sz and emem_sz <= EMEM_MAX) else None,
                required=has_emem,
            )
        )

    all_ok = not errors and all(seg.ok for seg in seg_list)
    return FwReport(
        ok=all_ok,
        file_bytes=file_bytes,
        expected_bytes=expected_bytes,
        signature_ok=sig_ok,
        version=version,
        subversion=subversion,
        subindex=subindex,
        year=year,
        month=month,
        day=day,
        hour=hour,
        minute=minute,
        has_emem=has_emem,
        segments=tuple(seg_list),
        errors=tuple(errors),
    )


def verify_fw_file(path: Path) -> FwReport:
    size = path.stat().st_size
    if size > MAX_FILE_BYTES:
        return verify_fw_bytes(b"", actual_size=size)
    return verify_fw_bytes(path.read_bytes(), actual_size=size)


def format_report(report: FwReport) -> str:
    lines: List[str] = []
    verdict = "PASS" if report.ok else "FAIL"
    exp = "unknown" if report.expected_bytes is None else str(report.expected_bytes)
    lines.append(f"RTL8812F firmware check: {verdict} (file_bytes={report.file_bytes}, expected_bytes={exp})")
    lines.append(f"header: sig_ok={report.signature_ok} has_emem={report.has_emem}")
    if report.version is not None:
        lines.append(
            f"meta: version=0x{report.version:04x} sub={report.subversion}.{report.subindex} "
            f"build={report.year:04d}-{report.month:02d}-{report.day:02d} "
            f"{report.hour:02d}:{report.minute:02d}"
        )
    for seg in report.segments:
        xor_txt = "SKIP" if seg.xor16_ok is None else ("OK" if seg.xor16_ok else "FAIL")
        seg_errs = ",".join(seg.errors) if seg.errors else "none"
        lines.append(
            f"segment {seg.name}: {'PASS' if seg.ok else 'FAIL'} "
            f"payload={seg.payload_bytes} total={seg.total_bytes} "
            f"dest=0x{seg.dest_masked:08x} bit31={seg.bit31_set} "
            f"window=0x{seg.base:08x}+0x{seg.limit:x} "
            f"size_ok={seg.size_ok} even={seg.dest_even} in_window={seg.in_window} "
            f"xor16={xor_txt} errors={seg_errs}"
        )
    if report.errors:
        lines.append(f"errors: {','.join(report.errors)}")
    return "\n".join(lines)


_CROSS_CHECK_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include "rtl8812fe_proto.h"

#define MAX_IMG (64U + 65536U + 65536U + 131072U + 24U)

int main(int argc, char **argv)
{
	static u8 buf[MAX_IMG];
	struct rtl8812fe_fw_info info = { 0 };
	FILE *fp;
	size_t n;
	int extra;

	if (argc != 2)
		return 2;
	fp = fopen(argv[1], "rb");
	if (!fp)
		return 2;
	n = fread(buf, 1, sizeof(buf), fp);
	extra = fgetc(fp);
	fclose(fp);
	if (extra != EOF) {
		puts("cross_check_c: FAIL (file_exceeds_max_size)");
		return 1;
	}
	if (!rtl8812fe_fw_parse(buf, n, &info)) {
		puts("cross_check_c: FAIL");
		return 1;
	}
	printf("cross_check_c: PASS version=0x%04x sub=%u.%u dmem=%u imem=%u emem=%u\n",
	       info.version, info.subversion, info.subindex,
	       info.dmem, info.imem, info.emem);
	return 0;
}
"""


def run_cross_check_c(fw_path: Path, proto_dir: Path) -> Tuple[int, str]:
    gcc = shutil.which("gcc")
    if gcc is None:
        return 0, "cross_check_c: SKIP (gcc not found)"
    proto_c = proto_dir / "rtl8812fe_proto.c"
    proto_h = proto_dir / "rtl8812fe_proto.h"
    if not (proto_c.is_file() and proto_h.is_file()):
        return 2, "cross_check_c: ERROR (rtl8812fe_proto.{c,h} not found)"

    with tempfile.TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        harness = tmp / "check_fw.c"
        exe = tmp / "check_fw"
        harness.write_text(_CROSS_CHECK_C, encoding="utf-8")
        compile_res = subprocess.run(
            [
                gcc,
                "-std=c11",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{proto_dir}",
                str(harness),
                str(proto_c),
                "-o",
                str(exe),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        if compile_res.returncode != 0:
            return 2, "cross_check_c: ERROR (compile failed)"
        run_res = subprocess.run(
            [str(exe), str(fw_path)],
            capture_output=True,
            text=True,
            check=False,
        )
        line = run_res.stdout.strip() or "cross_check_c: FAIL"
        return (0 if run_res.returncode == 0 else 1), line


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Read-only structural validator for RTL8812F MIPS 3081 firmware."
    )
    parser.add_argument("fw_path", type=Path, help="Local path to rtl8812Ffw.bin")
    parser.add_argument(
        "--cross-check-c",
        action="store_true",
        help="Compile and run a temporary check against rtl8812fe_proto.c if gcc is present",
    )
    parser.add_argument(
        "--proto-dir",
        type=Path,
        default=DEFAULT_PROTO_DIR,
        help="Directory containing rtl8812fe_proto.{c,h} for --cross-check-c",
    )
    args = parser.parse_args(argv)

    if not args.fw_path.is_file():
        print("ERROR: firmware file not found", file=sys.stderr)
        return 2

    try:
        report = verify_fw_file(args.fw_path)
    except OSError:
        print("ERROR: failed to read firmware file", file=sys.stderr)
        return 2

    print(format_report(report))
    rc = 0 if report.ok else 1

    if args.cross_check_c:
        c_rc, c_msg = run_cross_check_c(args.fw_path, args.proto_dir)
        print(c_msg)
        if c_rc != 0:
            rc = 1 if rc == 0 and c_rc == 1 else max(rc, c_rc)
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
