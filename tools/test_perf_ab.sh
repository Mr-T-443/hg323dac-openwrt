#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Offline host unit test suite for tools/perf_ab.sh using mocked procfs, sysfs,
# sysctl, uci, tc, dnsmasq, dig, nslookup, ping, and ping6.

set -eu

SCRIPT_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH='' cd -- "$SCRIPT_DIR/.." && pwd)
SCRIPT="$REPO_ROOT/tools/perf_ab.sh"

TMP_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/perf-ab-test.XXXXXXXX")
trap 'rm -rf "$TMP_ROOT"' EXIT INT TERM

PASS=0
LAST_OUT=""

fail() {
	printf 'FAIL: %s\n' "$*" >&2
	exit 1
}

ok() {
	PASS=$((PASS + 1))
	printf 'PASS: %s\n' "$1"
}

assert_contains() {
	ac_hay=$1
	ac_needle=$2
	ac_desc=$3
	case "$ac_hay" in
		*"$ac_needle"*) ;;
		*) fail "$ac_desc: expected '$ac_needle' in output:
$ac_hay" ;;
	esac
}

assert_not_contains() {
	anc_hay=$1
	anc_needle=$2
	anc_desc=$3
	case "$anc_hay" in
		*"$anc_needle"*) fail "$anc_desc: unexpected '$anc_needle' in output:
$anc_hay" ;;
		*) ;;
	esac
}

assert_rc() {
	ar_want=$1
	ar_desc=$2
	shift 2
	ar_rc=0
	LAST_OUT=$("$@" 2>&1) || ar_rc=$?
	[ "$ar_rc" -eq "$ar_want" ] || fail "$ar_desc: expected rc=$ar_want, got rc=$ar_rc (out: $LAST_OUT)"
}

# Build mock environment layout.
MOCK_BIN="$TMP_ROOT/bin"
MIN_BIN="$TMP_ROOT/minbin"
MOCK_PROC="$TMP_ROOT/proc"
MOCK_SYS="$TMP_ROOT/sys"
MOCK_ETC="$TMP_ROOT/etc"
MOCK_LOG="$TMP_ROOT/mock.log"
MOCK_STATE="$TMP_ROOT/state.env"
MOCK_SYSCTL_DB="$TMP_ROOT/sysctl.db"
MOCK_UCI_DB="$TMP_ROOT/uci.db"
MOCK_TC_DB="$TMP_ROOT/tc.db"
MOCK_DNS_CNT="$TMP_ROOT/dns.cnt"
STATE_FILE="$TMP_ROOT/perf_ab_baseline.state"
SYSCTL_CONF="$MOCK_ETC/sysctl.d/99-perf-ab.conf"
DNSMASQ_INIT="$MOCK_ETC/init.d/dnsmasq"

mkdir -p "$MOCK_BIN" "$MIN_BIN" "$MOCK_PROC" \
	"$MOCK_SYS/class/thermal/thermal_zone0" \
	"$MOCK_SYS/class/net/pppoe-wan/queues/rx-0" \
	"$MOCK_SYS/class/net/ifb4pppoe-wan" \
	"$MOCK_ETC/sysctl.d" "$MOCK_ETC/init.d"

# Minimal PATH containing standard POSIX utilities only (no network/router cmds).
for u in sh awk sed grep tr cut head tail cat mkdir rm mv printf basename dirname date sleep; do
	u_path=$(command -v "$u" 2>/dev/null || true)
	if [ -n "$u_path" ]; then
		ln -sf "$u_path" "$MIN_BIN/$u"
	fi
done

reset_fixtures() {
	unset MOCK_DNSMASQ_STALE MOCK_DOH_COUNT MOCK_FAIL_TC MOCK_FAIL_SYSCTL MOCK_BUDGET_EINVAL PERF_AB_KERNEL_HZ MOCK_UBUS_LIST MOCK_LOGREAD_FILE || true
	: > "$MOCK_LOG"
	rm -f "$STATE_FILE" "$SYSCTL_CONF" "$MOCK_PROC/config.gz" "$MOCK_PROC/loadavg" \
		"$MOCK_BIN/ubus" "$MOCK_BIN/logread"
	rm -rf "$MOCK_PROC/irq" "$MOCK_SYS/kernel" "$MOCK_SYS/class/net/eth0"
	printf '0\n' > "$MOCK_DNS_CNT"

	cat > "$MOCK_PROC/meminfo" <<'EOF'
MemTotal:         118376 kB
MemFree:           42000 kB
MemAvailable:      64692 kB
Slab:              18432 kB
SUnreclaim:        11200 kB
EOF
	cat > "$MOCK_PROC/stat" <<'EOF'
cpu  1000 0 500 8000 500 0 0 0 0 0
EOF
	cat > "$MOCK_PROC/interrupts" <<'EOF'
           CPU0       CPU1
  8:       1000        500   MIPS  timer
 24:       2000        300   GIC   eth0
ERR:          0
MIS:          0
EOF
	printf '1234.56 4000.00\n' > "$MOCK_PROC/uptime"
	printf '0.18 0.14 0.10 1/64 512\n' > "$MOCK_PROC/loadavg"
	printf '51250\n' > "$MOCK_SYS/class/thermal/thermal_zone0/temp"
	printf '0\n' > "$MOCK_SYS/class/net/pppoe-wan/queues/rx-0/rps_cpus"

	cat > "$MOCK_SYSCTL_DB" <<'EOF'
net.core.netdev_budget_usecs=2000
net.core.netdev_budget=300
vm.swappiness=60
net.ipv4.tcp_fastopen=1
net.netfilter.nf_conntrack_max=16384
net.ipv4.tcp_rmem=4096 87380 6291456
net.ipv4.tcp_wmem=4096 16384 4194304
net.core.rmem_max=212992
net.core.wmem_max=212992
EOF

	cat > "$MOCK_UCI_DB" <<'EOF'
dhcp.@dnsmasq[0].cachesize=1000
network.wan.ipv6=auto
sqm.@queue[0].interface=pppoe-wan
sqm.@queue[0].eqdisc_opts=overhead 34
sqm.@queue[0].iqdisc_opts=overhead 34
EOF

	cat > "$MOCK_TC_DB" <<'EOF'
pppoe-wan|qdisc cake 8001: root refcnt 2 bandwidth 90Mbit diffserv3 triple-isolate nat nowash no-ack-filter split-gso rtt 100.0ms raw overhead 0
ifb4pppoe-wan|qdisc cake 8002: root refcnt 2 bandwidth 90Mbit diffserv3 triple-isolate nat wash no-ack-filter split-gso rtt 100.0ms ingress raw overhead 0
EOF

	printf '0\n' > "$MOCK_STATE"
}

