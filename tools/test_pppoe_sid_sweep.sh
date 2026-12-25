#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Host unit tests for tools/pppoe_sid_sweep.sh using a mock debugfs directory.

set -eu

REPO_ROOT=$(CDPATH="" cd -- "$(dirname -- "$0")/.." && pwd)
SCRIPT="$REPO_ROOT/tools/pppoe_sid_sweep.sh"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/pppoe-sid-sweep-test.XXXXXXXX")
trap 'rm -rf -- "$WORK"' EXIT

fail() {
	printf 'FAIL: %s\n' "$*" >&2
	exit 1
}

assert_eq() {
	[ "$1" = "$2" ] || fail "$3: expected '$2', got '$1'"
}

assert_contains() {
	case "$1" in
		*"$2"*) ;;
		*) fail "$3: expected substring '$2' in '$1'" ;;
	esac
}

new_mock() {
	m_dir="$WORK/$1"
	rm -rf -- "$m_dir"
	mkdir -p "$m_dir/dbg"
	printf '1\n' > "$m_dir/dbg/laser"
	printf 'fffffe00 ffffffff ffffffff ffffffff\n' > "$m_dir/dbg/cnt_mask3"
	printf 'initial\n' > "$m_dir/dbg/pbo_diag"
	write_oam_dump "$m_dir/dbg/oam_dump" 10 20 30 40 "0x00000000" 0
	printf '%s\n' "$m_dir"
}

write_oam_dump() {
	cat > "$1" <<EOF
cfg: mode=epon oam_up=1 tx_tag2=0x00b2 tx_sid=-1
pbo_cnt: us_rx_good=10 us_rx_err=$2 us_rx_drop=0 us_tx_sid=10 ds_rx_err=0 ds_rx_drop=0
pbo_g012: good=5,$3,$4 bad=0,0,0 tx=5,$3,$4 rx=5,$3,$4 eob=0
pbo_g3: good=$5 bad=0 tx=$5 rx=$5 mask=0xfffffe00 0xffffffff 0xffffffff 0xffffffff
pbo_sv: 0x00000101 0x00000000 0x00000000 0x00000000
pbo_nic: ok=0x00000010 err=$6 miss=0x00000000 dsc=0x00000000 runout=0x00000000 io0=0x00000000 io1=0x00000000
sw_vlan: aft=0x00000000 ing=0x00000000 ctrl=0x00000001 svlan=0x00000000 pb45=0x00000000 egr5=0x1 egr9=0x0 mlen5=1522 txerr5=$7 misc=0x00000000
EOF
}

# Build a reusable probe hook driven by env vars MOCK_TARGET_SID, MOCK_STATE,
# MOCK_KILL_CASE, and MOCK_FAIL_CASE.
HOOK="$WORK/mock_probe.sh"
cat > "$HOOK" <<'EOF'
#!/bin/sh
set -eu

state_dir="$MOCK_STATE"
mkdir -p "$state_dir"

get_num() {
	if [ -f "$state_dir/$1" ]; then
		cat "$state_dir/$1"
	else
		printf '%s\n' "$2"
	fi
}

mask_has_sid() {
	awk -v m="$1" -v sid="$2" 'BEGIN {
		split(m, w, " ")
		wi = int(sid / 32) + 1
		bi = sid % 32
		word = tolower(w[wi])
		nib = 7 - int(bi / 4)
		ch = substr(word, nib + 1, 1)
		idx = index("0123456789abcdef", ch) - 1
		bit = bi % 4
		div = 1
		for (k = 0; k < bit; k++) div *= 2
		exit (int(idx / div) % 2 == 1) ? 0 : 1
	}'
}

err=$(get_num err 10)
g1=$(get_num g1 20)
g2=$(get_num g2 30)
g3=$(get_num g3 40)
pkt_err=$(get_num pkt_err "0x00000000")
txerr5=$(get_num txerr5 0)

if [ "$SWEEP_PHASE" = "sweep" ]; then
	m=$(cat "$DBG/cnt_mask3")
	printf '%s\n' "$m" >> "$state_dir/masks.log"
	if [ -n "${MOCK_KILL_CASE:-}" ] && [ "$MOCK_KILL_CASE" = "sweep" ]; then
		kill -TERM "$PPID"
		exit 0
	fi
	if [ -n "${MOCK_TARGET_SID:-}" ] && mask_has_sid "$m" "$MOCK_TARGET_SID"; then
		g3=$(( g3 + 2 ))
	fi
