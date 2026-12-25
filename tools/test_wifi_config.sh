#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Offline regression suite for tools/gen_wifi_config.sh.
set -euo pipefail

cd "$(dirname "$0")/.."
gen=./tools/gen_wifi_config.sh
tmp=$(mktemp -d "${TMPDIR:-/tmp}/wifi-cfg-test.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

expect_ok() {
	local name="$1"
	shift
	local out="$tmp/$name.out"
	"$gen" "$@" >"$out" 2>"$tmp/$name.err" || fail "$name exited non-zero: $(<"$tmp/$name.err")"
}

expect_fail() {
	local name="$1"
	shift
	if "$gen" "$@" >"$tmp/$name.out" 2>"$tmp/$name.err"; then
		fail "$name unexpectedly succeeded"
	fi
}

# 1. both bands with <PSK> placeholders (no env vars)
expect_ok both_placeholder --country IN --band both --ssid2g Lab2G --ssid5g Lab5G --ch2g 6 --ht2g HT20 --ch5g 36 --ht5g VHT80
grep -q "platform/18b00000.pcie/pci0001:00/0001:00:01.0" "$tmp/both_placeholder.out" || fail "missing 2.4G PCIe path"
grep -q "platform/18b20000.pcie/pci0000:00/0000:00:01.0" "$tmp/both_placeholder.out" || fail "missing 5G PCIe path"
grep -q "htmode='VHT80'" "$tmp/both_placeholder.out" || fail "missing VHT80"
grep -q "key='<PSK>'" "$tmp/both_placeholder.out" || fail "missing <PSK> placeholder"

# 2. 2g only + HT40+ + --wmm-vo + --no-stale-radio0
expect_ok only_2g --country US --band 2g --ssid2g Test2G --ch2g 1 --ht2g HT40+ --wmm-vo --no-stale-radio0
grep -q "radio_2g" "$tmp/only_2g.out" || fail "missing radio_2g"
if grep -q "radio_5g" "$tmp/only_2g.out"; then fail "unexpected radio_5g in 2g-only mode"; fi
grep -q "VoIP WMM note" "$tmp/only_2g.out" || fail "missing --wmm-vo note"
grep -q "stale unbound radio0" "$tmp/only_2g.out" || fail "missing --no-stale-radio0 note"

# 3. 5g only + HT40+ + channel 149
expect_ok only_5g --country DE --band 5g --ssid5g Test5G --ch5g 149 --ht5g HT40+
grep -q "radio_5g" "$tmp/only_5g.out" || fail "missing radio_5g"
if grep -q "radio_2g" "$tmp/only_5g.out"; then fail "unexpected radio_2g in 5g-only mode"; fi
grep -q "channel='149'" "$tmp/only_5g.out" || fail "missing ch5g 149"

# 4. env-based PSK injection (never on argv)
TEST_PSK_2G="SyntheticTestKey2G" TEST_PSK_5G="SyntheticTestKey5G" \
	expect_ok env_psk --country IN --band both --ssid2g Env2G --ssid5g Env5G --psk2g-env TEST_PSK_2G --psk5g-env TEST_PSK_5G
grep -q "key='SyntheticTestKey2G'" "$tmp/env_psk.out" || fail "env 2G PSK missing"
grep -q "key='SyntheticTestKey5G'" "$tmp/env_psk.out" || fail "env 5G PSK missing"

# 5. Confirm zero secrets leak when env vars are NOT passed
TEST_PSK_2G="ShouldNotLeak2G" expect_ok no_leak --country IN --band both --ssid2g Safe2G --ssid5g Safe5G
if grep -q "ShouldNotLeak2G" "$tmp/no_leak.out"; then fail "secret leaked without --psk2g-env"; fi

# 6. Invalid inputs / injection cases (all must fail)
expect_fail bad_country_lower --country in --band 2g --ssid2g Test2G
expect_fail bad_country_len --country IND --band 2g --ssid2g Test2G
expect_fail bad_band --country IN --band 6g --ssid2g Test2G
expect_fail bad_ch2g_0 --country IN --band 2g --ssid2g Test2G --ch2g 0
expect_fail bad_ch2g_14 --country IN --band 2g --ssid2g Test2G --ch2g 14
expect_fail bad_ht2g_ch11 --country IN --band 2g --ssid2g Test2G --ch2g 11 --ht2g HT40+
expect_fail bad_dfs_52 --country IN --band 5g --ssid5g Test5G --ch5g 52 --ht5g HT20
expect_fail bad_dfs_100 --country IN --band 5g --ssid5g Test5G --ch5g 100 --ht5g VHT80
expect_fail bad_ch165_vht80 --country IN --band 5g --ssid5g Test5G --ch5g 165 --ht5g VHT80
expect_fail bad_ht5g --country IN --band 5g --ssid5g Test5G --ch5g 36 --ht5g VHT160
expect_fail missing_ssid2g --country IN --band 2g
expect_fail missing_ssid5g --country IN --band 5g
expect_fail inject_ssid --country IN --band 2g --ssid2g 'bad;rm -rf /'
# shellcheck disable=SC2016
expect_fail inject_tick --country IN --band 2g --ssid2g 'bad`id`'
# shellcheck disable=SC2016
expect_fail inject_dollar --country IN --band 2g --ssid2g 'bad$(id)'
expect_fail bad_env_name --country IN --band 2g --ssid2g Test2G --psk2g-env 'BAD;VAR'
expect_fail unset_env --country IN --band 2g --ssid2g Test2G --psk2g-env UNSET_TEST_PSK_XYZ
SHORT_PSK="1234567" expect_fail short_psk --country IN --band 2g --ssid2g Test2G --psk2g-env SHORT_PSK
EMPTY_PSK="" expect_fail empty_psk --country IN --band 2g --ssid2g Test2G --psk2g-env EMPTY_PSK
expect_fail unknown_flag --country IN --band 2g --ssid2g Test2G --raw-password nope
expect_fail missing_value --country

echo "PASS: test_wifi_config.sh (valid modes, env PSK, no-leak, and 21 invalid/injection cases)"