cat > "$DNSMASQ_INIT" <<'EOF'
#!/bin/sh
printf 'DNSMASQ_INIT %s\n' "$*" >> "$MOCK_LOG"
exit 0
EOF
chmod +x "$DNSMASQ_INIT"

cat > "$MOCK_BIN/sysctl" <<'EOF'
#!/bin/sh
set -eu
if [ "${1:-}" = "-n" ]; then
	key=$2
	awk -v k="$key" '{
		pos = index($0, "=")
		if (pos > 0 && substr($0, 1, pos - 1) == k) {
			print substr($0, pos + 1)
			exit
		}
	}' "$MOCK_SYSCTL_DB"
	exit 0
fi
if [ "${1:-}" = "-w" ]; then
	kv=$2
	printf 'SYSCTL_W %s\n' "$kv" >> "$MOCK_LOG"
	if [ -n "${MOCK_FAIL_SYSCTL:-}" ]; then
		case "$kv" in
			*"$MOCK_FAIL_SYSCTL"*) printf 'mock sysctl fail\n' >&2; exit 2 ;;
		esac
	fi
	key=${kv%%=*}
	val=${kv#*=}
	if [ "${MOCK_BUDGET_EINVAL:-0}" = "1" ] && [ "$key" = "net.core.netdev_budget_usecs" ] && [ "$val" -lt 20000 ]; then
		printf "sysctl: error setting key '%s': Invalid argument\n" "$key" >&2
		exit 1
	fi
	tmp="${MOCK_SYSCTL_DB}.tmp.$$"
	awk -v k="$key" -v v="$val" '
	BEGIN { done = 0 }
	{
		pos = index($0, "=")
		if (pos > 0 && substr($0, 1, pos - 1) == k) {
			print k "=" v
			done = 1
		} else {
			print
		}
	}
	END { if (!done) print k "=" v }' "$MOCK_SYSCTL_DB" > "$tmp"
	mv -f "$tmp" "$MOCK_SYSCTL_DB"
	exit 0
fi
exit 1
EOF

cat > "$MOCK_BIN/uci" <<'EOF'
#!/bin/sh
set -eu
quiet=0
if [ "${1:-}" = "-q" ]; then
	quiet=1
	shift
fi
sub=${1:-}
shift || true
case "$sub" in
	get)
		key=$1
		val=$(awk -v k="$key" '{
			pos = index($0, "=")
			if (pos > 0 && substr($0, 1, pos - 1) == k) {
				print substr($0, pos + 1)
				found = 1
				exit
			}
		}' "$MOCK_UCI_DB")
		if [ -n "$val" ]; then
			printf '%s\n' "$val"
			exit 0
		fi
		[ "$quiet" -eq 1 ] || printf 'uci: Entry not found\n' >&2
		exit 1
		;;
	set)
		kv=$1
		printf 'UCI_SET %s\n' "$kv" >> "$MOCK_LOG"
		key=${kv%%=*}
		val=${kv#*=}
		tmp="${MOCK_UCI_DB}.tmp.$$"
		awk -v k="$key" -v v="$val" '
		BEGIN { done = 0 }
		{
			pos = index($0, "=")
			if (pos > 0 && substr($0, 1, pos - 1) == k) {
				print k "=" v
				done = 1
			} else {
				print
			}
		}
		END { if (!done) print k "=" v }' "$MOCK_UCI_DB" > "$tmp"
		mv -f "$tmp" "$MOCK_UCI_DB"
		exit 0
		;;
	delete)
		key=$1
		printf 'UCI_DEL %s\n' "$key" >> "$MOCK_LOG"
		tmp="${MOCK_UCI_DB}.tmp.$$"
		awk -v k="$key" '{
			pos = index($0, "=")
			if (!(pos > 0 && substr($0, 1, pos - 1) == k)) print
		}' "$MOCK_UCI_DB" > "$tmp"
		mv -f "$tmp" "$MOCK_UCI_DB"
		exit 0
		;;
	commit)
		printf 'UCI_COMMIT %s\n' "${1:-}" >> "$MOCK_LOG"
		exit 0
		;;
	show)
		if [ "${1:-}" = "https-dns-proxy" ]; then
			cnt=${MOCK_DOH_COUNT:-1}
			i=0
			while [ "$i" -lt "$cnt" ]; do
				printf 'https-dns-proxy.cfg%s=https-dns-proxy\n' "$i"
				i=$((i + 1))
			done
		fi
		exit 0
		;;
esac
exit 1
EOF

cat > "$MOCK_BIN/tc" <<'EOF'
#!/bin/sh
set -eu
if [ "${1:-}" = "-s" ] && [ "${2:-}" = "qdisc" ] && [ "${3:-}" = "show" ] && [ "${4:-}" = "dev" ]; then
	dev=$5
	line=$(awk -F'|' -v d="$dev" '$1 == d { print $2; exit }' "$MOCK_TC_DB")
	[ -n "$line" ] || exit 0
	printf '%s\n' "$line"
	printf ' Sent 123456 bytes 1000 pkt (dropped 3, overlimits 10 requeues 0)\n'
	printf ' memory used: 128Kb of 2048Kb\n'
	printf ' capacity estimate: 90Mbit\n'
	printf ' pk_delay          2.5ms   800us   120us\n'
	printf ' av_delay          500us   120us    30us\n'
	printf ' sp_delay           40us    20us    10us\n'
	printf ' drops                 1       2       0\n'
	printf ' marks                 4       1       0\n'
	printf ' ack_drop              5       0       0\n'
	exit 0
fi
if [ "${1:-}" = "qdisc" ] && [ "${2:-}" = "show" ] && [ "${3:-}" = "dev" ]; then
	dev=$4
	awk -F'|' -v d="$dev" '$1 == d { print $2; exit }' "$MOCK_TC_DB"
	exit 0
fi
if [ "${1:-}" = "qdisc" ] && [ "${2:-}" = "replace" ] && [ "${3:-}" = "dev" ]; then
	printf 'TC_REPLACE %s\n' "$*" >> "$MOCK_LOG"
	if [ "${MOCK_FAIL_TC:-0}" = "1" ]; then
		printf 'RTNETLINK answers: Invalid argument\n' >&2
		exit 2
	fi
	dev=$4
	shift 6
	tmp="${MOCK_TC_DB}.tmp.$$"
	awk -F'|' -v d="$dev" -v args="$*" '
	BEGIN { done = 0 }
	{
		if ($1 == d) { print d "|qdisc cake 8001: root refcnt 2 " args; done = 1 }
		else print
	}
	END { if (!done) print d "|qdisc cake 8001: root refcnt 2 " args }' "$MOCK_TC_DB" > "$tmp"
	mv -f "$tmp" "$MOCK_TC_DB"
	exit 0
fi
exit 1
EOF

