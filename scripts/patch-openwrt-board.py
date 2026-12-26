#!/usr/bin/env python3
"""Patch OpenWrt realtek/rtl960x for Netlink HG323DAC v4.1 (idempotent)."""
import pathlib
import re
import sys

if len(sys.argv) != 2:
    raise SystemExit("usage: patch-openwrt-board.py <openwrt-dir>")

ow = pathlib.Path(sys.argv[1])

# 1. 02_network: br-lan gets lan1 + lan2 (pon0 stays standalone).
net_f = ow / "target/linux/realtek/base-files/etc/board.d/02_network"
ns = net_f.read_text()
if "netlink,hg323dac-v41" not in ns:
    anchor = "\talphion,asee-1447|\\"
    assert anchor in ns, f"anchor not found in {net_f}"
    ns = ns.replace(anchor, "\talphion,asee-1447|\\\n\tnetlink,hg323dac-v41|\\", 1)
    net_f.write_text(ns)
    print(f"Patched {net_f}")
else:
    print(f"Already patched {net_f}")

# 2. platform.sh: RAM-boot write guard + single-slot raw kernel / UBI upgrade.
plat_f = ow / "target/linux/realtek/base-files/lib/upgrade/platform.sh"
ps = plat_f.read_text()
if "netlink,hg323dac-v41" not in ps:
    chk_anchor = "\talphion,asee-1447)\n\t\talphion_asee1447_check_slot || return 1\n\t\t;;"
    chk_add = """\tnetlink,hg323dac-v41)
\t\tif [ "$(rootfs_type)" = "tmpfs" ]; then
\t\t\techo "netlink,hg323dac-v41: running from RAM initramfs; refusing implicit flash write." >&2
\t\t\techo "Verify k0 write compatibility first or follow docs/PHASE3_INSTALL.md (override with -F)." >&2
\t\t\treturn 1
\t\tfi
\t\t;;"""
    assert chk_anchor in ps, f"check anchor not found in {plat_f}"
    ps = ps.replace(chk_anchor, chk_anchor + "\n" + chk_add, 1)

    upg_anchor = "\talphion,asee-1447|\\\n\teltex,rg-5520)"
    upg_add = """\tnetlink,hg323dac-v41)
\t\tCI_KERNPART="kernel"
\t\tCI_UBIPART="ubi"
\t\tCI_ROOTPART="rootfs"
\t\tnand_do_upgrade "$1"
\t\t;;"""
    assert upg_anchor in ps, f"upgrade anchor not found in {plat_f}"
    ps = ps.replace(upg_anchor, upg_add + "\n" + upg_anchor, 1)
    plat_f.write_text(ps)
    print(f"Patched {plat_f}")
else:
    print(f"Already patched {plat_f}")

# 3. rtl960x_dsa.c: allow port 5 (PON SerDes) internal 1000FD + enable RTL9607C OAM trap on port 5.
dsa_f = ow / "target/linux/realtek/files-6.18/drivers/net/dsa/rtl960x/rtl960x_dsa.c"
if dsa_f.is_file():
    ds = dsa_f.read_text()
    if "CONFIG_PON_RTL9603D" not in ds:
        setup_anchor = "\tret = rtl960x_vlan_setup(ds);\n\tif (ret)\n\t\treturn ret;"
        setup_add = """\t/* RTL9607C IEEE 802.3ah OAM (01:80:c2:00:00:02) trap to CPU on PON port 5. */
\tif (IS_ENABLED(CONFIG_PON_RTL9603D)) {
\t\tret = regmap_write(priv->map, 0x1c0cc, 0x1f); /* RMA_CTRL02 */
\t\tif (ret)
\t\t\tdev_warn(priv->dev, "PON RMA_CTRL02 write failed: %pe\\n", ERR_PTR(ret));
\t\tregmap_set_bits(priv->map, 0x170f4, BIT(5)); /* OAM_P_EN */
\t\tregmap_clear_bits(priv->map, 0x170ec, 0x3U << (2U * 5U)); /* OAM_P_CTRL_0 */
\t\tregmap_clear_bits(priv->map, 0x170f0, BIT(5)); /* OAM_P_CTRL_1 */
\t\tregmap_update_bits(priv->map, 0x1c2ec, GENMASK(2, 0), 7); /* OAM_CTRL_0 */
\t}"""
        assert setup_anchor in ds, f"setup anchor not found in {dsa_f}"
        ds = ds.replace(setup_anchor, setup_anchor + "\n\n" + setup_add, 1)

        caps_anchor = "\tcase 9:\n\tcase 10:"
        caps_new = "\tcase 5:\n\t\tif (!IS_ENABLED(CONFIG_PON_RTL9603D))\n\t\t\tbreak;\n\t\t__set_bit(PHY_INTERFACE_MODE_INTERNAL,\n\t\t\t  config->supported_interfaces);\n\t\tconfig->mac_capabilities = MAC_1000FD;\n\t\tbreak;\n\n\tcase 9:\n\tcase 10:"
        assert caps_anchor in ds, f"caps anchor not found in {dsa_f}"
        ds = ds.replace(caps_anchor, caps_new, 1)
        dsa_f.write_text(ds)
        print(f"Patched {dsa_f}")
    else:
        print(f"Already patched {dsa_f}")

