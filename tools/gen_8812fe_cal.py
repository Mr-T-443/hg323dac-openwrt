#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
"""Generate the 798-byte RTL8812FE/FR (F12C v1) unit-local calibration binary.

Accepts both Realtek HS XML root formats:
  - <Config Name="ROOT">         (Realtek Luna / HG323DAC style)
  - <Config_Information_File_HS> (D-Link R15 style)

Binary layout matches struct rtl8812fe_cal in
openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_proto.h:
  offset 0..3:     magic "F12C" (LE u32 0x43323146)
  offset 4:        version = 1 (u8)
  offset 5..6:     total length = 798 (LE u16)
  offset 7..8:     xcap[0], xcap[1] (two 7-bit trims, 0..127)
  offset 9:        ther (u8 thermal reference)
  offset 10..793:  ht40_1s[2][196] of { u8 flags; u8 value; }
  offset 794..797: IEEE CRC-32 over bytes 0..793 (LE u32)

Strictly stdlib-only. Never prints raw calibration arrays, scalar values,
MAC addresses, SSIDs, country strings, or credentials to stdout/stderr.
"""

from __future__ import annotations

import argparse
import os
import re
import stat
import struct
import sys
import tempfile
import xml.etree.ElementTree as ET
import zlib
from pathlib import Path
from typing import Mapping, Optional, Sequence, Tuple

CAL_MAGIC = b"F12C"
CAL_VERSION = 1
CAL_LEN = 798
HDR_FMT = "<4sBHBBB"
TAIL_FMT = "<I"

PATHS = 2
CHANNELS = 196
XCAP_MIN, XCAP_MAX = 0, 127
THER_MIN, THER_MAX = 0, 255
PWR_MIN, PWR_MAX = 0x00, 0x7F

FLAG_ABSENT = 0
FLAG_PRESENT = 1
FLAG_VALID = 2
FLAG_READY = FLAG_PRESENT | FLAG_VALID

SENSITIVE_SUBSTR = ("MAC", "ADDR", "SSID", "PSK", "KEY", "PASS", "LOID", "SECRET")
HEX_RE = re.compile(r"^[0-9a-fA-F]+$")
DEC_RE = re.compile(r"^[0-9]+$")

# Clear exit codes for CLI callers and automated tests.
EXIT_OK = 0
EXIT_USAGE = 2
EXIT_MALFORMED_XML = 3
EXIT_DUPLICATE_KEY = 4
EXIT_MISSING_KEY = 5
EXIT_BAD_SCALAR = 6
EXIT_BAD_XCAP = 7
EXIT_BAD_VECTOR = 8
EXIT_NO_USABLE_CHANNEL = 9
EXIT_IO = 10

PowerEntry = Tuple[int, int]


class CalError(ValueError):
    """Structured validation error carrying a deterministic CLI exit code."""

    def __init__(self, message: str, exit_code: int = EXIT_BAD_VECTOR) -> None:
        super().__init__(message)
        self.exit_code = exit_code


def is_allowed_key(name: str, prefix: str) -> bool:
    """Allow only non-sensitive keys under the target HW_WLAN<N>_ prefix."""
    upper = name.upper()
    return name.startswith(prefix) and not any(tok in upper for tok in SENSITIVE_SUBSTR)


def parse_xml_values(xml_path: Path, *, wlan_index: int = 0) -> Tuple[str, dict[str, str]]:
    """Parse non-sensitive HW_WLAN<N>_* <Value> entries from supported XML roots."""
    if wlan_index not in (0, 1):
        raise CalError("wlan_index must be 0 or 1", EXIT_USAGE)
    prefix = f"HW_WLAN{wlan_index}_"

    try:
        raw = xml_path.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise CalError(f"failed to read XML: {exc.strerror or 'I/O error'}", EXIT_MALFORMED_XML) from exc

    try:
        root = ET.fromstring(raw)
    except ET.ParseError as exc:
        line, col = exc.position
        raise CalError(f"malformed XML (line {line}, column {col})", EXIT_MALFORMED_XML) from exc

    if root.tag == "Config_Information_File_HS":
        root_kind = "Config_Information_File_HS"
    elif root.tag == "Config" and root.attrib.get("Name") == "ROOT":
        root_kind = 'Config[Name="ROOT"]'
    else:
        raise CalError(
            "unsupported XML root; expected <Config Name=\"ROOT\"> or <Config_Information_File_HS>",
            EXIT_MALFORMED_XML,
        )

    values: dict[str, str] = {}
    for elem in root.iter("Value"):
        name = elem.attrib.get("Name", "")
        if not is_allowed_key(name, prefix):
            continue
        if name in values:
            raise CalError(f"duplicate key: {name}", EXIT_DUPLICATE_KEY)
        values[name] = elem.attrib.get("Value", "")
    return root_kind, values