cat > "$MOCK_BIN/dnsmasq" <<'EOF'
#!/bin/sh
if [ "${1:-}" = "--help" ]; then
	if [ "${MOCK_DNSMASQ_STALE:-1}" = "1" ]; then
		printf '    --use-stale-cache[=<max_expiry>]\n'
	fi
	exit 0
fi
if [ "${1:-}" = "--test" ]; then
	if [ "${MOCK_DNSMASQ_STALE:-1}" = "1" ]; then
		printf 'dnsmasq: syntax check OK.\n'
		exit 0
	fi
	printf 'dnsmasq: bad option\n' >&2
	exit 1
fi
exit 1
EOF

cat > "$MOCK_BIN/dig" <<'EOF'
#!/bin/sh
cnt=$(cat "$MOCK_DNS_CNT")
cnt=$((cnt + 1))
printf '%s\n' "$cnt" > "$MOCK_DNS_CNT"
mod=$(( (cnt - 1) % 3 ))
case "$mod" in
	0) ms=42 ;;
	1) ms=12 ;;
	2) ms=2 ;;
esac
printf ';; Query time: %s msec\n' "$ms"
exit 0
EOF

cat > "$MOCK_BIN/nslookup" <<'EOF'
#!/bin/sh
printf 'Server: 127.0.0.1\nAddress: 127.0.0.1#53\nName: %s\nAddress: 93.184.216.34\n' "${1:-example.com}"
exit 0
EOF

cat > "$MOCK_BIN/ping" <<'EOF'
#!/bin/sh
if [ "${1:-}" = "-6" ]; then
	cat <<'OUT'
64 bytes from 2606:4700:4700::1111: seq=0 ttl=58 time=18.0 ms
64 bytes from 2606:4700:4700::1111: seq=1 ttl=58 time=22.0 ms
2 packets transmitted, 2 packets received, 0% packet loss
round-trip min/avg/max = 18.0/20.0/22.0 ms
OUT
	exit 0
fi
cat <<'OUT'
64 bytes from 1.1.1.1: icmp_seq=1 ttl=58 time=10.0 ms
64 bytes from 1.1.1.1: icmp_seq=2 ttl=58 time=14.0 ms
64 bytes from 1.1.1.1: icmp_seq=3 ttl=58 time=12.0 ms
--- 1.1.1.1 ping statistics ---
3 packets transmitted, 3 received, 0% packet loss, time 200ms
rtt min/avg/max/mdev = 10.000/12.000/14.000/1.632 ms
OUT
exit 0
EOF

cat > "$MOCK_BIN/ping6" <<'EOF'
#!/bin/sh
cat <<'OUT'
64 bytes from 2606:4700:4700::1111: icmp_seq=1 ttl=58 time=15.0 ms
64 bytes from 2606:4700:4700::1111: icmp_seq=2 ttl=58 time=19.0 ms
2 packets transmitted, 2 received, 0% packet loss, time 100ms
rtt min/avg/max/mdev = 15.000/17.000/19.000/2.000 ms
OUT
exit 0
EOF