# 4. tag_rtl8_4ap.c: RTL9607C PON port 5 TX tag word 2 module_param pon_tx_tag2 (default 0x00b2: KEEP|LEARN_DIS|DIRTX|PSEL) + RX dispatch to rtl960x_pon_rx_dispatch.
tag_f = ow / "target/linux/realtek/files-6.18/net/dsa/tag_rtl8_4ap.c"
if tag_f.is_file():
    ts = tag_f.read_text()
    inc_anchor = "#include <linux/etherdevice.h>"
    pon_param = """static unsigned short pon_tx_tag2 = RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX | RTL8_4AP_PSEL;
module_param(pon_tx_tag2, ushort, 0600);
MODULE_PARM_DESC(pon_tx_tag2, "RTL9607C PON port 5 TX CPU tag word 2 (default 0x00b2)");"""
    wt_anchor = "static void rtl8_4ap_write_tag(struct sk_buff *skb, struct net_device *dev,\n\t\t\t       void *tag)"
    tx_new = """\tif (IS_ENABLED(CONFIG_PON_RTL9603D) && pmask == BIT(RTL9607C_PON_PORT))
\t\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |
\t\t\t\t pon_tx_tag2);
\telse
\t\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |
\t\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX);"""
    tx_old_psel = "\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |\n\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX |\n\t\t\t ((IS_ENABLED(CONFIG_PON_RTL9603D) && pmask == BIT(RTL9607C_PON_PORT)) ?\n\t\t\t  RTL8_4AP_PSEL : 0));"
    tx_old_nold = """\tif (IS_ENABLED(CONFIG_PON_RTL9603D) && pmask == BIT(RTL9607C_PON_PORT))
\t\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |
\t\t\t\t RTL8_4_KEEP | RTL8_4AP_PSEL);
\telse
\t\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |
\t\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX);"""
    has_modparam_inc = ("#include <linux/moduleparam.h>" in ts or
                        "#include <linux/module.h>" in ts)
    if "rtl960x_pon_rx_dispatch" not in ts:
        inc_add = inc_anchor
        if not has_modparam_inc:
            inc_add += "\n#include <linux/moduleparam.h>"
        inc_add += "\n#if IS_ENABLED(CONFIG_PON_RTL9603D)\n#include <linux/rtl960x_pon_rx.h>\n#endif"
        assert inc_anchor in ts, f"inc anchor not found in {tag_f}"
        ts = ts.replace(inc_anchor, inc_add, 1)

        def_anchor = "#define RTL8_4AP_DIRTX\t\t\tBIT(1)"
        def_add = def_anchor + "\n#define RTL8_4AP_PSEL\t\t\tBIT(4)\n#define RTL9607C_PON_PORT\t\t5"
        assert def_anchor in ts, f"def anchor not found in {tag_f}"
        ts = ts.replace(def_anchor, def_add, 1)

        rx_def_anchor = "#define RTL8_4_RX_SOURCE_PORT\t\tGENMASK(3, 0)"
        rx_def_add = rx_def_anchor + "\n#define RTL8_4AP_RX_STREAM_ID\t\tGENMASK(12, 6)"
        assert rx_def_anchor in ts, f"rx def anchor not found in {tag_f}"
        ts = ts.replace(rx_def_anchor, rx_def_add, 1)

        assert wt_anchor in ts, f"write_tag anchor not found in {tag_f}"
        ts = ts.replace(wt_anchor, pon_param + "\n\n" + wt_anchor, 1)

        tx_anchor = "\ttag16[2] = htons(FIELD_PREP(RTL8_4AP_TX_PORTMASK_HIGH, pmask_high) |\n\t\t\t RTL8_4_LEARN_DIS | RTL8_4_KEEP | RTL8_4AP_DIRTX);"
        assert tx_anchor in ts, f"tx anchor not found in {tag_f}"
        ts = ts.replace(tx_anchor, tx_new, 1)

        sig_old = "static int rtl8_4ap_read_tag(struct sk_buff *skb, struct net_device *dev,\n\t\t\t     void *tag)"
        sig_new = "static int rtl8_4ap_read_tag(struct sk_buff *skb, struct net_device *dev,\n\t\t\t     void *tag, u8 *out_port, u8 *out_sid, u8 *out_reason)"
        assert sig_old in ts, f"read_tag sig not found in {tag_f}"
        ts = ts.replace(sig_old, sig_new, 1)

        port_old = "\tport = FIELD_GET(RTL8_4_RX_SOURCE_PORT, ntohs(tag16[2]));"
        port_new = port_old + "\n\t*out_port = port;\n\t*out_sid = FIELD_GET(RTL8_4AP_RX_STREAM_ID, ntohs(tag16[2]));\n\t*out_reason = reason;"
        assert port_old in ts, f"port anchor not found in {tag_f}"
        ts = ts.replace(port_old, port_new, 1)

        warn_old = '\t\tdev_warn_ratelimited(&dev->dev, "Unknown reason code: %d\\n", reason);'
        warn_new = '\t\tif (!(IS_ENABLED(CONFIG_PON_RTL9603D) && port == RTL9607C_PON_PORT))\n\t\t\tdev_warn_ratelimited(&dev->dev, "Unknown reason code: %d\\n", reason);'
        assert warn_old in ts, f"warn anchor not found in {tag_f}"
        ts = ts.replace(warn_old, warn_new, 1)

        rcv_old = """static struct sk_buff *rtl8_4ap_tag_rcv(struct sk_buff *skb,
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
}"""
        rcv_new = """static struct sk_buff *rtl8_4ap_tag_rcv(struct sk_buff *skb,
\t\t\t\t\tstruct net_device *dev)
{
\tu8 port = 0, stream_id = 0, reason = 0;

\tif (unlikely(!pskb_may_pull(skb, RTL8_4_TAG_LEN)))
\t\treturn NULL;

\tif (unlikely(rtl8_4ap_read_tag(skb, dev, dsa_etype_header_pos_rx(skb),
\t\t\t\t       &port, &stream_id, &reason)))
\t\treturn NULL;

\t/* Remove tag and recalculate checksum */
\tskb_pull_rcsum(skb, RTL8_4_TAG_LEN);

\tdsa_strip_etype_header(skb, RTL8_4_TAG_LEN);

#if IS_ENABLED(CONFIG_PON_RTL9603D)
\tif (port == RTL9607C_PON_PORT && rtl960x_pon_rx_dispatch(skb, port, stream_id, reason))
\t\treturn NULL;
#endif

\treturn skb;
}"""
        assert rcv_old in ts, f"rcv block not found in {tag_f}"
        ts = ts.replace(rcv_old, rcv_new, 1)
        tag_f.write_text(ts)
        print(f"Patched {tag_f}")
    elif "pon_tx_tag2" not in ts or not has_modparam_inc:
        changed = False
        if not has_modparam_inc:
            assert inc_anchor in ts, f"inc anchor not found in {tag_f}"
            ts = ts.replace(inc_anchor, inc_anchor + "\n#include <linux/moduleparam.h>", 1)
            changed = True
        if "static unsigned short pon_tx_tag2 =" not in ts:
            assert wt_anchor in ts, f"write_tag anchor not found in {tag_f}"
            ts = ts.replace(wt_anchor, pon_param + "\n\n" + wt_anchor, 1)
            changed = True
        if tx_new not in ts:
            if tx_old_psel in ts:
                ts = ts.replace(tx_old_psel, tx_new, 1)
            elif tx_old_nold in ts:
                ts = ts.replace(tx_old_nold, tx_new, 1)
            else:
                raise AssertionError(f"TX tag anchor not found in {tag_f}")
            changed = True
        if changed:
            tag_f.write_text(ts)
            print(f"Added pon_tx_tag2 module_param to {tag_f}")
    else:
        print(f"Already patched {tag_f}")

