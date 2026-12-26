#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Offline test suite for tools/gen_voip_qos.sh.
# Runs strictly in a temporary directory cleaned via trap; never touches router
# state or applies generated nftables/UCI snippets.
set -eu

LC_ALL=C
export LC_ALL

SCRIPT_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
GEN="${SCRIPT_DIR}/gen_voip_qos.sh"
TMPDIR_WORK=$(mktemp -d)
trap 'rm -rf "$TMPDIR_WORK"' EXIT HUP INT TERM

TESTS_RUN=0

fail() {
	printf 'FAIL: %s\n' "$1" >&2
	exit 1
}

pass_case() {
	TESTS_RUN=$((TESTS_RUN + 1))
}

assert_contains() {
	file="$1"
	needle="$2"
	label="$3"
	grep -qF -- "$needle" "$file" || fail "${label}: missing '${needle}'"
}

assert_not_contains() {
	file="$1"
	needle="$2"
	label="$3"
	if grep -qF -- "$needle" "$file"; then
		fail "${label}: unexpectedly contained '${needle}'"
	fi
}

check_nft() {
	file="$1"
	label="$2"
	if [ "$HAVE_NFT" -eq 1 ]; then
		if nft -c -f "$file" >/dev/null 2>"${TMPDIR_WORK}/nft.err"; then
			NFT_CHECKED=$((NFT_CHECKED + 1))
		elif grep -qF 'Operation not permitted' "${TMPDIR_WORK}/nft.err" &&
			! grep -qE 'syntax error|unexpected|unknown' "${TMPDIR_WORK}/nft.err"; then
			NFT_SKIP_PERM=$((NFT_SKIP_PERM + 1))
		else
			fail "${label}: nft -c -f failed: $(cat "${TMPDIR_WORK}/nft.err")"
		fi
	fi
}

expect_ok() {
	label="$1"
	out_file="$2"
	shift 2
	if ! "$GEN" "$@" >"$out_file" 2>"${TMPDIR_WORK}/err"; then
		fail "${label}: expected success, stderr=$(cat "${TMPDIR_WORK}/err")"
	fi
	pass_case
}

expect_fail() {
	label="$1"
	shift
	if "$GEN" "$@" >"${TMPDIR_WORK}/out" 2>"${TMPDIR_WORK}/err"; then
		fail "${label}: expected non-zero exit, got success"
	fi
	[ -s "${TMPDIR_WORK}/err" ] || fail "${label}: missing error message on stderr"
	pass_case
}

# 0. Syntax checks on both scripts.
[ -f "$GEN" ] || fail "missing $GEN"
sh -n "$GEN" || fail "sh -n failed on gen_voip_qos.sh"
sh -n "$0" || fail "sh -n failed on test_voip_qos.sh"
if command -v bash >/dev/null 2>&1; then
	bash -n "$GEN" || fail "bash -n failed on gen_voip_qos.sh"
	bash -n "$0" || fail "bash -n failed on test_voip_qos.sh"
fi
pass_case

HAVE_NFT=0
NFT_CHECKED=0
NFT_SKIP_PERM=0
if command -v nft >/dev/null 2>&1; then
	HAVE_NFT=1
fi

# 1. Valid nft, uci, and both outputs.
expect_ok "valid-nft" "${TMPDIR_WORK}/v.nft" \
	--wan-if pppoe-wan --rtp-ports 10000-20000 --sip-port 5060 \
	--dscp-rtp ef --dscp-sip af41 --format nft