chmod +x "$MOCK_BIN"/*

run_ab() {
	PATH="$MOCK_BIN:$MIN_BIN" \
	MOCK_LOG="$MOCK_LOG" \
	MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" \
	MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" \
	MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" \
	PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" \
	PERF_AB_SYS_ROOT="$MOCK_SYS" \
	PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" "$@"
}

# 1. Static privacy and destructive-command audit on perf_ab.sh.
if grep -Eni 'sshpass|password=|psk=|BEGIN (RSA|OPENSSH|EC) PRIVATE KEY|/home/[a-z]|192\.168\.|10\.[0-9]+\.[0-9]+\.|172\.(1[6-9]|2[0-9]|3[01])\.' "$SCRIPT"; then
	fail "perf_ab.sh contains forbidden secret/home/private-IP pattern"
fi
if grep -v '^[[:space:]]*#' "$SCRIPT" | grep -En '\b(laser|mtd[0-9]|mtdblock[0-9]|saveenv|fw_setenv|nandwrite|flashcp|oamd|network\.lan\.ipaddr)\b|init\.d/firewall'; then
	fail "perf_ab.sh references forbidden destructive target"
fi
ok "static privacy and safety audit"

# 2. Help and input validation.
reset_fixtures
assert_rc 0 "help flag" run_ab --help
assert_contains "$LAST_OUT" "--mode bench" "help mentions bench"
assert_rc 1 "missing mode" run_ab
assert_rc 1 "bad mode" run_ab --mode bogus
assert_rc 1 "bad format" run_ab --mode bench --format xml
assert_rc 1 "bad profile" run_ab --mode apply --profile turbo --dry-run
assert_rc 1 "live and dry-run mutually exclusive" run_ab --mode apply --profile lowlat --live --dry-run
assert_rc 1 "bad overhead > 256" run_ab --mode apply --profile lowlat --dry-run --overhead 300
assert_rc 1 "bad rps mask non-hex" run_ab --mode apply --profile maxtput --dry-run --rps-mask xyz
assert_rc 1 "bad up-rate" run_ab --mode apply --profile lowlat --dry-run --up-rate 0mbit
assert_rc 1 "bad ipv4 target" run_ab --mode bench --ipv4-target 999.1.1.1
assert_rc 1 "bad ipv6 target" run_ab --mode bench --ipv6-target notv6
assert_rc 1 "bad domain" run_ab --mode bench --domains "ok.com bad;id"
assert_rc 1 "bad load url" run_ab --mode bench --load-url "ftp://example.com"
ok "CLI help and input validation"

# 3. Refuse apply/restore without --live or --dry-run.
reset_fixtures
assert_rc 1 "apply refused without --live/--dry-run" run_ab --mode apply --profile lowlat
assert_rc 1 "restore refused without --live/--dry-run" run_ab --mode restore
[ ! -e "$STATE_FILE" ] || fail "state file created when apply refused"
[ ! -s "$MOCK_LOG" ] || fail "mutations logged when apply refused"
ok "refusal guards without --live/--dry-run"

# 4. --mode bench TSV & JSON with loaded RTT and mock /proc + /sys + tc.
reset_fixtures
assert_rc 0 "bench tsv" run_ab --mode bench --format tsv --sample-sec 0 --load-cmd "sleep 0.1"
assert_contains "$LAST_OUT" "dns_tool	dig" "bench tsv dns tool"
assert_contains "$LAST_OUT" "dns_cold_avg_ms	42.00" "bench tsv dns cold avg"
assert_contains "$LAST_OUT" "dns_warm_avg_ms	12.00" "bench tsv dns warm avg"
assert_contains "$LAST_OUT" "dns_cached_avg_ms	2.00" "bench tsv dns cached avg"
assert_contains "$LAST_OUT" "rtt_ipv4_idle_avg_ms	12.000" "bench tsv v4 idle avg"
assert_contains "$LAST_OUT" "rtt_ipv6_loaded_avg_ms	17.000" "bench tsv v6 loaded avg"
assert_contains "$LAST_OUT" "tc_egress_pk_delay_us	2500" "bench tsv pk_delay parsed"
assert_contains "$LAST_OUT" "tc_egress_av_delay_us	500" "bench tsv av_delay parsed"
assert_contains "$LAST_OUT" "tc_egress_sp_delay_us	40" "bench tsv sp_delay parsed"
assert_contains "$LAST_OUT" "tc_egress_drops	3" "bench tsv drops parsed"
assert_contains "$LAST_OUT" "tc_egress_marks	5" "bench tsv marks parsed"
assert_contains "$LAST_OUT" "tc_egress_ack_drop	5" "bench tsv ack_drop parsed"
assert_contains "$LAST_OUT" "tc_egress_memory_used_bytes	131072" "bench tsv mem_used parsed"
assert_contains "$LAST_OUT" "mem_available_kb	64692" "bench tsv MemAvailable"
assert_contains "$LAST_OUT" "slab_kb	18432" "bench tsv Slab"
assert_contains "$LAST_OUT" "sunreclaim_kb	11200" "bench tsv SUnreclaim"
assert_contains "$LAST_OUT" "thermal_zone0_mc	51250" "bench tsv thermal"

reset_fixtures
assert_rc 0 "bench json" run_ab --mode bench --format json --sample-sec 0 --load-cmd "sleep 0.1"
printf '%s\n' "$LAST_OUT" | python3 -c '
import json, sys
d = json.load(sys.stdin)
assert d["schema_version"] == 1
assert d["dns_domains_count"] == 5
assert d["dns_cold_max_ms"] == 42
assert d["tc_egress_drops"] == 3
assert d["mem_available_kb"] == 64692
assert d["thermal_zone0_mc"] == 51250
assert d["rtt_ipv4_idle_loss_pct"] == 0
'
ok "bench TSV and JSON parsing"

# 5. Bench fallback (nslookup without dig, ping -6 without ping6).
reset_fixtures
rm -f "$MOCK_BIN/dig" "$MOCK_BIN/ping6"
assert_rc 0 "bench fallback" run_ab --mode bench --format json --sample-sec 0 --domains "example.com example.org"
printf '%s\n' "$LAST_OUT" | python3 -c '
import json, sys
d = json.load(sys.stdin)
assert d["dns_tool"] == "nslookup"
assert d["dns_domains_count"] == 2
assert isinstance(d["dns_cold_avg_ms"], (int, float))
assert d["rtt_ipv6_idle_avg_ms"] == 20.0
'
ok "bench nslookup and ping -6 fallbacks"

# 6. Bench with missing commands (minimal PATH).
reset_fixtures
assert_rc 0 "bench missing cmds" env PATH="$MIN_BIN" \
	PERF_AB_PROC_ROOT="$TMP_ROOT/no-proc" \
	PERF_AB_SYS_ROOT="$TMP_ROOT/no-sys" \
	"$SCRIPT" --mode bench --format json --sample-sec 0
printf '%s\n' "$LAST_OUT" | python3 -c '
import json, sys
d = json.load(sys.stdin)
assert d["dns_tool"] == "na"
assert d["tc_egress_drops"] == "na"
assert d["rtt_ipv4_idle_avg_ms"] == "na"
assert d["mem_available_kb"] == "na"
assert d["thermal_zone0_mc"] == "na"
'
ok "bench handles missing commands cleanly"

# 7. --dry-run across all profiles and restore.
reset_fixtures
for prof in baseline lowlat maxtput lean; do
	assert_rc 0 "dry-run $prof" run_ab --mode apply --profile "$prof" --dry-run --fix-wan6-dup --rps-mask 5 --overhead 34 --commit
	assert_contains "$LAST_OUT" "[DRY-RUN]" "dry-run prefix for $prof"
done
assert_rc 0 "dry-run restore" run_ab --mode restore --dry-run
[ ! -e "$STATE_FILE" ] || fail "dry-run created state file"
[ ! -e "$SYSCTL_CONF" ] || fail "dry-run created sysctl conf"
[ ! -s "$MOCK_LOG" ] || fail "dry-run performed mutation"
ok "dry-run profiles and restore produce zero side effects"

# 8. Live apply lowlat -> maxtput -> lean (zero flash wear) -> restore.
reset_fixtures
MOCK_DNSMASQ_STALE=1
export MOCK_DNSMASQ_STALE
assert_rc 0 "apply lowlat live" run_ab --mode apply --profile lowlat --live
[ -r "$STATE_FILE" ] || fail "state file not saved on apply"
[ ! -e "$SYSCTL_CONF" ] || fail "sysctl conf written without --commit"
LOG_NOW=$(cat "$MOCK_LOG")
assert_not_contains "$LOG_NOW" "UCI_COMMIT" "zero uci commit without --commit"
assert_contains "$LOG_NOW" "SYSCTL_W net.core.netdev_budget_usecs=4000" "lowlat budget_usecs"
assert_contains "$LOG_NOW" "SYSCTL_W net.core.netdev_budget=150" "lowlat budget"
assert_contains "$LOG_NOW" "SYSCTL_W vm.swappiness=10" "lowlat swappiness"
assert_contains "$LOG_NOW" "SYSCTL_W net.ipv4.tcp_fastopen=3" "lowlat tcp_fastopen"
assert_contains "$LOG_NOW" "UCI_SET dhcp.@dnsmasq[0].cachesize=4000" "lowlat cachesize"
assert_contains "$LOG_NOW" "UCI_SET dhcp.@dnsmasq[0].allservers=1" "lowlat allservers"
assert_contains "$LOG_NOW" "UCI_SET dhcp.@dnsmasq[0].use_stale_cache=3600" "lowlat use_stale_cache"
assert_contains "$LOG_NOW" "rtt 50ms overhead 42 memlimit 2048K" "lowlat CAKE opts"
assert_contains "$LOG_NOW" "ack-filter" "lowlat ack-filter"
assert_contains "$LOG_NOW" "diffserv4" "lowlat diffserv4"
assert_contains "$LOG_NOW" "DNSMASQ_INIT reload" "lowlat dnsmasq reload"

# Capture baseline hash to verify maxtput/lean never overwrite pristine snapshot.
BASE_SNAP=$(cat "$STATE_FILE")

: > "$MOCK_LOG"
assert_rc 0 "apply maxtput live" run_ab --mode apply --profile maxtput --live --rps-mask 5 --overhead 34
[ "$(cat "$STATE_FILE")" = "$BASE_SNAP" ] || fail "baseline snapshot was overwritten by maxtput"
LOG_NOW=$(cat "$MOCK_LOG")
assert_not_contains "$LOG_NOW" "UCI_COMMIT" "maxtput zero uci commit"
assert_contains "$LOG_NOW" "SYSCTL_W net.core.netdev_budget_usecs=8000" "maxtput budget_usecs"
assert_contains "$LOG_NOW" "SYSCTL_W net.core.netdev_budget=300" "maxtput budget"
assert_contains "$LOG_NOW" "rtt 100ms overhead 34 memlimit 4096K" "maxtput CAKE opts"
[ "$(cat "$MOCK_SYS/class/net/pppoe-wan/queues/rx-0/rps_cpus")" = "5" ] || fail "rps_cpus not set to 5"

: > "$MOCK_LOG"
MOCK_DOH_COUNT=2
export MOCK_DOH_COUNT
assert_rc 0 "apply lean live" run_ab --mode apply --profile lean --live --fix-wan6-dup
unset MOCK_DOH_COUNT
assert_contains "$LAST_OUT" "2 https-dns-proxy instances" "lean single-DoH recommendation"
LOG_NOW=$(cat "$MOCK_LOG")
assert_not_contains "$LOG_NOW" "UCI_COMMIT" "lean zero uci commit"
assert_contains "$LOG_NOW" "UCI_SET network.wan.ipv6=1" "fix-wan6-dup applied"
assert_contains "$LOG_NOW" "SYSCTL_W net.netfilter.nf_conntrack_max=8192" "lean conntrack_max"
assert_contains "$LOG_NOW" "memlimit 1536K" "lean CAKE memlimit"

# Apply baseline profile keeps state file intact and restores original values.
: > "$MOCK_LOG"
assert_rc 0 "apply baseline live" run_ab --mode apply --profile baseline --live
[ -r "$STATE_FILE" ] || fail "apply baseline removed state file"
LOG_NOW=$(cat "$MOCK_LOG")
assert_contains "$LOG_NOW" "SYSCTL_W net.core.netdev_budget_usecs=2000" "baseline restored budget_usecs"
assert_contains "$LOG_NOW" "UCI_SET dhcp.@dnsmasq[0].cachesize=1000" "baseline restored cachesize"
assert_contains "$LOG_NOW" "UCI_DEL dhcp.@dnsmasq[0].allservers" "baseline deleted unset allservers"
assert_contains "$LOG_NOW" "UCI_DEL dhcp.@dnsmasq[0].use_stale_cache" "baseline deleted unset use_stale_cache"
assert_contains "$LOG_NOW" "UCI_SET network.wan.ipv6=auto" "baseline restored wan.ipv6"
assert_contains "$LOG_NOW" "rtt 100.0ms" "baseline restored CAKE rtt"
[ "$(cat "$MOCK_SYS/class/net/pppoe-wan/queues/rx-0/rps_cpus")" = "0" ] || fail "baseline did not restore rps_cpus"

# Full --mode restore removes state file.
assert_rc 0 "restore live" run_ab --mode restore --live
[ ! -e "$STATE_FILE" ] || fail "restore did not remove state file"
ok "live RAM-only A/B switches, baseline preservation, and restore"

# 9. dnsmasq without use-stale-cache skips option cleanly.
reset_fixtures
MOCK_DNSMASQ_STALE=0
export MOCK_DNSMASQ_STALE
assert_rc 0 "apply lowlat without stale cache" run_ab --mode apply --profile lowlat --live
assert_contains "$LAST_OUT" "use-stale-cache unsupported" "warns when use-stale-cache unsupported"
assert_not_contains "$(cat "$MOCK_LOG")" "use_stale_cache" "does not set unsupported use_stale_cache"
ok "dnsmasq use-stale-cache runtime capability check"

# 10. Mid-flight failure triggers automatic rollback.
reset_fixtures
MOCK_FAIL_TC=1
export MOCK_FAIL_TC
assert_rc 1 "apply fails when tc fails" run_ab --mode apply --profile lowlat --live
assert_contains "$LAST_OUT" "rolling back to pristine baseline" "rollback message emitted"
[ "$(grep '^net.core.netdev_budget_usecs=' "$MOCK_SYSCTL_DB")" = "net.core.netdev_budget_usecs=2000" ] || fail "rollback did not restore sysctl"
[ "$(grep '^dhcp.@dnsmasq\[0\].cachesize=' "$MOCK_UCI_DB")" = "dhcp.@dnsmasq[0].cachesize=1000" ] || fail "rollback did not restore uci cachesize"
ok "automatic rollback on mid-flight failure"

# 11. --commit persists sysctl.d and uci commits, and restore reverts committed state.
reset_fixtures
assert_rc 0 "apply lowlat commit" run_ab --mode apply --profile lowlat --live --commit --fix-wan6-dup
[ -f "$SYSCTL_CONF" ] || fail "sysctl conf not written on --commit"
assert_contains "$(cat "$SYSCTL_CONF")" "# Managed by perf_ab.sh" "sysctl conf marker"
assert_contains "$(cat "$SYSCTL_CONF")" "net.core.netdev_budget_usecs=4000" "sysctl conf value"
assert_contains "$(cat "$STATE_FILE")" "COMMITTED=1" "state marked committed"
LOG_NOW=$(cat "$MOCK_LOG")
assert_contains "$LOG_NOW" "UCI_COMMIT dhcp" "committed dhcp"
assert_contains "$LOG_NOW" "UCI_COMMIT network" "committed network"
assert_contains "$LOG_NOW" "UCI_COMMIT sqm" "committed sqm"

: > "$MOCK_LOG"
assert_rc 0 "restore committed live" run_ab --mode restore --live
[ ! -e "$SYSCTL_CONF" ] || fail "restore did not remove managed sysctl conf"
[ ! -e "$STATE_FILE" ] || fail "restore did not remove state file"
LOG_NOW=$(cat "$MOCK_LOG")
assert_contains "$LOG_NOW" "UCI_COMMIT dhcp" "restore committed dhcp"
assert_contains "$LOG_NOW" "UCI_COMMIT network" "restore committed network"
assert_contains "$LOG_NOW" "UCI_COMMIT sqm" "restore committed sqm"
ok "--commit persistence and committed restore"

# 12. Missing mutation tools on apply still exit 0 cleanly.
reset_fixtures
assert_rc 0 "apply missing cmds" env PATH="$MIN_BIN" \
	PERF_AB_STATE_FILE="$STATE_FILE" \
	PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$TMP_ROOT/no-proc" \
	PERF_AB_SYS_ROOT="$TMP_ROOT/no-sys" \
	PERF_AB_DNSMASQ_INIT="$TMP_ROOT/no-dnsmasq-init" \
	"$SCRIPT" --mode apply --profile lowlat --live
assert_contains "$LAST_OUT" "not found" "warns on missing tools"
ok "apply handles missing commands cleanly"

# 13. HZ=100 netdev_budget_usecs EINVAL skip (config.gz detection + sysctl probe).
reset_fixtures
sed -i 's/^net\.core\.netdev_budget_usecs=.*/net.core.netdev_budget_usecs=20000/' "$MOCK_SYSCTL_DB"
printf 'CONFIG_HZ=100\n' | gzip > "$MOCK_PROC/config.gz"
HZ_BIN="$TMP_ROOT/hzbin"
mkdir -p "$HZ_BIN"
gzip_path=$(command -v gzip || true)
[ -n "$gzip_path" ] && ln -sf "$gzip_path" "$HZ_BIN/gzip"
zcat_path=$(command -v zcat || true)
[ -n "$zcat_path" ] && ln -sf "$zcat_path" "$HZ_BIN/zcat"
assert_rc 0 "dry-run lowlat HZ=100 skips budget_usecs" env PATH="$MOCK_BIN:$HZ_BIN:$MIN_BIN" \
	MOCK_LOG="$MOCK_LOG" MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" PERF_AB_SYS_ROOT="$MOCK_SYS" PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" --mode apply --profile lowlat --dry-run
