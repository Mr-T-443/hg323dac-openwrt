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


ADVERSARIAL_HARNESS_TMPL = r"""
#include <arpa/inet.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint16_t __be16;

#define ETH_P_REALTEK 0x8899
#define ETH_P_8021Q   0x8100
#define ETH_P_PPP_DISC 0x8863
#define ETH_P_PPP_SES  0x8864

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

/* cputag-rtl9607c.csv MSB-first word-2 TX fields mapped to wire tag16[2] */
#define CSV_TX_TAG2_ASPRI       BIT(11)          /* CSV bit 68 */
#define CSV_TX_TAG2_CPUTAG_PRI  GENMASK(10, 8)   /* CSV bits 69..71 */
#define CSV_TX_TAG2_KEEP        BIT(7)           /* CSV bit 72 */
#define CSV_TX_TAG2_RSVD2       BIT(6)           /* CSV bit 73 */
#define CSV_TX_TAG2_DISLRN      BIT(5)           /* CSV bit 74 */
#define CSV_TX_TAG2_CPUTAG_PSEL BIT(4)           /* CSV bit 75 */
#define CSV_TX_TAG2_GMAC_ID     GENMASK(3, 2)    /* CSV bits 76..77 */
#define CSV_TX_TAG2_L34_KEEP    BIT(1)           /* CSV bit 78 (DIRTX alias) */
#define CSV_TX_TAG2_RSVD3       BIT(0)           /* CSV bit 79 */

/* cputag-rtl9607c.csv MSB-first word-2 TX fields mapped to wire tag16[3] */
#define CSV_TX_TAG3_EXTSPA      GENMASK(15, 13)  /* CSV bits 80..82 */
#define CSV_TX_TAG3_PPPOE_ACT   GENMASK(12, 11)  /* CSV bits 83..84 */
#define CSV_TX_TAG3_PPPOE_IDX   GENMASK(10, 7)   /* CSV bits 85..88 */
#define CSV_TX_TAG3_DST_SID     GENMASK(6, 0)    /* CSV bits 89..95 */

/* cputag-rtl9607c.csv MSB-first word-2 RX fields mapped to wire tag16[2] */
#define CSV_RX_TAG2_INT_PRI     GENMASK(15, 13)  /* CSV bits 64..66 */
#define CSV_RX_TAG2_PON_SID     GENMASK(12, 6)   /* CSV bits 67..73 */
#define CSV_RX_TAG2_L3ROUTING   BIT(5)           /* CSV bit 74 */
#define CSV_RX_TAG2_ORIGFORMAT  BIT(4)           /* CSV bit 75 */
#define CSV_RX_TAG2_SRC_PORT    GENMASK(3, 0)    /* CSV bits 76..79 */

#define RTL9607C_CPU_PORT 9

struct sk_buff {
	u16 pmask;
};

struct device {
	int dummy;
};

struct net_device {
	struct device dev;
};

static unsigned int warn_count;
#define dev_warn_ratelimited(d, fmt, ...) ((void)(d), (void)(fmt), warn_count++)

static u16 dsa_xmit_port_mask(struct sk_buff *skb, struct net_device *dev)
{
	(void)dev;
	return skb->pmask;
}

{defs}

{param_block}

{write_tag_fn}

{read_tag_fn}

struct tag2_expect {
	u16 val;
	u8 aspri;
	u8 pri;
	u8 keep;
	u8 dislrn;
	u8 psel;
	u8 l34_keep;
};

static void check_tag2_bits(const struct tag2_expect *e)
{
	assert(FIELD_GET(CSV_TX_TAG2_ASPRI, e->val) == e->aspri);
	assert(FIELD_GET(CSV_TX_TAG2_CPUTAG_PRI, e->val) == e->pri);
	assert(FIELD_GET(CSV_TX_TAG2_KEEP, e->val) == e->keep);
	assert(FIELD_GET(CSV_TX_TAG2_DISLRN, e->val) == e->dislrn);
	assert(FIELD_GET(CSV_TX_TAG2_CPUTAG_PSEL, e->val) == e->psel);
	assert(FIELD_GET(CSV_TX_TAG2_L34_KEEP, e->val) == e->l34_keep);
	assert(FIELD_GET(CSV_TX_TAG2_RSVD2, e->val) == 0);
	assert(FIELD_GET(CSV_TX_TAG2_GMAC_ID, e->val) == 0);
	assert(FIELD_GET(CSV_TX_TAG2_RSVD3, e->val) == 0);
}

static void check_wire_frame(u16 pmask, u16 vid, u16 pppoe_etype,
			     u16 expect_tag1, u16 expect_tag2)
{
	struct sk_buff skb = { .pmask = pmask };
	struct net_device dev = { 0 };
	u8 frame[64];

	memset(frame, 0xa5, sizeof(frame));
	/* Synthetic locally-administered DA/SA */
	frame[0] = 0x02; frame[5] = 0x01;
	frame[6] = 0x02; frame[11] = 0x02;

	/* VLAN 802.1Q C-tag + PPPoE EtherType placed after 8B CPU tag */
	frame[20] = (u8)(ETH_P_8021Q >> 8);
	frame[21] = (u8)(ETH_P_8021Q & 0xff);
	frame[22] = (u8)(vid >> 8);
	frame[23] = (u8)(vid & 0xff);
	frame[24] = (u8)(pppoe_etype >> 8);
	frame[25] = (u8)(pppoe_etype & 0xff);

	rtl8_4ap_write_tag(&skb, &dev, frame + 12);

	/* Wire byte-order assertions for 8-byte 0x8899 header */
	assert(((u16)frame[12] << 8 | frame[13]) == ETH_P_REALTEK);
	assert(((u16)frame[14] << 8 | frame[15]) == expect_tag1);
	assert(((u16)frame[16] << 8 | frame[17]) == expect_tag2);
	u16 tag3 = (u16)frame[18] << 8 | frame[19];
	assert(tag3 == 0);
	assert(FIELD_GET(CSV_TX_TAG3_EXTSPA, tag3) == 0);
	assert(FIELD_GET(CSV_TX_TAG3_PPPOE_ACT, tag3) == 0);
	assert(FIELD_GET(CSV_TX_TAG3_PPPOE_IDX, tag3) == 0);
	assert(FIELD_GET(CSV_TX_TAG3_DST_SID, tag3) == 0);

	/* Adjacent DA/SA, VLAN C-tag, and PPPoE EtherType remain intact */
	assert(frame[0] == 0x02 && frame[5] == 0x01);
	assert(frame[6] == 0x02 && frame[11] == 0x02);
	assert(((u16)frame[20] << 8 | frame[21]) == ETH_P_8021Q);
	assert(((u16)frame[22] << 8 | frame[23]) == vid);
	assert(((u16)frame[24] << 8 | frame[25]) == pppoe_etype);
	assert(frame[26] == 0xa5);
}

static void test_rx_bitfields(void)
{
	struct sk_buff skb = { 0 };
	struct net_device dev = { 0 };
	const u8 ports[] = { 0, 1, RTL9607C_PON_PORT, RTL9607C_CPU_PORT, 15 };
	const u8 sids[] = { 0, 1, 63, 127 };

	assert(RTL8_4AP_RX_STREAM_ID == CSV_RX_TAG2_PON_SID);
	assert(RTL8_4_RX_SOURCE_PORT == CSV_RX_TAG2_SRC_PORT);

	for (size_t i = 0; i < sizeof(ports) / sizeof(ports[0]); i++) {
		for (size_t j = 0; j < sizeof(sids) / sizeof(sids[0]); j++) {
			__be16 raw[4] = { 0 };
			u16 w2 = (u16)(FIELD_PREP(CSV_RX_TAG2_INT_PRI, 7) |
				       FIELD_PREP(CSV_RX_TAG2_PON_SID, sids[j]) |
				       CSV_RX_TAG2_L3ROUTING |
				       CSV_RX_TAG2_ORIGFORMAT |
				       FIELD_PREP(CSV_RX_TAG2_SRC_PORT, ports[i]));
			u8 out_port = 0xff, out_sid = 0xff, out_reason = 0xff;
			int ret;

			raw[0] = htons(ETH_P_REALTEK);
			raw[1] = htons(FIELD_PREP(RTL8_4_PROTOCOL,
						  RTL8_4_PROTOCOL_RTL9607C));
			raw[2] = htons(w2);
			raw[3] = 0;

			ret = rtl8_4ap_read_tag(&skb, &dev, raw,
						&out_port, &out_sid, &out_reason);
			assert(ret == ports[i]);
			assert(out_port == ports[i]);
			assert(out_sid == sids[j]);
			assert(out_reason == 0);
		}
	}
}

static void test_rfc4638_frame_math(void)
{
	const unsigned int ip_mtu = 1500;
	const unsigned int ppp_hdr = 2;
	const unsigned int pppoe_hdr = 6;
	const unsigned int ctag_len = 4;
	const unsigned int stag_len = 4;
	const unsigned int eth_hdr = 14;
	const unsigned int fcs_len = 4;
	const unsigned int rwt_limit = 1536;
	const unsigned int gmac_buf = 1598;

	unsigned int pon_mtu = ip_mtu + ppp_hdr + pppoe_hdr;
	unsigned int single_vlan_mtu = pon_mtu + ctag_len;
	unsigned int eth0_mtu = single_vlan_mtu + stag_len;
	unsigned int single_l2_fcs = eth_hdr + ctag_len + pon_mtu + fcs_len;
	unsigned int single_with_cputag_fcs = single_l2_fcs + RTL8_4_TAG_LEN;
	unsigned int single_with_cputag_nofcs = single_with_cputag_fcs - fcs_len;
	unsigned int double_with_cputag_fcs = single_with_cputag_fcs + stag_len;

	assert(pon_mtu == 1508);
	assert(single_vlan_mtu == 1512);
	assert(eth0_mtu == 1516);
	assert(single_l2_fcs == 1530);
	assert(single_with_cputag_nofcs == 1534);
	assert(single_with_cputag_nofcs <= rwt_limit);
	assert(single_with_cputag_fcs == 1538);
	assert(single_with_cputag_fcs == rwt_limit + 2);
	assert(double_with_cputag_fcs == 1542);
	assert(double_with_cputag_fcs <= gmac_buf);
}

int main(void)
{
	/* Verify driver bit constants align with cputag-rtl9607c.csv */
	assert(RTL8_4_KEEP == CSV_TX_TAG2_KEEP);
	assert(RTL8_4_LEARN_DIS == CSV_TX_TAG2_DISLRN);
	assert(RTL8_4AP_PSEL == CSV_TX_TAG2_CPUTAG_PSEL);
	assert(RTL8_4AP_DIRTX == CSV_TX_TAG2_L34_KEEP);
	assert(RTL8_4_TAG_LEN == 8);
	assert(_test_param_pon_tx_tag2 == &pon_tx_tag2);
	assert(_test_perm_pon_tx_tag2 == 0600);
	assert(_test_desc_pon_tx_tag2 != NULL);
	assert(pon_tx_tag2 == 0x00b2);

	const struct tag2_expect matrix[] = {
		/* { val, aspri, pri, keep, dislrn, psel, l34_keep } */
		{ 0x00b2, 0, 0, 1, 1, 1, 1 },
		{ 0x00a2, 0, 0, 1, 1, 0, 1 },
		{ 0x0090, 0, 0, 1, 0, 1, 0 },
		{ 0x0032, 0, 0, 0, 1, 1, 1 },
		{ 0x0000, 0, 0, 0, 0, 0, 0 },
		{ 0x0f90, 1, 7, 1, 0, 1, 0 },
	};
	const u16 vlans[] = { 202, 1831 };
	const u16 pppoe_types[] = { ETH_P_PPP_DISC, ETH_P_PPP_SES };

	for (size_t i = 0; i < sizeof(matrix) / sizeof(matrix[0]); i++) {
		check_tag2_bits(&matrix[i]);
		pon_tx_tag2 = matrix[i].val;
		u16 expect_pon = IS_ENABLED(CONFIG_PON_RTL9603D) ? matrix[i].val : 0x00a2;

		for (size_t v = 0; v < sizeof(vlans) / sizeof(vlans[0]); v++) {
			for (size_t p = 0; p < sizeof(pppoe_types) / sizeof(pppoe_types[0]); p++) {
				/* Port 5 (PON): single-port mask */
				check_wire_frame(BIT(RTL9607C_PON_PORT), vlans[v],
						 pppoe_types[p], 0x0420, expect_pon);
				/* Port 9 (CPU): pmask_high=2 -> tag16[2] bit 14 */
				check_wire_frame(BIT(RTL9607C_CPU_PORT), vlans[v],
						 pppoe_types[p], 0x0400, 0x40a2);
				/* Multi-port masks never use pon_tx_tag2 */
				check_wire_frame(BIT(RTL9607C_PON_PORT) | BIT(0), vlans[v],
						 pppoe_types[p], 0x0421, 0x00a2);
				check_wire_frame(BIT(RTL9607C_PON_PORT) | BIT(RTL9607C_CPU_PORT),
						 vlans[v], pppoe_types[p], 0x0420, 0x40a2);
			}
		}
	}

	/* Port 8 and port 10 high portmask packing (tag16[2] bits 15:13) */
	pon_tx_tag2 = 0x0f90;
	check_wire_frame(BIT(8), 202, ETH_P_PPP_SES, 0x0400, 0x20a2);
	check_wire_frame(BIT(10), 1831, ETH_P_PPP_DISC, 0x0400, 0x80a2);

	/* Adversarial high-bit overlap check for debug param on port 5 */
	pon_tx_tag2 = 0xe000;
	check_wire_frame(BIT(RTL9607C_PON_PORT), 202, ETH_P_PPP_SES, 0x0420,
			 IS_ENABLED(CONFIG_PON_RTL9603D) ? 0xe000 : 0x00a2);

	test_rx_bitfields();
	test_rfc4638_frame_math();
	assert(warn_count == 0);
	return 0;
}
"""


