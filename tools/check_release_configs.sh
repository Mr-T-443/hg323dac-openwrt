#!/usr/bin/env bash
# check_release_configs.sh — Validate HG323DAC release config hardening invariants
#
# Checks all 4 release configs under openwrt-port/config/:
#   - hg323dac-wired-router.config
#   - hg323dac-wifi24-router.config
#   - hg323dac-dualband-router.config
#   - hg323dac-minimal-onu.config
#
# Usage:
#   ./tools/check_release_configs.sh              # validate repo release configs
#   ./tools/check_release_configs.sh --self-test  # run synthetic fixture tests
#   ./tools/check_release_configs.sh <dir>        # validate configs in <dir>

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CONFIG_DIR="$REPO_ROOT/openwrt-port/config"

COMMON_REQUIRED=(
	"CONFIG_TARGET_realtek=y"
	"CONFIG_TARGET_realtek_rtl960x=y"
	"CONFIG_TARGET_realtek_rtl960x_DEVICE_netlink_hg323dac-v41=y"
	"CONFIG_TARGET_ROOTFS_SQUASHFS=y"
	"CONFIG_PACKAGE_firewall4=y"
	"CONFIG_PACKAGE_oamd=y"
	"CONFIG_PACKAGE_pon-track=y"
	"CONFIG_PACKAGE_i2c-tools=y"
	"CONFIG_PACKAGE_luci-app-onu=y"
)

# Forbidden active symbol patterns (=y or =m).
FORBIDDEN_PATTERNS=(
	'^CONFIG_DEVMEM=[ym]$'
	'^CONFIG_KERNEL_DEVMEM=[ym]$'
	'^CONFIG_BUSYBOX_CONFIG_DEVMEM=[ym]$'
	'^CONFIG_KERNEL_DEBUG_INFO[^=]*=[ym]$'
	'^CONFIG_PACKAGE_libopenssl=[ym]$'
	'^CONFIG_PACKAGE_openssl-util=[ym]$'
	'^CONFIG_PACKAGE_python3[^=]*=[ym]$'
	'^CONFIG_PACKAGE_firewall=[ym]$'
	'^CONFIG_PACKAGE_fw3=[ym]$'
	'^CONFIG_PACKAGE_kmod-usb[^=]*=[ym]$'
	'^CONFIG_PACKAGE_usb[^=]*=[ym]$'
	'^CONFIG_PACKAGE_siproxd=[ym]$'
	'^CONFIG_PACKAGE_baresip[^=]*=[ym]$'
	'^CONFIG_REALTEK_RTL9603D_RTKFXS=[ym]$'
	'^CONFIG_TARGET_ROOTFS_INITRAMFS=[ym]$'
)

extra_required_for() {
	case "$1" in
		hg323dac-wired-router.config)
			printf '%s\n' \
				"CONFIG_PACKAGE_sqm-scripts=y" \
				"CONFIG_PACKAGE_kmod-sched-cake=y" \
				"CONFIG_PACKAGE_chrony=y"
			;;
		hg323dac-wifi24-router.config)
			printf '%s\n' \
				"CONFIG_PACKAGE_kmod-rtl8192fe=y" \
				"CONFIG_PACKAGE_wpad-basic-mbedtls=y" \
				"CONFIG_PACKAGE_wireless-regdb=y"
			;;
		hg323dac-dualband-router.config)
			printf '%s\n' \
				"CONFIG_PACKAGE_kmod-rtl8192fe=y" \
				"CONFIG_PACKAGE_kmod-rtl8812fe=y" \
				"CONFIG_PACKAGE_wpad-basic-mbedtls=y" \
				"CONFIG_PACKAGE_wireless-regdb=y"
			;;
		hg323dac-minimal-onu.config)
			printf '%s\n' \
				"CONFIG_PACKAGE_ubi-utils=y" \
				"CONFIG_PACKAGE_mtd=y"
			;;
	esac
}

validate_one_config() {
	local cfg_name="$1"
	local cfg_path="$2"
	local sym pat hit
	local errors=()

	if [[ ! -r "$cfg_path" ]]; then
		printf '%-36s FAIL (missing: %s)\n' "$cfg_name" "$cfg_path"
		return 1
	fi

	for sym in "${COMMON_REQUIRED[@]}"; do
		if ! grep -Fxq "$sym" "$cfg_path"; then
			errors+=("missing:$sym")
		fi
	done

	while IFS= read -r sym; do
		[[ -n "$sym" ]] || continue
		if ! grep -Fxq "$sym" "$cfg_path"; then
			errors+=("missing:$sym")
		fi
	done < <(extra_required_for "$cfg_name")

	for pat in "${FORBIDDEN_PATTERNS[@]}"; do
		hit="$(grep -En "$pat" "$cfg_path" | head -n1 || true)"
		if [[ -n "$hit" ]]; then
			errors+=("forbidden:$hit")
		fi
	done

	if [[ "${#errors[@]}" -eq 0 ]]; then
		printf '%-36s PASS\n' "$cfg_name"
		return 0
	fi
	printf '%-36s FAIL (%s)\n' "$cfg_name" "${errors[*]}"
	return 1
}