elif [ "$SWEEP_PHASE" = "matrix" ]; then
	diag=$(cat "$DBG/pbo_diag")
	printf '%s|%s\n' "$SWEEP_CASE" "$diag" >> "$state_dir/matrix.log"
	if [ -n "${MOCK_KILL_CASE:-}" ] && [ "$MOCK_KILL_CASE" = "$SWEEP_CASE" ]; then
		kill -TERM "$PPID"
		exit 0
	fi
	if [ -n "${MOCK_FAIL_CASE:-}" ] && [ "$MOCK_FAIL_CASE" = "$SWEEP_CASE" ]; then
		exit 1
	fi
	case "$SWEEP_CASE" in
		"baseline")
			err=$(( err + 1 )); g1=$(( g1 + 2 )); g2=$(( g2 + 0 ))
			if [ "$g3" = "4294967294" ]; then g3=1; else g3=$(( g3 + 3 )); fi
			pkt_err="0x00000001"; txerr5=11 ;;
		"aer1")
			err=$(( err + 0 )); g1=$(( g1 + 4 )); g2=$(( g2 + 1 )); g3=$(( g3 + 5 ))
			pkt_err="0x00000002"; txerr5=12 ;;
		"sdk")
			err=$(( err + 2 )); g1=$(( g1 + 6 )); g2=$(( g2 + 2 )); g3=$(( g3 + 7 ))
			pkt_err="0x00000003"; txerr5=13 ;;
		"vlan 0 1")
			err=$(( err + 3 )); g1=$(( g1 + 8 )); g2=$(( g2 + 3 )); g3=$(( g3 + 9 ))
			pkt_err="0x00000004"; txerr5=14 ;;
		"vlan 1 0")
			err=$(( err + 4 )); g1=$(( g1 + 10 )); g2=$(( g2 + 4 )); g3=$(( g3 + 11 ))
			pkt_err="0x00000005"; txerr5=15 ;;
		"sid64")
			err=$(( err + 0 )); g1=$(( g1 + 0 )); g2=$(( g2 + 0 )); g3=$(( g3 + 8 ))
			pkt_err="0x00000006"; txerr5=16 ;;
		"io0_sdk")
			err=$(( err + 1 )); g1=$(( g1 + 1 )); g2=$(( g2 + 1 )); g3=$(( g3 + 6 ))
			pkt_err="0x00000007"; txerr5=17 ;;
		"probe6")
			err=$(( err + 2 )); g1=$(( g1 + 2 )); g2=$(( g2 + 2 )); g3=$(( g3 + 4 ))
			pkt_err="0x00000008"; txerr5=18 ;;
	esac
elif [ "$SWEEP_PHASE" = "tag2" ]; then
	t2=$(cat "$MOCK_TAG2_PARAM")
	printf '%s|%s\n' "$SWEEP_CASE" "$t2" >> "$state_dir/tag2.log"
	if [ -n "${MOCK_KILL_CASE:-}" ] && [ "$MOCK_KILL_CASE" = "tag2:$SWEEP_CASE" ]; then
		kill -TERM "$PPID"
		exit 0
	fi
	if [ -n "${MOCK_FAIL_CASE:-}" ] && [ "$MOCK_FAIL_CASE" = "tag2:$SWEEP_CASE" ]; then
		exit 1
	fi
	case "$SWEEP_CASE" in
		"0x00b2") err=$(( err + 8 )); g3=$(( g3 + 0 )); txerr5=21 ;;
		"0x00a2") err=$(( err + 6 )); g3=$(( g3 + 2 )); txerr5=22 ;;
		"0x0090") err=$(( err + 0 )); g3=$(( g3 + 8 )); txerr5=23 ;;
		"0x0f90") err=$(( err + 1 )); g3=$(( g3 + 7 )); txerr5=24 ;;
		"0x0032") err=$(( err + 2 )); g3=$(( g3 + 6 )); txerr5=25 ;;
	esac
fi

printf '%s\n' "$err" > "$state_dir/err"
printf '%s\n' "$g1" > "$state_dir/g1"
printf '%s\n' "$g2" > "$state_dir/g2"
printf '%s\n' "$g3" > "$state_dir/g3"
printf '%s\n' "$pkt_err" > "$state_dir/pkt_err"
printf '%s\n' "$txerr5" > "$state_dir/txerr5"

