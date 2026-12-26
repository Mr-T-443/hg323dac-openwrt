#!/bin/sh
# Validate the four HG323DAC release profiles, excluding bench images.
# Usage: tools/check_release_configs.sh [config-directory]
#        tools/check_release_configs.sh --resolved PROFILE.config path/to/.config
#        tools/check_release_configs.sh --self-test
# --resolved also checks that make defconfig retained every requested package.
set -eu
export LC_ALL=C

root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
config_dir=$root/openwrt-port/config
profiles="hg323dac-wired-router.config hg323dac-wifi24-router.config
hg323dac-dualband-router.config hg323dac-minimal-onu.config"

common="ethtool uboot-envtools kmod-gpio-button-hotplug mtd ubi-utils i2c-tools \
oamd pon-track firewall4 libmnl luci-mod-admin-full luci-theme-bootstrap \
rpcd-mod-rrdns uhttpd uhttpd-mod-ubus luci-app-onu"
router="iperf3 hg323dac-tidy luci-app-firewall dnsmasq odhcp6c odhcpd-ipv6only \
ppp ppp-mod-pppoe luci-proto-ppp luci-proto-ipv6 sqm-scripts kmod-sched-cake \
luci-app-sqm https-dns-proxy luci-app-https-dns-proxy chrony"
wifi="kmod-cfg80211 kmod-mac80211 kmod-rtl8192fe wireless-regdb \
rtl8192fu-firmware wpad-basic-mbedtls iw"

validate_config() {
	case "$1" in
		hg323dac-minimal-onu.config) packages=$common ;;
		hg323dac-wired-router.config) packages="$common $router" ;;
		hg323dac-wifi24-router.config) packages="$common $router $wifi" ;;
		hg323dac-dualband-router.config) packages="$common $router $wifi kmod-rtl8812fe luci-app-temp" ;;
		*) echo "Unknown release profile $1" >&2; return 1 ;;
	esac

	awk -v profile="$1" -v packages="$packages" -v source="${3:-}" '
	function fail(reason) {
		print profile, "FAIL", reason
		errors++
	}
	function forbidden(key,    name) {
		name = tolower(key)
		if ((name ~ /^config_kernel_debug_info/ && name != "config_kernel_debug_info_none") ||
		    name ~ /^config_target_rootfs_initramfs$/ ||
		    name ~ /(_devmem$|rtkfxs)/ || name ~ /^config_(kernel_)?usb(_|$)/) return 1
		if (sub(/^config_package_/, "", name))
			return name ~ /(devmem|openssl|python|usb)/ || name ~ /^(firewall$|fw3$|siproxd$|baresip)/
		return 0
	}
	BEGIN {
		required["CONFIG_TARGET_realtek"] = 1
		required["CONFIG_TARGET_realtek_rtl960x"] = 1
		required["CONFIG_TARGET_realtek_rtl960x_DEVICE_netlink_hg323dac-v41"] = 1
		required["CONFIG_TARGET_ROOTFS_SQUASHFS"] = 1
		required["CONFIG_BUSYBOX_CUSTOM"] = 1
		n = split(packages, pkg, /[[:space:]]+/)
		for (i = 1; i <= n; i++) required["CONFIG_PACKAGE_" pkg[i]] = 1
		# Hidden options may disappear after defconfig. Require explicit
		# opt-outs in the source and reject active symbols in both files.
		if (source == "") {
			disabled["CONFIG_DEVMEM"] = 1
			disabled["CONFIG_KERNEL_DEVMEM"] = 1
			disabled["CONFIG_BUSYBOX_CONFIG_DEVMEM"] = 1
			disabled["CONFIG_KERNEL_DEBUG_INFO"] = 1
			disabled["CONFIG_TARGET_ROOTFS_INITRAMFS"] = 1
		} else {
			while ((rc = getline line < source) > 0)
				if (sub(/=y$/, "", line) && line ~ /^CONFIG_PACKAGE_/) required[line] = 1
			close(source)
			if (rc < 0) fail("unreadable profile " source)
		}
	}
	/^# CONFIG_[^ ]+ is not set$/ { key = $2; value = "n" }
	/^CONFIG_[^=]+=/ {
		key = value = $0
		sub(/=.*/, "", key)
		sub(/^[^=]*=/, "", value)
	}
	{
		if (key == "") next
		if (key in seen) fail("duplicate " key " at line " FNR)
		seen[key] = value
		if (forbidden(key) && value != "n") fail("forbidden " key " at line " FNR)
		key = ""
	}
	END {
		for (key in required)
			if (seen[key] != "y") fail("missing " key "=y")
		for (key in disabled)
			if (!(key in seen)) fail("missing explicit disable " key)
		if (errors) exit 1
		print profile, "PASS"
	}' "$2"
}

