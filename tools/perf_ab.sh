#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Measurement-driven A/B performance tuner and benchmark harness for OpenWrt
# (HG323DAC: MIPS interAptiv 2C/4T, 115.6 MiB RAM, EPON PPPoE, SQM/CAKE,
# dnsmasq + https-dns-proxy).
#
# Safety invariants:
#   - Zero flash wear by default: --mode apply operates in RAM only unless
#     --commit is explicitly passed (no uci commit, no sysctl config writes).
#   - Pristine baseline backup in /tmp/perf_ab_baseline.state (never
#     overwritten across A/B switches) with atomic writes and --mode restore.
#   - Refuses --mode apply (and --mode restore) without --live or --dry-run.
#   - Automatic rollback to baseline if a live apply step fails mid-flight.
#   - Never touches optical TX controls, bootenv, flash partitions, oamd,
#     firewall state, or LAN addressing.

set -eu

# Defaults (all overridable via flags or environment variables).
MODE=""
PROFILE=""
PROFILE_SNAP=0
LIVE=0
DRY_RUN=0
COMMIT=0
FORMAT="tsv"
FIX_WAN6_DUP=0
MAX_LOAD="${PERF_AB_MAX_LOAD:-1.50}"
SYSCTL_LAST_SKIPPED=0
TIMING_SRC="date_s"
PREFLIGHT_STATUS="ok"
PREFLIGHT_WAN6_DUP=0
PREFLIGHT_UBUS_ERR=0
PREFLIGHT_HIGH_LOAD=0
PREFLIGHT_LOAD1="n/a"
PREFLIGHT_WARNINGS=""

STATE_FILE="${PERF_AB_STATE_FILE:-/tmp/perf_ab_baseline.state}"
SYSCTL_CONF="${PERF_AB_SYSCTL_CONF:-/etc/sysctl.d/99-perf-ab.conf}"
PROC_ROOT="${PERF_AB_PROC_ROOT:-/proc}"
SYS_ROOT="${PERF_AB_SYS_ROOT:-/sys}"
DNSMASQ_INIT="${PERF_AB_DNSMASQ_INIT:-/etc/init.d/dnsmasq}"

EGRESS_IFACE="${PERF_AB_IFACE:-pppoe-wan}"
INGRESS_IFACE="${PERF_AB_INGRESS_IFACE:-}"
INGRESS_EXPLICIT=0
UP_RATE="${PERF_AB_UP_RATE:-90mbit}"
DOWN_RATE="${PERF_AB_DOWN_RATE:-90mbit}"
OVERHEAD="${PERF_AB_OVERHEAD:-42}"
RPS_MASK="${PERF_AB_RPS_MASK:-0}"

DNS_SERVER="${PERF_AB_DNS_SERVER:-127.0.0.1}"
DOMAINS="${PERF_AB_DOMAINS:-example.com example.org cloudflare.com kernel.org openwrt.org}"
IPV4_TARGET="${PERF_AB_IPV4_TARGET:-1.1.1.1}"
IPV6_TARGET="${PERF_AB_IPV6_TARGET:-2606:4700:4700::1111}"
PING_COUNT="${PERF_AB_PING_COUNT:-5}"
PING_TIMEOUT="${PERF_AB_PING_TIMEOUT:-1}"
SAMPLE_SEC="${PERF_AB_SAMPLE_SEC:-1}"
LOAD_URL="${PERF_AB_LOAD_URL:-}"
LOAD_CMD="${PERF_AB_LOAD_CMD:-}"
STALE_CACHE_TTL="${PERF_AB_STALE_CACHE_TTL:-3600}"

LOAD_PID=""
TMP_FILES=""
CLEANUP_DONE=0
SYSCTL_CONF_MARKER="# Managed by perf_ab.sh"

# Runtime sysctl baseline keys (order preserved).
SYSCTL_KEYS="net.core.netdev_budget_usecs net.core.netdev_budget vm.swappiness net.ipv4.tcp_fastopen net.netfilter.nf_conntrack_max net.ipv4.tcp_rmem net.ipv4.tcp_wmem net.core.rmem_max net.core.wmem_max"

usage() {
	cat <<'EOF'
Usage: perf_ab.sh --mode <bench|apply|restore|profile-snap> [options]

Modes:
  --mode bench                    Measure DNS, RTT, CAKE qdisc, RAM, CPU, IRQs, thermal
  --mode apply --profile <name>   Apply profile (baseline|lowlat|maxtput|lean)
  --mode restore                  Restore untouched baseline snapshot from state file
  --mode profile-snap             Read-only snapshot of RPS, sysctl, IRQ affinity, tc, Wi-Fi stats
  --profile-snap                  Shorthand for --mode profile-snap (or append to --mode bench)

Execution guards (required for apply and restore):
  --live                          Execute mutations on the target
  --dry-run                       Print planned actions without changing state
  --commit                        Persist apply changes (sysctl.d + uci commit); off by default

Common options:
  --format <tsv|json>             Output format for --mode bench (default: tsv)
  --state-file <path>             Baseline state file (default: /tmp/perf_ab_baseline.state)
  --sysctl-conf <path>            Persistent sysctl file used only with --commit
                                  (default: /etc/sysctl.d/99-perf-ab.conf)
  --proc-root <path>              Procfs root (default: /proc)
  --sys-root <path>               Sysfs root (default: /sys)
  --dnsmasq-init <path>           dnsmasq init script (default: /etc/init.d/dnsmasq)
  --iface <name>                  Egress WAN interface (default: pppoe-wan)
  --ingress-iface <name>          Ingress IFB interface (default: ifb4<iface>)
  --up-rate <rate>                CAKE egress bandwidth (default: 90mbit)
  --down-rate <rate>              CAKE ingress bandwidth (default: 90mbit)
  --overhead <0..256>             CAKE framing overhead bytes (default: 42)
  --rps-mask <hex>                Optional explicit SMT-aware RPS CPU mask (default: 0, untouched)
  --fix-wan6-dup                  Set network.wan.ipv6='1' during apply to silence wan_6 error

Benchmark options:
  --dns-server <ip>               DNS server to query (default: 127.0.0.1)
  --domains "d1 d2 ..."           Space-separated domains (default: 5 public domains)
  --ipv4-target <ip>              IPv4 ping target (default: 1.1.1.1)
  --ipv6-target <ip>              IPv6 ping target (default: 2606:4700:4700::1111)
  --ping-count <n>                Echo count per RTT test (default: 5)
  --ping-timeout <sec>            Per-packet timeout seconds (default: 1)
  --sample-sec <sec>              CPU/IRQ delta sampling window in seconds (default: 1)
  --load-url <url>                Optional HTTP(S) URL streamed during loaded RTT test
  --load-cmd <cmd>                Optional command run during loaded RTT test
  --max-load <num>                Preflight 1m loadavg warning threshold (default: 1.50)
  -h, --help                      Show this help message
EOF
}

die() {
	printf 'ERROR: %s\n' "$*" >&2
	exit 1
}

warn() {
	printf 'WARN: %s\n' "$*" >&2
}

info() {
	printf 'INFO: %s\n' "$*" >&2
}

register_tmp() {
	TMP_FILES="${TMP_FILES}${TMP_FILES:+ }$1"
}

stop_load() {
	if [ -n "$LOAD_PID" ]; then
		kill "$LOAD_PID" 2>/dev/null || true
		wait "$LOAD_PID" 2>/dev/null || true
		LOAD_PID=""
	fi
}

cleanup() {
	cl_rc=$?
	if [ "$CLEANUP_DONE" -ne 0 ]; then
		exit "$cl_rc"
	fi
	CLEANUP_DONE=1
	trap '' INT TERM
	stop_load
	for cl_f in $TMP_FILES; do
		rm -f "$cl_f" 2>/dev/null || true
	done
	exit "$cl_rc"
}

trap cleanup EXIT INT TERM

is_uint() {
	case "$1" in
		""|*[!0-9]*) return 1 ;;
		*) return 0 ;;
	esac
}

is_pos_int() {
	case "$1" in
		""|0|*[!0-9]*) return 1 ;;
		*) return 0 ;;
	esac
}

is_hex() {
	case "$1" in
		""|*[!0-9a-fA-F]*) return 1 ;;
		*) return 0 ;;
	esac
}

is_iface() {
	case "$1" in
		""|-*|*[!A-Za-z0-9_.-]*) return 1 ;;
		*) return 0 ;;
	esac
}

is_domain() {
	case "$1" in
		""|-*|.*|*[!A-Za-z0-9.-]*) return 1 ;;
		*) return 0 ;;
	esac
}

is_ipv4() {
	iv_ip=$1
	case "$iv_ip" in
		""|*[!0-9.]*|.*|*.|*..*) return 1 ;;
	esac
	iv_old_ifs=$IFS
	IFS=.
	# shellcheck disable=SC2086
	set -- $iv_ip
	IFS=$iv_old_ifs
	[ "$#" -eq 4 ] || return 1
	for iv_oct in "$@"; do
		case "$iv_oct" in
			0[0-9]*) return 1 ;;
		esac
		[ "$iv_oct" -ge 0 ] && [ "$iv_oct" -le 255 ] || return 1
	done
	return 0
}

is_ipv6() {
	case "$1" in
		""|*[!0-9a-fA-F:]*) return 1 ;;
		*:*) return 0 ;;
		*) return 1 ;;
	esac
}

is_rate() {
	case "$1" in
		[1-9]*kbit) ir_num=${1%kbit} ;;
		[1-9]*mbit) ir_num=${1%mbit} ;;
		[1-9]*gbit) ir_num=${1%gbit} ;;
		[1-9]*kbps) ir_num=${1%kbps} ;;
		[1-9]*mbps) ir_num=${1%mbps} ;;
		[1-9]*bit)  ir_num=${1%bit} ;;
		[1-9]*bps)  ir_num=${1%bps} ;;
		*) return 1 ;;
	esac
	is_pos_int "$ir_num"
}

is_url() {
	case "$1" in
		http://*|https://*)
			case "$1" in
				*[[:space:]\"\'\;\|]*) return 1 ;;
				*) return 0 ;;
			esac
			;;
		*) return 1 ;;
	esac
}

is_json_number() {
	case "$1" in
		""|*[!0-9.-]*|-|.|*..*|*-) return 1 ;;
		-*)
			jn_rest=${1#-}
			case "$jn_rest" in
				*-*) return 1 ;;
			esac
			;;
	esac
	awk -v v="$1" 'BEGIN { exit (v ~ /^-?[0-9]+(\.[0-9]+)?$/ ? 0 : 1) }'
}

json_escape() {
	printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' | tr '\r\n\t' '   '
}

sysctl_key_to_state() {
	printf '%s' "$1" | tr '.' '_'
}

append_line() {
	if [ -n "$1" ]; then
		printf '%s\n%s' "$1" "$2"
	else
		printf '%s' "$2"
	fi
}

