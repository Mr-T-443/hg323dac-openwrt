#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OW_DIR="${1:-${REPO_ROOT}/openwrt}"
CONFIG_FILE="${2:-hg323dac-router-base.config}"

test -d "${OW_DIR}/target/linux/realtek" || {
  echo "ERROR: OpenWrt tree not found at ${OW_DIR}" >&2
  exit 1
}

# Verify oamd UAPI header matches kernel header
cmp -s \
  "${REPO_ROOT}/openwrt-port/target/linux/realtek/files-6.18/include/uapi/linux/rtl9603d_epon.h" \
  "${REPO_ROOT}/openwrt-port/package/oamd/src/rtl9603d_epon.h"

cp -r "${REPO_ROOT}/openwrt-port/target/linux/realtek/"* "${OW_DIR}/target/linux/realtek/"
rm -rf "${OW_DIR}/package/oamd" "${OW_DIR}/package/utils/pon-track"
cp -r "${REPO_ROOT}/openwrt-port/package/oamd" "${OW_DIR}/package/oamd"
mkdir -p "${OW_DIR}/package/utils"
cp -r "${REPO_ROOT}/openwrt-port/package/utils/pon-track" "${OW_DIR}/package/utils/pon-track"

python3 "${REPO_ROOT}/scripts/patch-openwrt-board.py" "${OW_DIR}"

MK="${OW_DIR}/target/linux/realtek/image/rtl960x.mk"
if ! grep -q '^define Device/netlink_hg323dac-v41$' "${MK}"; then
  cat >> "${MK}" <<'MK_EOF'

define Device/netlink_hg323dac-v41
  SOC := rtl9607
  DEVICE_VENDOR := Netlink
  DEVICE_MODEL := HG323DAC
  DEVICE_VARIANT := v4.1
  BLOCKSIZE := 128k
  PAGESIZE := 2048
  KERNEL_SIZE := 5m
  IMAGE_SIZE := 109m
  $(Device/kernel-lzma)
  KERNEL := $$(KERNEL) | check-size $$(KERNEL_SIZE)
  IMAGE/sysupgrade.bin := append-rootfs | pad-rootfs | sysupgrade-tar rootfs=$$$$@ | append-metadata
endef
TARGET_DEVICES += netlink_hg323dac-v41
MK_EOF
fi

# Minimal feed update: only packages feed is needed (iperf3 + i2c-tools).
if [ ! -f "${OW_DIR}/feeds/packages/utils/i2c-tools/Makefile" ]; then
  (cd "${OW_DIR}" && ./scripts/feeds update packages)
else
  (cd "${OW_DIR}" && ./scripts/feeds update -i)
fi
(cd "${OW_DIR}" && ./scripts/feeds install -p packages iperf3 i2c-tools)
python3 "${REPO_ROOT}/openwrt-port/package/utils/i2c-tools-min/strip-python.py" \
  "${OW_DIR}/feeds/packages/utils/i2c-tools/Makefile"

# Keep cached host tools/toolchain stamps valid across fresh git checkouts.
if [ -d "${OW_DIR}/staging_dir/host/stamp" ] && [ -x "${OW_DIR}/staging_dir/host/bin/ccache" ] \
   && ls "${OW_DIR}"/staging_dir/toolchain-*/stamp/.* 1>/dev/null 2>&1; then
  echo "Restored host+toolchain cache detected; aligning tools/toolchain mtimes"
  find "${OW_DIR}/tools" "${OW_DIR}/toolchain" -exec touch -h -d '2020-01-01 00:00:00 UTC' {} +
fi

cp "${REPO_ROOT}/openwrt-port/config/${CONFIG_FILE}" "${OW_DIR}/.config"
printf 'CONFIG_DEVEL=y\nCONFIG_CCACHE=y\n' >> "${OW_DIR}/.config"
make -C "${OW_DIR}" defconfig

# Enforce safety invariants
grep -q '^CONFIG_TARGET_realtek_rtl960x_DEVICE_netlink_hg323dac-v41=y' "${OW_DIR}/.config" || {
  echo "ERROR: target device netlink_hg323dac-v41 not selected after defconfig!" >&2
  exit 1
}
if grep -q '^CONFIG_PACKAGE_libopenssl=y' "${OW_DIR}/.config"; then
  echo "ERROR: OpenSSL unexpectedly pulled in!" >&2
  exit 1
fi
if grep -q '^CONFIG_PACKAGE_firewall=y' "${OW_DIR}/.config"; then
  echo "ERROR: legacy firewall3 unexpectedly enabled!" >&2
  exit 1
fi
if grep -q '^CONFIG_TARGET_ROOTFS_SQUASHFS=y' "${OW_DIR}/.config"; then
  grep -q '^CONFIG_PACKAGE_firewall4=y' "${OW_DIR}/.config" || {
    echo "ERROR: router SquashFS build missing firewall4!" >&2
    exit 1
  }
fi
grep -E '^(CONFIG_TARGET_realtek|CONFIG_TARGET_ROOTFS_|CONFIG_TARGET_INITRAMFS_|CONFIG_PON|CONFIG_PACKAGE_(ethtool|uboot-envtools|kmod-gpio-button-hotplug|mtd|ubi-utils|iperf3|i2c-tools|oamd|pon-track|firewall4|firewall|dnsmasq|odhcp6c|odhcpd-ipv6only|ppp|libopenssl)=)' "${OW_DIR}/.config" || true
