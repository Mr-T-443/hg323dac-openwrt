#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
"""Generate the 124-byte RTL8192FE/FR (R15C v1) calibration blob from Realtek HS XML.

Accepts both Realtek XML root formats:
  - <Config_Information_File_HS> (D-Link R15 style)
  - <Config Name="ROOT">         (Realtek Luna / HG323DAC style)

Binary layout matches struct rtl92fe_cal_blob in the GPL-2.0-only rtl8192fe driver
credited to tinyredphoenix/DLink-R15-OpenWRT (commit a504b2f7ca1e).

Strictly stdlib-only. Contains no device-specific calibration bytes or defaults
beyond format constants and CLI flags.
"""

from __future__ import annotations

import argparse
import os
import stat
import struct
import sys
import tempfile
import xml.etree.ElementTree as ET
import zlib
from pathlib import Path
from typing import Mapping

CAL_MAGIC = b"R15C"
CAL_VERSION = 1
CAL_LEN = 124
HDR_FMT = "<4sHHHHBBBBBBBB"
TAIL_FMT = "<HI"
CH_COUNT = 14

THER_MIN, THER_MAX = 7, 50
XCAP_MIN, XCAP_MAX = 1, 62  # fw.c enforces 1 <= xcap < 0x3f
PWR_MAX = 0x3F
DIFF_MAX = 0xFF  # packed pair of 4-bit signed nibbles (low=path A, high=path B)
RFE_MIN, RFE_MAX = 0, 65535


class CalError(ValueError):
    """Raised when an HS XML file or CLI parameter fails validation."""


def parse_xml_values(xml_path: Path) -> tuple[str, dict[str, str]]:
    """Parse <Value Name=... Value=...> entries from supported HS XML roots."""
    try:
        tree = ET.parse(xml_path)
    except (OSError, ET.ParseError) as exc:
        raise CalError(f"failed to parse XML {xml_path}: {exc}") from exc

    root = tree.getroot()
    if root.tag == "Config_Information_File_HS":
        root_kind = "Config_Information_File_HS"
    elif root.tag == "Config" and root.attrib.get("Name") == "ROOT":
        root_kind = 'Config[Name="ROOT"]'
    else:
        raise CalError(
            f"unsupported XML root <{root.tag} Name={root.attrib.get('Name')!r}>; "
            'expected <Config_Information_File_HS> or <Config Name="ROOT">'
        )

    values: dict[str, str] = {}
    for elem in root.iter("Value"):
        name = elem.attrib.get("Name")
        val = elem.attrib.get("Value")
        if name is not None and val is not None:
            values[name.strip()] = val.strip()
    return root_kind, values


def parse_scalar(values: Mapping[str, str], key: str, *, required: bool = True, default: int = 0) -> int:
    """Parse a scalar integer (decimal, or 0x-prefixed hex) from XML values."""
    raw = values.get(key)
    if raw is None or raw == "":
        if required:
            raise CalError(f"missing required key {key}")
        return default
    try:
        if raw.lower().startswith("0x"):
            return int(raw, 16)
        return int(raw, 10)
    except ValueError as exc:
        raise CalError(f"invalid integer for {key}: {raw!r}") from exc


def parse_hex_csv14(values: Mapping[str, str], key: str, max_val: int) -> bytes:
    """Parse a 14-element comma-separated list of hexadecimal byte values."""
    raw = values.get(key)
    if raw is None or raw == "":
        raise CalError(f"missing required key {key}")
    parts = [tok.strip() for tok in raw.split(",") if tok.strip() != ""]
    if len(parts) != CH_COUNT:
        raise CalError(f"{key}: expected {CH_COUNT} values, got {len(parts)}")
    out = bytearray()
    for idx, tok in enumerate(parts):
        try:
            val = int(tok, 16)
        except ValueError as exc:
            raise CalError(f"{key}[{idx}]: invalid hex byte {tok!r}") from exc
        if not (0 <= val <= max_val):
            raise CalError(f"{key}[{idx}]: value 0x{val:x} out of range [0x00..0x{max_val:02x}]")
        out.append(val)
    return bytes(out)


def check_range(name: str, val: int, lo: int, hi: int) -> None:
    if not (lo <= val <= hi):
        raise CalError(f"{name}={val} out of range [{lo}..{hi}]")