cat > "$DBG/oam_dump" <<EOD
cfg: mode=epon oam_up=1 tx_tag2=0x00b2 tx_sid=-1
pbo_cnt: us_rx_good=10 us_rx_err=$err us_rx_drop=0 us_tx_sid=10 ds_rx_err=0 ds_rx_drop=0
pbo_g012: good=5,$g1,$g2 bad=0,0,0 tx=5,$g1,$g2 rx=5,$g1,$g2 eob=0
pbo_g3: good=$g3 bad=0 tx=$g3 rx=$g3 mask=0xfffffe00 0xffffffff 0xffffffff 0xffffffff
pbo_nic: ok=0x00000010 err=$pkt_err miss=0x00000000 dsc=0x00000000 runout=0x00000000 io0=0x00000000 io1=0x00000000
sw_vlan: aft=0x00000000 ing=0x00000000 ctrl=0x00000001 svlan=0x00000000 pb45=0x00000000 egr5=0x1 egr9=0x0 mlen5=1522 txerr5=$txerr5 misc=0x00000000
EOD
EOF
chmod +x "$HOOK"

# Test 1: Refuses to run without --live or --dry-run, and leaves laser untouched.
m1=$(new_mock t1_refuse)
rc=0
out=$(sh "$SCRIPT" --dbg-dir "$m1/dbg" 2>&1) || rc=$?
[ "$rc" -ne 0 ] || fail "t1: expected non-zero exit without --live/--dry-run"
assert_contains "$out" "refusing to run without --live or --dry-run" "t1"
assert_eq "$(cat "$m1/dbg/laser")" "1" "t1 laser untouched"

rc=0
sh "$SCRIPT" --live --dry-run --dbg-dir "$m1/dbg" >/dev/null 2>&1 || rc=$?
[ "$rc" -ne 0 ] || fail "t1: expected non-zero exit with conflicting --live --dry-run"
rc=0
sh "$SCRIPT" --dry-run --min-sid 10 --max-sid 9 --dbg-dir "$m1/dbg" >/dev/null 2>&1 || rc=$?
[ "$rc" -ne 0 ] || fail "t1: expected non-zero exit when min-sid > max-sid"

# Test 2: Binary search hits SID 127 (0x7f), checks mask format and cleanup.
m2=$(new_mock t2_sid127)
out=$(MOCK_STATE="$m2/state" MOCK_TARGET_SID=127 \
	sh "$SCRIPT" --dry-run --dbg-dir "$m2/dbg" --probe-cmd "$HOOK" --no-matrix 2>"$m2/err")
assert_contains "$out" "SID: 127 (0x7f)" "t2"
grep -Eqv '^[0-9a-f]{8} [0-9a-f]{8} [0-9a-f]{8} [0-9a-f]{8}$' "$m2/state/masks.log" && \
	fail "t2: invalid cnt_mask3 format logged"
assert_eq "$(head -n 1 "$m2/state/masks.log")" "fffffe00 ffffffff ffffffff ffffffff" "t2 initial mask"
assert_eq "$(tail -n 1 "$m2/state/masks.log")" "00000000 00000000 00000000 80000000" "t2 final confirm mask"
assert_eq "$(cat "$m2/dbg/cnt_mask3")" "fffffe00 ffffffff ffffffff ffffffff" "t2 mask3 restored"
assert_eq "$(cat "$m2/dbg/laser")" "0" "t2 laser parked"

# Test 3: Binary search hits SID 16 (0x10).
m3=$(new_mock t3_sid16)
out=$(MOCK_STATE="$m3/state" MOCK_TARGET_SID=16 \
	sh "$SCRIPT" --dry-run --dbg-dir "$m3/dbg" --probe-cmd "$HOOK" --no-matrix 2>"$m3/err")
assert_contains "$out" "SID: 16 (0x10)" "t3"
assert_eq "$(tail -n 1 "$m3/state/masks.log")" "00010000 00000000 00000000 00000000" "t3 final confirm mask"
assert_eq "$(cat "$m3/dbg/laser")" "0" "t3 laser parked"

# Test 4: Binary search finds NONE in 9..127 (and ignores SID 8 in default range).
m4=$(new_mock t4_none)
out=$(MOCK_STATE="$m4/state" MOCK_TARGET_SID=8 \
	sh "$SCRIPT" --dry-run --dbg-dir "$m4/dbg" --probe-cmd "$HOOK" --no-matrix 2>"$m4/err")
assert_eq "$out" "SID: NONE in 9..127" "t4"
assert_eq "$(wc -l < "$m4/state/masks.log" | tr -d ' ')" "1" "t4 single precheck probe"
assert_eq "$(cat "$m4/dbg/laser")" "0" "t4 laser parked"

# Test 5: Explicit 0..127 sweep locates SID 8 (0x08) in 7 steps.
m5=$(new_mock t5_sid8_full)
out=$(MOCK_STATE="$m5/state" MOCK_TARGET_SID=8 \
	sh "$SCRIPT" --dry-run --dbg-dir "$m5/dbg" --probe-cmd "$HOOK" --min-sid 0 --max-sid 127 --no-matrix 2>"$m5/err")
