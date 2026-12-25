#!/usr/bin/env bash
# bench_wifi.sh — Privacy-safe dual-band Wi-Fi bench automation for HG323DAC (OpenWrt)
#
# Wraps SSH to root@<TARGET> (default: 192.168.5.1) for repeatable Wi-Fi checks.
# Authentication relies exclusively on your local SSH agent / key or interactive
# SSH prompt. Never hardcode passwords, PSKs, tokens, or unit MAC addresses.
#
# Host key checking:
#   BENCH_STRICT_HOST_KEY defaults to "accept-new" (records a new bench host key
#   on first connect while rejecting unexpected changes). Set it to "yes" when
#   using a pre-populated known_hosts file, or "no" only on an isolated lab link
#   if you frequently reflash ephemeral initramfs images (consider pairing with
#   BENCH_KNOWN_HOSTS=/dev/null instead of editing ~/.ssh/known_hosts).
#
# Environment overrides:
#   BENCH_TARGET           Router IPv4 address (default: 192.168.5.1)
#   BENCH_USER             SSH username (default: root)
#   BENCH_SSH_PORT         SSH port (default: 22)
#   BENCH_STRICT_HOST_KEY  yes | no | accept-new | ask (default: accept-new)
#   BENCH_KNOWN_HOSTS      Optional UserKnownHostsFile path
#   BENCH_RADIO_5G         UCI wireless device for 5 GHz (default: radio1)
#   BENCH_IFACE_2G         2.4 GHz AP interface (default: phy0-ap0)
#   BENCH_IFACE_5G         5 GHz AP interface (default: phy1-ap0)
#   BENCH_IPERF_PORT_2G    iperf3 port for 2.4 GHz / seq test (default: 5201)
#   BENCH_IPERF_PORT_5G    iperf3 port for 5 GHz test (default: 5202)
#   BENCH_SOAK_INTERVAL    Seconds between soak CSV samples (default: 5)
#   BENCH_SSH_BIN          SSH executable (default: ssh)

set -euo pipefail

DRY_RUN=0
TARGET="${BENCH_TARGET:-192.168.5.1}"
SSH_USER="${BENCH_USER:-root}"
SSH_PORT="${BENCH_SSH_PORT:-22}"
STRICT_HOST_KEY="${BENCH_STRICT_HOST_KEY:-accept-new}"
KNOWN_HOSTS="${BENCH_KNOWN_HOSTS:-}"
RADIO_5G="${BENCH_RADIO_5G:-radio1}"
IFACE_2G="${BENCH_IFACE_2G:-phy0-ap0}"
IFACE_5G="${BENCH_IFACE_5G:-phy1-ap0}"
IPERF_PORT_2G="${BENCH_IPERF_PORT_2G:-5201}"
IPERF_PORT_5G="${BENCH_IPERF_PORT_5G:-5202}"
SOAK_INTERVAL="${BENCH_SOAK_INTERVAL:-5}"
SSH_BIN="${BENCH_SSH_BIN:-ssh}"

ORIG_HTMODE=""
AB_RESTORE_ARMED=0

usage() {
	cat <<'EOF'
Usage: bench_wifi.sh [options] <subcommand> [args...]

Options:
  --target <ipv4>    Target router IPv4 address (default: 192.168.5.1)
  --user <name>      SSH username (default: root)
  --port <port>      SSH port 1-65535 (default: 22)
  --dry-run          Print SSH commands without executing them
  -h, --help         Show this help message

Subcommands:
  status                          Read iw dev, stations, driver stats, temp, RAM, IRQs
  irq-check                       Read online CPUs, /proc/interrupts & smp_affinity for eth0/rtl8192fe/rtl8812fe
  pon-safety                      Verify optical TX is strictly OFF (exit != 0 on mismatch)
  ab-widths [secs]                Cycle HT20 / HT40+ / VHT80 on 5 GHz (default: 10s each); restores original htmode via trap
  iperf-srv                       Start iperf3 -s -D on target (BENCH_IPERF_PORT_2G, default 5201)
  iperf-stop                      Stop running iperf3 server on target
  iperf-lan <server_ip> [secs]    Run bridged Wi-Fi <-> GbE iperf3 test to <server_ip> (default: 10s)
  iperf-seq <phone_ip> [secs]     Run sequential TX/RX iperf3 tests to <phone_ip> (default: 15s)
  iperf-simul <ip24> <ip5> [secs] Run parallel 2.4 GHz + 5 GHz iperf3 tests (default: 15s)
  soak <secs>                     Log periodic CSV + summary (temp, RAM, IRQs, stations, drops) for <secs>
EOF
}