assert_contains "$LAST_OUT" "SKIP(EINVAL:min=20000) net.core.netdev_budget_usecs=4000" "dry-run HZ=100 skip msg"

assert_rc 0 "live lowlat HZ=100 config.gz skips budget_usecs" env PATH="$MOCK_BIN:$HZ_BIN:$MIN_BIN" \
	MOCK_LOG="$MOCK_LOG" MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" PERF_AB_SYS_ROOT="$MOCK_SYS" PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" --mode apply --profile lowlat --live --commit
assert_contains "$LAST_OUT" "SKIP(EINVAL:min=20000) net.core.netdev_budget_usecs=4000" "lowlat config.gz skip msg"
assert_not_contains "$(cat "$MOCK_LOG")" "SYSCTL_W net.core.netdev_budget_usecs=4000" "did not invoke sysctl for blocked value"
assert_not_contains "$(cat "$SYSCTL_CONF")" "netdev_budget_usecs" "omitted skipped key from persistent sysctl.d"
assert_contains "$(cat "$SYSCTL_CONF")" "net.core.netdev_budget=150" "kept valid sysctl in persistent sysctl.d"
[ "$(grep '^net.core.netdev_budget_usecs=' "$MOCK_SYSCTL_DB")" = "net.core.netdev_budget_usecs=20000" ] || fail "budget_usecs did not stay 20000"

