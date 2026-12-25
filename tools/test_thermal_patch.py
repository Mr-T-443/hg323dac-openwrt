#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Host tests for section #6 (realtek-thermal.c) of scripts/patch-openwrt-board.py."""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
PATCH_SCRIPT = REPO_ROOT / "scripts" / "patch-openwrt-board.py"
THERMAL_REL = Path(
    "target/linux/realtek/files-6.18/drivers/thermal/realtek-thermal.c"
)
NET_REL = Path("target/linux/realtek/base-files/etc/board.d/02_network")
PLAT_REL = Path("target/linux/realtek/base-files/lib/upgrade/platform.sh")

CLEAN_FIXTURE = """\
// SPDX-License-Identifier: GPL-2.0-only
#include <linux/bitfield.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/overflow.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/units.h>
#include "thermal_hwmon.h"

#define RTL9607_THERMAL_CTRL_0\t\t0x150
#define RTL9607_REG_PPOW\t\tBIT(29)
#define RTL9607_THERMAL_STS_0\t\t0x178
#define RTL9607_TEMP_OUT_MASK\t\tGENMASK(18, 0)
#define RTL9607_TEMP_OUT_SIGN\t\tBIT(18)
#define RTL9607_TEMP_OUT_INT\t\tGENMASK(17, 10)
#define RTL9607_TEMP_OUT_FLOAT\t\tGENMASK(9, 0)

struct realtek_thermal_priv {
\tstruct regmap *regmap;
};

struct realtek_thermal_chip {
\tconst struct thermal_zone_device_ops *ops;
\tint (*init)(struct regmap *regmap);
};

static int rtl9607_get_temp(struct thermal_zone_device *tz, int *res)
{
\tstruct realtek_thermal_priv *priv = thermal_zone_device_priv(tz);
\tint offset = thermal_zone_get_offset(tz);
\tint slope = thermal_zone_get_slope(tz);
\tu32 val;
\tint ret;

\tret = regmap_read(priv->regmap, RTL9607_THERMAL_STS_0, &val);
\tif (ret)
\t\treturn ret;

\t/*
\t * The temperature sensor output consist of sign at bit 18, integer part at bits 17~10
\t * and fractional point with 0.5 scaling at bits 9~0.
\t * For simplicity, we only care about the integer part.
\t */
\t*res = FIELD_GET(RTL9607_TEMP_OUT_INT, val) * slope + offset;

\treturn 0;
}

static const struct thermal_zone_device_ops rtl9607_ops = {
\t.get_temp = rtl9607_get_temp,
};

static const struct realtek_thermal_chip rtl9607_chip = {
\t.ops = &rtl9607_ops,
\t.init = rtl9607_thermal_init
};

static int realtek_thermal_probe(struct platform_device *pdev)
{
\tpriv->regmap = regmap;

\tret = chip->init(priv->regmap);
\tif (ret)
\t\treturn ret;

\ttzdev = devm_thermal_of_zone_register(dev, 0, priv, chip->ops);
\treturn 0;
}
"""