die() {
	printf 'ERROR: %s\n' "$*" >&2
	exit 1
}

validate_ipv4() {
	local ip="$1"
	local label="${2:-IP address}"
	local IFS='.'
	local -a octets=()
	local o

	[[ "$ip" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]] || die "invalid $label: '$ip'"
	read -r -a octets <<< "$ip"
	[[ "${#octets[@]}" -eq 4 ]] || die "invalid $label: '$ip'"
	for o in "${octets[@]}"; do
		if [[ "$o" =~ ^0[0-9]+$ ]]; then
			die "invalid $label (leading zero): '$ip'"
		fi
		if (( 10#$o < 0 || 10#$o > 255 )); then
			die "invalid $label (octet out of range): '$ip'"
		fi
	done
}

validate_pos_int() {
	local val="$1"
	local label="${2:-duration}"
	[[ "$val" =~ ^[1-9][0-9]*$ ]] || die "invalid $label (expected positive integer): '$val'"
}

validate_port() {
	local port="$1"
	local label="${2:-port}"
	validate_pos_int "$port" "$label"
	(( 10#$port >= 1 && 10#$port <= 65535 )) || die "invalid $label (must be 1-65535): '$port'"
}

validate_ident() {
	local val="$1"
	local label="${2:-identifier}"
	[[ "$val" =~ ^[A-Za-z0-9_.-]+$ ]] || die "invalid $label: '$val'"
}

validate_htmode() {
	local mode="$1"
	case "$mode" in
		HT20|HT40+|HT40-|VHT20|VHT40|VHT80|VHT160|NOHT|HE20|HE40|HE80) ;;
		*) die "invalid htmode value: '$mode'" ;;
	esac
}

validate_strict_host_key() {
	case "$STRICT_HOST_KEY" in
		yes|no|accept-new|ask) ;;
		*) die "invalid BENCH_STRICT_HOST_KEY: '$STRICT_HOST_KEY' (use yes|no|accept-new|ask)" ;;
	esac
}

run_ssh() {
	local remote_cmd="$1"
	local -a ssh_cmd=(
		"$SSH_BIN"
		-p "$SSH_PORT"
		-o "StrictHostKeyChecking=${STRICT_HOST_KEY}"
		-o "BatchMode=yes"
		-o "ConnectTimeout=10"
	)

	if [[ -n "$KNOWN_HOSTS" ]]; then
		ssh_cmd+=(-o "UserKnownHostsFile=${KNOWN_HOSTS}")
	fi
	ssh_cmd+=("${SSH_USER}@${TARGET}" "$remote_cmd")

	if (( DRY_RUN )); then
		printf '[DRY-RUN] %s\n' "${ssh_cmd[*]}"
		return 0
	fi
	"${ssh_cmd[@]}"
}

