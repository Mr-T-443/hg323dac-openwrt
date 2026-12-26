#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OW_DIR="${1:-${REPO_ROOT}/openwrt}"
CONFIG_FILE="${2:-hg323dac-gui-router.config}"

test -d "${OW_DIR}/target/linux/realtek" || {
  echo "ERROR: OpenWrt tree not found at ${OW_DIR}" >&2
  exit 1
}
test -f "${OW_DIR}/target/linux/realtek/rtl960x/config-6.18" || {
  echo "ERROR: missing rtl960x/config-6.18 for PON configuration" >&2
  exit 1
}

# Verify oamd UAPI header matches kernel header
cmp -s \
  "${REPO_ROOT}/openwrt-port/target/linux/realtek/files-6.18/include/uapi/linux/rtl9603d_epon.h" \
  "${REPO_ROOT}/openwrt-port/package/oamd/src/rtl9603d_epon.h"

cp -r "${REPO_ROOT}/openwrt-port/target/linux/realtek/"* "${OW_DIR}/target/linux/realtek/"
rm -rf "${OW_DIR}/package/oamd" "${OW_DIR}/package/utils/pon-track" "${OW_DIR}/package/utils/hg323dac-tidy"
cp -r "${REPO_ROOT}/openwrt-port/package/oamd" "${OW_DIR}/package/oamd"
mkdir -p "${OW_DIR}/package/utils"
cp -r "${REPO_ROOT}/openwrt-port/package/utils/pon-track" "${OW_DIR}/package/utils/pon-track"
cp -r "${REPO_ROOT}/openwrt-port/package/utils/hg323dac-tidy" "${OW_DIR}/package/utils/hg323dac-tidy"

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

CFG_SRC="${REPO_ROOT}/openwrt-port/config/${CONFIG_FILE}"
test -f "${CFG_SRC}" || { echo "ERROR: missing config ${CFG_SRC}" >&2; exit 1; }

# Optional Phase 6 2.4 GHz Wi-Fi (native mac80211 RTL8192FE/FR driver, GPL-2.0-only).
if grep -qE '^CONFIG_PACKAGE_kmod-rtl8192fe=[ym]' "${CFG_SRC}"; then
  rm -rf "${OW_DIR}/package/kernel/rtl8192fe"
  cp -a "${REPO_ROOT}/openwrt-port/package/kernel/rtl8192fe" "${OW_DIR}/package/kernel/rtl8192fe"
  FW_MK="${OW_DIR}/package/firmware/linux-firmware/realtek.mk"
  if ! grep -q 'Package/rtl8192fu-firmware' "${FW_MK}"; then
    (cd "${OW_DIR}" && patch -p1 --forward < "${REPO_ROOT}/openwrt-port/package/kernel/rtl8192fe/0003-linux-firmware-add-rtl8192fu-firmware.patch")
  fi
fi

# Optional Phase 6 5 GHz Wi-Fi (opt-in RTL8812FE/FR module, GPL-2.0-only).
if grep -qE '^CONFIG_PACKAGE_kmod-rtl8812fe=[ym]' "${CFG_SRC}"; then
  rm -rf "${OW_DIR}/package/kernel/rtl8812fe"
  mkdir -p "${OW_DIR}/package/kernel"
  cp -a "${REPO_ROOT}/openwrt-port/package/kernel/rtl8812fe" "${OW_DIR}/package/kernel/rtl8812fe"
fi
if [ "${CONFIG_FILE}" = "hg323dac-wifi5-test.config" ] || [ "${CONFIG_FILE}" = "hg323dac-dualband-router.config" ]; then
  echo "Staging opt-in pcie0 DTS for 5 GHz Wi-Fi build (${CONFIG_FILE})"
  DTS_DIR="${OW_DIR}/target/linux/realtek/dts"
  mv -f "${DTS_DIR}/rtl9607_netlink_hg323dac-v41.dts" "${DTS_DIR}/rtl9607_netlink_hg323dac-v41-base.dts"
  sed 's|"rtl9607_netlink_hg323dac-v41.dts"|"rtl9607_netlink_hg323dac-v41-base.dts"|' \
    "${DTS_DIR}/rtl9607_netlink_hg323dac-v41-wifi5-test.dts" \
    > "${DTS_DIR}/rtl9607_netlink_hg323dac-v41.dts"
else
  rm -f "${OW_DIR}/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-base.dts"
fi