def build_cal_blob(
    values: Mapping[str, str],
    *,
    wlan_index: int = 1,
    rfe_type: int = 3,
    tx2path: int = 1,
    regd_etsi: int = 1,
    kfree_en: int = 0,
) -> tuple[bytes, list[str]]:
    """Validate XML fields and build the 124-byte R15C v1 CRC32-LE calibration blob."""
    check_range("wlan_index", wlan_index, 0, 1)
    check_range("rfe_type", rfe_type, RFE_MIN, RFE_MAX)
    check_range("tx2path", tx2path, 0, 1)
    check_range("regd_etsi", regd_etsi, 0, 1)
    check_range("kfree_en", kfree_en, 0, 255)

    prefix = f"HW_WLAN{wlan_index}_"
    ther = parse_scalar(values, prefix + "11N_THER", required=True)
    xcap = parse_scalar(values, prefix + "11N_XCAP", required=True)
    pa_type = parse_scalar(values, prefix + "11N_PA_TYPE", required=False, default=0)
    tssi_en = parse_scalar(values, prefix + "11N_TSSI1", required=False, default=0)

    check_range(prefix + "11N_THER", ther, THER_MIN, THER_MAX)
    check_range(prefix + "11N_XCAP", xcap, XCAP_MIN, XCAP_MAX)
    check_range(prefix + "11N_PA_TYPE", pa_type, 0, 255)
    check_range(prefix + "11N_TSSI1", tssi_en, 0, 255)

    cck_a = parse_hex_csv14(values, prefix + "TX_POWER_CCK_A", PWR_MAX)
    cck_b = parse_hex_csv14(values, prefix + "TX_POWER_CCK_B", PWR_MAX)
    ht40_1s_a = parse_hex_csv14(values, prefix + "TX_POWER_HT40_1S_A", PWR_MAX)
    ht40_1s_b = parse_hex_csv14(values, prefix + "TX_POWER_HT40_1S_B", PWR_MAX)
    diff_ht40_2s = parse_hex_csv14(values, prefix + "TX_POWER_DIFF_HT40_2S", DIFF_MAX)
    diff_ht20 = parse_hex_csv14(values, prefix + "TX_POWER_DIFF_HT20", DIFF_MAX)
    diff_ofdm = parse_hex_csv14(values, prefix + "TX_POWER_DIFF_OFDM", DIFF_MAX)

    header = struct.pack(
        HDR_FMT,
        CAL_MAGIC,
        CAL_VERSION,
        rfe_type,
        0,  # flags
        CAL_LEN,
        ther,
        xcap,
        kfree_en,
        pa_type,
        tssi_en,
        tx2path,
        regd_etsi,
        0,  # rsvd
    )
    body = header + cck_a + cck_b + ht40_1s_a + ht40_1s_b + diff_ht40_2s + diff_ht20 + diff_ofdm
    if len(body) != CAL_LEN - 6:
        raise CalError(f"internal layout error: body length {len(body)} != {CAL_LEN - 6}")
    body += struct.pack("<H", 0)  # rsvd2
    crc = zlib.crc32(body) & 0xFFFFFFFF
    blob = body + struct.pack("<I", crc)
    if len(blob) != CAL_LEN:
        raise CalError(f"internal layout error: blob length {len(blob)} != {CAL_LEN}")

    warnings: list[str] = []
    if rfe_type != 3:
        warnings.append(f"rfe_type={rfe_type} will be rejected by current rtl8192fe fw.c (requires 3)")
    if tx2path != 1:
        warnings.append(f"tx2path={tx2path} will be rejected by current rtl8192fe fw.c (requires 1)")
    if regd_etsi != 1:
        warnings.append(f"regd_etsi={regd_etsi} will be rejected by current rtl8192fe fw.c (requires 1)")
    if kfree_en or pa_type or tssi_en:
        warnings.append("non-zero KFREE/PA/TSSI metadata is preserved in v1 but not programmed by fw.c")
    return blob, warnings


def write_private_file(out_path: Path, data: bytes) -> None:
    """Atomically write output with mode 0600."""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".cal.", dir=out_path.parent)
    try:
        os.fchmod(fd, stat.S_IRUSR | stat.S_IWUSR)
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_name, out_path)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Build the 124-byte RTL8192FE/FR (R15C v1) calibration blob from Realtek HS XML."
    )
    parser.add_argument("xml_path", type=Path, help="Input HS XML file")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output calibration binary path")
    parser.add_argument("--wlan-index", type=int, default=1, choices=(0, 1), help="HW_WLAN<N>_* prefix (default: 1)")
    parser.add_argument("--rfe-type", type=int, default=3, help="RFE front-end type [0..65535] (default: 3)")
    parser.add_argument("--tx2path", type=int, default=1, choices=(0, 1), help="Dual-path TX flag (default: 1)")
    parser.add_argument("--regd-etsi", type=int, default=1, choices=(0, 1), help="ETSI/IN regdomain flag (default: 1)")
    parser.add_argument("--kfree-en", type=int, default=0, help="KFREE enable byte [0..255] (default: 0)")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_arg_parser().parse_args(argv)
    try:
        root_kind, values = parse_xml_values(args.xml_path)
        blob, warnings = build_cal_blob(
            values,
            wlan_index=args.wlan_index,
            rfe_type=args.rfe_type,
            tx2path=args.tx2path,
            regd_etsi=args.regd_etsi,
            kfree_en=args.kfree_en,
        )
        write_private_file(args.output, blob)
    except (CalError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    for warn in warnings:
        print(f"warning: {warn}", file=sys.stderr)
    print(
        f"wrote {len(blob)} B R15C v{CAL_VERSION} blob from {root_kind} "
        f"(wlan={args.wlan_index} rfe={args.rfe_type} tx2path={args.tx2path} regd_etsi={args.regd_etsi})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
