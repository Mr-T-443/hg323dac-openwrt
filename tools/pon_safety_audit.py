#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static optical/boot safety regression auditor for hg323dac-openwrt.

Pure stdlib, read-only scanner verifying critical optical, flash, GPIO, and
release-config hardening invariants across future refactors.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Callable


RELEASE_CONFIGS = (
    "hg323dac-wired-router.config",
    "hg323dac-wifi24-router.config",
    "hg323dac-dualband-router.config",
    "hg323dac-minimal-onu.config",
)

FORBIDDEN_DEVMEM = (
    "CONFIG_KERNEL_DEVMEM",
    "CONFIG_PACKAGE_DEVMEM",
    "CONFIG_DEVMEM",
    "CONFIG_BUSYBOX_CONFIG_DEVMEM",
)

FORBIDDEN_RELEASE_PKGS = (
    "libopenssl",
    "python3",
    "kmod-usb",
    "rtkfxs",
    "baresip-mod-rtkfxs",
)


def _find_line(text: str, pattern: str | re.Pattern[str]) -> int | None:
    rx = re.compile(pattern) if isinstance(pattern, str) else pattern
    for idx, line in enumerate(text.splitlines(), 1):
        if rx.search(line):
            return idx
    return None


def _read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def _result(rule: str, passed: bool, message: str, locations: list[str] | None = None) -> dict:
    return {
        "rule": rule,
        "status": "PASS" if passed else "FAIL",
        "message": message,
        "locations": locations or [],
    }


def check_pon_defaults(root: Path) -> dict:
    pon_c = root / "openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c"
    if not pon_c.is_file():
        return _result("pon_defaults_off", False, f"missing {pon_c.relative_to(root)}")
    text = _read_text(pon_c)
    bad = re.search(r"\bstatic\s+bool\s+epon_auto_init\s*=\s*(?:true|1)\s*;", text)
    if bad:
        ln = _find_line(text, r"\bstatic\s+bool\s+epon_auto_init\s*=\s*(?:true|1)\s*;")
        return _result(
            "pon_defaults_off",
            False,
            "epon_auto_init defaults to enabled",
            [f"{pon_c.relative_to(root)}:{ln}"],
        )
    auto_ln = _find_line(text, r"\bstatic\s+bool\s+epon_auto_init\s*(?:=\s*(?:false|0))?\s*;")
    laser_ln = _find_line(text, r"\bsds_keep_laser_off\s*\(")
    if auto_ln is None or laser_ln is None:
        return _result(
            "pon_defaults_off",
            False,
            "missing safe epon_auto_init=0 or sds_keep_laser_off() guard",
            [str(pon_c.relative_to(root))],
        )
    return _result(
        "pon_defaults_off",
        True,
        "epon_auto_init defaults to 0 and laser-off helper is present",
        [f"{pon_c.relative_to(root)}:{auto_ln}", f"{pon_c.relative_to(root)}:{laser_ln}"],
    )


def check_gn25l95_pw2_persist(root: Path) -> dict:
    gn_c = root / "openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c"
    if not gn_c.is_file():
        return _result("gn25l95_pw2_persist_guard", False, f"missing {gn_c.relative_to(root)}")
    text = _read_text(gn_c)
    pw2_ln = _find_line(text, r"GN25L95_TBL2_PW2|has_pw2")
    ctrl_ln = _find_line(text, r"GN25L95_TBL2_ACCESS_CTRL\s+0xc4")
    persist_ln = _find_line(text, r"GN25L95_TBL2_PERSIST_OFF")
    if None in (pw2_ln, ctrl_ln, persist_ln):
        return _result(
            "gn25l95_pw2_persist_guard",
            False,
            "missing PW2 unlock, 0xc4 access-control, or PERSIST_OFF guard in gn25l95.c",
            [str(gn_c.relative_to(root))],
        )
    return _result(
        "gn25l95_pw2_persist_guard",
        True,
        "PW2 unlock, 0xc4 access-control, and PERSIST_OFF guards present",
        [
            f"{gn_c.relative_to(root)}:{ctrl_ln}",
            f"{gn_c.relative_to(root)}:{persist_ln}",
            f"{gn_c.relative_to(root)}:{pw2_ln}",
        ],
    )


def check_scripts_no_flash_writes(root: Path) -> dict:
    targets = [
        root / "openwrt-port/target/linux/realtek/base-files/etc/init.d/hg323dac-bosa",
        root / "openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint",
    ]
    bad_rx = re.compile(r"\b(mtd(block)?[0-3]|saveenv|fw_setenv|nandwrite|flashcp)\b")
    hits: list[str] = []
    locs: list[str] = []
    for path in targets:
        if not path.is_file():
            return _result("scripts_no_protected_flash_write", False, f"missing {path.relative_to(root)}")
        locs.append(str(path.relative_to(root)))
        for idx, line in enumerate(_read_text(path).splitlines(), 1):
            stripped = line.lstrip()
            if stripped.startswith("#"):
                continue
            if bad_rx.search(line):
                hits.append(f"{path.relative_to(root)}:{idx}")
    if hits:
        return _result(
            "scripts_no_protected_flash_write",
            False,
            "protected flash (mtd0-3) or bootenv write command referenced",
            hits,
        )
    return _result(
        "scripts_no_protected_flash_write",
        True,
        "no mtd0-3 / saveenv / fw_setenv writes in init/maintenance scripts",
        locs,
    )