def _parse_scalar_token(raw: str, key: str, *, base: str, bad_code: int) -> int:
    token = raw.strip()
    if not token:
        raise CalError(f"{key}: empty scalar", bad_code)
    if base == "hex":
        if not HEX_RE.fullmatch(token) or len(token) > 2:
            raise CalError(f"{key}: invalid hex scalar format", bad_code)
        return int(token, 16)
    if base == "dec":
        if not DEC_RE.fullmatch(token):
            raise CalError(f"{key}: invalid decimal scalar format", bad_code)
        return int(token, 10)
    raise CalError("unsupported scalar base", EXIT_USAGE)


def parse_scalar(
    values: Mapping[str, str],
    key: str,
    *,
    base: str = "hex",
    lo: int,
    hi: int,
    bad_code: int,
    oob_code: int,
) -> int:
    """Parse and range-check a required scalar without leaking its raw value."""
    if key not in values:
        raise CalError(f"missing required key: {key}", EXIT_MISSING_KEY)
    val = _parse_scalar_token(values[key], key, base=base, bad_code=bad_code)
    if not (lo <= val <= hi):
        raise CalError(f"{key}: out of range [{lo}..{hi}]", oob_code)
    return val


def parse_hex_csv196(values: Mapping[str, str], key: str) -> list[int]:
    """Strictly parse a 196-element hex CSV without dropping empty holes."""
    if key not in values:
        raise CalError(f"missing required key: {key}", EXIT_MISSING_KEY)
    raw = values[key].strip()
    if not raw:
        raise CalError(f"{key}: empty vector", EXIT_BAD_VECTOR)
    parts = [tok.strip() for tok in raw.split(",")]
    if len(parts) != CHANNELS:
        raise CalError(f"{key}: expected {CHANNELS} entries, got {len(parts)}", EXIT_BAD_VECTOR)
    out: list[int] = []
    for idx, tok in enumerate(parts):
        if not HEX_RE.fullmatch(tok):
            raise CalError(f"{key}[{idx}]: invalid hex element", EXIT_BAD_VECTOR)
        val = int(tok, 16)
        if not (PWR_MIN <= val <= PWR_MAX):
            raise CalError(
                f"{key}[{idx}]: out of range [0x{PWR_MIN:02x}..0x{PWR_MAX:02x}]",
                EXIT_BAD_VECTOR,
            )
        out.append(val)
    return out


def encode_power_vector(raw_values: Sequence[int]) -> list[PowerEntry]:
    """Map 196 XML power bytes to (flags, value): 00 -> absent, nonzero -> READY."""
    if len(raw_values) != CHANNELS:
        raise CalError(f"expected {CHANNELS} entries, got {len(raw_values)}", EXIT_BAD_VECTOR)
    out: list[PowerEntry] = []
    for val in raw_values:
        if val == 0:
            out.append((FLAG_ABSENT, 0))
        elif PWR_MIN <= val <= PWR_MAX:
            out.append((FLAG_READY, val))
        else:
            raise CalError(f"power value out of range [0x{PWR_MIN:02x}..0x{PWR_MAX:02x}]", EXIT_BAD_VECTOR)
    return out


def validate_power_entries(label: str, entries: Sequence[PowerEntry]) -> int:
    """Validate 196 (flags, value) entries identically to rtl8812fe_proto.c."""
    if len(entries) != CHANNELS:
        raise CalError(f"{label}: expected {CHANNELS} entries, got {len(entries)}", EXIT_BAD_VECTOR)
    usable = 0
    for idx, (flags, value) in enumerate(entries):
        if not (0 <= value <= 0xFF):
            raise CalError(f"{label}[{idx}]: value byte out of range [0..255]", EXIT_BAD_VECTOR)
        if flags == FLAG_ABSENT:
            if value != 0:
                raise CalError(f"{label}[{idx}]: absent entry must have value 0", EXIT_BAD_VECTOR)
        elif flags == FLAG_PRESENT:
            pass
        elif flags == FLAG_READY:
            usable += 1
        else:
            raise CalError(f"{label}[{idx}]: invalid entry flags", EXIT_BAD_VECTOR)
    if usable == 0:
        raise CalError(f"{label}: no usable entry (flags={FLAG_READY})", EXIT_NO_USABLE_CHANNEL)
    return usable


def pack_cal_record(
    *,
    xcap0: int,
    xcap1: int,
    ther: int,
    path_a: Sequence[PowerEntry],
    path_b: Sequence[PowerEntry],
) -> tuple[bytes, int, int]:
    """Validate fields and pack the exact 798-byte F12C v1 wire record."""
    if not (XCAP_MIN <= xcap0 <= XCAP_MAX) or not (XCAP_MIN <= xcap1 <= XCAP_MAX):
        raise CalError(f"xcap out of range [{XCAP_MIN}..{XCAP_MAX}]", EXIT_BAD_XCAP)
    if not (THER_MIN <= ther <= THER_MAX):
        raise CalError(f"ther out of range [{THER_MIN}..{THER_MAX}]", EXIT_BAD_SCALAR)

    usable_a = validate_power_entries("path_a", path_a)
    usable_b = validate_power_entries("path_b", path_b)

    buf = bytearray()
    buf += struct.pack(HDR_FMT, CAL_MAGIC, CAL_VERSION, CAL_LEN, xcap0, xcap1, ther)
    for entries in (path_a, path_b):
        for flags, value in entries:
            buf.append(flags)
            buf.append(value)

    if len(buf) != CAL_LEN - 4:
        raise CalError(f"internal layout error: body size {len(buf)} != {CAL_LEN - 4}", EXIT_BAD_VECTOR)

    crc = zlib.crc32(buf) & 0xFFFFFFFF
    buf += struct.pack(TAIL_FMT, crc)
    if len(buf) != CAL_LEN:
        raise CalError(f"internal layout error: record size {len(buf)} != {CAL_LEN}", EXIT_BAD_VECTOR)
    return bytes(buf), usable_a, usable_b