# Detect kernel HZ if exposed via env override or /proc/config.gz (read-only).
detect_kernel_hz() {
	if [ -n "${PERF_AB_KERNEL_HZ:-}" ] && is_pos_int "$PERF_AB_KERNEL_HZ"; then
		printf '%s\n' "$PERF_AB_KERNEL_HZ"
		return 0
	fi
	dk_cfg="$PROC_ROOT/config.gz"
	if [ -r "$dk_cfg" ]; then
		dk_hz=""
		if command -v zcat >/dev/null 2>&1; then
			dk_hz=$(zcat "$dk_cfg" 2>/dev/null | sed -n 's/^CONFIG_HZ=\([0-9][0-9]*\)$/\1/p' | head -n 1 || true)
		elif command -v gzip >/dev/null 2>&1; then
			dk_hz=$(gzip -dc "$dk_cfg" 2>/dev/null | sed -n 's/^CONFIG_HZ=\([0-9][0-9]*\)$/\1/p' | head -n 1 || true)
		fi
		if is_pos_int "$dk_hz"; then
			printf '%s\n' "$dk_hz"
			return 0
		fi
	fi
	printf '\n'
}

# Linux 6.18 enforces netdev_budget_usecs >= 2 * USEC_PER_SEC / HZ.
netdev_budget_min_usecs() {
	nb_hz=$(detect_kernel_hz)
	if is_pos_int "$nb_hz"; then
		printf '%s\n' "$((2000000 / nb_hz))"
	else
		printf '\n'
	fi
}

# Read integer milliseconds from /proc/uptime centiseconds (IEEE-754 awk safe on 32-bit).
read_uptime_ms() {
	[ -r "$PROC_ROOT/uptime" ] || return 1
	awk 'NR == 1 {
		tok = $1
		if (tok ~ /^[0-9]+(\.[0-9]+)?$/) {
			dot = index(tok, ".")
			if (dot > 0) {
				sec = substr(tok, 1, dot - 1) + 0
				frac = substr(tok, dot + 1)
				while (length(frac) < 3) frac = frac "0"
				ms = sec * 1000 + substr(frac, 1, 3) + 0
			} else {
				ms = (tok + 0) * 1000
			}
			printf "%.0f\n", ms
			found = 1
			exit
		}
	} END { if (!found) exit 1 }' "$PROC_ROOT/uptime" 2>/dev/null
}

# Report active clock source for elapsed timing.
detect_timing_src() {
	if read_uptime_ms >/dev/null 2>&1; then
		printf 'proc_uptime_cs\n'
		return 0
	fi
	dt_val=$(date +%s%3N 2>/dev/null || true)
	case "$dt_val" in
		""|*[!0-9]*)
			printf 'date_s\n'
			;;
		*)
			if [ "${#dt_val}" -ge 13 ]; then
				printf 'date_ms\n'
			else
				printf 'date_s\n'
			fi
			;;
	esac
}

# Read current monotonic timestamp in milliseconds (POSIX + BusyBox safe).
# Prefers /proc/uptime centiseconds over date +%s%3N (unsupported on BusyBox).
now_ms() {
	if nm_up=$(read_uptime_ms); then
		printf '%s\n' "$nm_up"
		return 0
	fi
	nm_val=$(date +%s%3N 2>/dev/null || true)
	case "$nm_val" in
		""|*[!0-9]*)
			nm_s=$(date +%s 2>/dev/null || true)
			case "$nm_s" in
				""|*[!0-9]*) printf '0\n' ;;
				*) printf '%s000\n' "$nm_s" ;;
			esac
			;;
		*)
			if [ "${#nm_val}" -ge 13 ]; then
				printf '%s\n' "$nm_val"
			else
				nm_s=$(date +%s 2>/dev/null || true)
				case "$nm_s" in
					""|*[!0-9]*) printf '0\n' ;;
					*) printf '%s000\n' "$nm_s" ;;
				esac
			fi
			;;
	esac
}

elapsed_ms() {
	awk -v a="$1" -v b="$2" 'BEGIN { d = b - a; if (d < 0) d = 0; printf "%.0f\n", d }'
}

# Emit a metric row into BENCH_OUT_FILE in TSV or JSON format.
BENCH_FIRST=1
emit_kv() {
	ek_key=$1
	ek_val=$2
	if [ "$FORMAT" = "tsv" ]; then
		printf '%s\t%s\n' "$ek_key" "$ek_val"
	else
		if [ "$BENCH_FIRST" -eq 0 ]; then
			printf ',\n'
		fi
		BENCH_FIRST=0
		ek_esc_key=$(json_escape "$ek_key")
		if is_json_number "$ek_val"; then
			printf '  "%s": %s' "$ek_esc_key" "$ek_val"
		else
			ek_esc_val=$(json_escape "$ek_val")
			printf '  "%s": "%s"' "$ek_esc_key" "$ek_esc_val"
		fi
	fi
}

# Measure a single DNS lookup in milliseconds; prints integer ms or "na".
dns_query_ms() {
	dq_tool=$1
	dq_dom=$2
	if [ "$dq_tool" = "dig" ]; then
		dq_out=$(dig +time=2 +tries=1 "@$DNS_SERVER" "$dq_dom" 2>/dev/null || true)
		dq_ms=$(printf '%s\n' "$dq_out" | awk '/Query time:/ {
			for (i = 1; i <= NF; i++) {
				if ($i == "time:" && i + 1 <= NF) {
					print $(i + 1)
					found = 1
					exit
				}
			}
		} END { if (!found) print "" }')
		if is_uint "$dq_ms"; then
			printf '%s\n' "$dq_ms"
			return 0
		fi
		# Fallback to elapsed time if stub/version omits Query time line.
		dq_t0=$(now_ms)
		dig +time=2 +tries=1 "@$DNS_SERVER" "$dq_dom" >/dev/null 2>&1 || {
			printf 'na\n'
			return 0
		}
		dq_t1=$(now_ms)
		elapsed_ms "$dq_t0" "$dq_t1"
		return 0
	elif [ "$dq_tool" = "nslookup" ]; then
		dq_t0=$(now_ms)
		if ! nslookup "$dq_dom" "$DNS_SERVER" >/dev/null 2>&1; then
			printf 'na\n'
			return 0
		fi
		dq_t1=$(now_ms)
		elapsed_ms "$dq_t0" "$dq_t1"
		return 0
	fi
	printf 'na\n'
}

# Summarize space-separated integer ms values -> "avg max" or "na na".
calc_ms_stats() {
	awk -v raw="$1" 'BEGIN {
		n = split(raw, a, /[[:space:]]+/)
		cnt = 0; sum = 0; mx = -1
		for (i = 1; i <= n; i++) {
			if (a[i] ~ /^[0-9]+$/) {
				v = a[i] + 0
				sum += v
				if (v > mx) mx = v
				cnt++
			}
		}
		if (cnt == 0) {
			print "na na"
		} else {
			printf "%.2f %d\n", sum / cnt, mx
		}
	}'
}

run_dns_bench() {
	rd_tool="na"
	if command -v dig >/dev/null 2>&1; then
		rd_tool="dig"
	elif command -v nslookup >/dev/null 2>&1; then
		rd_tool="nslookup"
	fi

	DNS_TOOL="$rd_tool"
	DNS_COLD_AVG="na"
	DNS_COLD_MAX="na"
	DNS_WARM_AVG="na"
	DNS_WARM_MAX="na"
	DNS_CACHED_AVG="na"
	DNS_CACHED_MAX="na"
	DNS_DOM_CNT=0

	for rd_d in $DOMAINS; do
		DNS_DOM_CNT=$((DNS_DOM_CNT + 1))
	done

	if [ "$rd_tool" = "na" ]; then
		return 0
	fi

	rd_cold=""
	rd_warm=""
	rd_cached=""
	for rd_d in $DOMAINS; do
		rd_c=$(dns_query_ms "$rd_tool" "$rd_d")
		rd_w=$(dns_query_ms "$rd_tool" "$rd_d")
		rd_k=$(dns_query_ms "$rd_tool" "$rd_d")
		rd_cold="${rd_cold}${rd_cold:+ }$rd_c"
		rd_warm="${rd_warm}${rd_warm:+ }$rd_w"
		rd_cached="${rd_cached}${rd_cached:+ }$rd_k"
	done

	rd_cs=$(calc_ms_stats "$rd_cold")
	rd_ws=$(calc_ms_stats "$rd_warm")
	rd_ks=$(calc_ms_stats "$rd_cached")
	# shellcheck disable=SC2086
	set -- $rd_cs
	DNS_COLD_AVG=$1
	DNS_COLD_MAX=$2
	# shellcheck disable=SC2086
	set -- $rd_ws
	DNS_WARM_AVG=$1
	DNS_WARM_MAX=$2
	# shellcheck disable=SC2086
	set -- $rd_ks
	DNS_CACHED_AVG=$1
	DNS_CACHED_MAX=$2
}

# Parse iputils-ping or BusyBox ping output -> "min avg max jitter loss".
parse_ping_stats() {
	awk '
	{
		for (i = 1; i <= NF; i++) {
			if ($i ~ /^time=[0-9]+(\.[0-9]+)?$/) {
				v = $i
				sub(/^time=/, "", v)
				vals[++n] = v + 0
			} else if ($i ~ /^time=[0-9]+(\.[0-9]+)?ms$/) {
				v = $i
				sub(/^time=/, "", v)
				sub(/ms$/, "", v)
				vals[++n] = v + 0
			}
			if ($i ~ /^[0-9]+(\.[0-9]+)?%$/ && (i + 1 <= NF) && $(i + 1) == "packet") {
				l = $i
				sub(/%$/, "", l)
				loss = l
			}
		}
		if ($0 ~ /^(rtt|round-trip) min\/avg\/max/) {
			eq = index($0, "=")
			if (eq > 0) {
				rest = substr($0, eq + 1)
				gsub(/^[[:space:]]+/, "", rest)
				split(rest, parts, /[[:space:]]+/)
				split(parts[1], nums, "/")
				if (nums[1] != "") pmin = nums[1]
				if (nums[2] != "") pavg = nums[2]
				if (nums[3] != "") pmax = nums[3]
				if (nums[4] != "") pmdev = nums[4]
			}
		}
	}
	END {
		if (pmin == "" && n > 0) {
			sum = 0; mn = vals[1]; mx = vals[1]
			for (i = 1; i <= n; i++) {
				sum += vals[i]
				if (vals[i] < mn) mn = vals[i]
				if (vals[i] > mx) mx = vals[i]
			}
			pmin = sprintf("%.2f", mn)
			pavg = sprintf("%.2f", sum / n)
			pmax = sprintf("%.2f", mx)
		}
		if (n >= 2) {
			jdiff = 0
			for (i = 2; i <= n; i++) {
				d = vals[i] - vals[i - 1]
				if (d < 0) d = -d
				jdiff += d
			}
			pjitter = sprintf("%.2f", jdiff / (n - 1))
		} else if (pmdev != "") {
			pjitter = pmdev
		} else if (n == 1) {
			pjitter = "0.00"
		} else {
			pjitter = "na"
		}
		if (pmin == "") pmin = "na"
		if (pavg == "") pavg = "na"
		if (pmax == "") pmax = "na"
		if (loss == "") loss = "na"
		printf "%s %s %s %s %s\n", pmin, pavg, pmax, pjitter, loss
	}'
}

