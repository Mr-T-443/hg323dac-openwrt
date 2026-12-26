#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the real board patcher on disposable OpenWrt trees, offline."""

import itertools
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

PATCHER = Path(__file__).resolve().parents[1] / "scripts/patch-openwrt-board.py"
NETWORK = "base-files/etc/board.d/02_network"
PLATFORM = "base-files/lib/upgrade/platform.sh"
CONFIG = "rtl960x/config-6.18"
DSA = "files-6.18/drivers/net/dsa/rtl960x/rtl960x_dsa.c"
TAG = "files-6.18/net/dsa/tag_rtl8_4ap.c"
THERMAL = "files-6.18/drivers/thermal/realtek-thermal.c"
BOARD = "netlink,hg323dac-v41"
NET_CASE = "\talphion,asee-1447|\\\n"
CHECK = "\talphion,asee-1447)\n\t\talphion_asee1447_check_slot || return 1\n\t\t;;\n"
UPGRADE = NET_CASE + "\teltex,rg-5520)\n"
SETUP = "\tret = rtl960x_vlan_setup(ds);\n\tif (ret)\n\t\treturn ret;\n"
CAPS = "\tcase 9:\n\tcase 10:\n"
EXPECTED = """CONFIG_PON=y
CONFIG_PON_GN25L95=y
# CONFIG_PON_GN25L95_STORE is not set
# CONFIG_PON_OMCI_INJECT is not set
CONFIG_PON_RTL9603D=y
# CONFIG_PON_SIM is not set
"""


class BoardPatchTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="board patch ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.target = self.root / "target/linux/realtek"
        self.write(NETWORK, NET_CASE)
        self.write(PLATFORM, CHECK + UPGRADE)

    def write(self, name, data):
        path = self.target / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data, encoding="utf-8")

    def snapshot(self):
        return {p.relative_to(self.root): p.read_bytes()
                for p in self.root.rglob("*") if p.is_file()}

    def patch(self, error=None):
        result = subprocess.run(
            [sys.executable, "-I", str(PATCHER), str(self.root)],
            cwd=self.root, capture_output=True, text=True, timeout=10,
        )
        if error is None:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            self.assertIn(error, result.stderr.splitlines()[-1])

    def check_twice(self):
        self.patch()
        first = self.snapshot()
        self.patch()
        self.assertEqual(first, self.snapshot())
        self.assertEqual((self.target / NETWORK).read_text().count(BOARD), 1)
        platform = (self.target / PLATFORM).read_text()
        self.assertEqual(platform.count(BOARD + ")"), 2)
        self.assertIn('if [ "$(rootfs_type)" = "tmpfs" ]; then', platform)
        self.assertIn('nand_do_upgrade "$1"', platform)

    def test_missing_optional_files(self):
        # apply-port requires config-6.18, but the patcher alone skips absent overlays.
        files = self.snapshot().keys()
        self.check_twice()
        self.assertEqual(files, self.snapshot().keys())

    def test_missing_required_files(self):
        for name, data in ((NETWORK, NET_CASE), (PLATFORM, CHECK + UPGRADE)):
            with self.subTest(name=name):
                path = self.target / name
                path.unlink()
                self.patch("FileNotFoundError")
                self.assertFalse(path.exists())
                self.write(name, data)

    def test_missing_sections(self):
        for name, data, reason in (
            (NETWORK, "", "anchor not found"),
            (PLATFORM, UPGRADE, "check anchor not found"),
            (PLATFORM, CHECK, "upgrade anchor not found"),
            (DSA, CAPS, "setup anchor not found"),
            (DSA, SETUP, "caps anchor not found"),
            (TAG, "", "inc anchor not found"),
            (THERMAL, "", "regmap include anchor not found"),
        ):
            with self.subTest(name=name, reason=reason):
                self.write(name, data)
                self.patch(reason)
                self.assertEqual((self.target / name).read_text(), data)
                (self.target / name).unlink()
                self.write(NETWORK, NET_CASE)
                self.write(PLATFORM, CHECK + UPGRADE)

    def test_partial_config(self):
        self.write(DSA, SETUP + CAPS)
        keep = "# unrelated\nCONFIG_PON_EXTRA=y\nCONFIG_OTHER=m\n"
        self.write(CONFIG, "CONFIG_PON=y\n" + keep + "CONFIG_PON_SIM=y")
        self.check_twice()
        self.assertEqual((self.target / CONFIG).read_text(), keep + EXPECTED)
        dsa = (self.target / DSA).read_text()
        self.assertIn("case 5:", dsa)
        self.assertIn("RMA_CTRL02", dsa)

    def test_conflicting_settings(self):
        # Batch all combinations into one input to stress duplicate removal.
        symbols = [line.lstrip("# ").split("=")[0].split()[0]
                   for line in EXPECTED.splitlines()]
        settings = ("{}=y", "{}=m", "{}=n", "# {} is not set")
        lines = ["CONFIG_PON=y"]
        for index, values in enumerate(itertools.product(settings, repeat=len(symbols))):
            lines.extend(f"  {value.format(key)} " for key, value in zip(symbols, values))
            lines.append(f"# keep {index}")
        self.write(CONFIG, "\n".join(lines))
        self.check_twice()
        kept = "".join(line + "\n" for line in lines if line.startswith("# keep"))
        self.assertEqual((self.target / CONFIG).read_text(), kept + EXPECTED)


if __name__ == "__main__":
    unittest.main(verbosity=2)
