#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Read-only ONT sampler. Keep both snapshots in one awk process.
set -eu
export LC_ALL=C
proc=/proc
sys=/sys
dbg=/sys/kernel/debug
interval=5
explicit_interval=0
samples=1
format=tsv
dry=0

usage() {
	printf '%s\n' 'Usage: profile_ont.sh [--proc-root DIR] [--sys-root DIR] [--dbg-root DIR]' \
		'       [--interval SEC] [--samples N] [--format tsv|json] [--dry-run]' \
		'Defaults: 5 seconds, 1 sample, TSV. N=0 streams with an explicit interval.'
}

fail() {
	printf 'profile_ont: %s\n' "$1" >&2
	exit 2
}

number() {
	case "$1" in
		0) return 0 ;;
		''|0*|*[!0-9]*) fail 'expected an unsigned decimal integer' ;;
	esac
	[ "${#1}" -le 9 ] || fail 'integer too large'
}

option() {
	case "$1" in
		--proc-root) proc=$2 ;;
		--sys-root) sys=$2 ;;
		--dbg-root) dbg=$2 ;;
		--interval) number "$2"; interval=$2; explicit_interval=1 ;;
		--samples) number "$2"; samples=$2 ;;
		--format) format=$2 ;;
		*) fail 'unknown option' ;;
	esac
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		--help|-h) usage; exit 0 ;;
		--dry-run) dry=1; shift ;;
		*)
			case "${2:-}" in ''|--*) fail 'missing option value' ;; esac
			option "$1" "$2"
			shift 2 ;;
	esac
done
case "$format" in tsv|json) ;; *) fail 'expected tsv or json' ;; esac
[ "$interval" -gt 0 ] || fail 'interval must be positive'
[ "$samples" -gt 0 ] || [ "$explicit_interval" = 1 ] || fail 'streaming requires --interval'
if [ "$dry" = 1 ]; then
	printf 'dry-run: interval=%s samples=%s format=%s (no reads or sleep)\n' "$interval" "$samples" "$format"
	exit 0
fi

with_tc=0
if command -v tc >/dev/null 2>&1; then with_tc=1; fi
set -- "$proc"
for file in "$dbg"/ieee80211/phy*/rtl8192fe/stats "$dbg"/ieee80211/phy*/rtl8812fe/stats \
	"$dbg"/rtl8192fe/stats "$dbg"/rtl8812fe/stats "$sys"/class/hwmon/hwmon*/temp1_input \
	"$sys"/class/hwmon/hwmon*/power[12]_input; do
	if [ -f "$file" ] && [ -r "$file" ]; then set -- "$@" "$file"; fi
done

# shellcheck disable=SC2016
exec awk -v interval="$interval" -v samples="$samples" -v fmt="$format" -v tc="$with_tc" '
function record(key, value, gauge) {
	if (value !~ /^[0-9]+$/ && !(gauge && value ~ /^-[1-9][0-9]*$/)) return
	sub(/^0+/, "", value)
	if (value == "") value = "0"
	if (length(value) > 20 || (length(value) == 20 && ("x" value) > "x18446744073709551615")) return
	if (!(key in current)) order[++count] = key
	current[key] = value
	signed_value[key] = gauge
}

# Subtract in decimal chunks before conversion to double, even above 2^53.
function delta(a, b, gauge,    high,low,d) {
	if (gauge) return b - a
	a = sprintf("%20s", a)
	b = sprintf("%20s", b)
	high = substr(b,1,11) - substr(a,1,11)
	low = substr(b,12) - substr(a,12)
	d = high * 1e9 + low
	if (d >= 0) return d
	if (a + 0 <= 4294967295) return d + 4294967296
	return (high + 18446744073) * 1e9 + (low + 709551616)
}

function uptime(    path,parts,t) {
	path = proc "/uptime"
	t = -1
	if ((getline < path) > 0 && $1 ~ /^[0-9]+([.][0-9]+)?$/) {
		split($1, parts, /[.]/)
		t = parts[1] * 100 + substr(parts[2] "00",1,2)
	}
	close(path)
	return t
}

function cpu() {
	if ($1 !~ /^cpu[0-9]*$/) return
	record($1 ".user", $2)
	record($1 ".sys", $4)
	record($1 ".idle", $5)
	record($1 ".iowait", $6)
	record($1 ".softirq", $8)
}

function irq_name(line) {
	line = tolower(line)
	if (line ~ /eth0/) return "eth0"
	if (line ~ /8192fe/) return "rtl8192fe"
	if (line ~ /8812fe/) return "rtl8812fe"
	if (line ~ /pon/) return "pon"
	if (line ~ /timer/) return "timer"
	return ""
}

function interrupts(soft,    i,name,prefix) {
	if ($1 ~ /^CPU[0-9]+$/) {
		columns = NF
		for (i=1; i<=NF; i++) label[i] = tolower($i)
		return
	}
	if (soft) {
		name = $1
		sub(/:$/, "", name)
		if (name !~ /^(NET_RX|NET_TX|TIMER|HI|SCHED|RCU)$/) return
		prefix = "softirq." name
	} else {
		name = irq_name($0)
		if (name == "" || $1 !~ /^[0-9]+:$/) return
		prefix = "irq." name "." substr($1,1,length($1)-1)
	}
	for (i=1; i<=columns; i++)
		if (label[i] ~ /^cpu[0-9]+$/) record(prefix "." label[i], $(i+1))
}

function hex(s,    i,v) {
	if (s !~ /^[0-9a-fA-F]+$/ || length(s)>8) return ""
	v = 0
	for (i=1; i<=length(s); i++)
		v = v * 16 + index("0123456789abcdef",tolower(substr(s,i,1))) - 1
	return sprintf("%.0f", v)
}