validate_dir() {
	local dir="$1"
	local names=(
		"hg323dac-wired-router.config"
		"hg323dac-wifi24-router.config"
		"hg323dac-dualband-router.config"
		"hg323dac-minimal-onu.config"
	)
	local fail=0 name

	printf '%-36s %s\n' "CONFIG" "RESULT"
	printf '%-36s %s\n' "------------------------------------" "------"
	for name in "${names[@]}"; do
		if ! validate_one_config "$name" "$dir/$name"; then
			fail=1
		fi
	done
	return "$fail"
}

write_valid_fixture() {
	local dir="$1"
	local base
	base="$(cat <<'EOF'
CONFIG_TARGET_realtek=y
CONFIG_TARGET_realtek_rtl960x=y
CONFIG_TARGET_realtek_rtl960x_DEVICE_netlink_hg323dac-v41=y
CONFIG_TARGET_ROOTFS_SQUASHFS=y
CONFIG_PACKAGE_firewall4=y
CONFIG_PACKAGE_oamd=y
CONFIG_PACKAGE_pon-track=y
CONFIG_PACKAGE_i2c-tools=y
CONFIG_PACKAGE_luci-app-onu=y
EOF
)"
	printf '%s\nCONFIG_PACKAGE_sqm-scripts=y\nCONFIG_PACKAGE_kmod-sched-cake=y\nCONFIG_PACKAGE_chrony=y\n' "$base" > "$dir/hg323dac-wired-router.config"
	printf '%s\nCONFIG_PACKAGE_kmod-rtl8192fe=y\nCONFIG_PACKAGE_wpad-basic-mbedtls=y\nCONFIG_PACKAGE_wireless-regdb=y\n' "$base" > "$dir/hg323dac-wifi24-router.config"
	printf '%s\nCONFIG_PACKAGE_kmod-rtl8192fe=y\nCONFIG_PACKAGE_kmod-rtl8812fe=y\nCONFIG_PACKAGE_wpad-basic-mbedtls=y\nCONFIG_PACKAGE_wireless-regdb=y\n' "$base" > "$dir/hg323dac-dualband-router.config"
	printf '%s\nCONFIG_PACKAGE_ubi-utils=y\nCONFIG_PACKAGE_mtd=y\n' "$base" > "$dir/hg323dac-minimal-onu.config"
}

SELF_TEST_TMP=""

run_self_test() {
	local bad_line rc
	SELF_TEST_TMP="$(mktemp -d "${TMPDIR:-/tmp}/check-release-configs.XXXXXXXX")"
	trap 'rm -rf "${SELF_TEST_TMP:-}"' EXIT
	local tmpdir="$SELF_TEST_TMP"

	# 1. Valid synthetic suite must pass.
	write_valid_fixture "$tmpdir"
	if ! validate_dir "$tmpdir" >/dev/null; then
		printf 'SELF-TEST FAIL: valid synthetic fixtures rejected\n' >&2
		exit 1
	fi

	# 2. Every forbidden symbol must be rejected.
	local bad_cases=(
		"CONFIG_DEVMEM=y"
		"CONFIG_KERNEL_DEVMEM=y"
		"CONFIG_BUSYBOX_CONFIG_DEVMEM=y"
		"CONFIG_KERNEL_DEBUG_INFO=y"
		"CONFIG_KERNEL_DEBUG_INFO_REDUCED=y"
		"CONFIG_PACKAGE_libopenssl=y"
		"CONFIG_PACKAGE_python3=y"
		"CONFIG_PACKAGE_firewall=y"
		"CONFIG_PACKAGE_fw3=y"
		"CONFIG_PACKAGE_kmod-usb-core=m"
		"CONFIG_PACKAGE_siproxd=y"
		"CONFIG_PACKAGE_baresip=y"
		"CONFIG_REALTEK_RTL9603D_RTKFXS=y"
		"CONFIG_TARGET_ROOTFS_INITRAMFS=y"
	)

	for bad_line in "${bad_cases[@]}"; do
		write_valid_fixture "$tmpdir"
		printf '%s\n' "$bad_line" >> "$tmpdir/hg323dac-wired-router.config"
		rc=0
		validate_one_config "hg323dac-wired-router.config" "$tmpdir/hg323dac-wired-router.config" >/dev/null || rc=$?
		if [[ "$rc" -eq 0 ]]; then
			printf 'SELF-TEST FAIL: forbidden symbol not caught: %s\n' "$bad_line" >&2
			exit 1
		fi
	done

	# 3. Missing required symbol must be rejected.
	write_valid_fixture "$tmpdir"
	grep -v '^CONFIG_PACKAGE_kmod-rtl8812fe=y$' "$tmpdir/hg323dac-dualband-router.config" > "$tmpdir/tmp.cfg"
	mv "$tmpdir/tmp.cfg" "$tmpdir/hg323dac-dualband-router.config"
	rc=0
	validate_one_config "hg323dac-dualband-router.config" "$tmpdir/hg323dac-dualband-router.config" >/dev/null || rc=$?
	if [[ "$rc" -eq 0 ]]; then
		printf 'SELF-TEST FAIL: missing required symbol not caught\n' >&2
		exit 1
	fi

	printf 'PASS: check_release_configs.sh --self-test (%d forbidden cases + missing required + valid set)\n' "${#bad_cases[@]}"
}

main() {
	case "${1:-}" in
		--self-test)
			run_self_test
			;;
		-h|--help)
			sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
			;;
		"")
			validate_dir "$CONFIG_DIR"
			;;
		*)
			validate_dir "$1"
			;;
	esac
}

main "$@"