assert_contains "${TMPDIR_WORK}/v.nft" 'table inet hg323dac_voip_qos' "valid-nft"
assert_contains "${TMPDIR_WORK}/v.nft" 'delete table inet hg323dac_voip_qos' "valid-nft"
del_line=$(grep -nFx 'delete table inet hg323dac_voip_qos' "${TMPDIR_WORK}/v.nft" | cut -d: -f1)
tbl_line=$(grep -nFx 'table inet hg323dac_voip_qos {' "${TMPDIR_WORK}/v.nft" | cut -d: -f1)
[ -n "$del_line" ] && [ -n "$tbl_line" ] && [ "$del_line" -lt "$tbl_line" ] || fail "valid-nft: delete table must precede table definition"
assert_contains "${TMPDIR_WORK}/v.nft" 'oifname "pppoe-wan" udp dport 10000-20000' "valid-nft"
assert_contains "${TMPDIR_WORK}/v.nft" 'ip dscp set ef' "valid-nft"
assert_contains "${TMPDIR_WORK}/v.nft" 'ip6 dscp set ef' "valid-nft"
assert_contains "${TMPDIR_WORK}/v.nft" 'ip dscp set af41' "valid-nft"
assert_contains "${TMPDIR_WORK}/v.nft" 'ip6 dscp set af41' "valid-nft"
assert_not_contains "${TMPDIR_WORK}/v.nft" 'uci set ' "valid-nft"
check_nft "${TMPDIR_WORK}/v.nft" "valid-nft"

expect_ok "valid-uci" "${TMPDIR_WORK}/v.uci" \
	--wan-if pon0.202 --rtp-ports 16384-32767 --sip-port 5061 \
	--dscp-rtp 46 --dscp-sip cs3 --ingress-kbps 90000 --egress-kbps 90000 --format uci
assert_contains "${TMPDIR_WORK}/v.uci" "uci set sqm.wan.interface='pon0.202'" "valid-uci"
assert_contains "${TMPDIR_WORK}/v.uci" "uci set sqm.wan.download='90000'" "valid-uci"
assert_contains "${TMPDIR_WORK}/v.uci" "uci set sqm.wan.upload='90000'" "valid-uci"
assert_contains "${TMPDIR_WORK}/v.uci" "uci set sqm.wan.iqdisc_opts='nat dual-dsthost diffserv4'" "valid-uci"
assert_contains "${TMPDIR_WORK}/v.uci" "uci set sqm.wan.eqdisc_opts='nat dual-srchost diffserv4'" "valid-uci"
assert_contains "${TMPDIR_WORK}/v.uci" "uci set firewall.@defaults[0].flow_offloading='0'" "valid-uci"
assert_not_contains "${TMPDIR_WORK}/v.uci" 'table inet hg323dac_voip_qos' "valid-uci"
sh -n "${TMPDIR_WORK}/v.uci" || fail "valid-uci: sh -n failed"

expect_ok "valid-both" "${TMPDIR_WORK}/v.both" \
	--wan-if=pppoe-wan --rtp-ports=10000-20000 --sip-port=5060 \
	--dscp-rtp=EF --dscp-sip=CS3 --ingress-kbps=95000 --egress-kbps=45000 --format=both
assert_contains "${TMPDIR_WORK}/v.both" 'table inet hg323dac_voip_qos' "valid-both"
assert_contains "${TMPDIR_WORK}/v.both" 'ip dscp set ef' "valid-both"
assert_contains "${TMPDIR_WORK}/v.both" 'ip dscp set cs3' "valid-both"
assert_contains "${TMPDIR_WORK}/v.both" "uci set sqm.wan.download='95000'" "valid-both"
assert_contains "${TMPDIR_WORK}/v.both" "uci set sqm.wan.upload='45000'" "valid-both"

# 2. Boundary ports, single port, full range, and numeric/alias DSCP values.
expect_ok "boundary-min-port" "${TMPDIR_WORK}/b1.nft" \
	--wan-if eth0.2 --rtp-ports 1 --sip-port 1 --dscp-rtp 0 --dscp-sip 63 --format nft
assert_contains "${TMPDIR_WORK}/b1.nft" 'udp dport 1 ' "boundary-min-port"
assert_contains "${TMPDIR_WORK}/b1.nft" 'ip dscp set cs0' "boundary-min-port"
assert_contains "${TMPDIR_WORK}/b1.nft" 'ip dscp set 63' "boundary-min-port"
check_nft "${TMPDIR_WORK}/b1.nft" "boundary-min-port"