assert_contains "$out" "SID: 8 (0x08)" "t5"
assert_contains "$out" "steps=7" "t5 exact 7 steps"
assert_eq "$(tail -n 1 "$m5/state/masks.log")" "00000100 00000000 00000000 00000000" "t5 confirm mask"
assert_eq "$(cat "$m5/dbg/laser")" "0" "t5 laser parked"

# Test 6: Full matrix TSV output (including 32-bit wraparound) and restoration.
m6=$(new_mock t6_matrix)
mkdir -p "$m6/state"
write_oam_dump "$m6/dbg/oam_dump" 10 20 30 4294967294 "0x00000000" 10
printf '4294967294\n' > "$m6/state/g3"
out=$(MOCK_STATE="$m6/state" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m6/dbg" --probe-cmd "$HOOK" --no-sweep 2>"$m6/err")
expected_tsv=$(printf '%s\n' \
	'case	us_rx_err_delta	g1_rx_delta	g2_rx_delta	g3_rx_delta	pkt_err	txerr5' \
	'baseline	1	2	0	3	0x00000001	11' \
	'aer1	0	4	1	5	0x00000002	12' \
	'sdk	2	6	2	7	0x00000003	13' \
	'vlan 0 1	3	8	3	9	0x00000004	14' \
	'vlan 1 0	4	10	4	11	0x00000005	15')
assert_eq "$out" "$expected_tsv" "t6 tsv matrix"
expected_diag=$(printf '%s\n' \
	'baseline|initial' \
	'aer1|aer1' \
	'sdk|sdk' \
	'vlan 0 1|vlan 0 1' \
	'vlan 1 0|vlan 1 0')
assert_eq "$(cat "$m6/state/matrix.log")" "$expected_diag" "t6 pbo_diag sequence"
assert_eq "$(cat "$m6/dbg/pbo_diag")" "vlan 1 1" "t6 final vlan restore"
assert_eq "$(cat "$m6/dbg/laser")" "0" "t6 laser parked"

# Test 7: Trap on SIGTERM restores aer0, parks laser=0, and stops mock oamd.
m7=$(new_mock t7_term_aer1)
MOCK_OAMD="$WORK/mock_oamd.sh"
cat > "$MOCK_OAMD" <<'EOF'
#!/bin/sh
echo "$$" > "$MOCK_OAMD_PIDFILE"
trap 'exit 0' TERM INT
while :; do
	sleep 1
done
EOF
chmod +x "$MOCK_OAMD"
rc=0
MOCK_STATE="$m7/state" MOCK_KILL_CASE="aer1" MOCK_OAMD_PIDFILE="$m7/oamd.pid" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m7/dbg" --probe-cmd "$HOOK" --no-sweep \
	--start-oamd --oamd-bin "$MOCK_OAMD" --oamd-wait 1 >/dev/null 2>"$m7/err" || rc=$?
assert_eq "$rc" "143" "t7 exit status on SIGTERM"
assert_eq "$(cat "$m7/dbg/pbo_diag")" "aer0" "t7 aer0 restored on SIGTERM"
assert_eq "$(cat "$m7/dbg/laser")" "0" "t7 laser parked on SIGTERM"
[ -f "$m7/oamd.pid" ] || fail "t7 mock oamd did not start"
oamd_pid=$(cat "$m7/oamd.pid")
kill -0 "$oamd_pid" 2>/dev/null && fail "t7 mock oamd still running ($oamd_pid)"

# Test 8: Trap on SIGTERM during vlan 0 1 restores vlan 1 1 and during sweep restores mask3.
m8=$(new_mock t8_term_vlan)
rc=0
MOCK_STATE="$m8/state" MOCK_KILL_CASE="vlan 0 1" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m8/dbg" --probe-cmd "$HOOK" --no-sweep >/dev/null 2>"$m8/err" || rc=$?
assert_eq "$rc" "143" "t8a exit status"
assert_eq "$(cat "$m8/dbg/pbo_diag")" "vlan 1 1" "t8a vlan 1 1 restored"
assert_eq "$(cat "$m8/dbg/laser")" "0" "t8a laser parked"

m8b=$(new_mock t8_term_sweep)
rc=0
MOCK_STATE="$m8b/state" MOCK_KILL_CASE="sweep" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m8b/dbg" --probe-cmd "$HOOK" --no-matrix --min-sid 16 --max-sid 16 >/dev/null 2>"$m8b/err" || rc=$?
assert_eq "$rc" "143" "t8b exit status"
assert_eq "$(cat "$m8b/dbg/cnt_mask3")" "fffffe00 ffffffff ffffffff ffffffff" "t8b mask3 restored"
assert_eq "$(cat "$m8b/dbg/laser")" "0" "t8b laser parked"

# Test 9: Hook failure and missing pbo_g3: still park laser=0.
m9=$(new_mock t9_fail)
rc=0
MOCK_STATE="$m9/state" MOCK_FAIL_CASE="baseline" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m9/dbg" --probe-cmd "$HOOK" --no-sweep >/dev/null 2>"$m9/err" || rc=$?
[ "$rc" -ne 0 ] || fail "t9a expected non-zero on hook failure"
assert_eq "$(cat "$m9/dbg/laser")" "0" "t9a laser parked on error"

m9b=$(new_mock t9_no_g3)
printf 'pbo_cnt: us_rx_good=1 us_rx_err=0\n' > "$m9b/dbg/oam_dump"
rc=0
sh "$SCRIPT" --dry-run --dbg-dir "$m9b/dbg" --no-matrix >/dev/null 2>"$m9b/err" || rc=$?
[ "$rc" -ne 0 ] || fail "t9b expected non-zero when pbo_g3: missing"
assert_eq "$(cat "$m9b/dbg/laser")" "0" "t9b laser parked on missing pbo_g3:"

# Test 10: Plain --dry-run without --probe-cmd works with no pon0.202 and parks laser=0.
m10=$(new_mock t10_plain_dry)
out=$(sh "$SCRIPT" --dry-run --dbg-dir "$m10/dbg" 2>"$m10/err")
assert_contains "$out" "SID: NONE in 9..127" "t10 sweep"
assert_contains "$out" "case	us_rx_err_delta	g1_rx_delta	g2_rx_delta	g3_rx_delta	pkt_err	txerr5" "t10 header"
assert_contains "$(cat "$m10/err")" "ping6 -I pon0.202 -c 2 -W 1 ff02::1" "t10 dry-run command"
assert_eq "$(cat "$m10/dbg/laser")" "0" "t10 laser parked"

# Test 11: --sdk-extra appends sid64, io0_sdk, probe6 via direct pbo_diag writes.
m11=$(new_mock t11_sdk_extra)
out=$(MOCK_STATE="$m11/state" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m11/dbg" --probe-cmd "$HOOK" --no-sweep --sdk-extra 2>"$m11/err")
expected_tsv11=$(printf '%s\n' \
	'case	us_rx_err_delta	g1_rx_delta	g2_rx_delta	g3_rx_delta	pkt_err	txerr5' \
	'baseline	1	2	0	3	0x00000001	11' \
	'aer1	0	4	1	5	0x00000002	12' \
	'sdk	2	6	2	7	0x00000003	13' \
	'vlan 0 1	3	8	3	9	0x00000004	14' \
	'vlan 1 0	4	10	4	11	0x00000005	15' \
	'sid64	0	0	0	8	0x00000006	16' \
	'io0_sdk	1	1	1	6	0x00000007	17' \
	'probe6	2	2	2	4	0x00000008	18')
assert_eq "$out" "$expected_tsv11" "t11 sdk-extra tsv"
expected_diag11=$(printf '%s\n' \
	'baseline|initial' \
	'aer1|aer1' \
	'sdk|sdk' \
	'vlan 0 1|vlan 0 1' \
	'vlan 1 0|vlan 1 0' \
	'sid64|sid64' \
	'io0_sdk|io0_sdk' \
	'probe6|probe6')
assert_eq "$(cat "$m11/state/matrix.log")" "$expected_diag11" "t11 pbo_diag sequence"
assert_contains "$(cat "$m11/err")" "WARN: --sdk-extra applied (sid64 io0_sdk probe6)" "t11 warn"
assert_eq "$(cat "$m11/dbg/laser")" "0" "t11 laser parked"

# Test 12: --sdk-extra EINVAL skip via --pbo-diag-cmd, non-EINVAL failure, and /dev/full write error.
MOCK_PBO="$WORK/mock_pbo_diag.sh"
cat > "$MOCK_PBO" <<'EOF'
#!/bin/sh
set -eu
cmd=$1
case ",${MOCK_EINVAL_CMDS:-}," in
	*",$cmd,"*)
		printf 'printf: write error: Invalid argument\n' >&2
		exit "${MOCK_EINVAL_RC:-22}"
		;;
esac
case ",${MOCK_ERR_CMDS:-}," in
	*",$cmd,"*)
		printf 'printf: write error: I/O error\n' >&2
		exit 5
		;;