run_ping_probe() {
	rp_family=$1
	rp_target=$2
	rp_out=""
	if [ "$rp_family" = "4" ]; then
		if ! command -v ping >/dev/null 2>&1; then
			printf 'na na na na na\n'
			return 0
		fi
		rp_out=$(ping -c "$PING_COUNT" -W "$PING_TIMEOUT" "$rp_target" 2>/dev/null || true)
	else
		if command -v ping6 >/dev/null 2>&1; then
			rp_out=$(ping6 -c "$PING_COUNT" -W "$PING_TIMEOUT" "$rp_target" 2>/dev/null || true)
		elif command -v ping >/dev/null 2>&1; then
			rp_out=$(ping -6 -c "$PING_COUNT" -W "$PING_TIMEOUT" "$rp_target" 2>/dev/null || true)
		else
			printf 'na na na na na\n'
			return 0
		fi
	fi
	if [ -z "$rp_out" ]; then
		printf 'na na na na na\n'
		return 0
	fi
	printf '%s\n' "$rp_out" | parse_ping_stats
}

start_load_gen() {
	LOAD_PID=""
	if [ -n "$LOAD_CMD" ]; then
		sh -c "$LOAD_CMD" >/dev/null 2>&1 &
		LOAD_PID=$!
		return 0
	fi
	if [ -n "$LOAD_URL" ]; then
		if command -v curl >/dev/null 2>&1; then
			curl -fsS -o /dev/null --max-time 60 "$LOAD_URL" >/dev/null 2>&1 &
			LOAD_PID=$!
			return 0
		elif command -v wget >/dev/null 2>&1; then
			wget -q -O /dev/null "$LOAD_URL" >/dev/null 2>&1 &
			LOAD_PID=$!
			return 0
		else
			warn "neither curl nor wget found for --load-url; skipping loaded RTT"
			return 1
		fi
	fi
	return 1
}

# Parse `tc -s qdisc show dev <iface>` for CAKE metrics.
# Prints: pk_us av_us sp_us drops marks ack_drop mem_bytes
parse_tc_cake() {
	awk '
	function to_us(tok,    num, unit) {
		num = tok
		unit = tok
		sub(/[A-Za-z]+$/, "", num)
		sub(/^[0-9.]+/, "", unit)
		if (num !~ /^[0-9]+(\.[0-9]+)?$/) return -1
		if (unit == "ns") return num / 1000
		if (unit == "us") return num + 0
		if (unit == "ms") return num * 1000
		if (unit == "s") return num * 1000000
		return num + 0
	}
	function to_bytes(tok,    num, unit) {
		num = tok
		unit = tok
		sub(/[A-Za-z]+$/, "", num)
		sub(/^[0-9.]+/, "", unit)
		if (num !~ /^[0-9]+(\.[0-9]+)?$/) return -1
		if (unit == "b" || unit == "") return num + 0
		if (unit == "Kb" || unit == "KB" || unit == "K") return num * 1024
		if (unit == "Mb" || unit == "MB" || unit == "M") return num * 1048576
		if (unit == "Gb" || unit == "GB" || unit == "G") return num * 1073741824
		return num + 0
	}
	/qdisc cake/ { has_cake = 1 }
	/dropped [0-9]+/ {
		for (i = 1; i <= NF; i++) {
			if ($i == "dropped" && i + 1 <= NF) {
				d = $(i + 1)
				sub(/,/, "", d)
				if (d ~ /^[0-9]+$/) qdisc_dropped = d + 0
			}
		}
	}
	/^[[:space:]]*memory used:/ {
		for (i = 1; i <= NF; i++) {
			if ($i == "used:" && i + 1 <= NF) {
				mb = to_bytes($(i + 1))
				if (mb >= 0) mem_bytes = sprintf("%.0f", mb)
			}
		}
	}
	/^[[:space:]]*pk_delay/ {
		for (i = 2; i <= NF; i++) {
			v = to_us($i)
			if (v >= 0 && (!has_pk || v > pk_us)) { pk_us = v; has_pk = 1 }
		}
	}
	/^[[:space:]]*av_delay/ {
		for (i = 2; i <= NF; i++) {
			v = to_us($i)
			if (v >= 0 && (!has_av || v > av_us)) { av_us = v; has_av = 1 }
		}
	}
	/^[[:space:]]*sp_delay/ {
		for (i = 2; i <= NF; i++) {
			v = to_us($i)
			if (v >= 0 && (!has_sp || v > sp_us)) { sp_us = v; has_sp = 1 }
		}
	}
	/^[[:space:]]*drops[[:space:]]/ {
		has_drops = 1
		for (i = 2; i <= NF; i++) if ($i ~ /^[0-9]+$/) drops += $i
	}
	/^[[:space:]]*marks[[:space:]]/ {
		has_marks = 1
		for (i = 2; i <= NF; i++) if ($i ~ /^[0-9]+$/) marks += $i
	}
	/^[[:space:]]*ack_drop[[:space:]]/ {
		has_ack = 1
		for (i = 2; i <= NF; i++) if ($i ~ /^[0-9]+$/) ack_drop += $i
	}
	END {
		if (!has_cake) {
			print "na na na na na na na"
			exit
		}
		pk = has_pk ? sprintf("%.0f", pk_us) : "na"
		av = has_av ? sprintf("%.0f", av_us) : "na"
		sp = has_sp ? sprintf("%.0f", sp_us) : "na"
		dr = has_drops ? drops : (qdisc_dropped != "" ? qdisc_dropped : "na")
		mk = has_marks ? marks : "na"
		ad = has_ack ? ack_drop : "na"
		mb = (mem_bytes != "") ? mem_bytes : "na"
		printf "%s %s %s %s %s %s %s\n", pk, av, sp, dr, mk, ad, mb
	}'
}

read_tc_cake_stats() {
	rtc_dev=$1
	if ! command -v tc >/dev/null 2>&1 || [ -z "$rtc_dev" ]; then
		printf 'na na na na na na na\n'
		return 0
	fi
	rtc_out=$(tc -s qdisc show dev "$rtc_dev" 2>/dev/null || true)
	if [ -z "$rtc_out" ]; then
		printf 'na na na na na na na\n'
		return 0
	fi
	printf '%s\n' "$rtc_out" | parse_tc_cake
}

read_meminfo_val() {
	rm_key=$1
	if [ ! -r "$PROC_ROOT/meminfo" ]; then
		printf 'na\n'
		return 0
	fi
	awk -v k="${rm_key}:" '$1 == k && $2 ~ /^[0-9]+$/ { print $2; found = 1; exit }
		END { if (!found) print "na" }' "$PROC_ROOT/meminfo"
}

read_cpu_totals() {
	if [ ! -r "$PROC_ROOT/stat" ]; then
		printf 'na na\n'
		return 0
	fi
	awk '$1 == "cpu" {
		total = 0
		for (i = 2; i <= NF; i++) total += $i
		idle = ($5 + 0) + ($6 + 0)
		printf "%.0f %.0f\n", total, idle
		found = 1
		exit
	} END { if (!found) print "na na" }' "$PROC_ROOT/stat"
}

read_irq_sum() {
	if [ ! -r "$PROC_ROOT/interrupts" ]; then
		printf 'na\n'
		return 0
	fi
	awk 'NR > 1 && $1 !~ /^(ERR|MIS):$/ {
		for (i = 2; i <= NF; i++) {
			if ($i ~ /^[0-9]+$/) sum += $i
			else break
		}
	} END { printf "%.0f\n", sum }' "$PROC_ROOT/interrupts"
}

read_thermal_mc() {
	rt_path="$SYS_ROOT/class/thermal/thermal_zone0/temp"
	if [ ! -r "$rt_path" ]; then
		printf 'na\n'
		return 0
	fi
	rt_val=$(head -n 1 "$rt_path" 2>/dev/null | tr -d '[:space:]')
	case "$rt_val" in
		""|*[!0-9-]*) printf 'na\n' ;;
		*) printf '%s\n' "$rt_val" ;;
	esac
}

add_preflight_warn() {
	ap_msg=$1
	PREFLIGHT_STATUS="warn"
	PREFLIGHT_WARNINGS="${PREFLIGHT_WARNINGS}${PREFLIGHT_WARNINGS:+; }${ap_msg}"
	warn "PREFLIGHT: $ap_msg"
}

# Read-only preflight check for wan_6 collision, ubus errors, and high loadavg.
# Never mutates /etc/config/network or runtime system state.
run_preflight_checks() {
	PREFLIGHT_STATUS="ok"
	PREFLIGHT_WAN6_DUP=0
	PREFLIGHT_UBUS_ERR=0
	PREFLIGHT_HIGH_LOAD=0
	PREFLIGHT_LOAD1="n/a"
	PREFLIGHT_WARNINGS=""

	pf_wan_v6=$(read_uci_val 'network.wan.ipv6')
	pf_wan6_proto=$(read_uci_val 'network.wan6.proto')
	pf_wan6_show=""
	if command -v uci >/dev/null 2>&1; then
		pf_wan6_show=$(uci -q show network.wan6 2>/dev/null || true)
	fi
	if [ "$pf_wan_v6" = "auto" ] && { [ "$pf_wan6_proto" != "__UNSET__" ] || [ -n "$pf_wan6_show" ]; }; then
		PREFLIGHT_WAN6_DUP=1
		add_preflight_warn "wan_6 collision: network.wan.ipv6='auto' with explicit network.wan6 (never auto-mutated; resolve manually in /etc/config/network)"
	fi

	if command -v ubus >/dev/null 2>&1; then
		pf_ubus_list=$(ubus list 2>/dev/null || true)
		if printf '%s\n' "$pf_ubus_list" | grep -qx 'network.interface.wan_6' && \
		   printf '%s\n' "$pf_ubus_list" | grep -qx 'network.interface.wan6'; then
			PREFLIGHT_WAN6_DUP=1
			add_preflight_warn "duplicate live ubus interfaces: network.interface.wan_6 and network.interface.wan6 both registered"
		fi
	fi

	if command -v logread >/dev/null 2>&1; then
		pf_logs=$(logread 2>/dev/null | tail -n 200 || true)
		if [ -n "$pf_logs" ]; then
			pf_ubus_cnt=$(printf '%s\n' "$pf_logs" | grep -ciE 'wan_6.*(ubus|error|fail|crash|loop)|ubus[[:space:]]+error' || true)
			if is_pos_int "$pf_ubus_cnt"; then
				PREFLIGHT_UBUS_ERR=1
				add_preflight_warn "detected ${pf_ubus_cnt} wan_6/ubus error log line(s) in recent logread"
			fi
			pf_reload_cnt=$(printf '%s\n' "$pf_logs" | grep -ciE 'https-dns-proxy.*(reload|restart)|reloading https-dns-proxy' || true)
			if is_pos_int "$pf_reload_cnt" && [ "$pf_reload_cnt" -ge 5 ]; then
				PREFLIGHT_UBUS_ERR=1
				add_preflight_warn "detected ${pf_reload_cnt} https-dns-proxy reload log line(s) (possible wan_6 churn)"
			fi
		fi
	fi

	if [ -r "$PROC_ROOT/loadavg" ]; then
		pf_load1=$(awk 'NR == 1 { print $1; exit }' "$PROC_ROOT/loadavg" 2>/dev/null || true)
		if [ -n "$pf_load1" ] && is_json_number "$pf_load1"; then
			PREFLIGHT_LOAD1="$pf_load1"
			if awk -v l="$pf_load1" -v th="$MAX_LOAD" 'BEGIN { exit (l + 0 >= th + 0 ? 0 : 1) }'; then
				PREFLIGHT_HIGH_LOAD=1
				add_preflight_warn "high load average ${pf_load1} (>= ${MAX_LOAD}); A/B measurements may be skewed"
			fi
		fi
	fi
}