function softnet(    prefix,id) {
	id = row++
	if (NF >= 13 && hex($13) != "") id = hex($13)
	prefix = "softnet.cpu" id "."
	record(prefix "processed",hex($1))
	record(prefix "dropped",hex($2))
	record(prefix "time_squeeze",hex($3))
}

function memory(file) {
	if (file == "meminfo" && $1 ~ /^(MemAvailable|Slab|SUnreclaim|Cached):$/)
		record("meminfo." substr($1,1,length($1)-1), $2, 1)
	if (file == "vmstat" && $1 ~ /^(pgfault|pgmajfault|pgalloc_[a-z0-9_]+)$/)
		record("vmstat." $1, $2)
}

function read_proc(file,    path) {
	path = proc "/" file
	columns = row = 0
	while ((getline < path) > 0) {
		if (file == "stat") cpu()
		else if (file == "interrupts") interrupts(0)
		else if (file == "softirqs") interrupts(1)
		else if (file == "net/softnet_stat") softnet()
		else memory(file)
	}
	close(path)
}

function wifi(prefix,    i,n,pair,key,val,thermal) {
	thermal = sub(/^therm:[ \t]*/, "")
	gsub(/:[ \t]*/, "=")
	for (i=1; i<=NF; i++) {
		n = split($i,pair,"=")
		if (n != 2) continue
		key = pair[1]
		val = pair[2]
		if (key ~ /^(rx_ok|rx_rdu|tx_ok|tx_q_stop|napi_polls|bcn_ok|bcn_err|bcn_desc_busy|c2h_rx_cnt|h2c_tx_ok|h2c_tx_err|tx_data_seeded_cnt|tx_data_hw_ra_cnt|c2h_txrpt_cnt)$/)
			record(prefix key,val)
		else if (thermal && key ~ /^(raw|avg|base|delta|valid)$/)
			record(prefix "therm." key,val,1)
	}
}

function optional(path,    part,n,dev,field) {
	n = split(path,part,"/")
	dev = part[n-1]
	field = part[n]
	if (dev ~ /^hwmon[0-9]+$/) {
		if ((getline < path) > 0) record(dev "." field,$1,1)
	} else if (dev ~ /^rtl(8192|8812)fe$/) {
		while ((getline < path) > 0) wifi("wifi." dev ".")
	}
	close(path)
}

function qdisc(    cmd,prefix,dev,handle) {
	cmd = "tc -s qdisc show 2>/dev/null"
	prefix = ""
	while ((cmd | getline) > 0) {
		if ($1 == "qdisc") {
			dev = $5
			handle = $3
			sub(/:$/, "", handle)
			prefix = ""
			if (dev ~ /^(pppoe-wan|ifb4pppoe-wan|eth[0-9]+|pon[0-9]+|wlan[0-9]+|br-lan)$/ && handle ~ /^[0-9a-fA-F]+$/)
				prefix = "tc." dev "." handle "."
		} else if (prefix != "" && $1 == "Sent") {
			record(prefix "bytes",$2)
			record(prefix "packets",$4)
			sub(/,$/,"",$7)
			record(prefix "dropped",$7)
			sub(/,$/,"",$9)
			record(prefix "overlimits",$9)
		}
	}
	close(cmd)
}

function snapshot(    i,stamp) {
	for (i in previous) delete previous[i]
	for (i in current) {
		previous[i] = current[i]
		delete current[i]
	}
	count = 0
	stamp = uptime()
	read_proc("stat")
	read_proc("softirqs")
	read_proc("interrupts")
	read_proc("net/softnet_stat")
	read_proc("meminfo")
	read_proc("vmstat")
	for (i=2; i<ARGC; i++) optional(ARGV[i])
	if (tc) qdisc()
	return stamp
}

# Some BusyBox builds stub system() out and return success without sleeping.
function pause_sampling(    cmd,ok) {
	cmd = "sleep " interval " && echo ok"
	cmd | getline ok
	close(cmd)
	return ok == "ok"
}

function output(    i,key,rate,sep) {
	sep = ""
	if (fmt == "json")
		printf "%s{\"sample\":%.0f,\"elapsed_cs\":%.0f,\"clock\":\"%s\",\"metrics\":{", (samples>1 && sample>1 ? "," : ""),sample,elapsed,clock
	for (i=1; i<=count; i++) {
		key = order[i]
		if (!(key in previous)) continue
		rate = delta(previous[key],current[key],signed_value[key]) * 100 / elapsed
		if (fmt == "json")
			printf "%s\"%s\":{\"value\":%s,\"per_sec\":%.6f}",sep,key,current[key],rate
		else
			printf "%.0f\t%.0f\t%s\t%s\t%s\t%.6f\n",sample,elapsed,clock,key,current[key],rate
		sep = ","
	}
	if (fmt == "json") print "}}"
	else if (!sep) printf "%.0f\t%.0f\t%s\tn/a\tn/a\tn/a\n",sample,elapsed,clock
	fflush()
}

BEGIN {
	proc = ARGV[1]
	if (fmt == "tsv") print "sample\telapsed_cs\tclock\tmetric\tvalue\tper_sec"
	else if (samples>1) print "["
	start = snapshot()
	for (sample=1; !samples || sample<=samples; sample++) {
		if (!pause_sampling()) exit 1
		stop = snapshot()
		elapsed = stop - start
		clock = "uptime"
		if (start < 0 || elapsed <= 0) {
			elapsed = interval * 100
			clock = "interval"
		}
		output()
		start = stop
	}
	if (fmt == "json" && samples>1) print "]"
	exit
}' "$@"
