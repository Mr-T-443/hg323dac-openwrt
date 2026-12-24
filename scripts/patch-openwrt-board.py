#!/usr/bin/env python3
"""Register netlink,hg323dac-v41 in realtek 02_network and platform.sh idempotently."""
import pathlib, sys

if len(sys.argv) != 2:
    raise SystemExit("usage: patch-openwrt-board.py <openwrt-dir>")

ow = pathlib.Path(sys.argv[1])

# 1. Patch 02_network so br-lan gets standard lan1 + lan2 (instead of default switch VLAN bridge).
net_f = ow / "target/linux/realtek/base-files/etc/board.d/02_network"
ns = net_f.read_text()
if "netlink,hg323dac-v41" not in ns:
    anchor = "\tdigisol,dg-gr6011|\\"
    assert anchor in ns, f"anchor not found in {net_f}"
    ns = ns.replace(anchor, "\tdigisol,dg-gr6011|\\\n\tnetlink,hg323dac-v41|\\", 1)
    net_f.write_text(ns)
    print(f"Patched {net_f}")
else:
    print(f"Already patched {net_f}")

# 2. Patch platform.sh:
#    - RAM-boot write guard in platform_check_image (refuse sysupgrade from tmpfs without -F;
#      credits imathanasia's guard pattern from digisol-gr6011-openwrt#1)
#    - platform_do_upgrade routes netlink,hg323dac-v41 to raw MTD 'kernel' + 'ubi' ('rootfs') via nand_do_upgrade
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