# --- Read-only --profile-snap helpers ---

read_iface_rps() {
	ri_dev=$1
	ri_out=""
	for ri_p in "$SYS_ROOT/class/net/$ri_dev/queues"/rx-*/rps_cpus; do
		if [ -r "$ri_p" ]; then
			ri_q=$(basename "$(dirname "$ri_p")")
			ri_v=$(head -n 1 "$ri_p" 2>/dev/null | tr -d '[:space:]')
			[ -n "$ri_v" ] || ri_v="n/a"
			ri_out="${ri_out}${ri_out:+,}${ri_q}:${ri_v}"
		fi
	done
	if [ -z "$ri_out" ]; then
		printf 'n/a\n'
	else
		printf '%s\n' "$ri_out"
	fi
}

read_snap_sysctl() {
	rss_val=$(read_sysctl_val "$1")
	if [ -z "$rss_val" ] || [ "$rss_val" = "__UNSET__" ]; then
		printf 'n/a\n'
	else
		printf '%s\n' "$rss_val"
	fi
}

read_irq_affinity_for() {
	ria_name=$1
	if [ ! -r "$PROC_ROOT/interrupts" ]; then
		printf 'n/a\n'
		return 0
	fi
	ria_irqs=$(awk -v pat="(^|[^a-z0-9_])${ria_name}([^a-z0-9_]|$)" '
		NR > 1 && tolower($0) ~ pat {
			irq = $1
			sub(/:$/, "", irq)
			if (irq ~ /^[0-9]+$/) print irq
		}' "$PROC_ROOT/interrupts" 2>/dev/null || true)
	if [ -z "$ria_irqs" ]; then
		printf 'n/a\n'
		return 0
	fi
	ria_out=""
	for ria_n in $ria_irqs; do
		ria_af_path="$PROC_ROOT/irq/$ria_n/smp_affinity"
		if [ -r "$ria_af_path" ]; then
			ria_af=$(head -n 1 "$ria_af_path" 2>/dev/null | tr -d '[:space:]')
			[ -n "$ria_af" ] || ria_af="n/a"
		else
			ria_af="n/a"
		fi
		ria_out="${ria_out}${ria_out:+,}${ria_n}:${ria_af}"
	done
	printf '%s\n' "$ria_out"
}

summarize_tc_qdisc() {
	st_dev=$1
	if ! command -v tc >/dev/null 2>&1 || [ -z "$st_dev" ]; then
		printf 'n/a\n'
		return 0
	fi
	st_raw=$(tc -s qdisc show dev "$st_dev" 2>/dev/null || true)
	if [ -z "$st_raw" ]; then
		printf 'n/a\n'
		return 0
	fi
	if printf '%s\n' "$st_raw" | grep -q 'qdisc cake'; then
		st_parsed=$(printf '%s\n' "$st_raw" | parse_tc_cake)
		printf '%s\n' "$st_parsed" | awk '{
			pk = ($1 ~ /^[0-9]+$/) ? $1 "us" : "n/a"
			av = ($2 ~ /^[0-9]+$/) ? $2 "us" : "n/a"
			sp = ($3 ~ /^[0-9]+$/) ? $3 "us" : "n/a"
			dr = ($4 ~ /^[0-9]+$/) ? $4 : "n/a"
			mk = ($5 ~ /^[0-9]+$/) ? $5 : "n/a"
			ad = ($6 ~ /^[0-9]+$/) ? $6 : "n/a"
			mb = ($7 ~ /^[0-9]+$/) ? $7 "B" : "n/a"
			printf "cake(pk=%s,av=%s,sp=%s,drops=%s,marks=%s,ack_drop=%s,mem=%s)\n", pk, av, sp, dr, mk, ad, mb
		}'
		return 0
	fi
	printf '%s\n' "$st_raw" | awk '
		/^qdisc / {
			kind = $2
			if (dropped == "") dropped = "n/a"
		}
		/dropped [0-9]+/ {
			for (i = 1; i <= NF; i++) {
				if ($i == "dropped" && i + 1 <= NF) {
					d = $(i + 1); sub(/,/, "", d)
					if (d ~ /^[0-9]+$/) dropped = d
				}
			}
		}
		END {
			if (kind == "") print "n/a"
			else printf "%s(drops=%s)\n", kind, dropped
		}'
}

find_wifi_stats_file() {
	fw_drv=$1
	for fw_p in "$SYS_ROOT/kernel/debug/ieee80211"/phy*/"$fw_drv"/stats; do
		if [ -r "$fw_p" ]; then
			printf '%s\n' "$fw_p"
			return 0
		fi
	done
	printf '\n'
}

extract_debugfs_counter() {
	ed_file=$1
	ed_key=$2
	if [ -z "$ed_file" ] || [ ! -r "$ed_file" ]; then
		printf 'n/a\n'
		return 0
	fi
	awk -v k="${ed_key}:" '{
		for (i = 1; i < NF; i++) {
			if ($i == k) {
				print $(i + 1)
				found = 1
				exit
			}
		}
	} END { if (!found) print "n/a" }' "$ed_file"
}