def extract_read_tag_fn(src: str) -> str:
    fn_m = re.search(
        r"static int rtl8_4ap_read_tag\(.*?\n\}",
        src,
        re.DOTALL,
    )
    if not fn_m:
        raise AssertionError("rtl8_4ap_read_tag function not found")
    return fn_m.group(0)


class TagRtl84apAdversarialTest(unittest.TestCase):
    def test_adversarial_cputag_bitfields_and_rfc4638(self):
        cc = shutil.which("cc") or shutil.which("gcc")
        self.assertIsNotNone(cc, "host C compiler (cc/gcc) not found")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tag_f = make_stub_ow(root, CLEAN_FIXTURE)
            run_patch(root)
            patched = tag_f.read_text(encoding="utf-8")
            defs, param_block, write_tag_fn = extract_c_parts(patched)
            rx_defs = [
                line
                for line in patched.splitlines()
                if re.match(
                    r"#define\s+(RTL8_4_RX_SOURCE_PORT|RTL8_4AP_RX_STREAM_ID)\b",
                    line,
                )
            ]
            read_tag_fn = extract_read_tag_fn(patched)
            c_code = (
                ADVERSARIAL_HARNESS_TMPL.replace(
                    "{defs}", defs + "\n" + "\n".join(rx_defs)
                )
                .replace("{param_block}", param_block)
                .replace("{write_tag_fn}", write_tag_fn)
                .replace("{read_tag_fn}", read_tag_fn)
            )
            c_file = root / "test_tag_adv.c"
            bin_file = root / "test_tag_adv"
            c_file.write_text(c_code, encoding="utf-8")
            for cfg in ("1", "0"):
                subprocess.run(
                    [
                        cc,
                        "-Wall",
                        "-Wextra",
                        "-Werror",
                        "-Wno-unused-parameter",
                        "-O2",
                        f"-DCONFIG_PON_RTL9603D={cfg}",
                        str(c_file),
                        "-o",
                        str(bin_file),
                    ],
                    check=True,
                )
                subprocess.run([str(bin_file)], check=True)


if __name__ == "__main__":
    unittest.main()
