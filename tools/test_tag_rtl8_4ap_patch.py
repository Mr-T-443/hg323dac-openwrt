#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Host tests for section #4 (tag_rtl8_4ap.c) of scripts/patch-openwrt-board.py."""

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
TAG_REL = Path("target/linux/realtek/files-6.18/net/dsa/tag_rtl8_4ap.c")
NET_REL = Path("target/linux/realtek/base-files/etc/board.d/02_network")
PLAT_REL = Path("target/linux/realtek/base-files/lib/upgrade/platform.sh")

PON_PARAM_DECL = (
    "static unsigned short pon_tx_tag2 = "
    "RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX | RTL8_4AP_PSEL;"
)
PON_PARAM_REG = "module_param(pon_tx_tag2, ushort, 0600);"
PON_PARAM_DESC = (
    'MODULE_PARM_DESC(pon_tx_tag2, '
    '"RTL9607C PON port 5 TX CPU tag word 2 (default 0x00b2)");'
)

CLEAN_FIXTURE = """\
// SPDX-License-Identifier: GPL-2.0
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/etherdevice.h>

#include "tag.h"

#define RTL8_4_TAG_LEN\t\t\t8

#define RTL8_4_PROTOCOL\t\t\tGENMASK(15, 8)
#define   RTL8_4_PROTOCOL_RTL9607C\t0x04
#define RTL8_4_REASON\t\t\tGENMASK(7, 0)

#define RTL8_4AP_TX_PORTMASK_LOW\tGENMASK(7, 0)
#define RTL8_4AP_TX_PORTMASK_HIGH\tGENMASK(15, 13)
#define RTL9607C_TX_PORTMASK_HIGH\tGENMASK(10, 8)

#define RTL8_4AP_DIRTX\t\t\tBIT(1)
#define RTL8_4_LEARN_DIS\t\tBIT(5)
#define RTL8_4_KEEP\t\t\tBIT(7)

#define RTL8_4_RX_SOURCE_PORT\t\tGENMASK(3, 0)

static void rtl8_4ap_write_tag(struct sk_buff *skb, struct net_device *dev,
\t\t\t       void *tag)
{
\tu16 pmask = dsa_xmit_port_mask(skb, dev);
\t__be16 tag16[RTL8_4_TAG_LEN / 2];
\tu16 pmask_low, pmask_high;

\ttag16[0] = htons(ETH_P_REALTEK);

\tpmask_low = FIELD_GET(RTL8_4AP_TX_PORTMASK_LOW, pmask);
\ttag16[1] = htons(FIELD_PREP(RTL8_4_PROTOCOL, RTL8_4_PROTOCOL_RTL9607C) |
\t\t\t FIELD_PREP(RTL8_4AP_TX_PORTMASK_LOW, pmask_low));

\tpmask_high = FIELD_GET(RTL9607C_TX_PORTMASK_HIGH, pmask);
\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |
\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX);

\ttag16[3] = 0;

\tmemcpy(tag, tag16, RTL8_4_TAG_LEN);
}

static int rtl8_4ap_read_tag(struct sk_buff *skb, struct net_device *dev,
\t\t\t     void *tag)
{
\t__be16 tag16[RTL8_4_TAG_LEN / 2];
\tu8 reason = 0, port;

\tmemcpy(tag16, tag, RTL8_4_TAG_LEN);
\tport = FIELD_GET(RTL8_4_RX_SOURCE_PORT, ntohs(tag16[2]));
\tif (reason)
\t\tdev_warn_ratelimited(&dev->dev, "Unknown reason code: %d\\n", reason);
\treturn port;
}

static struct sk_buff *rtl8_4ap_tag_rcv(struct sk_buff *skb,
\t\t\t\t\tstruct net_device *dev)
{
\tif (unlikely(!pskb_may_pull(skb, RTL8_4_TAG_LEN)))
\t\treturn NULL;

\tif (unlikely(rtl8_4ap_read_tag(skb, dev, dsa_etype_header_pos_rx(skb))))
\t\treturn NULL;

\t/* Remove tag and recalculate checksum */
\tskb_pull_rcsum(skb, RTL8_4_TAG_LEN);

\tdsa_strip_etype_header(skb, RTL8_4_TAG_LEN);

\treturn skb;
}
"""