emit_profile_snap_kvs() {
	emit_kv "rps_cpus_eth0" "$(read_iface_rps eth0)"
	if [ "$EGRESS_IFACE" != "eth0" ]; then
		emit_kv "rps_cpus_${EGRESS_IFACE}" "$(read_iface_rps "$EGRESS_IFACE")"
	fi
	for ep_d in "$SYS_ROOT/class/net"/*; do
		[ -d "$ep_d/queues" ] || continue
		ep_name=$(basename "$ep_d")
		[ "$ep_name" != "eth0" ] && [ "$ep_name" != "$EGRESS_IFACE" ] || continue
		ep_rps=$(read_iface_rps "$ep_name")
		[ "$ep_rps" != "n/a" ] || continue
		emit_kv "rps_cpus_${ep_name}" "$ep_rps"
	done

	ep_hz=$(detect_kernel_hz)
	ep_min=$(netdev_budget_min_usecs)
	emit_kv "kernel_hz" "${ep_hz:-n/a}"
	emit_kv "netdev_budget" "$(read_snap_sysctl 'net.core.netdev_budget')"
	emit_kv "netdev_budget_usecs" "$(read_snap_sysctl 'net.core.netdev_budget_usecs')"
	emit_kv "netdev_budget_usecs_min" "${ep_min:-n/a}"
	emit_kv "tcp_congestion_control" "$(read_snap_sysctl 'net.ipv4.tcp_congestion_control')"

	emit_kv "irq_affinity_eth0" "$(read_irq_affinity_for eth0)"
	emit_kv "irq_affinity_rtl8192fe" "$(read_irq_affinity_for rtl8192fe)"
	emit_kv "irq_affinity_rtl8812fe" "$(read_irq_affinity_for rtl8812fe)"

	emit_kv "tc_qdisc_egress" "$(summarize_tc_qdisc "$EGRESS_IFACE")"
	emit_kv "tc_qdisc_ingress" "$(summarize_tc_qdisc "$INGRESS_IFACE")"

	ep_f92=$(find_wifi_stats_file rtl8192fe)
	ep_f88=$(find_wifi_stats_file rtl8812fe)
	emit_kv "wifi_rtl8192fe_rx_rdu" "$(extract_debugfs_counter "$ep_f92" rx_rdu)"
	emit_kv "wifi_rtl8192fe_bcn_err" "$(extract_debugfs_counter "$ep_f92" bcn_err)"
	emit_kv "wifi_rtl8192fe_tx_q_stop" "$(extract_debugfs_counter "$ep_f92" tx_q_stop)"
	emit_kv "wifi_rtl8812fe_rx_rdu" "$(extract_debugfs_counter "$ep_f88" rx_rdu)"
	emit_kv "wifi_rtl8812fe_bcn_err" "$(extract_debugfs_counter "$ep_f88" bcn_err)"
	emit_kv "wifi_rtl8812fe_tx_q_stop" "$(extract_debugfs_counter "$ep_f88" tx_q_stop)"
}

cmd_profile_snap() {
	if [ "$FORMAT" = "tsv" ]; then
		printf 'metric\tvalue\n'
	else
		BENCH_FIRST=1
		printf '{\n'
	fi
	emit_kv "schema_version" "1"
	emit_kv "mode" "profile-snap"
	emit_profile_snap_kvs
	if [ "$FORMAT" = "json" ]; then
		printf '\n}\n'
	fi
}

cmd_bench() {
	run_preflight_checks
	TIMING_SRC=$(detect_timing_src)
	MEM_AVAIL=$(read_meminfo_val "MemAvailable")
	MEM_SLAB=$(read_meminfo_val "Slab")
	MEM_SUNRECLAIM=$(read_meminfo_val "SUnreclaim")
	THERMAL_MC=$(read_thermal_mc)

	cb_cpu1=$(read_cpu_totals)
	cb_irq1=$(read_irq_sum)

	run_dns_bench

	cb_v4_idle=$(run_ping_probe 4 "$IPV4_TARGET")
	cb_v6_idle=$(run_ping_probe 6 "$IPV6_TARGET")

	cb_v4_loaded="na na na na na"
	cb_v6_loaded="na na na na na"
	if start_load_gen; then
		if [ "$SAMPLE_SEC" -gt 0 ]; then
			sleep "$SAMPLE_SEC"
		fi
		cb_v4_loaded=$(run_ping_probe 4 "$IPV4_TARGET")
		cb_v6_loaded=$(run_ping_probe 6 "$IPV6_TARGET")
		stop_load
	elif [ "$SAMPLE_SEC" -gt 0 ]; then
		sleep "$SAMPLE_SEC"
	fi

	cb_cpu2=$(read_cpu_totals)
	cb_irq2=$(read_irq_sum)

	CPU_PCT=$(awk -v s1="$cb_cpu1" -v s2="$cb_cpu2" 'BEGIN {
		split(s1, a, " "); split(s2, b, " ")
		if (a[1] !~ /^[0-9]+$/ || b[1] !~ /^[0-9]+$/) { print "na"; exit }
		dt = b[1] - a[1]
		di = b[2] - a[2]
		if (dt <= 0) { print "na"; exit }
		printf "%.2f\n", 100 * (dt - di) / dt
	}')

	IRQ_DELTA=$(awk -v i1="$cb_irq1" -v i2="$cb_irq2" 'BEGIN {
		if (i1 !~ /^[0-9]+$/ || i2 !~ /^[0-9]+$/) { print "na"; exit }
		d = i2 - i1
		if (d < 0) d = 0
		printf "%.0f\n", d
	}')

	cb_tc_eg=$(read_tc_cake_stats "$EGRESS_IFACE")
	cb_tc_in=$(read_tc_cake_stats "$INGRESS_IFACE")

	if [ "$FORMAT" = "tsv" ]; then
		printf 'metric\tvalue\n'
	else
		BENCH_FIRST=1
		printf '{\n'
	fi

	emit_kv "schema_version" "1"
	emit_kv "mode" "bench"
	emit_kv "timing_source" "$TIMING_SRC"
	emit_kv "preflight_status" "$PREFLIGHT_STATUS"
	emit_kv "preflight_wan6_dup" "$PREFLIGHT_WAN6_DUP"
	emit_kv "preflight_ubus_err" "$PREFLIGHT_UBUS_ERR"
	emit_kv "preflight_high_load" "$PREFLIGHT_HIGH_LOAD"
	emit_kv "loadavg_1m" "$PREFLIGHT_LOAD1"
	emit_kv "preflight_warnings" "${PREFLIGHT_WARNINGS:-none}"
	emit_kv "dns_domains_count" "$DNS_DOM_CNT"
	emit_kv "dns_tool" "$DNS_TOOL"
	emit_kv "dns_cold_avg_ms" "$DNS_COLD_AVG"
	emit_kv "dns_cold_max_ms" "$DNS_COLD_MAX"
	emit_kv "dns_warm_avg_ms" "$DNS_WARM_AVG"
	emit_kv "dns_warm_max_ms" "$DNS_WARM_MAX"
	emit_kv "dns_cached_avg_ms" "$DNS_CACHED_AVG"
	emit_kv "dns_cached_max_ms" "$DNS_CACHED_MAX"

	# shellcheck disable=SC2086
	set -- $cb_v4_idle
	emit_kv "rtt_ipv4_idle_min_ms" "$1"
	emit_kv "rtt_ipv4_idle_avg_ms" "$2"
	emit_kv "rtt_ipv4_idle_max_ms" "$3"
	emit_kv "rtt_ipv4_idle_jitter_ms" "$4"
	emit_kv "rtt_ipv4_idle_loss_pct" "$5"

	# shellcheck disable=SC2086
	set -- $cb_v6_idle
	emit_kv "rtt_ipv6_idle_min_ms" "$1"
	emit_kv "rtt_ipv6_idle_avg_ms" "$2"
	emit_kv "rtt_ipv6_idle_max_ms" "$3"
	emit_kv "rtt_ipv6_idle_jitter_ms" "$4"
	emit_kv "rtt_ipv6_idle_loss_pct" "$5"

	# shellcheck disable=SC2086
	set -- $cb_v4_loaded
	emit_kv "rtt_ipv4_loaded_min_ms" "$1"
	emit_kv "rtt_ipv4_loaded_avg_ms" "$2"
	emit_kv "rtt_ipv4_loaded_max_ms" "$3"
	emit_kv "rtt_ipv4_loaded_jitter_ms" "$4"
	emit_kv "rtt_ipv4_loaded_loss_pct" "$5"

	# shellcheck disable=SC2086
	set -- $cb_v6_loaded
	emit_kv "rtt_ipv6_loaded_min_ms" "$1"
	emit_kv "rtt_ipv6_loaded_avg_ms" "$2"
	emit_kv "rtt_ipv6_loaded_max_ms" "$3"
	emit_kv "rtt_ipv6_loaded_jitter_ms" "$4"
	emit_kv "rtt_ipv6_loaded_loss_pct" "$5"

	emit_kv "tc_egress_iface" "$EGRESS_IFACE"
	# shellcheck disable=SC2086
	set -- $cb_tc_eg
	emit_kv "tc_egress_pk_delay_us" "$1"
	emit_kv "tc_egress_av_delay_us" "$2"
	emit_kv "tc_egress_sp_delay_us" "$3"
	emit_kv "tc_egress_drops" "$4"
	emit_kv "tc_egress_marks" "$5"
	emit_kv "tc_egress_ack_drop" "$6"
	emit_kv "tc_egress_memory_used_bytes" "$7"

	emit_kv "tc_ingress_iface" "${INGRESS_IFACE:-na}"
	# shellcheck disable=SC2086
	set -- $cb_tc_in
	emit_kv "tc_ingress_pk_delay_us" "$1"
	emit_kv "tc_ingress_av_delay_us" "$2"
	emit_kv "tc_ingress_sp_delay_us" "$3"
	emit_kv "tc_ingress_drops" "$4"
	emit_kv "tc_ingress_marks" "$5"
	emit_kv "tc_ingress_ack_drop" "$6"
	emit_kv "tc_ingress_memory_used_bytes" "$7"

	emit_kv "mem_available_kb" "$MEM_AVAIL"
	emit_kv "slab_kb" "$MEM_SLAB"
	emit_kv "sunreclaim_kb" "$MEM_SUNRECLAIM"
	emit_kv "cpu_pct" "$CPU_PCT"
	emit_kv "irq_delta" "$IRQ_DELTA"
	emit_kv "thermal_zone0_mc" "$THERMAL_MC"

	if [ "$PROFILE_SNAP" -eq 1 ]; then
		emit_profile_snap_kvs
	fi

	if [ "$FORMAT" = "json" ]; then
		printf '\n}\n'
	fi
}

# --- Snapshot / Restore helpers ---

read_sysctl_val() {
	rs_key=$1
	if command -v sysctl >/dev/null 2>&1; then
		rs_val=$(sysctl -n "$rs_key" 2>/dev/null || true)
		if [ -n "$rs_val" ]; then
			# Collapse tabs/multi-spaces in tuple values (tcp_rmem/wmem).
			printf '%s\n' "$rs_val" | awk '{$1=$1; print}'
			return 0
		fi
	fi
	rs_proc="$PROC_ROOT/sys/$(printf '%s' "$rs_key" | tr '.' '/')"
	if [ -r "$rs_proc" ]; then
		awk '{$1=$1; print; exit}' "$rs_proc"
		return 0
	fi
	printf '__UNSET__\n'
}

read_uci_val() {
	ru_key=$1
	if ! command -v uci >/dev/null 2>&1; then
		printf '__UNSET__\n'
		return 0
	fi
	ru_val=$(uci -q get "$ru_key" 2>/dev/null || true)
	if [ -n "$ru_val" ]; then
		printf '%s\n' "$ru_val"
	else
		printf '__UNSET__\n'
	fi
}

# Extract only known safe CAKE arguments from `tc qdisc show dev <dev>`.
extract_cake_args() {
	ec_dev=$1
	if ! command -v tc >/dev/null 2>&1 || [ -z "$ec_dev" ]; then
		printf '__NONE__\n'
		return 0
	fi
	ec_line=$(tc qdisc show dev "$ec_dev" 2>/dev/null | awk '/qdisc cake.* root / { print; exit }')
	if [ -z "$ec_line" ]; then
		printf '__NONE__\n'
		return 0
	fi
	printf '%s\n' "$ec_line" | awk '
	BEGIN {
		f0["besteffort"]=1; f0["diffserv3"]=1; f0["diffserv4"]=1; f0["diffserv8"]=1
		f0["precedence"]=1; f0["flowblind"]=1; f0["srchost"]=1; f0["dsthost"]=1
		f0["hosts"]=1; f0["flows"]=1; f0["dual-srchost"]=1; f0["dual-dsthost"]=1
		f0["triple-isolate"]=1; f0["nat"]=1; f0["nonat"]=1; f0["wash"]=1; f0["nowash"]=1
		f0["ingress"]=1; f0["egress"]=1; f0["ack-filter"]=1; f0["ack-filter-aggressive"]=1
		f0["no-ack-filter"]=1; f0["split-gso"]=1; f0["no-split-gso"]=1; f0["raw"]=1
		f0["atm"]=1; f0["ptm"]=1; f0["noatm"]=1; f0["bridged-ptm"]=1; f0["conservative"]=1
		f0["via-ethernet"]=1; f0["ether-vlan"]=1; f0["autorate-ingress"]=1; f0["unlimited"]=1
		f1["bandwidth"]=1; f1["rtt"]=1; f1["overhead"]=1; f1["mpu"]=1; f1["memlimit"]=1; f1["fwmark"]=1
	}
	{
		started = 0
		for (i = 1; i <= NF; i++) {
			if (!started) {
				if ($i == "cake") started = 1
				continue
			}
			t = $i
			if (t in f0) {
				out = out (out ? " " : "") t
			} else if (t in f1 && i + 1 <= NF) {
				v = $(i + 1)
				if (v ~ /^[A-Za-z0-9_.:\/-]+$/) {
					out = out (out ? " " : "") t " " v
					i++
				}
			}
		}
	}
	END {
		if (out == "") print "__NONE__"
		else print out
	}'
}

write_baseline_snapshot() {
	if [ -e "$STATE_FILE" ]; then
		info "preserving existing baseline snapshot at $STATE_FILE"
		return 0
	fi
	wb_dir=$(dirname "$STATE_FILE")
	mkdir -p "$wb_dir" 2>/dev/null || die "cannot create state directory: $wb_dir"
	wb_tmp="${STATE_FILE}.tmp.$$"
	register_tmp "$wb_tmp"

	wb_old_umask=$(umask)
	umask 077
	{
		printf 'VERSION=1\n'
		printf 'EGRESS_IFACE=%s\n' "$EGRESS_IFACE"
		printf 'INGRESS_IFACE=%s\n' "${INGRESS_IFACE:-__NONE__}"
		for wb_k in $SYSCTL_KEYS; do
			wb_sk="SYSCTL_$(sysctl_key_to_state "$wb_k")"
			wb_v=$(read_sysctl_val "$wb_k")
			printf '%s=%s\n' "$wb_sk" "$wb_v"
		done
		printf 'UCI_DHCP_CACHESIZE=%s\n' "$(read_uci_val 'dhcp.@dnsmasq[0].cachesize')"
		printf 'UCI_DHCP_ALLSERVERS=%s\n' "$(read_uci_val 'dhcp.@dnsmasq[0].allservers')"
		printf 'UCI_DHCP_USE_STALE_CACHE=%s\n' "$(read_uci_val 'dhcp.@dnsmasq[0].use_stale_cache')"
		printf 'UCI_NETWORK_WAN_IPV6=%s\n' "$(read_uci_val 'network.wan.ipv6')"
		printf 'UCI_SQM_IQDISC_OPTS=%s\n' "$(read_uci_val 'sqm.@queue[0].iqdisc_opts')"
		printf 'UCI_SQM_EQDISC_OPTS=%s\n' "$(read_uci_val 'sqm.@queue[0].eqdisc_opts')"
		printf 'TC_EGRESS=%s\n' "$(extract_cake_args "$EGRESS_IFACE")"
		printf 'TC_INGRESS=%s\n' "$(extract_cake_args "$INGRESS_IFACE")"
		wb_rps_idx=0
		for wb_rp in "$SYS_ROOT/class/net/$EGRESS_IFACE/queues"/rx-*/rps_cpus; do
			if [ -r "$wb_rp" ]; then
				wb_rname=$(basename "$(dirname "$wb_rp")")
				wb_rval=$(head -n 1 "$wb_rp" 2>/dev/null | tr -d '[:space:]')
				printf 'RPS_%s=%s:%s\n' "$wb_rps_idx" "$wb_rname" "${wb_rval:-0}"
				wb_rps_idx=$((wb_rps_idx + 1))
			fi
		done
		if [ -f "$SYSCTL_CONF" ]; then
			printf 'SYSCTL_CONF_EXISTED=1\n'
		else
			printf 'SYSCTL_CONF_EXISTED=0\n'
		fi
		printf 'COMMITTED=0\n'
	} > "$wb_tmp" || die "failed to write baseline snapshot: $wb_tmp"
	umask "$wb_old_umask"

	mv -f "$wb_tmp" "$STATE_FILE" || die "failed to move baseline snapshot into place: $STATE_FILE"
	info "saved untouched baseline snapshot to $STATE_FILE"
}

