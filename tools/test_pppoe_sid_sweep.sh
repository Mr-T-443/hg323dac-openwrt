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

printf 'PASS: pppoe_sid_sweep.sh (10 tests: guards, SID 0x7f/0x10/NONE/0x08, TSV matrix + wrap, SIGTERM traps + oamd stop, errors, dry-run)\n'