validate_dir() {
	result=0
	for profile in $profiles; do
		validate_config "$profile" "$1/$profile" || result=1
	done
	return "$result"
}

expect_failure() {
	if validate_config "$profile" "$tmp/candidate" "${2:-}" > "$tmp/result"; then
		echo "SELF-TEST FAIL accepted $1" >&2
		exit 1
	fi
	grep -Fq "$1" "$tmp/result" || { cat "$tmp/result" >&2; exit 1; }
}

self_test() {
	tmp=$(mktemp -d "${TMPDIR:-/tmp}/check-release-configs.XXXXXXXX")
	trap 'rm -rf "$tmp"' EXIT
	validate_dir "$config_dir"
	profile=hg323dac-dualband-router.config
	base=$config_dir/$profile
	for key in DEVMEM KERNEL_DEVMEM BUSYBOX_CONFIG_DEVMEM PACKAGE_devmem2 \
		KERNEL_DEBUG_INFO KERNEL_DEBUG_INFO_REDUCED PACKAGE_libopenssl3 \
		PACKAGE_openssl-util PACKAGE_wpad-openssl PACKAGE_libpython3 \
		PACKAGE_python3-light PACKAGE_firewall PACKAGE_fw3 PACKAGE_kmod-usb-core \
		PACKAGE_libusb-1.0 PACKAGE_kmod-rtkfxs REALTEK_RTL9603D_RTKFXS \
		PACKAGE_siproxd PACKAGE_baresip TARGET_ROOTFS_INITRAMFS; do
		for value in y m; do
			sed "/^# CONFIG_$key is not set$/d" "$base" > "$tmp/candidate"
			printf 'CONFIG_%s=%s\n' "$key" "$value" >> "$tmp/candidate"
			expect_failure "forbidden CONFIG_$key "
		done
	done
	for pkg in luci-app-onu luci-app-temp kmod-rtl8812fe ppp-mod-pppoe sqm-scripts; do
		sed "/^CONFIG_PACKAGE_$pkg=y$/d" "$base" > "$tmp/candidate"
		expect_failure "missing CONFIG_PACKAGE_$pkg=y"
	done
	sed '/^# CONFIG_KERNEL_DEVMEM is not set$/d' "$base" > "$tmp/candidate"
	expect_failure 'missing explicit disable CONFIG_KERNEL_DEVMEM'
	validate_config "$profile" "$tmp/candidate" "$base" >/dev/null
	cp "$base" "$tmp/candidate"
	echo '# CONFIG_PACKAGE_oamd is not set' >> "$tmp/candidate"
	expect_failure 'duplicate CONFIG_PACKAGE_oamd'
	cp "$base" "$tmp/request"
	echo 'CONFIG_PACKAGE_extra=y' >> "$tmp/request"
	cp "$base" "$tmp/candidate"
	expect_failure 'missing CONFIG_PACKAGE_extra=y' "$tmp/request"
	validate_config "$profile" "$tmp/request" "$tmp/request" >/dev/null
	echo 'PASS: check_release_configs.sh --self-test'
}

case "${1:-}" in
	--self-test) self_test ;;
	--resolved)
		[ "$#" -eq 3 ] || { echo 'Expected PROFILE.config and generated .config' >&2; exit 2; }
		validate_config "$2" "$config_dir/$2"
		validate_config "$2" "$3" "$config_dir/$2" ;;
	-h|--help) sed -n '2,6s/^# //p' "$0" ;;
	*) validate_dir "${1:-$config_dir}" ;;
esac
