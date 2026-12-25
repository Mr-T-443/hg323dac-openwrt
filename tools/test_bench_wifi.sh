#!/usr/bin/env bash
# test_bench_wifi.sh — Offline mock-SSH and --dry-run tests for tools/bench_wifi.sh
set -euo pipefail

cd "$(dirname "$0")/.."
SCRIPT="$PWD/tools/bench_wifi.sh"
TMPDIR_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/bench-wifi-test.XXXXXXXX")"
trap 'rm -rf "$TMPDIR_ROOT"' EXIT

LOG_FILE="$TMPDIR_ROOT/ssh.log"
STUB_SSH="$TMPDIR_ROOT/ssh"

fail() {
	printf 'FAIL: %s\n' "$*" >&2
	exit 1
}

assert_contains() {
	local haystack="$1"
	local needle="$2"
	local desc="$3"
	[[ "$haystack" == *"$needle"* ]] || fail "$desc: expected '$needle' in output:\n$haystack"
}

assert_rc() {
	local expected="$1"
	local desc="$2"
	shift 2
	local rc=0
	local out
	out="$("$@" 2>&1)" || rc=$?
	[[ "$rc" -eq "$expected" ]] || fail "$desc: expected rc=$expected, got rc=$rc (out: $out)"
	LAST_OUT="$out"
}

# Build a stub ssh binary that records all invocations and returns realistic responses.
cat > "$STUB_SSH" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
LOG="${BENCH_TEST_SSH_LOG:?}"
printf 'CALL: %s\n' "$*" >> "$LOG"
# Last argument is the remote command string.
REMOTE="${@: -1}"

if [[ "$REMOTE" == "uci -q get wireless.radio1.htmode" ]]; then
	printf '%s\n' "${MOCK_ORIG_HTMODE:-HT20}"
	exit 0
fi

if [[ -n "${MOCK_FAIL_ON:-}" && "$REMOTE" == *"$MOCK_FAIL_ON"* ]]; then
	printf 'mock failure on: %s\n' "$MOCK_FAIL_ON" >&2
	exit 2
fi

if [[ "$REMOTE" == *"PON SAFETY"* ]]; then
	if [[ "${MOCK_PON_FAIL:-0}" == "1" ]]; then
		printf 'laser=1 (expected 0)\n'
		printf 'SAFETY FAIL: laser is 1, expected 0\n' >&2
		exit 1
	fi
	printf 'laser=0 (expected 0)\ntx_dis_gpio=1 (expected 1)\ngpio0_4_dat=1 (expected 1)\nburst_oe=0 (expected 0)\ntx_dis_oe=0 (expected 0)\nPON SAFETY: PASS (optical TX OFF)\n'
	exit 0
fi

if [[ "$REMOTE" == *"timestamp,temp_mc,mem_avail_kb"* ]]; then
	printf 'timestamp,temp_mc,mem_avail_kb,irqs_total,stations_2g,stations_5g,rx_drop_2g,rx_err_5g\n'
	printf '2026-12-25T00:00:00Z,49000,64692,12345,1,1,0,0\n'
	printf '2026-12-25T00:00:05Z,54000,60392,12900,1,1,2,0\n'
	printf '# SUMMARY: samples=2 min_temp_mc=49000 max_temp_mc=54000 min_mem_avail_kb=60392 delta_irqs=555 delta_rx_drop_2g=2 delta_rx_err_5g=0\n'
	exit 0
fi

if [[ "$REMOTE" == *"smp_affinity"* ]]; then
	printf '=== online CPUs ===\n0-1\n=== interrupts ===\neth0 CPU1\nrtl8192fe CPU0\nrtl8812fe CPU0\n=== smp_affinity ===\neth0 irq=24 smp_affinity=2\nrtl8192fe irq=30 smp_affinity=1\nrtl8812fe irq=31 smp_affinity=1\n'
	exit 0
fi

if [[ "$REMOTE" == *"iperf3 -s -D"* ]]; then
	printf 'iperf3 server started on port 5201\n'
	exit 0
fi

if [[ "$REMOTE" == *"killall iperf3"* ]]; then
	printf 'iperf3 server stopped\n'
	exit 0