PATCHED_PSEL_FIXTURE = """\
// SPDX-License-Identifier: GPL-2.0
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/etherdevice.h>
#if IS_ENABLED(CONFIG_PON_RTL9603D)
#include <linux/rtl960x_pon_rx.h>
#endif

#include "tag.h"

#define RTL8_4_TAG_LEN\t\t\t8

#define RTL8_4_PROTOCOL\t\t\tGENMASK(15, 8)
#define   RTL8_4_PROTOCOL_RTL9607C\t0x04
#define RTL8_4_REASON\t\t\tGENMASK(7, 0)

#define RTL8_4AP_TX_PORTMASK_LOW\tGENMASK(7, 0)
#define RTL8_4AP_TX_PORTMASK_HIGH\tGENMASK(15, 13)
#define RTL9607C_TX_PORTMASK_HIGH\tGENMASK(10, 8)

#define RTL8_4AP_DIRTX\t\t\tBIT(1)
#define RTL8_4AP_PSEL\t\t\tBIT(4)
#define RTL9607C_PON_PORT\t\t5
#define RTL8_4_LEARN_DIS\t\tBIT(5)
#define RTL8_4_KEEP\t\t\tBIT(7)

#define RTL8_4_RX_SOURCE_PORT\t\tGENMASK(3, 0)
#define RTL8_4AP_RX_STREAM_ID\t\tGENMASK(12, 6)

static void rtl8_4ap_write_tag(struct sk_buff *skb, struct net_device *dev,
\t\t\t       void *tag)
{
\tu16 pmask = dsa_xmit_port_mask(skb, dev);
\t__be16 tag16[RTL8_4_TAG_LEN / 2];
\tu16 pmask_low, pmask_high;

\ttag16[0] = htons(ETH_P_REALTEK);

\tpmask_low = FIELD_GET(RTL8_4AP_TX_PORTMASK_LOW, pmask);
\ttag16[1] = htons(FIELD_PREP(RTL8_4_PROTOCOL, RTL8_4_PROTOCOL_RTL9607C) |
\t\t\t FIELD_PREP(RTL8_4AP_TX_PORTMASK_LOW, pmask_low));

\tpmask_high = FIELD_GET(RTL9607C_TX_PORTMASK_HIGH, pmask);
\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |
\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX |
\t\t\t ((IS_ENABLED(CONFIG_PON_RTL9603D) && pmask == BIT(RTL9607C_PON_PORT)) ?
\t\t\t  RTL8_4AP_PSEL : 0));

\ttag16[3] = 0;

\tmemcpy(tag, tag16, RTL8_4_TAG_LEN);
}

static struct sk_buff *rtl8_4ap_tag_rcv(struct sk_buff *skb,
\t\t\t\t\tstruct net_device *dev)
{
#if IS_ENABLED(CONFIG_PON_RTL9603D)
\tif (port == RTL9607C_PON_PORT && rtl960x_pon_rx_dispatch(skb, port, stream_id, reason))
\t\treturn NULL;
#endif
\treturn skb;
}
"""

PATCHED_NOLD_WITH_MODULE_H_FIXTURE = (
    PATCHED_PSEL_FIXTURE.replace(
        "#include <linux/etherdevice.h>\n",
        "#include <linux/etherdevice.h>\n#include <linux/module.h>\n",
        1,
    ).replace(
        "\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |\n"
        "\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX |\n"
        "\t\t\t ((IS_ENABLED(CONFIG_PON_RTL9603D) && pmask == BIT(RTL9607C_PON_PORT)) ?\n"
        "\t\t\t  RTL8_4AP_PSEL : 0));",
        "\tif (IS_ENABLED(CONFIG_PON_RTL9603D) && pmask == BIT(RTL9607C_PON_PORT))\n"
        "\t\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |\n"
        "\t\t\t\t RTL8_4_KEEP | RTL8_4AP_PSEL);\n"
        "\telse\n"
        "\t\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |\n"
        "\t\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX);",
        1,
    )
)