def build_cal_blob(
    values: Mapping[str, str],
    *,
    wlan_index: int = 0,
    scalar_base: str = "hex",
    entries_a: Optional[Sequence[PowerEntry]] = None,
    entries_b: Optional[Sequence[PowerEntry]] = None,
) -> tuple[bytes, dict[str, int], list[str]]:
    """Validate XML keys and build the 798-byte F12C v1 calibration blob."""
    if wlan_index not in (0, 1):
        raise CalError("wlan_index must be 0 or 1", EXIT_USAGE)
    prefix = f"HW_WLAN{wlan_index}_"

    xcap0 = parse_scalar(
        values,
        prefix + "11N_XCAP",
        base=scalar_base,
        lo=XCAP_MIN,
        hi=XCAP_MAX,
        bad_code=EXIT_BAD_XCAP,
        oob_code=EXIT_BAD_XCAP,
    )
    xcap1 = parse_scalar(
        values,
        prefix + "11N_XCAP_2",
        base=scalar_base,
        lo=XCAP_MIN,
        hi=XCAP_MAX,
        bad_code=EXIT_BAD_XCAP,
        oob_code=EXIT_BAD_XCAP,
    )
    ther = parse_scalar(
        values,
        prefix + "11N_THER",
        base=scalar_base,
        lo=THER_MIN,
        hi=THER_MAX,
        bad_code=EXIT_BAD_SCALAR,
        oob_code=EXIT_BAD_SCALAR,
    )

    if entries_a is None:
        raw_a = parse_hex_csv196(values, prefix + "TX_POWER_5G_HT40_1S_A")
        entries_a = encode_power_vector(raw_a)
    if entries_b is None:
        raw_b = parse_hex_csv196(values, prefix + "TX_POWER_5G_HT40_1S_B")
        entries_b = encode_power_vector(raw_b)

    blob, usable_a, usable_b = pack_cal_record(
        xcap0=xcap0,
        xcap1=xcap1,
        ther=ther,
        path_a=entries_a,
        path_b=entries_b,
    )

    warnings: list[str] = []
    if ther in (0x00, 0xFF):
        warnings.append(f"{prefix}11N_THER is sentinel value (verify calibration)")
    stats = {"path_a_ready": usable_a, "path_b_ready": usable_b}
    return blob, stats, warnings


def write_private_file(out_path: Path, data: bytes) -> None:
    """Atomically write output with mode 0600."""
    try:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp_name = tempfile.mkstemp(prefix=".cal.", dir=out_path.parent)
    except OSError as exc:
        raise CalError(f"failed to create temp file: {exc.strerror or 'I/O error'}", EXIT_IO) from exc
    try:
        os.fchmod(fd, stat.S_IRUSR | stat.S_IWUSR)
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_name, out_path)
    except OSError as exc:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise CalError(f"failed to write output: {exc.strerror or 'I/O error'}", EXIT_IO) from exc


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Build the 798-byte RTL8812FE/FR (F12C v1) calibration binary from Realtek HS XML."
    )
    parser.add_argument("xml_path", type=Path, help="Input HS XML file")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output calibration binary path")
    parser.add_argument(
        "--wlan-index",
        type=int,
        default=0,
        choices=(0, 1),
        help="HW_WLAN<N>_* prefix (default: 0)",
    )
    parser.add_argument(
        "--scalar-base",
        choices=("hex", "dec"),
        default="hex",
        help="Radix for XCAP/XCAP_2/THER scalar fields (default: hex, matching Luna XML & validator)",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    args = build_arg_parser().parse_args(argv)
    if not args.xml_path.is_file():
        print("error: input XML file not found", file=sys.stderr)
        return EXIT_USAGE

    try:
        root_kind, values = parse_xml_values(args.xml_path, wlan_index=args.wlan_index)
        blob, stats, warnings = build_cal_blob(
            values,
            wlan_index=args.wlan_index,
            scalar_base=args.scalar_base,
        )
        write_private_file(args.output, blob)
    except CalError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return exc.exit_code

    for warn in warnings:
        print(f"warning: {warn}", file=sys.stderr)
    print(
        f"wrote {len(blob)} B F12C v{CAL_VERSION} cal from {root_kind} "
        f"(wlan={args.wlan_index} path_a_ready={stats['path_a_ready']} "
        f"path_b_ready={stats['path_b_ready']} mode=0600)"
    )
    return EXIT_OK


if __name__ == "__main__":
    raise SystemExit(main())