fi

printf 'MOCK_OK\n'
EOF
chmod +x "$STUB_SSH"

LAST_OUT=""

# 1. Static privacy / safety check on bench_wifi.sh (no hardcoded passwords/keys/home paths).
if grep -Eni 'sshpass|password=|psk=|BEGIN (RSA|OPENSSH|EC) PRIVATE KEY|/home/[a-z]' "$SCRIPT"; then
	fail "bench_wifi.sh contains forbidden secret/password/home-path pattern"
fi

# 2. Usage and help.
assert_rc 0 "help flag" "$SCRIPT" --help
assert_contains "$LAST_OUT" "Subcommands:" "help mentions subcommands"
assert_rc 1 "missing subcommand" "$SCRIPT"
assert_rc 1 "unknown subcommand" "$SCRIPT" --dry-run bogus-cmd
assert_rc 1 "unknown option" "$SCRIPT" --unknown-opt status

# 3. Strict input validation.
assert_rc 1 "bad target IP (alpha)" "$SCRIPT" --dry-run --target not-an-ip status
assert_rc 1 "bad target IP (octet > 255)" "$SCRIPT" --dry-run --target 192.168.5.300 status
assert_rc 1 "bad target IP (leading zero)" "$SCRIPT" --dry-run --target 192.168.05.1 status
assert_rc 1 "bad ssh port (0)" "$SCRIPT" --dry-run --port 0 status
assert_rc 1 "bad ssh port (70000)" "$SCRIPT" --dry-run --port 70000 status
assert_rc 1 "bad strict host key" env BENCH_STRICT_HOST_KEY=invalid "$SCRIPT" --dry-run status
assert_rc 1 "bad ab-widths secs" "$SCRIPT" --dry-run ab-widths abc
assert_rc 1 "bad ab-widths zero" "$SCRIPT" --dry-run ab-widths 0
assert_rc 1 "bad iperf-seq ip" "$SCRIPT" --dry-run iperf-seq 999.1.1.1 10
assert_rc 1 "bad iperf-seq secs" "$SCRIPT" --dry-run iperf-seq 192.168.5.100 -5
assert_rc 1 "bad iperf-simul missing args" "$SCRIPT" --dry-run iperf-simul 192.168.5.100
assert_rc 1 "bad iperf-simul ip5" "$SCRIPT" --dry-run iperf-simul 192.168.5.100 '192.168.5.2;id'
assert_rc 1 "bad soak missing secs" "$SCRIPT" --dry-run soak
assert_rc 1 "bad soak non-numeric" "$SCRIPT" --dry-run soak 10s
assert_rc 1 "status extra arg" "$SCRIPT" --dry-run status extra
assert_rc 1 "irq-check extra arg" "$SCRIPT" --dry-run irq-check extra
assert_rc 1 "iperf-srv extra arg" "$SCRIPT" --dry-run iperf-srv extra
assert_rc 1 "iperf-stop extra arg" "$SCRIPT" --dry-run iperf-stop extra
assert_rc 1 "bad iperf-lan missing ip" "$SCRIPT" --dry-run iperf-lan
assert_rc 1 "bad iperf-lan ip" "$SCRIPT" --dry-run iperf-lan 999.0.0.1 10
assert_rc 1 "bad iperf-lan secs" "$SCRIPT" --dry-run iperf-lan 192.168.5.10 0
assert_rc 1 "pon-safety extra arg" "$SCRIPT" --dry-run pon-safety extra

# 4. --dry-run coverage for every subcommand (stub ssh must NOT be called).
: > "$LOG_FILE"
run_dry() {
	env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" --dry-run "$@"
}

assert_rc 0 "dry-run status" run_dry status
assert_contains "$LAST_OUT" "[DRY-RUN]" "dry-run status prefix"
assert_contains "$LAST_OUT" "rtl8192fe/stats" "dry-run status reads 8192fe"
assert_contains "$LAST_OUT" "rtl8812fe/stats" "dry-run status reads 8812fe"
assert_contains "$LAST_OUT" "StrictHostKeyChecking=accept-new" "dry-run status host key policy"