HOST_HARNESS_TMPL = r"""
#include <arpa/inet.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint16_t u16;
typedef uint16_t __be16;

#define ETH_P_REALTEK 0x8899
#define BIT(n) (1U << (n))
#define GENMASK(h, l) (((~0U) - (1U << (l)) + 1U) & (~0U >> (31U - (h))))
#define FIELD_GET(mask, reg) (((reg) & (mask)) >> __builtin_ctz(mask))
#define FIELD_PREP(mask, val) ((((unsigned int)(val)) << __builtin_ctz(mask)) & (mask))
#define IS_ENABLED(cfg) (cfg)

#define module_param(name, type, perm) \
	static const void *const _test_param_##name = &(name); \
	static const unsigned int _test_perm_##name = (perm)
#define MODULE_PARM_DESC(name, desc) \
	static const char *const _test_desc_##name = (desc)

struct sk_buff {
	u16 pmask;
};

struct net_device {
	int dummy;
};

static u16 dsa_xmit_port_mask(struct sk_buff *skb, struct net_device *dev)
{
	(void)dev;
	return skb->pmask;
}

{defs}

{param_block}

{write_tag_fn}

static u16 emit_tag2(u16 pmask)
{
	struct sk_buff skb = { .pmask = pmask };
	struct net_device dev = { 0 };
	__be16 raw[4] = { 0 };

	rtl8_4ap_write_tag(&skb, &dev, raw);
	assert(ntohs(raw[0]) == ETH_P_REALTEK);
	assert(ntohs(raw[1]) == ((RTL8_4_PROTOCOL_RTL9607C << 8) | (pmask & 0xff)));
	assert(ntohs(raw[3]) == 0);
	return ntohs(raw[2]);
}

int main(void)
{
	assert(_test_param_pon_tx_tag2 == &pon_tx_tag2);
	assert(_test_perm_pon_tx_tag2 == 0600);
	assert(_test_desc_pon_tx_tag2 != NULL);
	assert(pon_tx_tag2 == 0x00b2);

#if IS_ENABLED(CONFIG_PON_RTL9603D)
	/* Default: LAN=0x00a2, PON=0x00b2 */
	assert(emit_tag2(BIT(0)) == 0x00a2);
	assert(emit_tag2(BIT(1)) == 0x00a2);
	assert(emit_tag2(BIT(5)) == 0x00b2);

	/* Overrides apply only to PON port 5 */
	const unsigned short overrides[] = { 0x0090, 0x0f90, 0x00a2 };
	for (size_t i = 0; i < sizeof(overrides) / sizeof(overrides[0]); i++) {
		pon_tx_tag2 = overrides[i];
		assert(emit_tag2(BIT(5)) == overrides[i]);
		assert(emit_tag2(BIT(0)) == 0x00a2);
		assert(emit_tag2(BIT(1)) == 0x00a2);
	}
#else
	pon_tx_tag2 = 0x0f90;
	assert(emit_tag2(BIT(5)) == 0x00a2);
	assert(emit_tag2(BIT(0)) == 0x00a2);
#endif
	assert(emit_tag2(BIT(8)) == 0x20a2);
	return 0;
}
"""


def make_stub_ow(root: Path, tag_content: str) -> Path:
    for rel in (NET_REL, PLAT_REL):
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("netlink,hg323dac-v41\n", encoding="utf-8")
    tag_f = root / TAG_REL
    tag_f.parent.mkdir(parents=True, exist_ok=True)
    tag_f.write_text(tag_content, encoding="utf-8")
    return tag_f


def run_patch(root: Path) -> str:
    res = subprocess.run(
        [sys.executable, str(PATCH_SCRIPT), str(root)],
        capture_output=True,
        text=True,
        check=True,
    )
    return res.stdout


def extract_c_parts(src: str) -> tuple[str, str, str]:
    needed_defs = [
        line
        for line in src.splitlines()
        if re.match(
            r"#define\s+(RTL8_4_TAG_LEN|RTL8_4_PROTOCOL|RTL8_4_PROTOCOL_RTL9607C|"
            r"RTL8_4AP_TX_PORTMASK_LOW|RTL8_4AP_TX_PORTMASK_HIGH|"
            r"RTL9607C_TX_PORTMASK_HIGH|RTL8_4AP_DIRTX|RTL8_4AP_PSEL|"
            r"RTL9607C_PON_PORT|RTL8_4_LEARN_DIS|RTL8_4_KEEP)\b",
            line,
        )
    ]
    param_m = re.search(
        r"static unsigned short pon_tx_tag2 = .*?MODULE_PARM_DESC\([^;]+;",
        src,
        re.DOTALL,
    )
    if not param_m:
        raise AssertionError("pon_tx_tag2 module_param block not found")
    fn_m = re.search(
        r"static void rtl8_4ap_write_tag\(.*?\n\}",
        src,
        re.DOTALL,
    )
    if not fn_m:
        raise AssertionError("rtl8_4ap_write_tag function not found")
    return "\n".join(needed_defs), param_m.group(0), fn_m.group(0)