cmd_status() {
	[[ $# -eq 0 ]] || die "status takes no arguments"
	local remote_cmd
	remote_cmd="
echo '=== iw dev ==='
iw dev
echo '=== station dump (${IFACE_2G}) ==='
iw dev '${IFACE_2G}' station dump 2>/dev/null || echo '(not available)'
echo '=== station dump (${IFACE_5G}) ==='
iw dev '${IFACE_5G}' station dump 2>/dev/null || echo '(not available)'
echo '=== rtl8192fe/stats ==='
for f in /sys/kernel/debug/ieee80211/phy*/rtl8192fe/stats; do
  [ -r \"\$f\" ] && { echo \"-- \$f\"; cat \"\$f\"; }
done
echo '=== rtl8812fe/stats ==='
for f in /sys/kernel/debug/ieee80211/phy*/rtl8812fe/stats; do
  [ -r \"\$f\" ] && { echo \"-- \$f\"; cat \"\$f\"; }
done
echo '=== thermal ==='
cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo '(not available)'
echo '=== memory ==='
grep -E '^(MemTotal|MemAvailable):' /proc/meminfo
echo '=== interrupts ==='
grep -iE 'rtl8192|rtl8812|pcie|eth0' /proc/interrupts 2>/dev/null || cat /proc/interrupts
"
	run_ssh "$remote_cmd"
}

cmd_irq_check() {
	[[ $# -eq 0 ]] || die "irq-check takes no arguments"
	local remote_cmd
	# shellcheck disable=SC2016
	remote_cmd='
echo "=== online CPUs ==="
cat /sys/devices/system/cpu/online 2>/dev/null || echo "(not available)"
echo "=== interrupts (eth0 / rtl8192fe / rtl8812fe) ==="
grep -iE "CPU0|eth0|rtl8192fe|rtl8812fe" /proc/interrupts 2>/dev/null || echo "(not available)"
echo "=== smp_affinity ==="
for name in eth0 rtl8192fe rtl8812fe; do
  irq=$(awk -v n="$name" "tolower(\$0) ~ tolower(n) {sub(/:/, \"\", \$1); print \$1; exit}" /proc/interrupts 2>/dev/null || true)
  if [ -n "$irq" ] && [ -r "/proc/irq/$irq/smp_affinity" ]; then
    aff=$(tr -d "[:space:]" < "/proc/irq/$irq/smp_affinity")
    printf "%s irq=%s smp_affinity=%s\n" "$name" "$irq" "$aff"
  else
    printf "%s irq=missing\n" "$name"
  fi
done
'
	run_ssh "$remote_cmd"
}

cmd_iperf_srv() {
	[[ $# -eq 0 ]] || die "iperf-srv takes no arguments"
	local remote_cmd
	remote_cmd="
set -eu
command -v iperf3 >/dev/null 2>&1 || { echo 'ERROR: iperf3 not installed on target' >&2; exit 1; }
killall iperf3 >/dev/null 2>&1 || true
iperf3 -s -D -p '${IPERF_PORT_2G}'
echo 'iperf3 server started on port ${IPERF_PORT_2G}'
"
	run_ssh "$remote_cmd"
}

cmd_iperf_stop() {
	[[ $# -eq 0 ]] || die "iperf-stop takes no arguments"
	local remote_cmd
	remote_cmd="
if killall iperf3 >/dev/null 2>&1; then
  echo 'iperf3 server stopped'
else
  echo 'iperf3 server not running'
fi
"
	run_ssh "$remote_cmd"
}

cmd_iperf_lan() {
	[[ $# -ge 1 && $# -le 2 ]] || die "usage: iperf-lan <server_ip> [secs]"
	local server_ip="$1"
	local secs="${2:-10}"
	validate_ipv4 "$server_ip" "LAN server IP"
	validate_pos_int "$secs" "iperf-lan duration"

	printf '=== iperf3 LAN forward (router -> %s:%s, %ss) ===\n' "$server_ip" "$IPERF_PORT_2G" "$secs"
	run_ssh "iperf3 -c '${server_ip}' -p '${IPERF_PORT_2G}' -P 4 -t '${secs}'"
	printf '=== iperf3 LAN reverse (%s:%s -> router, %ss) ===\n' "$server_ip" "$IPERF_PORT_2G" "$secs"
	run_ssh "iperf3 -c '${server_ip}' -p '${IPERF_PORT_2G}' -P 4 -t '${secs}' -R"
}

cmd_pon_safety() {
	[[ $# -eq 0 ]] || die "pon-safety takes no arguments"
	local remote_cmd
	# shellcheck disable=SC2016
	remote_cmd='
set -eu
DBG=/sys/kernel/debug/rtl9603d-pon
FAIL=0
check_eq() {
  key="$1"
  expected="$2"
  actual="$3"
  printf "%s=%s (expected %s)\n" "$key" "$actual" "$expected"
  if [ "$actual" != "$expected" ]; then
    echo "SAFETY FAIL: $key is $actual, expected $expected" >&2
    FAIL=1
  fi
}
read_kv() {
  key="$1"
  if [ -r "$DBG/$key" ]; then
    tr -d "[:space:]" < "$DBG/$key"
  elif [ -r "$DBG/status" ]; then
    grep -oE "(^|[[:space:]])$key=[^[:space:]]+" "$DBG/status" | head -n1 | cut -d= -f2 || echo "missing"
  else
    echo "missing"
  fi
}
check_eq laser 0 "$(read_kv laser)"
check_eq tx_dis_gpio 1 "$(read_kv tx_dis_gpio)"
check_eq gpio0_4_dat 1 "$(read_kv gpio0_4_dat)"
check_eq burst_oe 0 "$(read_kv burst_oe)"
check_eq tx_dis_oe 0 "$(read_kv tx_dis_oe)"
if [ "$FAIL" -ne 0 ]; then
  exit 1
fi
echo "PON SAFETY: PASS (optical TX OFF)"
'
	run_ssh "$remote_cmd"
}

ab_restore_htmode() {
	local rc=$?
	if (( AB_RESTORE_ARMED )) && [[ -n "$ORIG_HTMODE" ]]; then
		AB_RESTORE_ARMED=0
		printf 'Restoring %s htmode=%s\n' "$RADIO_5G" "$ORIG_HTMODE" >&2
		run_ssh "uci set wireless.${RADIO_5G}.htmode='${ORIG_HTMODE}' && uci commit wireless && wifi reload ${RADIO_5G}" || true
	fi
	return "$rc"
}

cmd_ab_widths() {
	local secs="${1:-10}"
	[[ $# -le 1 ]] || die "ab-widths accepts at most 1 argument: [secs]"
	validate_pos_int "$secs" "ab-widths duration"

	local mode
	if (( DRY_RUN )); then
		ORIG_HTMODE="<original_htmode>"
		run_ssh "uci -q get wireless.${RADIO_5G}.htmode"
		for mode in HT20 HT40+ VHT80; do
			printf '=== Width trial: %s (%ss) ===\n' "$mode" "$secs"
			run_ssh "uci set wireless.${RADIO_5G}.htmode='${mode}' && uci commit wireless && wifi reload ${RADIO_5G} && sleep ${secs} && iw dev && for f in /sys/kernel/debug/ieee80211/phy*/rtl8812fe/stats; do [ -r \"\$f\" ] && { echo \"-- \$f\"; cat \"\$f\"; }; done"
		done
		printf '=== Restore original htmode ===\n'
		run_ssh "uci set wireless.${RADIO_5G}.htmode='${ORIG_HTMODE}' && uci commit wireless && wifi reload ${RADIO_5G}"
		return 0
	fi

	ORIG_HTMODE="$(run_ssh "uci -q get wireless.${RADIO_5G}.htmode" | tr -d '[:space:]')"
	validate_htmode "$ORIG_HTMODE"
	printf 'Recorded original %s htmode=%s\n' "$RADIO_5G" "$ORIG_HTMODE"

	AB_RESTORE_ARMED=1
	trap ab_restore_htmode EXIT INT TERM

	for mode in HT20 HT40+ VHT80; do
		printf '=== Width trial: %s (%ss) ===\n' "$mode" "$secs"
		run_ssh "uci set wireless.${RADIO_5G}.htmode='${mode}' && uci commit wireless && wifi reload ${RADIO_5G} && sleep ${secs} && iw dev && for f in /sys/kernel/debug/ieee80211/phy*/rtl8812fe/stats; do [ -r \"\$f\" ] && { echo \"-- \$f\"; cat \"\$f\"; }; done"
	done

	ab_restore_htmode
	trap - EXIT INT TERM
}

cmd_iperf_seq() {
	[[ $# -ge 1 && $# -le 2 ]] || die "usage: iperf-seq <phone_ip> [secs]"
	local phone_ip="$1"
	local secs="${2:-15}"
	validate_ipv4 "$phone_ip" "phone IP"
	validate_pos_int "$secs" "iperf-seq duration"

	printf '=== iperf3 seq forward (router -> %s:%s, %ss) ===\n' "$phone_ip" "$IPERF_PORT_2G" "$secs"
	run_ssh "iperf3 -c '${phone_ip}' -p '${IPERF_PORT_2G}' -t '${secs}'"
	printf '=== iperf3 seq reverse (%s:%s -> router, %ss) ===\n' "$phone_ip" "$IPERF_PORT_2G" "$secs"
	run_ssh "iperf3 -c '${phone_ip}' -p '${IPERF_PORT_2G}' -t '${secs}' -R"
}

cmd_iperf_simul() {
	[[ $# -ge 2 && $# -le 3 ]] || die "usage: iperf-simul <ip24> <ip5> [secs]"
	local ip24="$1"
	local ip5="$2"
	local secs="${3:-15}"
	validate_ipv4 "$ip24" "2.4 GHz peer IP"
	validate_ipv4 "$ip5" "5 GHz peer IP"
	validate_pos_int "$secs" "iperf-simul duration"

	local remote_cmd
	remote_cmd="
set -u
iperf3 -c '${ip24}' -p '${IPERF_PORT_2G}' -t '${secs}' > /tmp/bench_iperf_2g.log 2>&1 &
PID24=\$!
iperf3 -c '${ip5}' -p '${IPERF_PORT_5G}' -t '${secs}' > /tmp/bench_iperf_5g.log 2>&1 &
PID5=\$!
wait \"\$PID24\"; RC24=\$?
wait \"\$PID5\"; RC5=\$?
echo '=== 2.4 GHz iperf3 (rc='\"\$RC24\"') ==='
cat /tmp/bench_iperf_2g.log
echo '=== 5 GHz iperf3 (rc='\"\$RC5\"') ==='
cat /tmp/bench_iperf_5g.log
rm -f /tmp/bench_iperf_2g.log /tmp/bench_iperf_5g.log
[ \"\$RC24\" -eq 0 ] && [ \"\$RC5\" -eq 0 ]
"
	run_ssh "$remote_cmd"
}

cmd_soak() {
	[[ $# -eq 1 ]] || die "usage: soak <secs>"
	local total_secs="$1"
	validate_pos_int "$total_secs" "soak duration"

	local remote_cmd
	remote_cmd="
echo 'timestamp,temp_mc,mem_avail_kb,irqs_total,stations_2g,stations_5g,rx_drop_2g,rx_err_5g'
elapsed=0
min_temp=''
max_temp=''
min_mem=''
first_irq=''
last_irq=''
first_d2=''
last_d2=''
first_d5=''
last_d5=''
samples=0
while [ \"\$elapsed\" -le ${total_secs} ]; do
  ts=\$(date -u +%Y-%m-%dT%H:%M:%SZ)
  temp=\$(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo -1)
  mem=\$(awk '/^MemAvailable:/{print \$2}' /proc/meminfo 2>/dev/null || echo -1)
  irqs=\$(awk 'NR>1{for(i=2;i<=NF;i++) if(\$i~/^[0-9]+\$/) s+=\$i} END{print s+0}' /proc/interrupts 2>/dev/null || echo 0)
  st2=\$(iw dev '${IFACE_2G}' station dump 2>/dev/null | grep -c '^Station ' || echo 0)
  st5=\$(iw dev '${IFACE_5G}' station dump 2>/dev/null | grep -c '^Station ' || echo 0)
  d2=0
  for f in /sys/kernel/debug/ieee80211/phy*/rtl8192fe/stats; do
    [ -r \"\$f\" ] && d2=\$(grep -oE 'rx_drop: [0-9]+' \"\$f\" | head -n1 | awk '{print \$2}')
  done
  d5=0
  for f in /sys/kernel/debug/ieee80211/phy*/rtl8812fe/stats; do
    [ -r \"\$f\" ] && d5=\$(grep -oE 'rx_err: [0-9]+' \"\$f\" | head -n1 | awk '{print \$2}')
  done
  d2=\${d2:-0}
  d5=\${d5:-0}
  if [ \"\$temp\" -ge 0 ] 2>/dev/null; then
    [ -z \"\$min_temp\" ] || [ \"\$temp\" -lt \"\$min_temp\" ] && min_temp=\"\$temp\"
    [ -z \"\$max_temp\" ] || [ \"\$temp\" -gt \"\$max_temp\" ] && max_temp=\"\$temp\"
  fi
  if [ \"\$mem\" -ge 0 ] 2>/dev/null; then
    [ -z \"\$min_mem\" ] || [ \"\$mem\" -lt \"\$min_mem\" ] && min_mem=\"\$mem\"
  fi
  [ -z \"\$first_irq\" ] && first_irq=\"\$irqs\"
  last_irq=\"\$irqs\"
  [ -z \"\$first_d2\" ] && first_d2=\"\$d2\"
  last_d2=\"\$d2\"
  [ -z \"\$first_d5\" ] && first_d5=\"\$d5\"
  last_d5=\"\$d5\"
  samples=\$((samples + 1))
  printf '%s,%s,%s,%s,%s,%s,%s,%s\n' \"\$ts\" \"\$temp\" \"\$mem\" \"\$irqs\" \"\$st2\" \"\$st5\" \"\$d2\" \"\$d5\"
  if [ \"\$elapsed\" -ge ${total_secs} ]; then
    break
  fi
  sleep ${SOAK_INTERVAL}
  elapsed=\$((elapsed + ${SOAK_INTERVAL}))
done
d_irq=\$((last_irq - first_irq))
d_d2=\$((last_d2 - first_d2))
d_d5=\$((last_d5 - first_d5))
printf '# SUMMARY: samples=%s min_temp_mc=%s max_temp_mc=%s min_mem_avail_kb=%s delta_irqs=%s delta_rx_drop_2g=%s delta_rx_err_5g=%s\n' \"\$samples\" \"\${min_temp:-na}\" \"\${max_temp:-na}\" \"\${min_mem:-na}\" \"\$d_irq\" \"\$d_d2\" \"\$d_d5\"
"
	run_ssh "$remote_cmd"
}

main() {
	while [[ $# -gt 0 ]]; do
		case "$1" in
			--target)
				[[ $# -ge 2 ]] || die "--target requires an IPv4 address"
				TARGET="$2"
				shift 2
				;;
			--user)
				[[ $# -ge 2 ]] || die "--user requires a username"
				SSH_USER="$2"
				shift 2
				;;
			--port)
				[[ $# -ge 2 ]] || die "--port requires a port number"
				SSH_PORT="$2"
				shift 2
				;;
			--dry-run)
				DRY_RUN=1
				shift
				;;
			-h|--help)
				usage
				exit 0
				;;
			--)
				shift
				break
				;;
			-*)
				die "unknown option: '$1' (try --help)"
				;;
			*)
				break
				;;
		esac
	done

	validate_ipv4 "$TARGET" "target IP"
	validate_ident "$SSH_USER" "SSH user"
	validate_port "$SSH_PORT" "SSH port"
	validate_strict_host_key
	validate_ident "$RADIO_5G" "BENCH_RADIO_5G"
	validate_ident "$IFACE_2G" "BENCH_IFACE_2G"
	validate_ident "$IFACE_5G" "BENCH_IFACE_5G"
	validate_port "$IPERF_PORT_2G" "BENCH_IPERF_PORT_2G"
	validate_port "$IPERF_PORT_5G" "BENCH_IPERF_PORT_5G"
	validate_pos_int "$SOAK_INTERVAL" "BENCH_SOAK_INTERVAL"

	[[ $# -ge 1 ]] || { usage >&2; exit 1; }
	local subcmd="$1"
	shift

	case "$subcmd" in
		status)      cmd_status "$@" ;;
		irq-check)   cmd_irq_check "$@" ;;
		pon-safety)  cmd_pon_safety "$@" ;;
		ab-widths)   cmd_ab_widths "$@" ;;
		iperf-srv)   cmd_iperf_srv "$@" ;;
		iperf-stop)  cmd_iperf_stop "$@" ;;
		iperf-lan)   cmd_iperf_lan "$@" ;;
		iperf-seq)   cmd_iperf_seq "$@" ;;
		iperf-simul) cmd_iperf_simul "$@" ;;
		soak)        cmd_soak "$@" ;;
		*)           die "unknown subcommand: '$subcmd' (try --help)" ;;
	esac
}

main "$@"