assert_rc 0 "dry-run irq-check" run_dry irq-check
assert_contains "$LAST_OUT" "/sys/devices/system/cpu/online" "dry-run irq-check online CPUs"
assert_contains "$LAST_OUT" "smp_affinity" "dry-run irq-check smp_affinity"
assert_contains "$LAST_OUT" "rtl8192fe" "dry-run irq-check 8192fe"
assert_contains "$LAST_OUT" "rtl8812fe" "dry-run irq-check 8812fe"

assert_rc 0 "dry-run iperf-srv" run_dry iperf-srv
assert_contains "$LAST_OUT" "iperf3 -s -D -p '5201'" "dry-run iperf-srv command"

assert_rc 0 "dry-run iperf-stop" run_dry iperf-stop
assert_contains "$LAST_OUT" "killall iperf3" "dry-run iperf-stop command"

assert_rc 0 "dry-run iperf-lan" run_dry iperf-lan 192.168.5.10 10
assert_contains "$LAST_OUT" "iperf3 -c '192.168.5.10' -p '5201' -P 4 -t '10'" "dry-run iperf-lan fwd"
assert_contains "$LAST_OUT" "-R" "dry-run iperf-lan rev"

assert_rc 0 "dry-run pon-safety" run_dry pon-safety
assert_contains "$LAST_OUT" "laser" "dry-run pon-safety checks laser"
assert_contains "$LAST_OUT" "tx_dis_gpio" "dry-run pon-safety checks tx_dis_gpio"
assert_contains "$LAST_OUT" "gpio0_4_dat" "dry-run pon-safety checks gpio0_4_dat"
assert_contains "$LAST_OUT" "burst_oe" "dry-run pon-safety checks burst_oe"
assert_contains "$LAST_OUT" "tx_dis_oe" "dry-run pon-safety checks tx_dis_oe"

assert_rc 0 "dry-run ab-widths" run_dry ab-widths 12
assert_contains "$LAST_OUT" "HT20" "dry-run ab-widths HT20"
assert_contains "$LAST_OUT" "HT40+" "dry-run ab-widths HT40+"
assert_contains "$LAST_OUT" "VHT80" "dry-run ab-widths VHT80"
assert_contains "$LAST_OUT" "sleep 12" "dry-run ab-widths secs"
assert_contains "$LAST_OUT" "Restore original htmode" "dry-run ab-widths restore"

assert_rc 0 "dry-run iperf-seq" run_dry iperf-seq 192.168.5.130 20
assert_contains "$LAST_OUT" "iperf3 -c '192.168.5.130' -p '5201' -t '20'" "dry-run iperf-seq fwd"
assert_contains "$LAST_OUT" "-R" "dry-run iperf-seq rev"

assert_rc 0 "dry-run iperf-simul" run_dry iperf-simul 192.168.5.130 192.168.5.203 15
assert_contains "$LAST_OUT" "192.168.5.130" "dry-run iperf-simul ip24"
assert_contains "$LAST_OUT" "192.168.5.203" "dry-run iperf-simul ip5"
assert_contains "$LAST_OUT" "-t '15'" "dry-run iperf-simul secs"

assert_rc 0 "dry-run soak" run_dry soak 30
assert_contains "$LAST_OUT" "timestamp,temp_mc,mem_avail_kb,irqs_total,stations_2g,stations_5g,rx_drop_2g,rx_err_5g" "dry-run soak header"
assert_contains "$LAST_OUT" "# SUMMARY:" "dry-run soak summary"

[[ ! -s "$LOG_FILE" ]] || fail "--dry-run invoked ssh unexpectedly: $(<"$LOG_FILE")"

# 5. Stubbed SSH execution tests.
: > "$LOG_FILE"
assert_rc 0 "mock status" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" --target 192.168.5.1 status
assert_contains "$(<"$LOG_FILE")" "root@192.168.5.1" "mock status ssh target"

: > "$LOG_FILE"
assert_rc 0 "mock pon-safety pass" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" pon-safety
assert_contains "$LAST_OUT" "PON SAFETY: PASS" "mock pon-safety pass message"