# Feeds: packages (+ optional Phase 5 extras) + luci (when enabled).
install_if_requested() {
  local feed="$1" pkg="$2"
  if grep -qE "^CONFIG_PACKAGE_${pkg}=[ym]$" "${CFG_SRC}"; then
    (cd "${OW_DIR}" && ./scripts/feeds install -p "${feed}" "${pkg}") || {
      echo "ERROR: failed to install ${pkg} from ${feed}" >&2
      exit 1
    }
  fi
}

if [ ! -f "${OW_DIR}/feeds/packages/utils/i2c-tools/Makefile" ]; then
  (cd "${OW_DIR}" && ./scripts/feeds update packages)
else
  (cd "${OW_DIR}" && ./scripts/feeds update -i)
fi
(cd "${OW_DIR}" && ./scripts/feeds install -p packages iperf3 i2c-tools)
install_if_requested packages sqm-scripts
install_if_requested packages https-dns-proxy
install_if_requested packages chrony
if grep -q '^CONFIG_PACKAGE_mosquitto-nossl=y' "${CFG_SRC}"; then
  python3 "${REPO_ROOT}/openwrt-port/package/utils/mosquitto-min/enable-ws-mbedtls.py" \
    "${OW_DIR}/feeds/packages/net/mosquitto/Makefile"
  (cd "${OW_DIR}" && ./scripts/feeds update -i)
  (cd "${OW_DIR}" && ./scripts/feeds install -p packages mosquitto libwebsockets)
fi
python3 "${REPO_ROOT}/openwrt-port/package/utils/i2c-tools-min/strip-python.py" \
  "${OW_DIR}/feeds/packages/utils/i2c-tools/Makefile"

if grep -qE '^CONFIG_PACKAGE_luci-app-(onu|temp|sqm|https-dns-proxy)=[ym]$' "${CFG_SRC}"; then
  if [ ! -f "${OW_DIR}/feeds/luci/collections/luci-light/Makefile" ]; then
    (cd "${OW_DIR}" && ./scripts/feeds update luci)
  fi
  (cd "${OW_DIR}" && ./scripts/feeds install -p luci luci-light)
  install_if_requested luci luci-app-sqm
  install_if_requested luci luci-app-https-dns-proxy
fi

if grep -q '^CONFIG_PACKAGE_luci-app-onu=y' "${CFG_SRC}"; then
  rm -rf "${OW_DIR}/luci-app-onu-src" "${OW_DIR}/package/luci-app-onu"
  gh repo clone Mr-T-443/luci-app-onu "${OW_DIR}/luci-app-onu-src" -- --depth 1
  mkdir -p "${OW_DIR}/package/luci-app-onu"
  cp -a "${OW_DIR}/luci-app-onu-src/openwrt" "${OW_DIR}/luci-app-onu-src/src" \
        "${OW_DIR}/luci-app-onu-src/root" "${OW_DIR}/luci-app-onu-src/htdocs" \
        "${OW_DIR}/package/luci-app-onu/"
  # Avoid OpenWrt metadata.pm $srcpackage{"openwrt"} collision between multiple */openwrt/Makefile packages.
  test -s "${OW_DIR}/package/luci-app-onu/openwrt/Makefile" || { echo "ERROR: missing luci-app-onu/openwrt/Makefile" >&2; exit 1; }
  sed 's|$(CURDIR)/../|$(CURDIR)/|g' "${OW_DIR}/package/luci-app-onu/openwrt/Makefile" > "${OW_DIR}/package/luci-app-onu/Makefile"
  test -s "${OW_DIR}/package/luci-app-onu/Makefile" || { echo "ERROR: empty flattened luci-app-onu/Makefile" >&2; exit 1; }
  rm -rf "${OW_DIR}/package/luci-app-onu/openwrt"
fi

if grep -q '^CONFIG_PACKAGE_luci-app-temp=y' "${CFG_SRC}"; then
  rm -rf "${OW_DIR}/luci-app-temp-src" "${OW_DIR}/package/luci-app-temp"
  gh repo clone Mr-T-443/luci-app-temp "${OW_DIR}/luci-app-temp-src" -- --depth 1
  mkdir -p "${OW_DIR}/package/luci-app-temp"
  cp -a "${OW_DIR}/luci-app-temp-src/openwrt" "${OW_DIR}/luci-app-temp-src/src" \
        "${OW_DIR}/luci-app-temp-src/root" "${OW_DIR}/luci-app-temp-src/htdocs" \
        "${OW_DIR}/package/luci-app-temp/"
  test -s "${OW_DIR}/package/luci-app-temp/openwrt/Makefile" || { echo "ERROR: missing luci-app-temp/openwrt/Makefile" >&2; exit 1; }
  sed 's|$(CURDIR)/../|$(CURDIR)/|g' "${OW_DIR}/package/luci-app-temp/openwrt/Makefile" > "${OW_DIR}/package/luci-app-temp/Makefile"
  test -s "${OW_DIR}/package/luci-app-temp/Makefile" || { echo "ERROR: empty flattened luci-app-temp/Makefile" >&2; exit 1; }
  rm -rf "${OW_DIR}/package/luci-app-temp/openwrt"
