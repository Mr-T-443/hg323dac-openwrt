#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Unit tests for tools/pon_safety_audit.py."""

from __future__ import annotations

import shutil
import tempfile
import unittest
from pathlib import Path

import sys

TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
sys.path.insert(0, str(TOOLS_DIR))

import pon_safety_audit as audit  # noqa: E402


def _make_clean_fixture(base: Path) -> None:
    files = {
        "openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c": (
            "static bool epon_auto_init;\n"
            "static inline void sds_keep_laser_off(void *p) { (void)p; }\n"
        ),
        "openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c": (
            "#define GN25L95_TBL2_ACCESS_CTRL 0xc4\n"
            "#define GN25L95_TBL2_PERSIST_OFF 0x03\n"
            "#define GN25L95_TBL2_PW2 0xcd\n"
        ),
        "openwrt-port/target/linux/realtek/base-files/etc/init.d/hg323dac-bosa": (
            "#!/bin/sh\n# mtd3 comment only is allowed\nlogger safe\n"
        ),
        "openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint": (
            "#!/bin/sh\necho laser=0\n"
        ),
        "openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts": (
            "tx-disable-gpios = <&gpio0 2 GPIO_ACTIVE_HIGH>;\n"
            "tx-power-gpios = <&gpio0 4 GPIO_ACTIVE_LOW>;\n"
        ),
    }
    for name in audit.RELEASE_CONFIGS:
        files[f"openwrt-port/config/{name}"] = (
            "# CONFIG_KERNEL_DEVMEM is not set\n"
            "# CONFIG_PACKAGE_libopenssl is not set\n"
            "# CONFIG_PACKAGE_python3 is not set\n"
        )
    for rel, content in files.items():
        p = base / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")


class TestPonSafetyAudit(unittest.TestCase):
    def setUp(self) -> None:
        self.tmpdir = Path(tempfile.mkdtemp(prefix="pon-audit-test-"))
        self.addCleanup(shutil.rmtree, self.tmpdir, True)
        _make_clean_fixture(self.tmpdir)

    def test_real_repo_passes(self) -> None:
        report = audit.run_audit(REPO_ROOT)
        self.assertTrue(report["ok"], report)
        self.assertEqual(report["failed"], 0)

    def test_clean_fixture_passes(self) -> None:
        report = audit.run_audit(self.tmpdir)
        self.assertTrue(report["ok"], report)

    def test_catches_epon_auto_init_enabled(self) -> None:
        p = self.tmpdir / "openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c"
        p.write_text("static bool epon_auto_init = true;\nstatic void sds_keep_laser_off(void) {}\n", encoding="utf-8")
        res = audit.check_pon_defaults(self.tmpdir)
        self.assertEqual(res["status"], "FAIL")

    def test_catches_missing_pw2_persist_guard(self) -> None:
        p = self.tmpdir / "openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c"
        p.write_text("/* stripped */\n", encoding="utf-8")
        res = audit.check_gn25l95_pw2_persist(self.tmpdir)
        self.assertEqual(res["status"], "FAIL")

    def test_catches_mtd_or_saveenv_write(self) -> None:
        p = self.tmpdir / "openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint"
        p.write_text("#!/bin/sh\ndd if=/dev/zero of=/dev/mtd0\n", encoding="utf-8")
        res = audit.check_scripts_no_flash_writes(self.tmpdir)
        self.assertEqual(res["status"], "FAIL")

    def test_catches_wrong_tx_dis_gpio(self) -> None:
        p = self.tmpdir / "openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts"
        p.write_text("tx-disable-gpios = <&gpio0 2 GPIO_ACTIVE_LOW>;\n", encoding="utf-8")
        res = audit.check_tx_dis_gpio(self.tmpdir)
        self.assertEqual(res["status"], "FAIL")

    def test_catches_devmem_enabled(self) -> None:
        p = self.tmpdir / "openwrt-port/config/hg323dac-dualband-router.config"
        p.write_text("CONFIG_KERNEL_DEVMEM=y\n", encoding="utf-8")
        res = audit.check_release_configs_devmem(self.tmpdir)
        self.assertEqual(res["status"], "FAIL")

    def test_catches_forbidden_release_packages(self) -> None:
        for pkg in ("libopenssl", "python3", "kmod-usb-core", "rtkfxs"):
            _make_clean_fixture(self.tmpdir)
            p = self.tmpdir / "openwrt-port/config/hg323dac-wired-router.config"
            p.write_text(f"CONFIG_PACKAGE_{pkg}=y\n", encoding="utf-8")
            res = audit.check_release_configs_hardening(self.tmpdir)
            self.assertEqual(res["status"], "FAIL", pkg)


if __name__ == "__main__":
    unittest.main()