# 5. rtl960x/config-6.18: enable PON + GN25L95 + RTL9603D/9607C EPON driver (safe bench defaults).
kcfg_f = ow / "target/linux/realtek/rtl960x/config-6.18"
if kcfg_f.is_file():
    ks = kcfg_f.read_text()
    pon_config = """CONFIG_PON=y
CONFIG_PON_GN25L95=y
# CONFIG_PON_GN25L95_STORE is not set
# CONFIG_PON_OMCI_INJECT is not set
CONFIG_PON_RTL9603D=y
# CONFIG_PON_SIM is not set
"""
    # Drop all previous definitions, including conflicting duplicates.
    pon_symbols = set(re.findall(r"CONFIG_\w+", pon_config))
    keep = []
    for line in ks.splitlines():
        setting = re.match(r"^(?:# )?(CONFIG_\w+)(?:=| is not set$)", line.strip())
        if not setting or setting[1] not in pon_symbols:
            keep.append(line)
    patched = "\n".join([*keep, pon_config])
    if patched != ks:
        kcfg_f.write_text(patched)
        print(f"Patched {kcfg_f}")
    else:
        print(f"Already patched {kcfg_f}")

# 6. realtek-thermal.c: decode signed 19-bit Q8.10 fixed-point to millidegrees C + expose THERMAL_STS_1..4 RO sysfs attrs.
thermal_f = ow / "target/linux/realtek/files-6.18/drivers/thermal/realtek-thermal.c"
if thermal_f.is_file():
    tms = thermal_f.read_text()
    if "rtl9607_decode_mc" not in tms:
        inc_anchor = "#include <linux/regmap.h>"
        inc_new = inc_anchor + "\n#include <linux/sysfs.h>"
        assert inc_anchor in tms, f"regmap include anchor not found in {thermal_f}"
        tms = tms.replace(inc_anchor, inc_new, 1)

        def_anchor = "#define RTL9607_TEMP_OUT_FLOAT\t\tGENMASK(9, 0)"
        def_new = """#define RTL9607_THERMAL_STS_1\t\t0x17c
#define RTL9607_THERMAL_STS_2\t\t0x180
#define RTL9607_THERMAL_STS_3\t\t0x184
#define RTL9607_THERMAL_STS_4\t\t0x188
#define RTL9607_TEMP_OUT_FLOAT\t\tGENMASK(9, 0)
#define RTL9607_TEMP_FRAC_BITS\t\t10U
#define RTL9607_TEMP_TWO_COMP_BASE\tBIT(19)
#define RTL9607_ADC_OUT_MASK\t\tGENMASK(21, 0)
#define RTL9607_PWRON_OUT_MASK\t\tGENMASK(21, 0)
#define RTL9607_PWRON_HIGH_MASK\t\tGENMASK(21, 19)
#define RTL9607_PWRON_RDY\t\tBIT(22)"""
        assert def_anchor in tms, f"RTL9607 define anchor not found in {thermal_f}"
        tms = tms.replace(def_anchor, def_new, 1)

        chip_struct_old = """struct realtek_thermal_chip {
\tconst struct thermal_zone_device_ops *ops;
\tint (*init)(struct regmap *regmap);
};"""
        chip_struct_new = """struct realtek_thermal_chip {
\tconst struct thermal_zone_device_ops *ops;
\tint (*init)(struct regmap *regmap);
\tconst struct attribute_group *attr_group;
};"""
        assert chip_struct_old in tms, f"chip struct anchor not found in {thermal_f}"
        tms = tms.replace(chip_struct_old, chip_struct_new, 1)

        fn_old = """static int rtl9607_get_temp(struct thermal_zone_device *tz, int *res)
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
}"""
        fn_new = """static int rtl9607_decode_mc(u32 raw)
{
\tu32 mag = raw & RTL9607_TEMP_OUT_MASK;
\tbool neg = !!(mag & RTL9607_TEMP_OUT_SIGN);
\tu32 int_part, frac_part;
\tint mc;

\tif (neg)
\t\tmag = RTL9607_TEMP_TWO_COMP_BASE - mag;

\tint_part = mag >> RTL9607_TEMP_FRAC_BITS;
\tfrac_part = mag & RTL9607_TEMP_OUT_FLOAT;
\tmc = (int)(int_part * MILLIDEGREE_PER_DEGREE +
\t\t   ((frac_part * MILLIDEGREE_PER_DEGREE) >> RTL9607_TEMP_FRAC_BITS));
\treturn neg ? -mc : mc;
}

static int rtl9607_get_temp(struct thermal_zone_device *tz, int *res)
{
\tstruct realtek_thermal_priv *priv = thermal_zone_device_priv(tz);
\tint offset = thermal_zone_get_offset(tz);
\tint slope = thermal_zone_get_slope(tz);
\tint temp;
\tu32 val;
\tint ret;

\tret = regmap_read(priv->regmap, RTL9607_THERMAL_STS_0, &val);
\tif (ret)
\t\treturn ret;

\ttemp = rtl9607_decode_mc(val);
\t/* rtl960x.dtsi sets coefficients = <1000 0> for legacy integer-degree output. */
\tif (slope == MILLIDEGREE_PER_DEGREE)
\t\tslope = 1;
\tif (check_mul_overflow(temp, slope, &temp) ||
\t    check_add_overflow(temp, offset, &temp))
\t\treturn -ERANGE;

\t*res = temp;
\treturn 0;
}

static ssize_t rtl9607_read_sts_mc(struct device *dev, u32 reg, char *buf)
{
\tstruct realtek_thermal_priv *priv = dev_get_drvdata(dev);
\tu32 val;
\tint ret;

\tret = regmap_read(priv->regmap, reg, &val);
\tif (ret)
\t\treturn ret;

\treturn sysfs_emit(buf, "%d\\n", rtl9607_decode_mc(val));
}

static ssize_t adc_raw_show(struct device *dev, struct device_attribute *attr,
\t\t\t    char *buf)
{
\tstruct realtek_thermal_priv *priv = dev_get_drvdata(dev);
\tu32 val;
\tint ret;

\t(void)attr;
\tret = regmap_read(priv->regmap, RTL9607_THERMAL_STS_1, &val);
\tif (ret)
\t\treturn ret;

\treturn sysfs_emit(buf, "%u\\n", (u32)FIELD_GET(RTL9607_ADC_OUT_MASK, val));
}
static DEVICE_ATTR_RO(adc_raw);

static ssize_t tm_max_mc_show(struct device *dev, struct device_attribute *attr,
\t\t\t      char *buf)
{
\t(void)attr;
\treturn rtl9607_read_sts_mc(dev, RTL9607_THERMAL_STS_2, buf);
}
static DEVICE_ATTR_RO(tm_max_mc);

static ssize_t tm_min_mc_show(struct device *dev, struct device_attribute *attr,
\t\t\t      char *buf)
{
\t(void)attr;
\treturn rtl9607_read_sts_mc(dev, RTL9607_THERMAL_STS_3, buf);
}
static DEVICE_ATTR_RO(tm_min_mc);

static ssize_t pwron_rdy_show(struct device *dev, struct device_attribute *attr,
\t\t\t      char *buf)
{
\tstruct realtek_thermal_priv *priv = dev_get_drvdata(dev);
\tu32 val;
\tint ret;

\t(void)attr;
\tret = regmap_read(priv->regmap, RTL9607_THERMAL_STS_4, &val);
\tif (ret)
\t\treturn ret;

\treturn sysfs_emit(buf, "%u\\n", (val & RTL9607_PWRON_RDY) ? 1U : 0U);
}
static DEVICE_ATTR_RO(pwron_rdy);

static ssize_t pwron_raw_show(struct device *dev, struct device_attribute *attr,
\t\t\t      char *buf)
{
\tstruct realtek_thermal_priv *priv = dev_get_drvdata(dev);
\tu32 val;
\tint ret;

\t(void)attr;
\tret = regmap_read(priv->regmap, RTL9607_THERMAL_STS_4, &val);
\tif (ret)
\t\treturn ret;

\treturn sysfs_emit(buf, "%u\\n", (u32)FIELD_GET(RTL9607_PWRON_OUT_MASK, val));
}
static DEVICE_ATTR_RO(pwron_raw);

static ssize_t pwron_mc_show(struct device *dev, struct device_attribute *attr,
\t\t\t     char *buf)
{
\tstruct realtek_thermal_priv *priv = dev_get_drvdata(dev);
\tu32 val;
\tint ret;

\t(void)attr;
\tret = regmap_read(priv->regmap, RTL9607_THERMAL_STS_4, &val);
\tif (ret)
\t\treturn ret;
\tif (!(val & RTL9607_PWRON_RDY))
\t\treturn -EAGAIN;
\tif (val & RTL9607_PWRON_HIGH_MASK)
\t\treturn -ERANGE;

\treturn sysfs_emit(buf, "%d\\n", rtl9607_decode_mc(val));
}
static DEVICE_ATTR_RO(pwron_mc);

static struct attribute *rtl9607_thermal_attrs[] = {
\t&dev_attr_adc_raw.attr,
\t&dev_attr_tm_max_mc.attr,
\t&dev_attr_tm_min_mc.attr,
\t&dev_attr_pwron_rdy.attr,
\t&dev_attr_pwron_raw.attr,
\t&dev_attr_pwron_mc.attr,
\tNULL,
};

static const struct attribute_group rtl9607_thermal_group = {
\t.attrs = rtl9607_thermal_attrs,
};"""
        assert fn_old in tms, f"rtl9607_get_temp anchor not found in {thermal_f}"
        tms = tms.replace(fn_old, fn_new, 1)

        chip_old = """static const struct realtek_thermal_chip rtl9607_chip = {
\t.ops = &rtl9607_ops,
\t.init = rtl9607_thermal_init
};"""
        chip_new = """static const struct realtek_thermal_chip rtl9607_chip = {
\t.ops = &rtl9607_ops,
\t.init = rtl9607_thermal_init,
\t.attr_group = &rtl9607_thermal_group,
};"""
        assert chip_old in tms, f"rtl9607_chip anchor not found in {thermal_f}"
        tms = tms.replace(chip_old, chip_new, 1)

        probe_old = """\tpriv->regmap = regmap;

\tret = chip->init(priv->regmap);
\tif (ret)
\t\treturn ret;

\ttzdev = devm_thermal_of_zone_register(dev, 0, priv, chip->ops);"""
        probe_new = """\tpriv->regmap = regmap;
\tplatform_set_drvdata(pdev, priv);

\tret = chip->init(priv->regmap);
\tif (ret)
\t\treturn ret;

\tif (chip->attr_group) {
\t\tret = devm_device_add_group(dev, chip->attr_group);
\t\tif (ret)
\t\t\treturn ret;
\t}

\ttzdev = devm_thermal_of_zone_register(dev, 0, priv, chip->ops);"""
        assert probe_old in tms, f"probe anchor not found in {thermal_f}"
        tms = tms.replace(probe_old, probe_new, 1)

        thermal_f.write_text(tms)
        print(f"Patched {thermal_f}")
    else:
        print(f"Already patched {thermal_f}")
