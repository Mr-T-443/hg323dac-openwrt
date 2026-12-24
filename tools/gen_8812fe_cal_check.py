#!/usr/bin/env python3
"""Read-only schema validator for RTL8812FE (5 GHz) HW_WLAN0_* keys in Luna XML.

Reports key presence, CSV/field lengths, nonzero counts, and numeric bounds only.
Never prints raw calibration arrays, scalar hex values, MAC addresses, SSIDs,
country strings, or credentials.
"""

import argparse
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Dict, List, Optional, Tuple

EXPECTED_5G_PWR_196 = (
    "HW_WLAN0_TX_POWER_5G_HT40_1S_A",
    "HW_WLAN0_TX_POWER_5G_HT40_1S_B",
    "HW_WLAN0_TX_POWER_5G_HT40_1S_C",
    "HW_WLAN0_TX_POWER_5G_HT40_1S_D",
)

EXPECTED_5G_TSSI_196 = (
    "HW_WLAN0_TX_POWER_TSSI_5G_HT40_1S_A",
    "HW_WLAN0_TX_POWER_TSSI_5G_HT40_1S_B",
    "HW_WLAN0_TX_POWER_TSSI_5G_HT40_1S_C",
    "HW_WLAN0_TX_POWER_TSSI_5G_HT40_1S_D",
)

_DIFF_5G_PREFIXES = (
    "20BW1S_OFDM1T",
    "40BW2S_20BW2S",
    "40BW3S_20BW3S",
    "40BW4S_20BW4S",
    "RSVD_OFDM4T",
    "80BW1S_160BW1S",
    "80BW2S_160BW2S",
    "80BW3S_160BW3S",
    "80BW4S_160BW4S",
)

EXPECTED_5G_DIFF_14 = tuple(
    f"HW_WLAN0_TX_POWER_DIFF_5G_{pfx}_{path}"
    for pfx in _DIFF_5G_PREFIXES
    for path in ("A", "B", "C", "D")
)

EXPECTED_LEGACY_2G_14 = (
    "HW_WLAN0_TX_POWER_CCK_A",
    "HW_WLAN0_TX_POWER_CCK_B",
    "HW_WLAN0_TX_POWER_CCK_C",
    "HW_WLAN0_TX_POWER_CCK_D",
    "HW_WLAN0_TX_POWER_HT40_1S_A",
    "HW_WLAN0_TX_POWER_HT40_1S_B",
    "HW_WLAN0_TX_POWER_HT40_1S_C",
    "HW_WLAN0_TX_POWER_HT40_1S_D",
    "HW_WLAN0_TX_POWER_DIFF_OFDM",
    "HW_WLAN0_TX_POWER_DIFF_HT20",
    "HW_WLAN0_TX_POWER_DIFF_HT40_2S",
)

# (key_name, max_hex_digits, lo_bound, hi_bound, warn_if_zero)
EXPECTED_SCALARS: Tuple[Tuple[str, int, int, int, bool], ...] = (
    ("HW_WLAN0_11N_THER", 2, 0x00, 0xFF, True),
    ("HW_WLAN0_11N_THER_2", 2, 0x00, 0xFF, True),
    ("HW_WLAN0_11N_XCAP", 2, 0x00, 0x7F, True),
    ("HW_WLAN0_11N_XCAP_2", 2, 0x00, 0x7F, False),
    ("HW_WLAN0_11N_PA_TYPE", 2, 0x00, 0x0F, False),
    ("HW_WLAN0_11N_TSSI1", 2, 0x00, 0xFF, False),
    ("HW_WLAN0_11N_TSSI2", 2, 0x00, 0xFF, False),
    ("HW_WLAN0_11N_TRSWITCH", 2, 0x00, 0x0F, False),
    ("HW_WLAN0_11N_TRSWPAPE_C9", 2, 0x00, 0x0F, False),
    ("HW_WLAN0_11N_TRSWPAPE_CC", 2, 0x00, 0x0F, False),
    ("HW_WLAN0_11N_TARGET_PWR", 2, 0x00, 0xFF, False),
    ("HW_WLAN0_REG_DOMAIN", 2, 0x00, 0xFF, False),
    ("HW_WLAN0_COUNTRYCODE", 2, 0x00, 0xFF, False),
)

COUNTRYSTR_KEY = "HW_WLAN0_COUNTRYSTR"
SENSITIVE_SUBSTR = ("MAC", "ADDR", "SSID", "PSK", "KEY", "PASS", "LOID", "SECRET")
HEX_RE = re.compile(r"^[0-9a-fA-F]+$")


def is_allowed_key(name: str) -> bool:
    upper = name.upper()
    return name.startswith("HW_WLAN0_") and not any(tok in upper for tok in SENSITIVE_SUBSTR)


def load_hw_wlan0_keys(path: Path) -> Dict[str, str]:
    raw = path.read_text(encoding="utf-8", errors="replace")
    try:
        root = ET.fromstring(raw)
    except ET.ParseError as exc:
        raise ValueError("malformed XML") from exc

    is_r15_root = root.tag == "Config_Information_File_HS"
    is_luna_root = root.tag == "Config" and root.attrib.get("Name") == "ROOT"
    if not (is_r15_root or is_luna_root):
        raise ValueError("unsupported XML root")

    keys: Dict[str, str] = {}
    for elem in root.iter("Value"):
        name = elem.attrib.get("Name", "")
        if not is_allowed_key(name):
            continue
        if name in keys:
            raise ValueError(f"duplicate key: {name}")
        keys[name] = elem.attrib.get("Value", "")
    return keys