state_get() {
	sg_want=$1
	if [ ! -r "$STATE_FILE" ]; then
		printf '__MISSING__\n'
		return 0
	fi
	awk -v key="$sg_want" '
	{
		pos = index($0, "=")
		if (pos > 0 && substr($0, 1, pos - 1) == key) {
			print substr($0, pos + 1)
			found = 1
			exit
		}
	}
	END { if (!found) print "__MISSING__" }' "$STATE_FILE"
}

state_mark_committed() {
	[ -r "$STATE_FILE" ] || return 0
	sm_tmp="${STATE_FILE}.tmp.$$"
	register_tmp "$sm_tmp"
	sm_old_umask=$(umask)
	umask 077
	awk '{
		if ($0 ~ /^COMMITTED=/) print "COMMITTED=1"
		else print $0
	}' "$STATE_FILE" > "$sm_tmp" || {
		umask "$sm_old_umask"
		return 1
	}
	umask "$sm_old_umask"
	mv -f "$sm_tmp" "$STATE_FILE"
}

apply_sysctl_kv() {
	as_k=$1
	as_v=$2
	SYSCTL_LAST_SKIPPED=0
	as_min=""
	if [ "$as_k" = "net.core.netdev_budget_usecs" ]; then
		as_min=$(netdev_budget_min_usecs)
		if [ -n "$as_min" ] && is_uint "$as_v" && [ "$as_v" -lt "$as_min" ]; then
			SYSCTL_LAST_SKIPPED=1
			if [ "$DRY_RUN" -eq 1 ]; then
				printf '[DRY-RUN] SKIP(EINVAL:min=%s) %s=%s\n' "$as_min" "$as_k" "$as_v"
			else
				warn "SKIP(EINVAL:min=${as_min}) ${as_k}=${as_v} (keeping current kernel value)"
			fi
			return 0
		fi
	fi
	if [ "$DRY_RUN" -eq 1 ]; then
		printf '[DRY-RUN] sysctl -w %s="%s"\n' "$as_k" "$as_v"
		return 0
	fi
	if ! command -v sysctl >/dev/null 2>&1; then
		warn "sysctl command not found; skipping $as_k"
		SYSCTL_LAST_SKIPPED=1
		return 0
	fi
	as_rc=0
	as_out=$(sysctl -w "${as_k}=${as_v}" 2>&1) || as_rc=$?
	if [ "$as_rc" -eq 0 ]; then
		return 0
	fi
	if [ "$as_k" = "net.core.netdev_budget_usecs" ] && \
	   printf '%s\n' "$as_out" | grep -qiE 'invalid argument|einval'; then
		if [ -n "$as_min" ]; then
			as_floor=$as_min
		else
			as_cur=$(read_sysctl_val "$as_k")
			case "$as_cur" in
				20000|8000|6666|4000|2000)
					if is_uint "$as_v" && [ "$as_v" -lt "$as_cur" ]; then
						as_floor=$as_cur
					else
						as_floor="unknown"
					fi
					;;
				*)
					as_floor="unknown"
					;;
			esac
		fi
		SYSCTL_LAST_SKIPPED=1
		warn "SKIP(EINVAL:min=${as_floor}) ${as_k}=${as_v} (keeping current kernel value)"
		return 0
	fi
	if [ -n "$as_out" ]; then
		printf '%s\n' "$as_out" >&2
	fi
	return 1
}

apply_uci_set_or_del() {
	au_k=$1
	au_v=$2
	if [ "$DRY_RUN" -eq 1 ]; then
		if [ "$au_v" = "__UNSET__" ]; then
			printf '[DRY-RUN] uci -q delete %s\n' "$au_k"
		else
			printf '[DRY-RUN] uci set %s=%s\n' "$au_k" "$au_v"
		fi
		return 0
	fi
	if ! command -v uci >/dev/null 2>&1; then
		warn "uci command not found; skipping $au_k"
		return 0
	fi
	if [ "$au_v" = "__UNSET__" ]; then
		uci -q delete "$au_k" 2>/dev/null || true
	else
		uci set "${au_k}=${au_v}" || return 1
	fi
}

apply_tc_cake() {
	at_dev=$1
	at_args=$2
	[ -n "$at_dev" ] && [ "$at_dev" != "__NONE__" ] || return 0
	[ -n "$at_args" ] && [ "$at_args" != "__NONE__" ] || return 0
	if [ "$DRY_RUN" -eq 1 ]; then
		printf '[DRY-RUN] tc qdisc replace dev %s root cake %s\n' "$at_dev" "$at_args"
		return 0
	fi
	if ! command -v tc >/dev/null 2>&1; then
		warn "tc command not found; skipping CAKE on $at_dev"
		return 0
	fi
	# shellcheck disable=SC2086
	tc qdisc replace dev "$at_dev" root cake $at_args || return 1
}

reload_dnsmasq() {
	if [ "$DRY_RUN" -eq 1 ]; then
		printf '[DRY-RUN] %s reload\n' "$DNSMASQ_INIT"
		return 0
	fi
	if [ -x "$DNSMASQ_INIT" ]; then
		"$DNSMASQ_INIT" reload || return 1
	else
		warn "dnsmasq init script not executable ($DNSMASQ_INIT); skipping reload"
	fi
}

dnsmasq_supports_stale_cache() {
	if ! command -v dnsmasq >/dev/null 2>&1; then
		return 1
	fi
	if ! dnsmasq --help 2>&1 | grep -q 'use-stale-cache'; then
		return 1
	fi
	ds_tmp="/tmp/perf_ab_dnsmasq_test.$$.conf"
	register_tmp "$ds_tmp"
	printf 'use-stale-cache=%s\n' "$STALE_CACHE_TTL" > "$ds_tmp"
	if dnsmasq --test -C "$ds_tmp" >/dev/null 2>&1; then
		rm -f "$ds_tmp"
		return 0
	fi
	rm -f "$ds_tmp"
	return 1
}

apply_rps_mask() {
	ar_dev=$1
	ar_mask=$2
	[ "$ar_mask" != "0" ] || return 0
	ar_found=0
	for ar_p in "$SYS_ROOT/class/net/$ar_dev/queues"/rx-*/rps_cpus; do
		[ -e "$ar_p" ] || continue
		ar_found=1
		if [ "$DRY_RUN" -eq 1 ]; then
			printf '[DRY-RUN] printf "%s\\n" > %s\n' "$ar_mask" "$ar_p"
		else
			printf '%s\n' "$ar_mask" > "$ar_p" || return 1
		fi
	done
	if [ "$ar_found" -eq 0 ]; then
		warn "no rps_cpus queues found under $SYS_ROOT/class/net/$ar_dev/queues"
	fi
}

check_single_doh() {
	cs_cnt=0
	if command -v uci >/dev/null 2>&1; then
		cs_cnt=$(uci -q show https-dns-proxy 2>/dev/null | grep -c '=https-dns-proxy$' || true)
	fi
	if [ "$cs_cnt" -gt 1 ]; then
		info "RECOMMEND (lean): $cs_cnt https-dns-proxy instances configured; consider consolidating to 1 to save RAM on 115 MiB devices"
	elif [ "$cs_cnt" -eq 1 ]; then
		info "OK (lean): single https-dns-proxy instance configured"
	else
		info "INFO (lean): no https-dns-proxy UCI instances detected (if running multiple DoH proxies manually, consolidate to 1)"
	fi
}

write_persistent_sysctl() {
	wp_lines=$1
	if [ "$DRY_RUN" -eq 1 ]; then
		printf '[DRY-RUN] write persistent sysctl file %s\n' "$SYSCTL_CONF"
		return 0
	fi
	wp_dir=$(dirname "$SYSCTL_CONF")
	mkdir -p "$wp_dir" 2>/dev/null || return 1
	wp_tmp="${SYSCTL_CONF}.tmp.$$"
	register_tmp "$wp_tmp"
	{
		printf '%s\n' "$SYSCTL_CONF_MARKER"
		printf '%s\n' "$wp_lines"
	} > "$wp_tmp" || return 1
	mv -f "$wp_tmp" "$SYSCTL_CONF"
}