def check_tx_dis_gpio(root: Path) -> dict:
    dts = root / "openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts"
    if not dts.is_file():
        return _result("tx_dis_gpio_safety", False, f"missing {dts.relative_to(root)}")
    text = _read_text(dts)
    dis_ln = _find_line(text, r"tx-disable-gpios\s*=\s*<&gpio0\s+2\s+GPIO_ACTIVE_HIGH>")
    pwr_ln = _find_line(text, r"tx-power-gpios\s*=\s*<&gpio0\s+4\s+GPIO_ACTIVE_LOW>")
    if dis_ln is None or pwr_ln is None:
        return _result(
            "tx_dis_gpio_safety",
            False,
            "missing safe tx-disable-gpios (gpio0 2 ACTIVE_HIGH) or tx-power-gpios (gpio0 4 ACTIVE_LOW)",
            [str(dts.relative_to(root))],
        )
    return _result(
        "tx_dis_gpio_safety",
        True,
        "DTS enforces gpio0-2 ACTIVE_HIGH TX_DISABLE and gpio0-4 ACTIVE_LOW TX power",
        [f"{dts.relative_to(root)}:{dis_ln}", f"{dts.relative_to(root)}:{pwr_ln}"],
    )


def check_release_configs_devmem(root: Path) -> dict:
    cfg_dir = root / "openwrt-port/config"
    hits: list[str] = []
    checked: list[str] = []
    for name in RELEASE_CONFIGS:
        path = cfg_dir / name
        if not path.is_file():
            return _result("release_configs_no_devmem", False, f"missing {path.relative_to(root)}")
        checked.append(str(path.relative_to(root)))
        for idx, line in enumerate(_read_text(path).splitlines(), 1):
            for sym in FORBIDDEN_DEVMEM:
                if re.match(rf"^{sym}=[ym]\b", line):
                    hits.append(f"{path.relative_to(root)}:{idx}:{sym}")
    if hits:
        return _result("release_configs_no_devmem", False, "forbidden DEVMEM symbol enabled in release config", hits)
    return _result("release_configs_no_devmem", True, "zero DEVMEM symbols enabled across release configs", checked)


def check_release_configs_hardening(root: Path) -> dict:
    cfg_dir = root / "openwrt-port/config"
    hits: list[str] = []
    checked: list[str] = []
    for name in RELEASE_CONFIGS:
        path = cfg_dir / name
        if not path.is_file():
            return _result("release_configs_hardening", False, f"missing {path.relative_to(root)}")
        checked.append(str(path.relative_to(root)))
        for idx, line in enumerate(_read_text(path).splitlines(), 1):
            for pkg in FORBIDDEN_RELEASE_PKGS:
                if re.match(rf"^CONFIG_PACKAGE_{re.escape(pkg)}[^=]*=[ym]\b", line):
                    hits.append(f"{path.relative_to(root)}:{idx}:{line.strip()}")
    if hits:
        return _result(
            "release_configs_hardening",
            False,
            "forbidden package enabled in release config (libopenssl/python3/kmod-usb/rtkfxs)",
            hits,
        )
    return _result(
        "release_configs_hardening",
        True,
        "zero libopenssl/python3/kmod-usb/rtkfxs enabled across release configs",
        checked,
    )


CHECKS: tuple[Callable[[Path], dict], ...] = (
    check_pon_defaults,
    check_gn25l95_pw2_persist,
    check_scripts_no_flash_writes,
    check_tx_dis_gpio,
    check_release_configs_devmem,
    check_release_configs_hardening,
)


def run_audit(root: Path) -> dict:
    results = [fn(root) for fn in CHECKS]
    failed = sum(1 for r in results if r["status"] != "PASS")
    return {"ok": failed == 0, "failed": failed, "total": len(results), "results": results}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Static optical/boot safety regression auditor.")
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parent.parent)
    ap.add_argument("--json", action="store_true", help="Emit JSON report")
    args = ap.parse_args(argv)

    report = run_audit(args.repo_root.resolve())
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        for r in report["results"]:
            loc_str = f" ({', '.join(r['locations'])})" if r["locations"] else ""
            print(f"[{r['status']}] {r['rule']}: {r['message']}{loc_str}")
        print(f"Summary: {report['total'] - report['failed']}/{report['total']} passed")
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