esac
printf '%s\n' "$cmd" > "$DBG/pbo_diag"
EOF
chmod +x "$MOCK_PBO"

m12=$(new_mock t12_einval_skip)
out=$(MOCK_STATE="$m12/state" MOCK_EINVAL_CMDS="sid64,probe6" MOCK_EINVAL_RC=1 \
	sh "$SCRIPT" --dry-run --dbg-dir "$m12/dbg" --probe-cmd "$HOOK" --pbo-diag-cmd "$MOCK_PBO" \
	--no-sweep --sdk-extra 2>"$m12/err")
expected_tsv12=$(printf '%s\n' \
	'case	us_rx_err_delta	g1_rx_delta	g2_rx_delta	g3_rx_delta	pkt_err	txerr5' \
	'baseline	1	2	0	3	0x00000001	11' \
	'aer1	0	4	1	5	0x00000002	12' \
	'sdk	2	6	2	7	0x00000003	13' \
	'vlan 0 1	3	8	3	9	0x00000004	14' \
	'vlan 1 0	4	10	4	11	0x00000005	15' \
	'sid64	SKIP(EINVAL)	-	-	-	-	-' \
	'io0_sdk	1	1	1	6	0x00000007	17' \
	'probe6	SKIP(EINVAL)	-	-	-	-	-')