do_restore() {
	dr_remove_state=$1
	if [ "$DRY_RUN" -eq 1 ]; then
		printf '[DRY-RUN] restore baseline from %s\n' "$STATE_FILE"
		if [ ! -r "$STATE_FILE" ]; then
			warn "baseline state file does not exist yet: $STATE_FILE"
		fi
		return 0
	fi
	if [ ! -r "$STATE_FILE" ]; then
		die "baseline state file not found: $STATE_FILE"
	fi

	dr_err=0
	dr_eg=$(state_get "EGRESS_IFACE")
	dr_in=$(state_get "INGRESS_IFACE")
	[ "$dr_eg" != "__MISSING__" ] || dr_eg="$EGRESS_IFACE"
	[ "$dr_in" != "__MISSING__" ] && [ "$dr_in" != "__NONE__" ] || dr_in=""

	for dr_k in $SYSCTL_KEYS; do
		dr_sk="SYSCTL_$(sysctl_key_to_state "$dr_k")"
		dr_v=$(state_get "$dr_sk")
		if [ "$dr_v" != "__MISSING__" ] && [ "$dr_v" != "__UNSET__" ]; then
			apply_sysctl_kv "$dr_k" "$dr_v" || dr_err=1
		fi
	done

	dr_cs=$(state_get "UCI_DHCP_CACHESIZE")
	dr_as=$(state_get "UCI_DHCP_ALLSERVERS")
	dr_us=$(state_get "UCI_DHCP_USE_STALE_CACHE")
	dr_w6=$(state_get "UCI_NETWORK_WAN_IPV6")
	dr_si=$(state_get "UCI_SQM_IQDISC_OPTS")
	dr_se=$(state_get "UCI_SQM_EQDISC_OPTS")
	dr_committed=$(state_get "COMMITTED")
	dr_dns_changed=0

	if [ "$dr_cs" != "__MISSING__" ]; then
		apply_uci_set_or_del "dhcp.@dnsmasq[0].cachesize" "$dr_cs" || dr_err=1
		dr_dns_changed=1
	fi
	if [ "$dr_as" != "__MISSING__" ]; then
		apply_uci_set_or_del "dhcp.@dnsmasq[0].allservers" "$dr_as" || dr_err=1
		dr_dns_changed=1
	fi
	if [ "$dr_us" != "__MISSING__" ]; then
		apply_uci_set_or_del "dhcp.@dnsmasq[0].use_stale_cache" "$dr_us" || dr_err=1
		dr_dns_changed=1
	fi
	if [ "$dr_w6" != "__MISSING__" ]; then
		apply_uci_set_or_del "network.wan.ipv6" "$dr_w6" || dr_err=1
	fi
	if [ "$dr_si" != "__MISSING__" ] && [ "$dr_si" != "__UNSET__" ]; then
		apply_uci_set_or_del "sqm.@queue[0].iqdisc_opts" "$dr_si" || dr_err=1
	fi
	if [ "$dr_se" != "__MISSING__" ] && [ "$dr_se" != "__UNSET__" ]; then
		apply_uci_set_or_del "sqm.@queue[0].eqdisc_opts" "$dr_se" || dr_err=1
	fi

	if [ "$dr_committed" = "1" ] && command -v uci >/dev/null 2>&1; then
		uci commit dhcp || dr_err=1
		uci commit network || dr_err=1
		uci -q get sqm.@queue[0].interface >/dev/null 2>&1 && { uci commit sqm || dr_err=1; }
		if [ -f "$SYSCTL_CONF" ] && grep -qF "$SYSCTL_CONF_MARKER" "$SYSCTL_CONF" 2>/dev/null; then
			rm -f "$SYSCTL_CONF" || dr_err=1
		fi
	fi

	if [ "$dr_dns_changed" -eq 1 ] && command -v uci >/dev/null 2>&1; then
		reload_dnsmasq || dr_err=1
	fi

	dr_tce=$(state_get "TC_EGRESS")
	dr_tci=$(state_get "TC_INGRESS")
	if [ "$dr_tce" != "__MISSING__" ] && [ "$dr_tce" != "__NONE__" ]; then
		apply_tc_cake "$dr_eg" "$dr_tce" || dr_err=1
	fi
	if [ -n "$dr_in" ] && [ "$dr_tci" != "__MISSING__" ] && [ "$dr_tci" != "__NONE__" ]; then
		apply_tc_cake "$dr_in" "$dr_tci" || dr_err=1
	fi

	if [ -r "$STATE_FILE" ]; then
		while IFS='=' read -r dr_rk dr_rv || [ -n "$dr_rk" ]; do
			case "$dr_rk" in
				RPS_*)
					dr_qname=${dr_rv%%:*}
					dr_qval=${dr_rv#*:}
					dr_qpath="$SYS_ROOT/class/net/$dr_eg/queues/$dr_qname/rps_cpus"
					if [ -w "$dr_qpath" ] && is_hex "$dr_qval"; then
						printf '%s\n' "$dr_qval" > "$dr_qpath" || dr_err=1
					fi
					;;
			esac
		done < "$STATE_FILE"
	fi

	if [ "$dr_err" -ne 0 ]; then
		warn "restore completed with errors; preserving $STATE_FILE"
		return 1
	fi
	if [ "$dr_remove_state" -eq 1 ]; then
		rm -f "$STATE_FILE"
	fi
	info "baseline restored cleanly"
	return 0
}

apply_fail_rollback() {
	af_msg=$1
	warn "$af_msg; rolling back to pristine baseline"
	if [ "$DRY_RUN" -eq 0 ]; then
		do_restore 0 || warn "rollback encountered errors; inspect $STATE_FILE"
	fi
	die "$af_msg"
}

cmd_apply() {
	run_preflight_checks
	if [ "$DRY_RUN" -eq 0 ]; then
		write_baseline_snapshot
	else
		printf '[DRY-RUN] snapshot baseline (if absent) to %s\n' "$STATE_FILE"
	fi

	if [ "$PROFILE" = "baseline" ]; then
		if [ "$DRY_RUN" -eq 1 ]; then
			printf '[DRY-RUN] restore baseline profile from %s\n' "$STATE_FILE"
			return 0
		fi
		do_restore 0 || die "failed to restore baseline profile"
		return 0
	fi

	ca_sysctl_dump=""
	ca_dns_reload=0

	if [ "$FIX_WAN6_DUP" -eq 1 ]; then
		apply_uci_set_or_del "network.wan.ipv6" "1" || apply_fail_rollback "failed setting network.wan.ipv6"
		info "set network.wan.ipv6='1' (run ifup wan or network reload to apply to live netifd)"
	fi

	case "$PROFILE" in
		lowlat)
			if apply_sysctl_kv "net.core.netdev_budget_usecs" "4000"; then
				if [ "$SYSCTL_LAST_SKIPPED" -eq 0 ]; then
					ca_sysctl_dump=$(append_line "$ca_sysctl_dump" "net.core.netdev_budget_usecs=4000")
				fi
			else
				apply_fail_rollback "sysctl netdev_budget_usecs failed"
			fi
			apply_sysctl_kv "net.core.netdev_budget" "150" || apply_fail_rollback "sysctl netdev_budget failed"
			[ "$SYSCTL_LAST_SKIPPED" -eq 0 ] && ca_sysctl_dump=$(append_line "$ca_sysctl_dump" "net.core.netdev_budget=150")
			apply_sysctl_kv "vm.swappiness" "10" || apply_fail_rollback "sysctl vm.swappiness failed"
			[ "$SYSCTL_LAST_SKIPPED" -eq 0 ] && ca_sysctl_dump=$(append_line "$ca_sysctl_dump" "vm.swappiness=10")
			apply_sysctl_kv "net.ipv4.tcp_fastopen" "3" || apply_fail_rollback "sysctl tcp_fastopen failed"
			[ "$SYSCTL_LAST_SKIPPED" -eq 0 ] && ca_sysctl_dump=$(append_line "$ca_sysctl_dump" "net.ipv4.tcp_fastopen=3")

			apply_uci_set_or_del "dhcp.@dnsmasq[0].cachesize" "4000" || apply_fail_rollback "uci dnsmasq cachesize failed"
			apply_uci_set_or_del "dhcp.@dnsmasq[0].allservers" "1" || apply_fail_rollback "uci dnsmasq allservers failed"
			ca_dns_reload=1

			if [ "$DRY_RUN" -eq 1 ]; then
				printf '[DRY-RUN] check dnsmasq --help/--test for use-stale-cache=%s before setting dhcp.@dnsmasq[0].use_stale_cache\n' "$STALE_CACHE_TTL"
			elif dnsmasq_supports_stale_cache; then
				apply_uci_set_or_del "dhcp.@dnsmasq[0].use_stale_cache" "$STALE_CACHE_TTL" || apply_fail_rollback "uci dnsmasq use_stale_cache failed"
			else
				warn "dnsmasq use-stale-cache unsupported or dnsmasq absent; skipping"
			fi

			ca_eg_opts="bandwidth ${UP_RATE} diffserv4 dual-srchost nat ack-filter rtt 50ms overhead ${OVERHEAD} memlimit 2048K"
			ca_in_opts="bandwidth ${DOWN_RATE} diffserv4 dual-dsthost nat ingress rtt 50ms overhead ${OVERHEAD} memlimit 2048K"
			apply_tc_cake "$EGRESS_IFACE" "$ca_eg_opts" || apply_fail_rollback "tc CAKE egress failed on $EGRESS_IFACE"
			if [ -n "$INGRESS_IFACE" ]; then
				apply_tc_cake "$INGRESS_IFACE" "$ca_in_opts" || apply_fail_rollback "tc CAKE ingress failed on $INGRESS_IFACE"
			fi
			;;
		maxtput)
			if apply_sysctl_kv "net.core.netdev_budget_usecs" "8000"; then
				if [ "$SYSCTL_LAST_SKIPPED" -eq 0 ]; then
					ca_sysctl_dump=$(append_line "$ca_sysctl_dump" "net.core.netdev_budget_usecs=8000")
				fi
			else
				apply_fail_rollback "sysctl netdev_budget_usecs failed"
			fi
			apply_sysctl_kv "net.core.netdev_budget" "300" || apply_fail_rollback "sysctl netdev_budget failed"
			[ "$SYSCTL_LAST_SKIPPED" -eq 0 ] && ca_sysctl_dump=$(append_line "$ca_sysctl_dump" "net.core.netdev_budget=300")

			ca_eg_opts="bandwidth ${UP_RATE} diffserv4 dual-srchost nat ack-filter rtt 100ms overhead ${OVERHEAD} memlimit 4096K"
			ca_in_opts="bandwidth ${DOWN_RATE} diffserv4 dual-dsthost nat ingress rtt 100ms overhead ${OVERHEAD} memlimit 4096K"
			apply_tc_cake "$EGRESS_IFACE" "$ca_eg_opts" || apply_fail_rollback "tc CAKE egress failed on $EGRESS_IFACE"
			if [ -n "$INGRESS_IFACE" ]; then
				apply_tc_cake "$INGRESS_IFACE" "$ca_in_opts" || apply_fail_rollback "tc CAKE ingress failed on $INGRESS_IFACE"
			fi

			apply_rps_mask "$EGRESS_IFACE" "$RPS_MASK" || apply_fail_rollback "failed setting RPS mask $RPS_MASK"
			;;
		lean)
			ca_sysctl_dump=$(printf 'net.netfilter.nf_conntrack_max=8192\nnet.ipv4.tcp_rmem=4096 65536 524288\nnet.ipv4.tcp_wmem=4096 32768 262144\nnet.core.rmem_max=524288\nnet.core.wmem_max=262144')
			apply_sysctl_kv "net.netfilter.nf_conntrack_max" "8192" || apply_fail_rollback "sysctl nf_conntrack_max failed"
			apply_sysctl_kv "net.ipv4.tcp_rmem" "4096 65536 524288" || apply_fail_rollback "sysctl tcp_rmem failed"
			apply_sysctl_kv "net.ipv4.tcp_wmem" "4096 32768 262144" || apply_fail_rollback "sysctl tcp_wmem failed"
			apply_sysctl_kv "net.core.rmem_max" "524288" || apply_fail_rollback "sysctl rmem_max failed"
			apply_sysctl_kv "net.core.wmem_max" "262144" || apply_fail_rollback "sysctl wmem_max failed"

			ca_eg_opts="bandwidth ${UP_RATE} besteffort dual-srchost nat rtt 100ms overhead ${OVERHEAD} memlimit 1536K"
			ca_in_opts="bandwidth ${DOWN_RATE} besteffort dual-dsthost nat ingress rtt 100ms overhead ${OVERHEAD} memlimit 1536K"
			apply_tc_cake "$EGRESS_IFACE" "$ca_eg_opts" || apply_fail_rollback "tc CAKE egress failed on $EGRESS_IFACE"
			if [ -n "$INGRESS_IFACE" ]; then
				apply_tc_cake "$INGRESS_IFACE" "$ca_in_opts" || apply_fail_rollback "tc CAKE ingress failed on $INGRESS_IFACE"
			fi

			check_single_doh
			;;
	esac

	if [ "$ca_dns_reload" -eq 1 ]; then
		reload_dnsmasq || apply_fail_rollback "dnsmasq reload failed"
	fi

	if [ "$COMMIT" -eq 1 ]; then
		if [ -n "$ca_sysctl_dump" ]; then
			write_persistent_sysctl "$ca_sysctl_dump" || apply_fail_rollback "failed writing $SYSCTL_CONF"
		fi
		if [ "$DRY_RUN" -eq 1 ]; then
			[ "$ca_dns_reload" -eq 1 ] && printf '[DRY-RUN] uci commit dhcp\n'
			[ "$FIX_WAN6_DUP" -eq 1 ] && printf '[DRY-RUN] uci commit network\n'
		elif command -v uci >/dev/null 2>&1; then
			[ "$ca_dns_reload" -eq 1 ] && { uci commit dhcp || apply_fail_rollback "uci commit dhcp failed"; }
			[ "$FIX_WAN6_DUP" -eq 1 ] && { uci commit network || apply_fail_rollback "uci commit network failed"; }
			if uci -q get sqm.@queue[0].interface >/dev/null 2>&1; then
				apply_uci_set_or_del "sqm.@queue[0].eqdisc_opts" "rtt $([ "$PROFILE" = "lowlat" ] && printf '50ms' || printf '100ms') overhead ${OVERHEAD}" || apply_fail_rollback "uci sqm eqdisc_opts failed"
				apply_uci_set_or_del "sqm.@queue[0].iqdisc_opts" "rtt $([ "$PROFILE" = "lowlat" ] && printf '50ms' || printf '100ms') overhead ${OVERHEAD}" || apply_fail_rollback "uci sqm iqdisc_opts failed"
				uci commit sqm || apply_fail_rollback "uci commit sqm failed"
			fi
			state_mark_committed || warn "failed to mark COMMITTED=1 in $STATE_FILE"
		fi
		info "applied profile '$PROFILE' (persisted via --commit)"
	else
		info "applied profile '$PROFILE' in RAM only (zero flash wear; pass --commit to persist)"
	fi
}