HOST_HARNESS_TMPL = r"""
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef int ssize_t;

#define BIT(n) (1U << (n))
#define GENMASK(h, l) (((~0U) - (1U << (l)) + 1U) & (~0U >> (31U - (h))))
#define FIELD_GET(mask, reg) (((reg) & (mask)) >> __builtin_ctz(mask))
#define MILLIDEGREE_PER_DEGREE 1000
#define PAGE_SIZE 4096
#define check_mul_overflow(a, b, d) __builtin_mul_overflow((a), (b), (d))
#define check_add_overflow(a, b, d) __builtin_add_overflow((a), (b), (d))

struct regmap {
	u32 regs[0x200 / 4];
	int force_err;
};

struct realtek_thermal_priv {
	struct regmap *regmap;
};

struct thermal_zone_device {
	struct realtek_thermal_priv *priv;
	int slope;
	int offset;
};

struct device {
	struct realtek_thermal_priv *drvdata;
};

struct attribute {
	const char *name;
	unsigned int mode;
};

struct device_attribute {
	struct attribute attr;
	ssize_t (*show)(struct device *dev, struct device_attribute *attr,
			char *buf);
};

struct attribute_group {
	struct attribute **attrs;
};

#define DEVICE_ATTR_RO(_name) \
	struct device_attribute dev_attr_##_name = { \
		.attr = { .name = #_name, .mode = 0444 }, \
		.show = _name##_show, \
	}

static int regmap_read(struct regmap *map, u32 reg, u32 *val)
{
	if (map->force_err)
		return map->force_err;
	assert((reg & 3U) == 0U && reg < sizeof(map->regs));
	*val = map->regs[reg / 4U];
	return 0;
}

static struct realtek_thermal_priv *thermal_zone_device_priv(
	struct thermal_zone_device *tz)
{
	return tz->priv;
}

static int thermal_zone_get_slope(struct thermal_zone_device *tz)
{
	return tz->slope;
}

static int thermal_zone_get_offset(struct thermal_zone_device *tz)
{
	return tz->offset;
}

static struct realtek_thermal_priv *dev_get_drvdata(struct device *dev)
{
	return dev->drvdata;
}

static int sysfs_emit(char *buf, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, PAGE_SIZE, fmt, ap);
	va_end(ap);
	assert(n >= 0 && n < PAGE_SIZE);
	return n;
}

{defs}

{c_body}

static void check_decode_vectors(void)
{
	static const struct {
		u32 raw;
		int expected_mc;
	} vectors[] = {
		{ 0x00000U, 0 },
		{ 0x0f000U, 60000 },
		{ 0x0f200U, 60500 },
		{ 0x8f200U, 60500 },
		{ 0x1a3ffU, 104999 },
		{ 0x7eb00U, -5250 },
		{ 0x7ffffU, 0 },
		{ 0x3ffffU, 255999 },
		{ 0x40000U, -256000 },
		{ 0x40001U, -255999 },
	};
	for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
		assert(rtl9607_decode_mc(vectors[i].raw) ==
		       vectors[i].expected_mc);
	}
}

static void check_get_temp_coeffs(struct thermal_zone_device *tz,
				  struct regmap *map)
{
	int res = 0;

	map->regs[RTL9607_THERMAL_STS_0 / 4U] = 0x0f200U;
	tz->slope = 1000;
	tz->offset = 0;
	assert(rtl9607_get_temp(tz, &res) == 0 && res == 60500);

	tz->slope = 1000;
	tz->offset = 500;
	assert(rtl9607_get_temp(tz, &res) == 0 && res == 61000);

	tz->slope = 1;
	tz->offset = 0;
	assert(rtl9607_get_temp(tz, &res) == 0 && res == 60500);

	tz->slope = 1;
	tz->offset = -250;
	assert(rtl9607_get_temp(tz, &res) == 0 && res == 60250);

	tz->slope = 2;
	tz->offset = 100;
	assert(rtl9607_get_temp(tz, &res) == 0 && res == 121100);

	map->regs[RTL9607_THERMAL_STS_0 / 4U] = 0x7eb00U;
	tz->slope = 1000;
	tz->offset = 0;
	assert(rtl9607_get_temp(tz, &res) == 0 && res == -5250);

	map->regs[RTL9607_THERMAL_STS_0 / 4U] = 0x3ffffU;
	tz->slope = 100000;
	tz->offset = 0;
	assert(rtl9607_get_temp(tz, &res) == -ERANGE);

	map->force_err = -EIO;
	assert(rtl9607_get_temp(tz, &res) == -EIO);
	map->force_err = 0;
}

static void check_sysfs_attrs(struct device *dev, struct regmap *map)
{
	char buf[PAGE_SIZE];

	map->regs[RTL9607_THERMAL_STS_1 / 4U] = 0xff3fffffU;
	assert(adc_raw_show(dev, &dev_attr_adc_raw, buf) > 0);
	assert(strcmp(buf, "4194303\n") == 0);

	map->regs[RTL9607_THERMAL_STS_2 / 4U] = 0x0001a3ffU;
	assert(tm_max_mc_show(dev, &dev_attr_tm_max_mc, buf) > 0);
	assert(strcmp(buf, "104999\n") == 0);

	map->regs[RTL9607_THERMAL_STS_3 / 4U] = 0x0007eb00U;
	assert(tm_min_mc_show(dev, &dev_attr_tm_min_mc, buf) > 0);
	assert(strcmp(buf, "-5250\n") == 0);

	map->regs[RTL9607_THERMAL_STS_4 / 4U] = 0x0000f200U;
	assert(pwron_rdy_show(dev, &dev_attr_pwron_rdy, buf) > 0);
	assert(strcmp(buf, "0\n") == 0);
	assert(pwron_mc_show(dev, &dev_attr_pwron_mc, buf) == -EAGAIN);

	map->regs[RTL9607_THERMAL_STS_4 / 4U] = RTL9607_PWRON_RDY | 0x0000f200U;
	assert(pwron_rdy_show(dev, &dev_attr_pwron_rdy, buf) > 0);
	assert(strcmp(buf, "1\n") == 0);
	assert(pwron_raw_show(dev, &dev_attr_pwron_raw, buf) > 0);
	assert(strcmp(buf, "61952\n") == 0);
	assert(pwron_mc_show(dev, &dev_attr_pwron_mc, buf) > 0);
	assert(strcmp(buf, "60500\n") == 0);

	map->regs[RTL9607_THERMAL_STS_4 / 4U] = RTL9607_PWRON_RDY | 0x0020f200U;
	assert(pwron_mc_show(dev, &dev_attr_pwron_mc, buf) == -ERANGE);
	assert(pwron_raw_show(dev, &dev_attr_pwron_raw, buf) > 0);
	assert(strcmp(buf, "2159104\n") == 0);

	assert(rtl9607_thermal_group.attrs[6] == NULL);
}

int main(void)
{
	struct regmap map = { 0 };
	struct realtek_thermal_priv priv = { .regmap = &map };
	struct thermal_zone_device tz = { .priv = &priv };
	struct device dev = { .drvdata = &priv };

	check_decode_vectors();
	check_get_temp_coeffs(&tz, &map);
	check_sysfs_attrs(&dev, &map);
	return 0;
}
"""


