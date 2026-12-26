#!/bin/sh
# Host-only mock test suite for read-only hg323dac-pon-check.
# Covers healthy, wedged PBO, reg-loop, duplicate-MAC, u32 wraparound,
# counter reset, and missing pon0/debugfs cases.
set -eu

REPO_ROOT=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
SCRIPT="$REPO_ROOT/openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-pon-check"
TMP_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/pon-check-test.XXXXXX")
trap 'rm -rf "$TMP_ROOT"' EXIT INT TERM

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

assert_contains() {
	haystack="$1"
	needle="$2"
	label="$3"
	case "$haystack" in
	*"$needle"*) ;;
	*) fail "$label: expected substring '$needle' in output:\n$haystack" ;;
	esac
}

assert_not_contains() {
	haystack="$1"
	needle="$2"
	label="$3"
	case "$haystack" in
	*"$needle"*) fail "$label: unexpected substring '$needle' in output:\n$haystack" ;;
	esac
}

# Static read-only & flash-safety audit on hg323dac-pon-check.
if grep -Ein 'mtd(block)?[0-3]|saveenv|fw_setenv|nandwrite|flashcp' "$SCRIPT" >/dev/null; then
	fail "static: protected flash/bootenv reference found"
fi
if grep -En '/home/|laser[[:space:]]*=|echo.*>|printf.*>|ip[[:space:]]+link[[:space:]]+set' "$SCRIPT" >/dev/null; then
	fail "static: unsafe write or hardcoded /home/ path found"
fi

make_common() {
	base="$1"
	rm -rf "$base"
	mkdir -p "$base/net/pon0" "$base/net/eth0/queues/rx-0" "$base/hwmon/hwmon0" \
		"$base/proc/irq/24" "$base/dbg1" "$base/dbg2" "$base/bin"
	echo up > "$base/net/pon0/operstate"
	echo 1 > "$base/net/pon0/carrier"
	echo 1000 > "$base/net/pon0/speed"
	echo 1504 > "$base/net/pon0/mtu"
	echo 10 > "$base/net/pon0/ifindex"
	echo "02:00:00:00:00:01" > "$base/net/pon0/address"
	echo c > "$base/net/eth0/queues/rx-0/rps_cpus"
	echo " 24: 100 0 0 0 eth0" > "$base/proc/interrupts"
	echo 2 > "$base/proc/irq/24/smp_affinity"
	echo gn25l95 > "$base/hwmon/hwmon0/name"
	echo 42000 > "$base/hwmon/hwmon0/temp1_input"

	cat > "$base/bin/ip" <<'EOF'
#!/bin/sh
exit 0
EOF
	cat > "$base/bin/dmesg" <<'EOF'
#!/bin/sh
exit 0
EOF
	cat > "$base/bin/oamd" <<'EOF'
#!/bin/sh
printf 'state up\nregistered 1\noam_complete 1\nreg_no_oam_streak 0\nctc_agrees_no_prov 0\n'
EOF
	chmod +x "$base/bin/ip" "$base/bin/dmesg" "$base/bin/oamd"
}

add_vlan() {
	base="$1"
	name="$2"
	idx="$3"
	mac="$4"
	mkdir -p "$base/net/$name"
	echo 10 > "$base/net/$name/iflink"
	echo "$idx" > "$base/net/$name/ifindex"
	echo "$mac" > "$base/net/$name/address"
}

write_dbg() {
	dir="$1"
	oam_up="$2"
	reg="$3"
	rpt0="$4"
	gate0="$5"
	good="$6"
	err="$7"
	txsid="$8"
	sram="$9"
	cat > "$dir/epon_status" <<EOF
mode epon
laser 0 (auth=0 tx_dis_optic=1 burst_oe=0 dig18=0x00000000 force_ben=0x00000000)
oam_up $oam_up loopback 0 data_hold 0 cdr_resets 0
cnt_032ea8 reg_ack=1 rpt0=$rpt0 gate0=$gate0 reg_req=1
oam_rx=10 oam_rx_drop=0 oam_tx=10 oam_tx_drop=0 gate_rx=$gate0 reg_done=$reg dereg=0 refused=0
pbo_pool us=0x00000000(sram=$sram,dram=0,vld=0) ds=0x00000000 us_stat=0x00000000 ds_stat=0x00000000 sch_ctl=0x00000000 wfq0=0x00000000
EOF
	cat > "$dir/status" <<EOF
cfg: mode=epon oam_up=$oam_up tx_tag2=0x0000 tx_sid=0
cnt: oam_rx=10 rx_drop=0 oam_tx=10 tx_drop=0 gate_rx=$gate0 reg=$reg dereg=0 ref=0
pbo: us_pool=0x00000000(sram=$sram,dram=0,vld=0) ds_pool=0x00000000 us_stat=0x00000000 ds_stat=0x00000000
pbo_cnt: us_rx_good=$good us_rx_err=$err us_rx_drop=0 us_tx_sid=$txsid ds_rx_err=0 ds_rx_drop=0
EOF
}

run_check() {
	base="$1"
	PON_CHECK_SYS_NET="$base/net" \
	PON_CHECK_SYS_HWMON="$base/hwmon" \
	PON_CHECK_PROC="$base/proc" \
	PON_CHECK_DBG_DIR="$base/dbg1" \
	PON_CHECK_DBG_DIR2="$base/dbg2" \
	PON_CHECK_OAMD="$base/bin/oamd" \
	PON_CHECK_IP="$base/bin/ip" \
	PON_CHECK_DMESG="$base/bin/dmesg" \
	PON_CHECK_DELAY=0 \
	sh "$SCRIPT"
}