assert_rc 0 "live maxtput HZ=100 config.gz skips budget_usecs" env PATH="$MOCK_BIN:$HZ_BIN:$MIN_BIN" \
	MOCK_LOG="$MOCK_LOG" MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" PERF_AB_SYS_ROOT="$MOCK_SYS" PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" --mode apply --profile maxtput --live
assert_contains "$LAST_OUT" "SKIP(EINVAL:min=20000) net.core.netdev_budget_usecs=8000" "maxtput config.gz skip msg"

# Probe path without config.gz: mock sysctl returns Invalid argument for <20000.
reset_fixtures
sed -i 's/^net\.core\.netdev_budget_usecs=.*/net.core.netdev_budget_usecs=20000/' "$MOCK_SYSCTL_DB"
MOCK_BUDGET_EINVAL=1
export MOCK_BUDGET_EINVAL
assert_rc 0 "live lowlat probes EINVAL cleanly" run_ab --mode apply --profile lowlat --live --commit
assert_contains "$LAST_OUT" "SKIP(EINVAL:min=20000) net.core.netdev_budget_usecs=4000" "probe skip msg"
assert_not_contains "$LAST_OUT" "rolling back" "EINVAL skip did not trigger rollback"
assert_not_contains "$(cat "$SYSCTL_CONF")" "netdev_budget_usecs" "probe omitted skipped key from sysctl.d"
assert_rc 0 "live maxtput probes EINVAL cleanly" run_ab --mode apply --profile maxtput --live
assert_contains "$LAST_OUT" "SKIP(EINVAL:min=20000) net.core.netdev_budget_usecs=8000" "maxtput probe skip msg"
unset MOCK_BUDGET_EINVAL

# Non-EINVAL sysctl error on netdev_budget_usecs still fails and rolls back.
reset_fixtures
MOCK_FAIL_SYSCTL="netdev_budget_usecs"
export MOCK_FAIL_SYSCTL
assert_rc 1 "non-EINVAL sysctl error still rolls back" run_ab --mode apply --profile lowlat --live
assert_contains "$LAST_OUT" "rolling back to pristine baseline" "non-EINVAL rollback emitted"
unset MOCK_FAIL_SYSCTL
ok "HZ=100 netdev_budget_usecs EINVAL detection and probe skip"

# 14. BusyBox date ignoring %3N uses /proc/uptime centiseconds with clean fallback.
reset_fixtures
BB_BIN="$TMP_ROOT/bbbin"
mkdir -p "$BB_BIN"
cat > "$BB_BIN/date" <<'EOF'
#!/bin/sh
if [ "${1:-}" = "+%s%3N" ]; then
	printf '1766680000%%3N\n'
	exit 0
fi
printf '1766680000\n'
EOF
cat > "$BB_BIN/nslookup" <<'EOF'
#!/bin/sh
cur=$(awk 'NR == 1 { print $1 }' "$MOCK_PROC_UPTIME")
nxt=$(awk -v c="$cur" 'BEGIN { printf "%.2f", c + 0.05 }')
printf '%s 200.00\n' "$nxt" > "$MOCK_PROC_UPTIME"
printf 'Server: 127.0.0.1\nAddress: 127.0.0.1#53\nName: %s\nAddress: 93.184.216.34\n' "${1:-example.com}"
exit 0
EOF
chmod +x "$BB_BIN/date" "$BB_BIN/nslookup"
rm -f "$MOCK_BIN/dig"
printf '100.10 200.00\n' > "$MOCK_PROC/uptime"
STD_OUT="$TMP_ROOT/bench.stdout"
STD_ERR="$TMP_ROOT/bench.stderr"
PATH="$BB_BIN:$MOCK_BIN:$MIN_BIN" \
	MOCK_PROC_UPTIME="$MOCK_PROC/uptime" \
	MOCK_LOG="$MOCK_LOG" MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" PERF_AB_SYS_ROOT="$MOCK_SYS" PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" --mode bench --format json --sample-sec 0 --domains "example.com" > "$STD_OUT" 2> "$STD_ERR"