expect_ok "boundary-max-port" "${TMPDIR_WORK}/b2.nft" \
	--wan-if eth0.2 --rtp-ports 65535 --sip-port 65535 --dscp-rtp va --dscp-sip le --format nft
assert_contains "${TMPDIR_WORK}/b2.nft" 'udp dport 65535 ' "boundary-max-port"
assert_contains "${TMPDIR_WORK}/b2.nft" 'ip dscp set 44' "boundary-max-port"
assert_contains "${TMPDIR_WORK}/b2.nft" 'ip dscp set 1' "boundary-max-port"
check_nft "${TMPDIR_WORK}/b2.nft" "boundary-max-port"

expect_ok "boundary-equal-range" "${TMPDIR_WORK}/b3.nft" \
	--wan-if wan --rtp-ports 10000-10000 --sip-port 5060 --format nft
assert_contains "${TMPDIR_WORK}/b3.nft" 'udp dport 10000 ' "boundary-equal-range"
assert_not_contains "${TMPDIR_WORK}/b3.nft" '10000-10000' "boundary-equal-range"
check_nft "${TMPDIR_WORK}/b3.nft" "boundary-equal-range"

expect_ok "boundary-full-range" "${TMPDIR_WORK}/b4.nft" \
	--wan-if a12345678901234 --rtp-ports 1-65535 --sip-port 5060 \
	--ingress-kbps 100 --egress-kbps 10000000 --format nft
assert_contains "${TMPDIR_WORK}/b4.nft" 'oifname "a12345678901234"' "boundary-full-range"
assert_contains "${TMPDIR_WORK}/b4.nft" 'udp dport 1-65535 ' "boundary-full-range"
check_nft "${TMPDIR_WORK}/b4.nft" "boundary-full-range"

expect_ok "help-flag" "${TMPDIR_WORK}/help.txt" --help
assert_contains "${TMPDIR_WORK}/help.txt" 'Usage:' "help-flag"

# 3. Invalid inputs and injection attempts (must all fail non-zero).
expect_fail "empty-args"
expect_fail "missing-wan-if" --format nft
expect_fail "empty-wan-if" --wan-if "" --format nft
expect_fail "empty-rtp-ports" --wan-if pppoe-wan --rtp-ports "" --format nft
expect_fail "empty-sip-port" --wan-if pppoe-wan --sip-port "" --format nft
expect_fail "empty-dscp-rtp" --wan-if pppoe-wan --dscp-rtp "" --format nft
expect_fail "empty-dscp-sip" --wan-if pppoe-wan --dscp-sip "" --format nft
expect_fail "empty-format" --wan-if pppoe-wan --format ""
expect_fail "missing-rates-uci" --wan-if pppoe-wan --format uci
expect_fail "missing-egress-both" --wan-if pppoe-wan --ingress-kbps 90000 --format both
expect_fail "unknown-flag" --wan-if pppoe-wan --bogus foo --format nft
expect_fail "positional-arg" --wan-if pppoe-wan --format nft extra
expect_fail "missing-value" --wan-if
expect_fail "duplicate-wan-if" --wan-if pppoe-wan --wan-if wan --format nft

# Bad interface names / injection.
expect_fail "ifname-too-long" --wan-if a123456789012345 --format nft
expect_fail "ifname-leading-dash" --wan-if -bad --format nft
expect_fail "ifname-leading-digit" --wan-if 0eth --format nft
expect_fail "ifname-slash" --wan-if eth0/1 --format nft
expect_fail "ifname-dotdot" --wan-if eth..0 --format nft
expect_fail "ifname-trailing-dot" --wan-if eth0. --format nft
expect_fail "ifname-trailing-dash" --wan-if eth0- --format nft
expect_fail "ifname-semicolon" --wan-if 'eth0;id' --format nft
# shellcheck disable=SC2016
expect_fail "ifname-subshell" --wan-if 'eth$(id)' --format nft
# shellcheck disable=SC2016
expect_fail "ifname-backtick" --wan-if 'eth`id`' --format nft
expect_fail "ifname-quote" --wan-if 'eth0"' --format nft
expect_fail "ifname-space" --wan-if 'eth 0' --format nft
expect_fail "ifname-newline" --wan-if "$(printf 'eth0\nid')" --format nft