fi

# Keep cached host tools/toolchain stamps valid across fresh git checkouts.
if [ -d "${OW_DIR}/staging_dir/host/stamp" ] && [ -x "${OW_DIR}/staging_dir/host/bin/ccache" ] \
   && ls "${OW_DIR}"/staging_dir/toolchain-*/stamp/.* 1>/dev/null 2>&1; then
  echo "Restored host+toolchain cache detected; aligning tools/toolchain mtimes"
  find "${OW_DIR}/tools" "${OW_DIR}/toolchain" -exec touch -h -d '2020-01-01 00:00:00 UTC' {} +
fi

rm -rf "${OW_DIR}/tmp/info" "${OW_DIR}/tmp/.packageinfo" "${OW_DIR}/tmp/.config-package.in"
cp "${CFG_SRC}" "${OW_DIR}/.config"
printf 'CONFIG_DEVEL=y\nCONFIG_CCACHE=y\n' >> "${OW_DIR}/.config"
make -C "${OW_DIR}" defconfig

# Enforce safety & hygiene invariants
case "${CONFIG_FILE}" in
  hg323dac-wired-router.config|hg323dac-wifi24-router.config|\
  hg323dac-dualband-router.config|hg323dac-minimal-onu.config)
    sh "${REPO_ROOT}/tools/check_release_configs.sh" --resolved "${CONFIG_FILE}" "${OW_DIR}/.config"
    ;;
esac

for req_pkg in luci-app-onu onud luci-app-temp tempd ucode-mod-socket oamd pon-track kmod-rtl8192fe kmod-rtl8812fe; do
  if grep -qE "^CONFIG_PACKAGE_${req_pkg}=[ym]" "${CFG_SRC}"; then
    grep -qE "^CONFIG_PACKAGE_${req_pkg}=[ym]" "${OW_DIR}/.config" || {
      echo "ERROR: requested package ${req_pkg} dropped during defconfig!" >&2
      exit 1
    }
  fi
done
grep -q '^CONFIG_TARGET_realtek_rtl960x_DEVICE_netlink_hg323dac-v41=y' "${OW_DIR}/.config" || {
  echo "ERROR: target device netlink_hg323dac-v41 not selected after defconfig!" >&2
  exit 1
}
for banned in libopenssl python3 python3-light firewall siproxd baresip baresip-mod-rtkfxs; do
  if grep -qE "^CONFIG_PACKAGE_${banned}=[ym]" "${CFG_SRC}" || grep -qE "^CONFIG_PACKAGE_${banned}=[ym]" "${OW_DIR}/.config"; then
    echo "ERROR: banned package ${banned} unexpectedly enabled!" >&2
    exit 1
  fi
done
if grep -q '^CONFIG_TARGET_ROOTFS_SQUASHFS=y' "${OW_DIR}/.config"; then
  grep -q '^CONFIG_PACKAGE_firewall4=y' "${OW_DIR}/.config" || {
    echo "ERROR: router SquashFS build missing firewall4!" >&2
    exit 1
  }
fi
grep -E '^(CONFIG_TARGET_realtek|CONFIG_TARGET_ROOTFS_|CONFIG_TARGET_INITRAMFS_|CONFIG_PON|CONFIG_PACKAGE_(ethtool|uboot-envtools|kmod-gpio-button-hotplug|mtd|ubi-utils|iperf3|i2c-tools|oamd|pon-track|hg323dac-tidy|firewall4|firewall|dnsmasq|odhcp6c|odhcpd-ipv6only|ppp|luci-app-onu|luci-app-temp|tempd|luci-app-firewall|sqm-scripts|kmod-sched-cake|luci-app-sqm|https-dns-proxy|luci-app-https-dns-proxy|chrony|chrony-nts|mosquitto-nossl|libwebsockets-mbedtls|libopenssl|siproxd|baresip)=)' "${OW_DIR}/.config" || true