# --- Argument Parsing ---

while [ "$#" -gt 0 ]; do
	case "$1" in
		--mode)
			[ "$#" -ge 2 ] || die "--mode requires a value"
			MODE=$2; shift 2 ;;
		--profile)
			[ "$#" -ge 2 ] || die "--profile requires a value"
			PROFILE=$2; shift 2 ;;
		--profile-snap) PROFILE_SNAP=1; shift ;;
		--live) LIVE=1; shift ;;
		--dry-run) DRY_RUN=1; shift ;;
		--commit) COMMIT=1; shift ;;
		--fix-wan6-dup) FIX_WAN6_DUP=1; shift ;;
		--format)
			[ "$#" -ge 2 ] || die "--format requires tsv|json"
			FORMAT=$2; shift 2 ;;
		--state-file)
			[ "$#" -ge 2 ] || die "--state-file requires a path"
			STATE_FILE=$2; shift 2 ;;
		--sysctl-conf)
			[ "$#" -ge 2 ] || die "--sysctl-conf requires a path"
			SYSCTL_CONF=$2; shift 2 ;;
		--proc-root)
			[ "$#" -ge 2 ] || die "--proc-root requires a path"
			PROC_ROOT=$2; shift 2 ;;
		--sys-root)
			[ "$#" -ge 2 ] || die "--sys-root requires a path"
			SYS_ROOT=$2; shift 2 ;;
		--dnsmasq-init)
			[ "$#" -ge 2 ] || die "--dnsmasq-init requires a path"
			DNSMASQ_INIT=$2; shift 2 ;;
		--iface)
			[ "$#" -ge 2 ] || die "--iface requires an interface name"
			EGRESS_IFACE=$2; shift 2 ;;
		--ingress-iface)
			[ "$#" -ge 2 ] || die "--ingress-iface requires an interface name"
			INGRESS_IFACE=$2; INGRESS_EXPLICIT=1; shift 2 ;;
		--up-rate)
			[ "$#" -ge 2 ] || die "--up-rate requires a bandwidth rate"
			UP_RATE=$2; shift 2 ;;
		--down-rate)
			[ "$#" -ge 2 ] || die "--down-rate requires a bandwidth rate"
			DOWN_RATE=$2; shift 2 ;;
		--overhead)
			[ "$#" -ge 2 ] || die "--overhead requires an integer 0..256"
			OVERHEAD=$2; shift 2 ;;
		--rps-mask)
			[ "$#" -ge 2 ] || die "--rps-mask requires a hex bitmask"
			RPS_MASK=$2; shift 2 ;;
		--dns-server)
			[ "$#" -ge 2 ] || die "--dns-server requires an IP"
			DNS_SERVER=$2; shift 2 ;;
		--domains)
			[ "$#" -ge 2 ] || die "--domains requires a domain list"
			DOMAINS=$2; shift 2 ;;
		--ipv4-target)
			[ "$#" -ge 2 ] || die "--ipv4-target requires an IPv4 address"
			IPV4_TARGET=$2; shift 2 ;;
		--ipv6-target)
			[ "$#" -ge 2 ] || die "--ipv6-target requires an IPv6 address"
			IPV6_TARGET=$2; shift 2 ;;
		--ping-count)
			[ "$#" -ge 2 ] || die "--ping-count requires a positive integer"
			PING_COUNT=$2; shift 2 ;;
		--ping-timeout)
			[ "$#" -ge 2 ] || die "--ping-timeout requires a positive integer"
			PING_TIMEOUT=$2; shift 2 ;;
		--sample-sec)
			[ "$#" -ge 2 ] || die "--sample-sec requires a non-negative integer"
			SAMPLE_SEC=$2; shift 2 ;;
		--load-url)
			[ "$#" -ge 2 ] || die "--load-url requires an HTTP(S) URL"
			LOAD_URL=$2; shift 2 ;;
		--load-cmd)
			[ "$#" -ge 2 ] || die "--load-cmd requires a command string"
			LOAD_CMD=$2; shift 2 ;;
		--max-load)
			[ "$#" -ge 2 ] || die "--max-load requires a numeric threshold"
			MAX_LOAD=$2; shift 2 ;;
		-h|--help)
			usage; exit 0 ;;
		*)
			die "unknown option: $1" ;;
	esac
done

# Validate common arguments.
if [ -z "$MODE" ] && [ "$PROFILE_SNAP" -eq 1 ]; then
	MODE="profile-snap"
fi

case "$MODE" in
	bench|apply|restore|profile-snap) ;;
	*) die "invalid or missing --mode (expected bench|apply|restore|profile-snap)" ;;
esac

if [ "$PROFILE_SNAP" -eq 1 ] && { [ "$MODE" = "apply" ] || [ "$MODE" = "restore" ]; }; then
	die "--profile-snap is read-only and cannot be combined with --mode $MODE"
fi

if ! is_json_number "$MAX_LOAD" || ! awk -v v="$MAX_LOAD" 'BEGIN { exit (v + 0 > 0 ? 0 : 1) }'; then
	die "invalid --max-load '$MAX_LOAD' (expected positive number)"
fi

case "$FORMAT" in
	tsv|json) ;;
	*) die "invalid --format '$FORMAT' (expected tsv|json)" ;;
esac

is_iface "$EGRESS_IFACE" || die "invalid --iface '$EGRESS_IFACE'"
if [ "$INGRESS_EXPLICIT" -eq 0 ]; then
	if [ -d "$SYS_ROOT/class/net/ifb4${EGRESS_IFACE}" ]; then
		INGRESS_IFACE="ifb4${EGRESS_IFACE}"
	else
		INGRESS_IFACE=""
	fi
elif [ -n "$INGRESS_IFACE" ]; then
	is_iface "$INGRESS_IFACE" || die "invalid --ingress-iface '$INGRESS_IFACE'"
fi

is_rate "$UP_RATE" || die "invalid --up-rate '$UP_RATE'"
is_rate "$DOWN_RATE" || die "invalid --down-rate '$DOWN_RATE'"
is_uint "$OVERHEAD" && [ "$OVERHEAD" -le 256 ] || die "invalid --overhead '$OVERHEAD' (expected 0..256)"
is_hex "$RPS_MASK" || die "invalid --rps-mask '$RPS_MASK' (expected hex)"

if [ "$LIVE" -eq 1 ] && [ "$DRY_RUN" -eq 1 ]; then
	die "--live and --dry-run are mutually exclusive"
fi

case "$MODE" in
	bench)
		if is_ipv4 "$DNS_SERVER" || is_ipv6 "$DNS_SERVER"; then
			:
		else
			die "invalid --dns-server '$DNS_SERVER'"
		fi
		is_ipv4 "$IPV4_TARGET" || die "invalid --ipv4-target '$IPV4_TARGET'"
		is_ipv6 "$IPV6_TARGET" || die "invalid --ipv6-target '$IPV6_TARGET'"
		is_pos_int "$PING_COUNT" || die "invalid --ping-count '$PING_COUNT'"
		is_pos_int "$PING_TIMEOUT" || die "invalid --ping-timeout '$PING_TIMEOUT'"
		is_uint "$SAMPLE_SEC" || die "invalid --sample-sec '$SAMPLE_SEC'"
		[ -n "$DOMAINS" ] || die "--domains cannot be empty"
		for d_chk in $DOMAINS; do
			is_domain "$d_chk" || die "invalid domain in --domains: '$d_chk'"
		done
		if [ -n "$LOAD_URL" ]; then
			is_url "$LOAD_URL" || die "invalid --load-url '$LOAD_URL'"
		fi
		cmd_bench
		;;
	apply)
		case "$PROFILE" in
			baseline|lowlat|maxtput|lean) ;;
			*) die "invalid or missing --profile (expected baseline|lowlat|maxtput|lean)" ;;
		esac
		if [ "$LIVE" -eq 0 ] && [ "$DRY_RUN" -eq 0 ]; then
			die "--mode apply requires --live (or use --dry-run to preview)"
		fi
		cmd_apply
		;;
	restore)
		if [ "$LIVE" -eq 0 ] && [ "$DRY_RUN" -eq 0 ]; then
			die "--mode restore requires --live (or use --dry-run to preview)"
		fi
		do_restore 1 || exit 1
		;;
	profile-snap)
		cmd_profile_snap
		;;
esac