def parse_hex_csv(val: str) -> Tuple[Optional[List[int]], Optional[str]]:
    if not val.strip():
        return None, "empty"
    parts = [tok.strip() for tok in val.split(",")]
    nums: List[int] = []
    for tok in parts:
        if not HEX_RE.fullmatch(tok):
            return None, "non-hex-element"
        nums.append(int(tok, 16))
    return nums, None


def check_csv_key(
    keys: Dict[str, str],
    name: str,
    expected_len: int,
    lo: int,
    hi: int,
    require_nonzero: bool,
) -> Tuple[str, str]:
    if name not in keys:
        return "MISSING", f"{name}: absent"
    nums, err = parse_hex_csv(keys[name])
    if err is not None or nums is None:
        return "FAIL", f"{name}: invalid ({err})"
    if len(nums) != expected_len:
        return "FAIL", f"{name}: len={len(nums)} (expected {expected_len})"
    mn, mx = min(nums), max(nums)
    nz = sum(1 for v in nums if v != 0)
    if mn < lo or mx > hi:
        return "FAIL", f"{name}: len={len(nums)} nz={nz} range=0x{mn:02x}..0x{mx:02x} out_of_bounds(0x{lo:02x}..0x{hi:02x})"
    if require_nonzero and nz == 0:
        return "WARN", f"{name}: len={len(nums)} nz=0 (all-zero on active path)"
    return "OK", f"{name}: len={len(nums)} nz={nz} range=0x{mn:02x}..0x{mx:02x}"


def check_scalar_key(
    keys: Dict[str, str],
    name: str,
    max_hex_len: int,
    lo: int,
    hi: int,
    warn_if_zero: bool,
) -> Tuple[str, str]:
    if name not in keys:
        return "MISSING", f"{name}: absent"
    val = keys[name].strip()
    if not HEX_RE.fullmatch(val) or len(val) > max_hex_len:
        return "FAIL", f"{name}: bad_format(len={len(val)}, max_hex={max_hex_len})"
    num = int(val, 16)
    in_bounds = lo <= num <= hi
    is_zero = num == 0
    is_ff = (len(val) == 2 and num == 0xFF) or (len(val) == 1 and num == 0x0F)
    if not in_bounds:
        return "FAIL", f"{name}: hex[{len(val)}] out_of_bounds(0x{lo:02x}..0x{hi:02x})"
    if is_ff:
        return "WARN", f"{name}: hex[{len(val)}] unset_ff=True"
    if warn_if_zero and is_zero:
        return "WARN", f"{name}: hex[{len(val)}] zero=True"
    return "OK", f"{name}: hex[{len(val)}] in_bounds=True zero={is_zero}"


def check_countrystr(keys: Dict[str, str]) -> Tuple[str, str]:
    if COUNTRYSTR_KEY not in keys:
        return "MISSING", f"{COUNTRYSTR_KEY}: absent"
    val = keys[COUNTRYSTR_KEY].strip()
    alpha2 = bool(re.fullmatch(r"[A-Za-z]{2}", val))
    if not alpha2:
        return "WARN", f"{COUNTRYSTR_KEY}: len={len(val)} alpha2=False"
    return "OK", f"{COUNTRYSTR_KEY}: len={len(val)} alpha2=True"


def validate_xml(path: Path) -> int:
    keys = load_hw_wlan0_keys(path)
    counts = {"OK": 0, "WARN": 0, "MISSING": 0, "FAIL": 0}
    lines: List[str] = []

    def record(status: str, msg: str) -> None:
        counts[status] += 1
        lines.append(f"[{status:7s}] {msg}")

    for name in EXPECTED_5G_PWR_196:
        req_nz = name.endswith(("_A", "_B"))
        record(*check_csv_key(keys, name, 196, 0x00, 0x7F, req_nz))

    for name in EXPECTED_5G_TSSI_196:
        req_nz = name.endswith(("_A", "_B"))
        record(*check_csv_key(keys, name, 196, 0x00, 0xFF, req_nz))

    for name in EXPECTED_5G_DIFF_14:
        record(*check_csv_key(keys, name, 14, 0x00, 0xFF, False))

    for name in EXPECTED_LEGACY_2G_14:
        record(*check_csv_key(keys, name, 14, 0x00, 0xFF, False))

    for spec in EXPECTED_SCALARS:
        record(*check_scalar_key(keys, *spec))

    record(*check_countrystr(keys))

    print(f"HW_WLAN0 schema summary: total_parsed={len(keys)} "
          f"checked={sum(counts.values())} "
          f"OK={counts['OK']} WARN={counts['WARN']} "
          f"MISSING={counts['MISSING']} FAIL={counts['FAIL']}")
    for ln in lines:
        print(ln)

    return 1 if counts["FAIL"] > 0 else 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Read-only schema validator for RTL8812FE HW_WLAN0_* Luna XML keys."
    )
    parser.add_argument("xml_path", type=Path, help="Path to local Luna config_hs.xml")
    args = parser.parse_args(argv)
    if not args.xml_path.is_file():
        print(f"ERROR: file not found: {args.xml_path}", file=sys.stderr)
        return 2
    try:
        return validate_xml(args.xml_path)
    except (ValueError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