assert_rc 1 "mock pon-safety fail" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" MOCK_PON_FAIL=1 "$SCRIPT" pon-safety
assert_contains "$LAST_OUT" "SAFETY FAIL" "mock pon-safety fail message"

# ab-widths normal flow: reads original htmode, tests 3 widths, restores original.
: > "$LOG_FILE"
assert_rc 0 "mock ab-widths normal" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" MOCK_ORIG_HTMODE=HT20 "$SCRIPT" ab-widths 3
assert_contains "$(<"$LOG_FILE")" "uci set wireless.radio1.htmode='HT20'" "ab-widths HT20"
assert_contains "$(<"$LOG_FILE")" "uci set wireless.radio1.htmode='HT40+'" "ab-widths HT40+"
assert_contains "$(<"$LOG_FILE")" "uci set wireless.radio1.htmode='VHT80'" "ab-widths VHT80"
TAIL_CALL="$(tail -n 1 "$LOG_FILE")"
assert_contains "$TAIL_CALL" "htmode='HT20'" "ab-widths restores original HT20"

# ab-widths failure mid-run: trap MUST still restore original htmode.
: > "$LOG_FILE"
assert_rc 2 "mock ab-widths restore on error" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" MOCK_ORIG_HTMODE=HT40+ MOCK_FAIL_ON="htmode='VHT80'" "$SCRIPT" ab-widths 3
assert_contains "$LAST_OUT" "Restoring radio1 htmode=HT40+" "ab-widths trap logs restore"
TAIL_CALL="$(tail -n 1 "$LOG_FILE")"
assert_contains "$TAIL_CALL" "htmode='HT40+'" "ab-widths trap restores original HT40+"

# ab-widths invalid original htmode from router must fail closed.
: > "$LOG_FILE"
assert_rc 1 "mock ab-widths bad orig htmode" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" MOCK_ORIG_HTMODE="BAD;rm" "$SCRIPT" ab-widths 3
assert_contains "$LAST_OUT" "invalid htmode value" "ab-widths rejects bad htmode"

: > "$LOG_FILE"
assert_rc 0 "mock iperf-seq" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" iperf-seq 192.168.5.130 5
assert_contains "$(<"$LOG_FILE")" "192.168.5.130" "mock iperf-seq target"

: > "$LOG_FILE"
assert_rc 0 "mock iperf-simul" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" iperf-simul 192.168.5.130 192.168.5.203 5
assert_contains "$(<"$LOG_FILE")" "192.168.5.203" "mock iperf-simul ip5"

: > "$LOG_FILE"
assert_rc 0 "mock irq-check" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" irq-check
assert_contains "$LAST_OUT" "eth0 irq=24 smp_affinity=2" "mock irq-check eth0"
assert_contains "$LAST_OUT" "rtl8812fe irq=31 smp_affinity=1" "mock irq-check 8812fe"

: > "$LOG_FILE"
assert_rc 0 "mock iperf-srv" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" iperf-srv
assert_contains "$LAST_OUT" "iperf3 server started on port 5201" "mock iperf-srv"

: > "$LOG_FILE"
assert_rc 0 "mock iperf-stop" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" iperf-stop
assert_contains "$LAST_OUT" "iperf3 server stopped" "mock iperf-stop"

: > "$LOG_FILE"
assert_rc 0 "mock iperf-lan" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" iperf-lan 192.168.5.10 5
assert_contains "$(<"$LOG_FILE")" "192.168.5.10" "mock iperf-lan target"

: > "$LOG_FILE"
assert_rc 0 "mock soak" env BENCH_SSH_BIN="$STUB_SSH" BENCH_TEST_SSH_LOG="$LOG_FILE" "$SCRIPT" soak 10
assert_contains "$LAST_OUT" "timestamp,temp_mc,mem_avail_kb" "mock soak CSV header"
assert_contains "$LAST_OUT" "min_temp_mc=49000 max_temp_mc=54000 min_mem_avail_kb=60392" "mock soak summary"
assert_contains "$LAST_OUT" "delta_irqs=555 delta_rx_drop_2g=2 delta_rx_err_5g=0" "mock soak deltas"

printf 'PASS: tools/bench_wifi.sh (help, validation, dry-run, mock SSH, restore trap, privacy check)\n'