def make_stub_ow(root: Path, thermal_src: str) -> Path:
    for rel in (NET_REL, PLAT_REL):
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("netlink,hg323dac-v41\n", encoding="utf-8")
    thermal_f = root / THERMAL_REL
    thermal_f.parent.mkdir(parents=True, exist_ok=True)
    thermal_f.write_text(thermal_src, encoding="utf-8")
    return thermal_f


def run_patch(root: Path) -> str:
    res = subprocess.run(
        [sys.executable, str(PATCH_SCRIPT), str(root)],
        capture_output=True,
        text=True,
        check=True,
    )
    return res.stdout


def extract_c_parts(src: str) -> tuple[str, str]:
    defs = [
        line
        for line in src.splitlines()
        if re.match(r"#define\s+RTL9607_(THERMAL_STS_|TEMP_|ADC_|PWRON_)", line)
    ]
    block = re.search(
        r"static int rtl9607_decode_mc\(.*?static const struct attribute_group "
        r"rtl9607_thermal_group = \{.*?\};",
        src,
        re.DOTALL,
    )
    if not block:
        raise AssertionError("patched rtl9607 thermal block not found")
    return "\n".join(defs), block.group(0)


class ThermalPatchTest(unittest.TestCase):
    def assert_patched_invariants(self, src: str) -> None:
        self.assertEqual(src.count("#include <linux/sysfs.h>"), 1)
        self.assertEqual(src.count("rtl9607_decode_mc"), 4)
        self.assertEqual(src.count("platform_set_drvdata(pdev, priv);"), 1)
        self.assertEqual(src.count("devm_device_add_group(dev, chip->attr_group);"), 1)
        self.assertEqual(src.count(".attr_group = &rtl9607_thermal_group,"), 1)
        for name in ("adc_raw", "tm_max_mc", "tm_min_mc", "pwron_rdy", "pwron_raw", "pwron_mc"):
            self.assertEqual(src.count(f"DEVICE_ATTR_RO({name});"), 1)

    def _run_twice_and_check(self, initial: str, expect_first: str) -> str:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            thermal_f = make_stub_ow(root, initial)
            out1 = run_patch(root)
            self.assertIn(expect_first, out1)
            after1 = thermal_f.read_text(encoding="utf-8")
            out2 = run_patch(root)
            self.assertIn(f"Already patched {thermal_f}", out2)
            after2 = thermal_f.read_text(encoding="utf-8")
            self.assertEqual(after1, after2)
            self.assert_patched_invariants(after2)
            return after2

    def _compile_and_run_c(self, src: str) -> None:
        cc = shutil.which("gcc") or shutil.which("cc")
        self.assertIsNotNone(cc, "host C compiler not found")
        defs, c_body = extract_c_parts(src)
        code = HOST_HARNESS_TMPL.replace("{defs}", defs).replace("{c_body}", c_body)
        env = dict(os.environ)
        env["UBSAN_OPTIONS"] = "halt_on_error=1"
        with tempfile.TemporaryDirectory() as tmp:
            c_file = Path(tmp) / "test_thermal.c"
            bin_file = Path(tmp) / "test_thermal"
            c_file.write_text(code, encoding="utf-8")
            subprocess.run(
                [
                    cc,
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-Wformat=2",
                    "-fsanitize=address,undefined",
                    str(c_file),
                    "-o",
                    str(bin_file),
                ],
                check=True,
            )
            subprocess.run([str(bin_file)], check=True, env=env)

    def test_clean_fixture_idempotency_and_math(self) -> None:
        patched = self._run_twice_and_check(CLEAN_FIXTURE, "Patched ")
        self._compile_and_run_c(patched)

    def test_optional_env_realtek_thermal_path(self) -> None:
        env_path = os.environ.get("REALTEK_THERMAL_PATH")
        if not env_path:
            self.skipTest("REALTEK_THERMAL_PATH not set")
        src = Path(env_path).read_text(encoding="utf-8")
        expect_first = "Already patched " if "rtl9607_decode_mc" in src else "Patched "
        patched = self._run_twice_and_check(src, expect_first)
        self._compile_and_run_c(patched)


if __name__ == "__main__":
    unittest.main()