# Bad ports and ranges.
expect_fail "sip-port-zero" --wan-if pppoe-wan --sip-port 0 --format nft
expect_fail "sip-port-65536" --wan-if pppoe-wan --sip-port 65536 --format nft
expect_fail "sip-port-lz" --wan-if pppoe-wan --sip-port 05060 --format nft
expect_fail "sip-port-neg" --wan-if pppoe-wan --sip-port -5060 --format nft
expect_fail "sip-port-inject" --wan-if pppoe-wan --sip-port '5060;id' --format nft
expect_fail "sip-port-overflow" --wan-if pppoe-wan --sip-port 999999999999999999999 --format nft
expect_fail "rtp-port-zero" --wan-if pppoe-wan --rtp-ports 0-20000 --format nft
expect_fail "rtp-port-65536" --wan-if pppoe-wan --rtp-ports 10000-65536 --format nft
expect_fail "rtp-port-reversed" --wan-if pppoe-wan --rtp-ports 20000-10000 --format nft
expect_fail "rtp-port-multi-dash" --wan-if pppoe-wan --rtp-ports 10000-15000-20000 --format nft
expect_fail "rtp-port-comma" --wan-if pppoe-wan --rtp-ports 10000,20000 --format nft
expect_fail "rtp-port-open-end" --wan-if pppoe-wan --rtp-ports 10000- --format nft
# shellcheck disable=SC2016
expect_fail "rtp-port-inject" --wan-if pppoe-wan --rtp-ports '10000-20000$(id)' --format nft

# Bad DSCP values.
expect_fail "dscp-64" --wan-if pppoe-wan --dscp-rtp 64 --format nft
expect_fail "dscp-neg" --wan-if pppoe-wan --dscp-rtp -1 --format nft
expect_fail "dscp-lz" --wan-if pppoe-wan --dscp-sip 08 --format nft
expect_fail "dscp-unknown" --wan-if pppoe-wan --dscp-rtp af99 --format nft
expect_fail "dscp-inject" --wan-if pppoe-wan --dscp-sip 'ef;id' --format nft

# Bad rates and format.
expect_fail "ing-zero" --wan-if pppoe-wan --ingress-kbps 0 --egress-kbps 90000 --format uci
expect_fail "ing-too-low" --wan-if pppoe-wan --ingress-kbps 99 --egress-kbps 90000 --format uci
expect_fail "eg-too-high" --wan-if pppoe-wan --ingress-kbps 90000 --egress-kbps 10000001 --format uci
expect_fail "rate-lz" --wan-if pppoe-wan --ingress-kbps 090000 --egress-kbps 90000 --format uci
expect_fail "rate-overflow" --wan-if pppoe-wan --ingress-kbps 999999999999999999 --egress-kbps 90000 --format uci
expect_fail "rate-inject" --wan-if pppoe-wan --ingress-kbps '90000;id' --egress-kbps 90000 --format uci
expect_fail "rate-bad-even-for-nft" --wan-if pppoe-wan --ingress-kbps 0 --format nft
expect_fail "format-bad" --wan-if pppoe-wan --format xml

if [ "$HAVE_NFT" -eq 0 ]; then
	NFT_STATUS="nft not installed (skipped)"
elif [ "$NFT_CHECKED" -gt 0 ] && [ "$NFT_SKIP_PERM" -eq 0 ]; then
	NFT_STATUS="nft -c -f validated (${NFT_CHECKED} files)"
elif [ "$NFT_SKIP_PERM" -gt 0 ]; then
	NFT_STATUS="nft -c -f skipped on ${NFT_SKIP_PERM} files (requires root/CAP_NET_ADMIN)"
else
	NFT_STATUS="nft -c -f not invoked"
fi
printf 'PASS: %d test cases (%s)\n' "$TESTS_RUN" "$NFT_STATUS"