python3 - "$STD_OUT" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["timing_source"] == "proc_uptime_cs", d["timing_source"]
assert d["dns_tool"] == "nslookup"
assert d["dns_cold_avg_ms"] == 50.0, d["dns_cold_avg_ms"]
assert d["dns_warm_avg_ms"] == 50.0, d["dns_warm_avg_ms"]
assert d["dns_cached_avg_ms"] == 50.0, d["dns_cached_avg_ms"]
PY

# Fallback when /proc/uptime is unavailable and BusyBox date prints literal %3N.
rm -f "$MOCK_PROC/uptime"
cat > "$BB_BIN/nslookup" <<'EOF'
#!/bin/sh
printf 'Server: 127.0.0.1\nAddress: 127.0.0.1#53\nName: %s\nAddress: 93.184.216.34\n' "${1:-example.com}"
exit 0
EOF
chmod +x "$BB_BIN/nslookup"
PATH="$BB_BIN:$MOCK_BIN:$MIN_BIN" \
	MOCK_LOG="$MOCK_LOG" MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" PERF_AB_SYS_ROOT="$MOCK_SYS" PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" --mode bench --format json --sample-sec 0 --domains "example.com" > "$STD_OUT" 2> "$STD_ERR"
python3 - "$STD_OUT" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["timing_source"] == "date_s", d["timing_source"]
assert d["dns_cold_avg_ms"] == 0.0, d["dns_cold_avg_ms"]
PY
# Restore dig mock for remaining tests.
cat > "$MOCK_BIN/dig" <<'EOF'
#!/bin/sh
cnt=$(cat "$MOCK_DNS_CNT")
cnt=$((cnt + 1))
printf '%s\n' "$cnt" > "$MOCK_DNS_CNT"
mod=$(( (cnt - 1) % 3 ))
case "$mod" in
	0) ms=42 ;;
	1) ms=12 ;;
	2) ms=2 ;;
esac
printf ';; Query time: %s msec\n' "$ms"
exit 0
EOF
chmod +x "$MOCK_BIN/dig"
ok "BusyBox date without %3N uses /proc/uptime centiseconds with fallback"

# 15. Read-only preflight health check (clean vs wan_6 collision / ubus error / high load).
reset_fixtures
run_ab --mode bench --format json --sample-sec 0 > "$STD_OUT" 2> "$STD_ERR"
assert_not_contains "$(cat "$STD_ERR")" "PREFLIGHT:" "clean state emits no preflight warnings"
python3 - "$STD_OUT" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["preflight_status"] == "ok", d
assert d["preflight_wan6_dup"] == 0, d
assert d["preflight_ubus_err"] == 0, d
assert d["preflight_high_load"] == 0, d
assert d["loadavg_1m"] == 0.18, d
PY

# Inject wan_6 collision, duplicate live ubus interfaces, logread errors + reloads, and high loadavg.
printf 'network.wan6.proto=dhcpv6\n' >> "$MOCK_UCI_DB"
printf '2.05 1.90 1.75 2/85 900\n' > "$MOCK_PROC/loadavg"
cat > "$MOCK_BIN/ubus" <<'EOF'
#!/bin/sh
if [ "${1:-}" = "list" ]; then
	printf 'network.interface.wan\nnetwork.interface.wan6\nnetwork.interface.wan_6\n'
	exit 0
fi
exit 1
EOF
MOCK_LOGREAD_FILE="$TMP_ROOT/logread.txt"
cat > "$MOCK_LOGREAD_FILE" <<'EOF'
Sat Dec 26 00:01:00 2026 daemon.notice netifd: Interface 'wan_6' has ubus error
Sat Dec 26 00:01:01 2026 daemon.notice procd: reloading https-dns-proxy
Sat Dec 26 00:01:02 2026 daemon.notice procd: reloading https-dns-proxy
Sat Dec 26 00:01:03 2026 daemon.notice procd: reloading https-dns-proxy
Sat Dec 26 00:01:04 2026 daemon.notice procd: reloading https-dns-proxy
Sat Dec 26 00:01:05 2026 daemon.notice procd: reloading https-dns-proxy
EOF
cat > "$MOCK_BIN/logread" <<'EOF'
#!/bin/sh
cat "$MOCK_LOGREAD_FILE"
EOF
chmod +x "$MOCK_BIN/ubus" "$MOCK_BIN/logread"
export MOCK_LOGREAD_FILE
run_ab --mode bench --format json --sample-sec 0 > "$STD_OUT" 2> "$STD_ERR"
ERR_NOW=$(cat "$STD_ERR")
assert_contains "$ERR_NOW" "PREFLIGHT: wan_6 collision" "preflight flags wan_6 config collision"
assert_contains "$ERR_NOW" "duplicate live ubus interfaces" "preflight flags live ubus dup"
assert_contains "$ERR_NOW" "wan_6/ubus error" "preflight flags ubus error logs"
assert_contains "$ERR_NOW" "https-dns-proxy reload" "preflight flags reload churn"
assert_contains "$ERR_NOW" "high load average 2.05" "preflight flags high loadavg"
python3 - "$STD_OUT" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["preflight_status"] == "warn", d
assert d["preflight_wan6_dup"] == 1, d
assert d["preflight_ubus_err"] == 1, d
assert d["preflight_high_load"] == 1, d
assert d["loadavg_1m"] == 2.05, d
PY
[ "$(grep '^network\.wan\.ipv6=' "$MOCK_UCI_DB")" = "network.wan.ipv6=auto" ] || fail "preflight mutated network.wan.ipv6"
[ ! -s "$MOCK_LOG" ] || fail "preflight performed mutation during bench"

assert_rc 0 "apply dry-run emits preflight warnings" run_ab --mode apply --profile lowlat --dry-run
assert_contains "$LAST_OUT" "PREFLIGHT: wan_6 collision" "apply dry-run preflight warning"
[ "$(grep '^network\.wan\.ipv6=' "$MOCK_UCI_DB")" = "network.wan.ipv6=auto" ] || fail "preflight dry-run mutated network.wan.ipv6"
ok "read-only preflight wan_6 collision, ubus error, and loadavg check"

# 16. Read-only --profile-snap (populated + bench combined + missing files -> n/a).
reset_fixtures
mkdir -p "$MOCK_SYS/class/net/eth0/queues/rx-0" \
	"$MOCK_SYS/class/net/eth0/queues/rx-1" \
	"$MOCK_PROC/irq/24" "$MOCK_PROC/irq/31" "$MOCK_PROC/irq/32" \
	"$MOCK_SYS/kernel/debug/ieee80211/phy0/rtl8192fe" \
	"$MOCK_SYS/kernel/debug/ieee80211/phy1/rtl8812fe"