assert_eq "$out" "$expected_tsv12" "t12 einval skip tsv (rc=1)"
assert_contains "$(cat "$m12/err")" "skip matrix sid64: unsupported by kernel (EINVAL)" "t12 sid64 skip stderr"
assert_contains "$(cat "$m12/err")" "skip matrix probe6: unsupported by kernel (EINVAL)" "t12 probe6 skip stderr"
assert_contains "$(cat "$m12/err")" "WARN: --sdk-extra applied (io0_sdk)" "t12 only io0_sdk applied"
assert_eq "$(cat "$m12/dbg/laser")" "0" "t12 laser parked"

m12b=$(new_mock t12b_einval_rc22)
out=$(MOCK_STATE="$m12b/state" MOCK_EINVAL_CMDS="sid64,io0_sdk,probe6" MOCK_EINVAL_RC=22 \
	sh "$SCRIPT" --dry-run --dbg-dir "$m12b/dbg" --probe-cmd "$HOOK" --pbo-diag-cmd "$MOCK_PBO" \
	--no-sweep --sdk-extra 2>"$m12b/err")
assert_contains "$out" "sid64	SKIP(EINVAL)" "t12b sid64 rc22 skip"
assert_contains "$out" "io0_sdk	SKIP(EINVAL)" "t12b io0_sdk rc22 skip"
assert_contains "$out" "probe6	SKIP(EINVAL)" "t12b probe6 rc22 skip"
case "$(cat "$m12b/err")" in
	*"WARN: --sdk-extra applied"*) fail "t12b unexpected applied warn when all skipped" ;;
esac
assert_eq "$(cat "$m12b/dbg/laser")" "0" "t12b laser parked"

m12c=$(new_mock t12c_io_err)
rc=0
MOCK_STATE="$m12c/state" MOCK_ERR_CMDS="sid64" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m12c/dbg" --probe-cmd "$HOOK" --pbo-diag-cmd "$MOCK_PBO" \
	--no-sweep --sdk-extra >/dev/null 2>"$m12c/err" || rc=$?
[ "$rc" -ne 0 ] || fail "t12c expected non-zero on non-EINVAL write error"
assert_contains "$(cat "$m12c/err")" "I/O error" "t12c stderr message"
assert_eq "$(cat "$m12c/dbg/laser")" "0" "t12c laser parked on error"

rc=0
sh "$SCRIPT" --dry-run --dbg-dir "$m12c/dbg" --pbo-diag-cmd "$m12c/missing_hook" >/dev/null 2>&1 || rc=$?
assert_eq "$rc" "2" "t12d non-executable pbo-diag-cmd rejected"

if [ -e /dev/full ] && [ -w /dev/full ]; then
	m12e=$(new_mock t12e_dev_full)
	ln -sf /dev/full "$m12e/dbg/pbo_diag"
	rc=0
	sh "$SCRIPT" --dry-run --dbg-dir "$m12e/dbg" --no-sweep >/dev/null 2>"$m12e/err" || rc=$?
	[ "$rc" -ne 0 ] || fail "t12e expected non-zero writing to /dev/full"
	assert_eq "$(cat "$m12e/dbg/laser")" "0" "t12e laser parked on /dev/full"
fi