# 1. Healthy session with distinct VLAN MACs and RPS=c.
c1="$TMP_ROOT/healthy"
make_common "$c1"
add_vlan "$c1" "pon0.202" 11 "02:00:00:00:00:11"
add_vlan "$c1" "pon0.1831" 12 "02:00:00:00:00:12"
write_dbg "$c1/dbg1" 1 1 100 200 50 0 50 0
write_dbg "$c1/dbg2" 1 1 110 210 60 0 60 0
out=$(run_check "$c1")
assert_contains "$out" "eth0 rps_cpus=c" "healthy"
assert_contains "$out" "OK: vlan_macs_unique count=2" "healthy"
assert_contains "$out" "OK: pbo_us_healthy" "healthy"
assert_not_contains "$out" "WARN:" "healthy"

# 2. Wedged PBO_US (all 4 wedge symptoms).
c2="$TMP_ROOT/wedged"
make_common "$c2"
write_dbg "$c2/dbg1" 1 1 100 200 50 2 50 1
write_dbg "$c2/dbg2" 1 1 100 220 55 5 50 4
out=$(run_check "$c2")
assert_contains "$out" "WARN: PBO_US_WEDGE" "wedged"
assert_contains "$out" "rpt0_stalled_while_gate0_advances" "wedged"
assert_contains "$out" "us_tx_sid_stalled" "wedged"
assert_contains "$out" "rising_us_rx_err" "wedged"
assert_contains "$out" "us_pool_sram_growth" "wedged"

# 3. Reg-loop (oam_up=0, climbing reg count) + oamd streak & CTC restart warning.
c3="$TMP_ROOT/regloop"
make_common "$c3"
cat > "$c3/bin/oamd" <<'EOF'
#!/bin/sh
printf 'state registering\nregistered 0\noam_complete 0\nreg_no_oam_streak 16\nctc_agrees_no_prov 3\n'
EOF
chmod +x "$c3/bin/oamd"
write_dbg "$c3/dbg1" 0 245 100 200 50 0 50 0
write_dbg "$c3/dbg2" 0 246 101 201 51 0 51 0
out=$(run_check "$c3")
assert_contains "$out" "WARN: OAM_REG_LOOP oam_up=0 reg=246 delta_reg=1" "regloop"
assert_contains "$out" "WARN: OAM_REG_LOOP oamd oam_complete=0 reg_no_oam_streak=16" "regloop"
assert_contains "$out" "WARN: CTC_RESTART_NO_PROV count=3" "regloop"

# 4. Duplicate MAC across VLAN subinterfaces (including non-pon0.* name via iflink).
c4="$TMP_ROOT/dupmac"
make_common "$c4"
add_vlan "$c4" "pon0.202" 11 "02:00:00:00:00:aa"
add_vlan "$c4" "voip_dev" 12 "02:00:00:00:00:AA"
write_dbg "$c4/dbg1" 1 1 10 20 10 0 10 0
write_dbg "$c4/dbg2" 1 1 15 25 15 0 15 0
out=$(run_check "$c4")
assert_contains "$out" "WARN: DUPLICATE_MAC mac=02:00:00:00:00:aa" "dupmac"
assert_contains "$out" "pon0.202" "dupmac"
assert_contains "$out" "voip_dev" "dupmac"

# 5a. Healthy uint32_t wraparound across 0xffffffff must NOT false-alarm.
c5="$TMP_ROOT/wrap_ok"
make_common "$c5"
write_dbg "$c5/dbg1" 1 4294967295 4294967290 4294967290 4294967290 10 4294967290 0
write_dbg "$c5/dbg2" 1 4294967295 5 5 5 10 5 0
out=$(run_check "$c5")
assert_contains "$out" "OK: pbo_us_healthy (gate0_d=11 rpt0_d=11 us_tx_sid_d=11 us_rx_err_d=0 sram=0->0)" "wrap_ok"
assert_not_contains "$out" "WARN:" "wrap_ok"

# 5b. Wedged PBO across gate0 uint32_t wraparound must still fire.
c5b="$TMP_ROOT/wrap_wedge"
make_common "$c5b"
write_dbg "$c5b/dbg1" 1 1 4294967290 4294967290 100 0 4294967290 0
write_dbg "$c5b/dbg2" 1 1 4294967290 5 100 0 4294967290 0
out=$(run_check "$c5b")
assert_contains "$out" "WARN: PBO_US_WEDGE rpt0_stalled_while_gate0_advances,us_tx_sid_stalled" "wrap_wedge"

# 5c. Non-wrap counter reset reports INFO without false wedge alarm.
c5c="$TMP_ROOT/reset"
make_common "$c5c"
write_dbg "$c5c/dbg1" 1 5 500 500 500 0 500 0
write_dbg "$c5c/dbg2" 1 1 10 10 10 0 10 0
out=$(run_check "$c5c")
assert_contains "$out" "INFO: COUNTER_RESET" "reset"
assert_not_contains "$out" "WARN: PBO_US_WEDGE" "reset"

# 6. Missing pon0 and missing debugfs handled gracefully (exit 0 + non-fatal warnings).
c6="$TMP_ROOT/missing"
make_common "$c6"
rm -rf "$c6/net/pon0" "$c6/dbg1" "$c6/dbg2"
out=$(run_check "$c6")
assert_contains "$out" "WARN: pon0 interface missing (non-fatal)" "missing"
assert_contains "$out" "WARN: debugfs missing" "missing"

echo "PASS: test_pon_check.sh (healthy, wedged, reg-loop, dup-mac, wraparound, reset, missing-debugfs, read-only)"