printf '3\n' > "$MOCK_SYS/class/net/eth0/queues/rx-0/rps_cpus"
printf 'c\n' > "$MOCK_SYS/class/net/eth0/queues/rx-1/rps_cpus"
printf '5\n' > "$MOCK_SYS/class/net/pppoe-wan/queues/rx-0/rps_cpus"
printf 'net.ipv4.tcp_congestion_control=cubic\n' >> "$MOCK_SYSCTL_DB"
printf 'CONFIG_HZ=100\n' | gzip > "$MOCK_PROC/config.gz"
cat > "$MOCK_PROC/interrupts" <<'EOF'
           CPU0       CPU1
  8:       1000        500   MIPS  timer
 24:       2000        300   GIC   eth0
 31:        400         50   GIC   rtl8192fe
 32:        250        100   GIC   rtl8812fe
EOF
printf '3\n' > "$MOCK_PROC/irq/24/smp_affinity"
printf '1\n' > "$MOCK_PROC/irq/31/smp_affinity"
printf '2\n' > "$MOCK_PROC/irq/32/smp_affinity"
cat > "$MOCK_SYS/kernel/debug/ieee80211/phy0/rtl8192fe/stats" <<'EOF'
irq: 400 rx_ok: 1200 rx_rdu: 8 rx_drop: 0
tx_dma_reclaimed: 50 tx_dma_noack_requested: 2 tx_bd_err: 0 tx_stall: 0 cam_err: 0 bcn_ok: 99 bcn_err: 3 tag_err: 0 rx_err: 0 c2h_rx: 0 drain_tmo: 0
EOF
cat > "$MOCK_SYS/kernel/debug/ieee80211/phy1/rtl8812fe/stats" <<'EOF'
rx_rdu: 4
tx_q_stop: 2
bcn_err: 1
EOF

assert_rc 0 "profile-snap tsv" env PATH="$MOCK_BIN:$HZ_BIN:$MIN_BIN" \
	MOCK_LOG="$MOCK_LOG" MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" PERF_AB_SYS_ROOT="$MOCK_SYS" PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" --profile-snap
assert_contains "$LAST_OUT" "rps_cpus_eth0	rx-0:3,rx-1:c" "snap eth0 rps_cpus"
assert_contains "$LAST_OUT" "rps_cpus_pppoe-wan	rx-0:5" "snap pppoe-wan rps_cpus"
assert_contains "$LAST_OUT" "netdev_budget	300" "snap netdev_budget"
assert_contains "$LAST_OUT" "netdev_budget_usecs	2000" "snap netdev_budget_usecs"
assert_contains "$LAST_OUT" "tcp_congestion_control	cubic" "snap tcp_congestion_control"
assert_contains "$LAST_OUT" "irq_affinity_eth0	24:3" "snap irq eth0"
assert_contains "$LAST_OUT" "irq_affinity_rtl8192fe	31:1" "snap irq rtl8192fe"
assert_contains "$LAST_OUT" "irq_affinity_rtl8812fe	32:2" "snap irq rtl8812fe"
assert_contains "$LAST_OUT" "tc_qdisc_egress	cake(pk=2500us,av=500us,sp=40us,drops=3,marks=5,ack_drop=5,mem=131072B)" "snap tc egress"
assert_contains "$LAST_OUT" "wifi_rtl8192fe_rx_rdu	8" "snap 8192fe rx_rdu"
assert_contains "$LAST_OUT" "wifi_rtl8192fe_bcn_err	3" "snap 8192fe bcn_err"
assert_contains "$LAST_OUT" "wifi_rtl8192fe_tx_q_stop	n/a" "snap 8192fe missing tx_q_stop -> n/a"
assert_contains "$LAST_OUT" "wifi_rtl8812fe_rx_rdu	4" "snap 8812fe rx_rdu"
assert_contains "$LAST_OUT" "wifi_rtl8812fe_bcn_err	1" "snap 8812fe bcn_err"
assert_contains "$LAST_OUT" "wifi_rtl8812fe_tx_q_stop	2" "snap 8812fe tx_q_stop"

env PATH="$MOCK_BIN:$HZ_BIN:$MIN_BIN" \
	MOCK_LOG="$MOCK_LOG" MOCK_SYSCTL_DB="$MOCK_SYSCTL_DB" MOCK_UCI_DB="$MOCK_UCI_DB" \
	MOCK_TC_DB="$MOCK_TC_DB" MOCK_DNS_CNT="$MOCK_DNS_CNT" \
	PERF_AB_STATE_FILE="$STATE_FILE" PERF_AB_SYSCTL_CONF="$SYSCTL_CONF" \
	PERF_AB_PROC_ROOT="$MOCK_PROC" PERF_AB_SYS_ROOT="$MOCK_SYS" PERF_AB_DNSMASQ_INIT="$DNSMASQ_INIT" \
	"$SCRIPT" --mode bench --profile-snap --format json --sample-sec 0 > "$STD_OUT" 2> "$STD_ERR"
python3 - "$STD_OUT" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["kernel_hz"] == 100, d
assert d["netdev_budget_usecs_min"] == 20000, d
assert d["tcp_congestion_control"] == "cubic", d
assert d["wifi_rtl8192fe_rx_rdu"] == 8, d
assert d["wifi_rtl8812fe_tx_q_stop"] == 2, d
assert d["wifi_rtl8192fe_tx_q_stop"] == "n/a", d
assert d["dns_tool"] == "dig", d
PY
assert_rc 1 "profile-snap rejected with --mode apply" run_ab --mode apply --profile lowlat --dry-run --profile-snap
[ ! -e "$STATE_FILE" ] || fail "profile-snap created state file"
[ ! -s "$MOCK_LOG" ] || fail "profile-snap performed mutations"

# Missing files path -> all fields emit n/a cleanly.
env PATH="$MIN_BIN" \
	PERF_AB_PROC_ROOT="$TMP_ROOT/no-proc" \
	PERF_AB_SYS_ROOT="$TMP_ROOT/no-sys" \
	"$SCRIPT" --profile-snap --format json > "$STD_OUT" 2> "$STD_ERR"
python3 - "$STD_OUT" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
for k in (
    "rps_cpus_eth0", "rps_cpus_pppoe-wan", "kernel_hz", "netdev_budget",
    "netdev_budget_usecs", "netdev_budget_usecs_min", "tcp_congestion_control",
    "irq_affinity_eth0", "irq_affinity_rtl8192fe", "irq_affinity_rtl8812fe",
    "tc_qdisc_egress", "tc_qdisc_ingress",
    "wifi_rtl8192fe_rx_rdu", "wifi_rtl8192fe_bcn_err", "wifi_rtl8192fe_tx_q_stop",
    "wifi_rtl8812fe_rx_rdu", "wifi_rtl8812fe_bcn_err", "wifi_rtl8812fe_tx_q_stop",
):
    assert d[k] == "n/a", (k, d[k])
PY
ok "--profile-snap normal, combined bench JSON, and missing-files n/a"

printf 'ALL %d TESTS PASSED\n' "$PASS"