# Test 13: --sdk-extra SIGTERM during io0_sdk still parks laser=0 and warns.
m13=$(new_mock t13_term_sdk_extra)
rc=0
MOCK_STATE="$m13/state" MOCK_KILL_CASE="io0_sdk" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m13/dbg" --probe-cmd "$HOOK" --no-sweep --sdk-extra \
	>/dev/null 2>"$m13/err" || rc=$?
assert_eq "$rc" "143" "t13 exit status on SIGTERM"
assert_contains "$(cat "$m13/err")" "WARN: --sdk-extra applied (sid64 io0_sdk)" "t13 applied warn on SIGTERM"
assert_eq "$(cat "$m13/dbg/laser")" "0" "t13 laser parked on SIGTERM"

# Test 14: --tag2-sweep tests all 5 values and restores original decimal value.
m14=$(new_mock t14_tag2_sweep)
printf '178\n' > "$m14/pon_tx_tag2"
out=$(MOCK_STATE="$m14/state" MOCK_TAG2_PARAM="$m14/pon_tx_tag2" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m14/dbg" --probe-cmd "$HOOK" \
	--no-sweep --no-matrix --tag2-sweep --tag2-param "$m14/pon_tx_tag2" 2>"$m14/err")
expected_tsv14=$(printf '%s\n' \
	'tag2	us_rx_err_delta	g1_rx_delta	g2_rx_delta	g3_rx_delta	pkt_err	txerr5' \
	'0x00b2	8	0	0	0	0x00000000	21' \
	'0x00a2	6	0	0	2	0x00000000	22' \
	'0x0090	0	0	0	8	0x00000000	23' \
	'0x0f90	1	0	0	7	0x00000000	24' \
	'0x0032	2	0	0	6	0x00000000	25')
assert_eq "$out" "$expected_tsv14" "t14 tag2 tsv"
expected_t2=$(printf '%s\n' \
	'0x00b2|0x00b2' \
	'0x00a2|0x00a2' \
	'0x0090|0x0090' \
	'0x0f90|0x0f90' \
	'0x0032|0x0032')
assert_eq "$(cat "$m14/state/tag2.log")" "$expected_t2" "t14 tag2 sequence"
assert_eq "$(cat "$m14/pon_tx_tag2")" "178" "t14 original pon_tx_tag2 restored"
assert_eq "$(cat "$m14/dbg/laser")" "0" "t14 laser parked"

# Test 15: --tag2-sweep handles missing, unwritable, unreadable, empty, and empty-arg paths.
m15=$(new_mock t15_tag2_edges)
out=$(sh "$SCRIPT" --dry-run --dbg-dir "$m15/dbg" --no-sweep --no-matrix \
	--tag2-sweep --tag2-param "$m15/missing_param" 2>"$m15/err")
assert_contains "$out" "ALL	SKIP(MISSING)" "t15a missing skip row"
assert_contains "$(cat "$m15/err")" "skip tag2-sweep: parameter file not found" "t15a missing stderr"
assert_eq "$(cat "$m15/dbg/laser")" "0" "t15a laser parked"

if [ "$(id -u)" -ne 0 ]; then
	m15b=$(new_mock t15b_tag2_ro)
	printf '178\n' > "$m15b/pon_tx_tag2"
	chmod 0444 "$m15b/pon_tx_tag2"
	out=$(sh "$SCRIPT" --dry-run --dbg-dir "$m15b/dbg" --no-sweep --no-matrix \
		--tag2-sweep --tag2-param "$m15b/pon_tx_tag2" 2>"$m15b/err")
	chmod 0644 "$m15b/pon_tx_tag2"
	assert_contains "$out" "ALL	SKIP(UNWRITABLE)" "t15b ro skip row"
	assert_eq "$(cat "$m15b/pon_tx_tag2")" "178" "t15b ro untouched"
	assert_eq "$(cat "$m15b/dbg/laser")" "0" "t15b laser parked"

	m15c=$(new_mock t15c_tag2_wo)
	printf '178\n' > "$m15c/pon_tx_tag2"
	chmod 0200 "$m15c/pon_tx_tag2"
	out=$(sh "$SCRIPT" --dry-run --dbg-dir "$m15c/dbg" --no-sweep --no-matrix \
		--tag2-sweep --tag2-param "$m15c/pon_tx_tag2" 2>"$m15c/err")
	chmod 0644 "$m15c/pon_tx_tag2"
	assert_contains "$out" "ALL	SKIP(UNWRITABLE)" "t15c wo skip row"
	assert_eq "$(cat "$m15c/pon_tx_tag2")" "178" "t15c wo untouched"
	assert_eq "$(cat "$m15c/dbg/laser")" "0" "t15c laser parked"
fi

m15d=$(new_mock t15d_tag2_empty)
: > "$m15d/pon_tx_tag2"
rc=0
sh "$SCRIPT" --dry-run --dbg-dir "$m15d/dbg" --no-sweep --no-matrix \
	--tag2-sweep --tag2-param "$m15d/pon_tx_tag2" >/dev/null 2>"$m15d/err" || rc=$?
[ "$rc" -ne 0 ] || fail "t15d expected non-zero on empty pon_tx_tag2"
assert_eq "$(cat "$m15d/dbg/laser")" "0" "t15d laser parked"

rc=0
sh "$SCRIPT" --dry-run --dbg-dir "$m15/dbg" --tag2-param "" >/dev/null 2>&1 || rc=$?
assert_eq "$rc" "2" "t15e empty tag2-param rejected"

# Test 16: --tag2-sweep restores original value on SIGTERM and on probe failure.
m16=$(new_mock t16_tag2_term)
printf '178\n' > "$m16/pon_tx_tag2"
rc=0
MOCK_STATE="$m16/state" MOCK_TAG2_PARAM="$m16/pon_tx_tag2" MOCK_KILL_CASE="tag2:0x0090" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m16/dbg" --probe-cmd "$HOOK" \
	--no-sweep --no-matrix --tag2-sweep --tag2-param "$m16/pon_tx_tag2" >/dev/null 2>"$m16/err" || rc=$?
assert_eq "$rc" "143" "t16a exit status on SIGTERM"
assert_eq "$(cat "$m16/pon_tx_tag2")" "178" "t16a original pon_tx_tag2 restored on SIGTERM"
assert_eq "$(cat "$m16/dbg/laser")" "0" "t16a laser parked on SIGTERM"

m16b=$(new_mock t16b_tag2_fail)
printf '178\n' > "$m16b/pon_tx_tag2"
rc=0
MOCK_STATE="$m16b/state" MOCK_TAG2_PARAM="$m16b/pon_tx_tag2" MOCK_FAIL_CASE="tag2:0x0f90" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m16b/dbg" --probe-cmd "$HOOK" \
	--no-sweep --no-matrix --tag2-sweep --tag2-param "$m16b/pon_tx_tag2" >/dev/null 2>"$m16b/err" || rc=$?
[ "$rc" -ne 0 ] || fail "t16b expected non-zero on probe failure"
assert_eq "$(cat "$m16b/pon_tx_tag2")" "178" "t16b original pon_tx_tag2 restored on failure"
assert_eq "$(cat "$m16b/dbg/laser")" "0" "t16b laser parked on failure"

m16c=$(new_mock t16c_combined)
printf '178\n' > "$m16c/pon_tx_tag2"
out=$(MOCK_STATE="$m16c/state" MOCK_TARGET_SID=64 MOCK_TAG2_PARAM="$m16c/pon_tx_tag2" \
	sh "$SCRIPT" --dry-run --dbg-dir "$m16c/dbg" --probe-cmd "$HOOK" \
	--sdk-extra --tag2-sweep --tag2-param "$m16c/pon_tx_tag2" 2>"$m16c/err")
assert_contains "$out" "SID: 64 (0x40)" "t16c sweep hit sid 64"
assert_contains "$out" "sid64	0	0	0	8" "t16c matrix sid64 row"
assert_contains "$out" "0x0032	2	0	0	6" "t16c tag2 final row"
assert_eq "$(cat "$m16c/dbg/cnt_mask3")" "fffffe00 ffffffff ffffffff ffffffff" "t16c mask3 restored"
assert_eq "$(cat "$m16c/pon_tx_tag2")" "178" "t16c pon_tx_tag2 restored"
assert_eq "$(cat "$m16c/dbg/laser")" "0" "t16c laser parked"

# Test 17: --no-matrix with --sdk-extra warns clearly and parks laser=0.
m17=$(new_mock t17_nomatrix_extra)
sh "$SCRIPT" --dry-run --dbg-dir "$m17/dbg" --no-sweep --no-matrix --sdk-extra >/dev/null 2>"$m17/err"
assert_contains "$(cat "$m17/err")" "WARN: --sdk-extra ignored because --no-matrix was specified" "t17 warn"
assert_eq "$(cat "$m17/dbg/laser")" "0" "t17 laser parked"

printf 'PASS: pppoe_sid_sweep.sh (17 tests: guards, SID 0x7f/0x10/NONE/0x08, TSV matrix + wrap, sdk-extra + EINVAL skip, tag2-sweep + restore, SIGTERM traps + oamd stop, errors, dry-run)\n'