class TagRtl84apPatchTest(unittest.TestCase):
    def assert_patched_invariants(self, src: str, expect_module_h: bool = False):
        has_modparam = src.count("#include <linux/moduleparam.h>")
        has_module = src.count("#include <linux/module.h>")
        if expect_module_h:
            self.assertEqual(has_module, 1)
            self.assertEqual(has_modparam, 0)
        else:
            self.assertEqual(has_modparam, 1)
            self.assertEqual(has_module, 0)
        self.assertEqual(src.count(PON_PARAM_DECL), 1)
        self.assertEqual(src.count(PON_PARAM_REG), 1)
        self.assertEqual(src.count(PON_PARAM_DESC), 1)
        self.assertEqual(src.count("rtl960x_pon_rx_dispatch"), 1)
        self.assertIn("pon_tx_tag2);", src)

    def compile_and_run_c(self, src: str):
        cc = shutil.which("cc") or shutil.which("gcc")
        self.assertIsNotNone(cc, "host C compiler (cc/gcc) not found")
        defs, param_block, write_tag_fn = extract_c_parts(src)
        c_code = (
            HOST_HARNESS_TMPL.replace("{defs}", defs)
            .replace("{param_block}", param_block)
            .replace("{write_tag_fn}", write_tag_fn)
        )
        with tempfile.TemporaryDirectory() as tmp:
            c_file = Path(tmp) / "test_tag2.c"
            bin_file = Path(tmp) / "test_tag2"
            c_file.write_text(c_code, encoding="utf-8")
            for cfg in ("1", "0"):
                subprocess.run(
                    [
                        cc,
                        "-Wall",
                        "-Wextra",
                        "-Werror",
                        "-O2",
                        f"-DCONFIG_PON_RTL9603D={cfg}",
                        str(c_file),
                        "-o",
                        str(bin_file),
                    ],
                    check=True,
                )
                subprocess.run([str(bin_file)], check=True)

    def _run_twice_and_check(
        self, initial: str, expect_first: str, expect_module_h: bool = False
    ) -> str:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tag_f = make_stub_ow(root, initial)
            out1 = run_patch(root)
            self.assertIn(expect_first, out1)
            after1 = tag_f.read_text(encoding="utf-8")
            out2 = run_patch(root)
            self.assertIn(f"Already patched {tag_f}", out2)
            after2 = tag_f.read_text(encoding="utf-8")
            self.assertEqual(after1, after2)
            self.assert_patched_invariants(after2, expect_module_h=expect_module_h)
            return after2

    def test_clean_upstream_fixture_and_c_behavior(self):
        patched = self._run_twice_and_check(CLEAN_FIXTURE, "Patched ")
        self.compile_and_run_c(patched)

    def test_upgrade_patched_psel_without_pon_tx_tag2(self):
        patched = self._run_twice_and_check(
            PATCHED_PSEL_FIXTURE, "Added pon_tx_tag2 module_param to "
        )
        self.compile_and_run_c(patched)

    def test_upgrade_patched_nold_keeps_existing_module_h(self):
        patched = self._run_twice_and_check(
            PATCHED_NOLD_WITH_MODULE_H_FIXTURE,
            "Added pon_tx_tag2 module_param to ",
            expect_module_h=True,
        )
        self.compile_and_run_c(patched)

    def test_optional_env_tag_rtl8_4ap_path(self):
        env_path = os.environ.get("TAG_RTL8_4AP_PATH")
        if not env_path:
            self.skipTest("TAG_RTL8_4AP_PATH not set")
        src = Path(env_path).read_text(encoding="utf-8")
        expect_module_h = "#include <linux/module.h>" in src
        has_mod_inc = expect_module_h or "#include <linux/moduleparam.h>" in src
        if "rtl960x_pon_rx_dispatch" not in src:
            expect_first = "Patched "
        elif "pon_tx_tag2" not in src or not has_mod_inc:
            expect_first = "Added pon_tx_tag2 module_param to "
        else:
            expect_first = "Already patched "
        patched = self._run_twice_and_check(
            src, expect_first, expect_module_h=expect_module_h
        )
        self.compile_and_run_c(patched)


if __name__ == "__main__":
    unittest.main()
