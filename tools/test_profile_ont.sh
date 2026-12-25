#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Host tests. The fake sleep switches fixture trees between reads.
set -eu
profile=$(dirname "$0")/profile_ont.sh
work=$(mktemp -d)
export work
trap 'rm -rf "$work"' EXIT
trap 'exit 1' INT TERM HUP

fail() {
	printf 'FAIL: %s\n' "$*" >&2
	exit 1
}

mkdir "$work/bin" "$work/empty"
cat > "$work/bin/sleep" <<'EOF'
#!/bin/sh
set -eu
[ "$1" = 5 ] || exit 1
[ ! -f "$work/fail" ] || exit 1
if [ -f "$work/stream" ] && [ -f "$work/current/second" ]; then exit 1; fi
rm "$work/current"
ln -s "$work/after" "$work/current"
EOF
cat > "$work/bin/tc" <<'EOF'
#!/bin/sh
[ "$*" = "-s qdisc show" ] || exit 1
cat "$work/current/tc"
EOF
cat > "$work/bin/date" <<'EOF'
#!/bin/sh
touch "$work/bad-clock"
exit 1
EOF
chmod +x "$work"/bin/*
export PATH="$work/bin:$PATH"

fixture() {
	tree=$work/$1
	n=$2
	proc=$tree/proc
	wifi=$tree/dbg/ieee80211
	hw=$tree/sys/class/hwmon
	mkdir -p "$proc/net" "$wifi/phy1/rtl8192fe" "$wifi/phy0/rtl8812fe" "$hw/hwmon0" "$hw/hwmon1"
	printf '%s 0.00\n' "$3" > "$proc/uptime"
	cat > "$proc/stat" <<EOF
cpu $n 2 5 150 8 7 15 0
cpu0 40 2 $n 90 3 7 1 0
cpu1 10 0 4 60 5 0 $n 0
intr 500
EOF
	cat > "$proc/softirqs" <<EOF
 CPU0 CPU1
 HI: 1 2
 TIMER: $n 5
 NET_RX: 3 $n
 NET_TX: 5 6
 SCHED: 7 8
 RCU: 9 10
 BLOCK: 10 11
EOF
	cat > "$proc/interrupts" <<EOF
 CPU0 CPU1
 24: 0 $n MIPS GIC 12 Level eth0
 30: 1 0 PCI rtl8192fe
 31: 3 1 PCI 8812fe
 32: $n 1 rtl9607c-pon
 33: 4 1 timer
 35: 0 0 PRIVATE_MARKER
EOF
	printf '%s 0000000a 000000FF\n10 0 0 0 0 0 0 0 0 0 0 0 03\n' "$4" > "$proc/net/softnet_stat"
	cat > "$proc/meminfo" <<EOF
MemAvailable: $((1000 - n)) kB
Slab: $n kB
SUnreclaim: 30 kB
Cached: 50 kB
EOF
	cat > "$proc/vmstat" <<EOF
pgfault $5
pgmajfault $6
pgalloc_normal $n
pgalloc_bad Inf
pgalloc_over 18446744073709551616
pgalloc_neg -1
pgalloc_weird" 8
EOF
	cat > "$wifi/phy1/rtl8192fe/stats" <<EOF
mac0: PRIVATE_MARKER
irq: 1 rx_ok: $n rx_rdu: 3 rx_drop: 4
bcn_ok: 10 bcn_err: 0 bcn_desc_busy: $n c2h_rx_cnt: 0
therm: units=raw_meter valid=1 raw=38 avg=38 base=35 delta=-2 age_ms=234
EOF
	cat > "$wifi/phy0/rtl8812fe/stats" <<EOF
rx_ok: $n
rx_rdu: $n
tx_ok: $n
tx_q_stop: 4
napi_polls: $n
h2c_tx_ok: 1
tx_ok: PRIVATE_MARKER
EOF
	printf '60700\n' > "$hw/hwmon0/temp1_input"
	printf '34500\n' > "$hw/hwmon1/temp1_input"
	printf '1741\n' > "$hw/hwmon1/power1_input"
	printf '%s\n' "$n" > "$hw/hwmon1/power2_input"
	cat > "$tree/tc" <<EOF
qdisc cake 801a: dev pppoe-wan root bandwidth 90Mbit
 Sent $n bytes 2 pkt (dropped $n, overlimits 1 requeues 0)
qdisc cake 1: dev PRIVATE_MARKER root
 Sent 45 bytes 6 pkt (dropped 0, overlimits 0 requeues 0)
EOF
}

fixture before 10 42949672.98 fffffffd 4294967294 18446744073709551614
fixture after 15 42949674.23 00000002 1 3
touch "$work/after/second"
mkdir -p "$work/minimal/proc"
printf 'cpu 10 0 2 7 0 0 0\n' > "$work/minimal/proc/stat"
root="$work/current"

run_profile() {
	"$runner" "$profile" --proc-root "$root/proc" --sys-root "$root/sys" --dbg-root "$root/dbg" "$@"
}

expect_error() {
	if sh "$profile" "$@" --dry-run > /dev/null 2>&1; then fail "accepted $*"; fi
}

for bad in 0 -1 00 01 1.5 1e2 2147483648 '1;echo' ''; do
	expect_error --interval "$bad"
	expect_error --samples "$bad"
done
expect_error --format csv
expect_error --wat 1
expect_error --proc-root
if sh "$profile" --interval 2>/dev/null; then fail 'missing interval'; fi
sh "$profile" --interval 5 --samples 0 --dry-run | grep -q 'samples=0' || fail 'stream dry run'
[ ! -e "$root" ] || fail 'dry run used sleep'

reset_tree() {
	rm -f "$root"
	ln -s "$work/$1" "$root"
}

manifest() {
	find "$work/before" "$work/after" "$work/empty" "$work/minimal" -type f -exec cksum {} \; | sort
}

check_output() {
	python3 - "$work" <<'PY'
import csv, json, pathlib, sys
base = pathlib.Path(sys.argv[1])
with (base / "out.tsv").open() as f:
    rows = csv.DictReader(f, delimiter="\t")
    assert rows.fieldnames == "sample elapsed_cs clock metric value per_sec".split(), rows.fieldnames
    tsv = {}
    for row in rows:
        assert len(row) == 6 and row["sample"] == "1", row
        assert row["elapsed_cs"] == "125" and row["clock"] == "uptime", row
        key = row["metric"]
        assert key not in tsv, key
        tsv[key] = dict(value=int(row["value"]), per_sec=float(row["per_sec"]))
first, second = json.loads((base / "out.json").read_text())
assert first == dict(sample=1, elapsed_cs=125, clock="uptime", metrics=tsv), first
assert second["sample"] == 2 and second["clock"] == "interval" and second["elapsed_cs"] == 500, second
assert all(v["per_sec"] == 0 for v in second["metrics"].values()), second
for key in """cpu.user cpu0.sys cpu1.softirq softirq.NET_RX.cpu1 softirq.TIMER.cpu0
irq.eth0.24.cpu1 irq.pon.32.cpu0 vmstat.pgalloc_normal meminfo.Slab wifi.rtl8192fe.rx_ok
wifi.rtl8192fe.bcn_desc_busy wifi.rtl8812fe.napi_polls wifi.rtl8812fe.tx_ok
wifi.rtl8812fe.rx_rdu hwmon1.power2_input tc.pppoe-wan.801a.bytes tc.pppoe-wan.801a.dropped""".split():
    assert tsv.get(key) == dict(value=15, per_sec=4), (key, tsv.get(key))
for key, val, rate in [
    ("vmstat.pgfault", 1, 2.4), ("vmstat.pgmajfault", 3, 4),
    ("softnet.cpu0.processed", 2, 4), ("softnet.cpu0.time_squeeze", 255, 0),
    ("softnet.cpu3.processed", 16, 0), ("meminfo.MemAvailable", 985, -4),
    ("wifi.rtl8192fe.therm.delta", -2, 0), ("hwmon0.temp1_input", 60700, 0),
    ("hwmon1.power1_input", 1741, 0)]:
    assert tsv.get(key) == dict(value=val, per_sec=rate), (key, tsv.get(key))
required = """cpu.idle cpu.iowait softirq.HI.cpu1 softirq.NET_TX.cpu0 softirq.SCHED.cpu1
softirq.RCU.cpu0 irq.rtl8192fe.30.cpu0 irq.rtl8812fe.31.cpu1 irq.timer.33.cpu0
meminfo.Cached meminfo.SUnreclaim softnet.cpu0.dropped wifi.rtl8192fe.bcn_ok
wifi.rtl8192fe.bcn_err wifi.rtl8192fe.c2h_rx_cnt wifi.rtl8812fe.h2c_tx_ok
wifi.rtl8812fe.tx_q_stop wifi.rtl8192fe.therm.raw""".split()
assert set(required) <= tsv.keys(), set(required) - tsv.keys()
assert [k for k in tsv if "pgalloc" in k] == ["vmstat.pgalloc_normal"], tsv
assert "PRIVATE_MARKER" not in str(first) and "BLOCK" not in str(first), first
assert json.loads((base / "empty.json").read_text()) == dict(
    sample=1, elapsed_cs=500, clock="interval", metrics={})
minimal = json.loads((base / "minimal.json").read_text())
assert minimal["clock"] == "interval" and minimal["elapsed_cs"] == 500, minimal
assert minimal["metrics"]["cpu.user"] == dict(value=15, per_sec=1), minimal
assert all(k.startswith("cpu.") for k in minimal["metrics"]), minimal
PY
}

suite() {
	runner=$1
	reset_tree before
	run_profile > "$work/out.tsv"
	reset_tree before
	run_profile --format json --samples 2 > "$work/out.json"
	reset_tree empty
	run_profile --format json > "$work/empty.json"
	reset_tree minimal
	run_profile --format json > "$work/minimal.json"
	check_output
	reset_tree before
	touch "$work/stream"
	if run_profile --interval 5 --samples 0 --format json > "$work/stream.json"; then
		fail 'stream ignored sleep failure'
	fi
	python3 -c 'import json,sys; assert json.load(sys.stdin)["elapsed_cs"] == 125' < "$work/stream.json"
	rm "$work/stream"
}

manifest > "$work/initial"
suite sh
busybox=$(command -v busybox || true)
if [ -z "$busybox" ] && [ -x /usr/lib/initcpio/busybox ]; then busybox=/usr/lib/initcpio/busybox; fi
if [ -n "$busybox" ]; then
	ln -s "$busybox" "$work/bin/awk"
	ln -s "$busybox" "$work/bin/ash"
	suite "$work/bin/ash"
	printf '%s\n' 'PASS: BusyBox ash and awk'
fi
reset_tree before
touch "$work/fail"
if run_profile > /dev/null; then fail 'ignored sleep failure'; fi
[ ! -f "$work/bad-clock" ] || fail 'called date'
manifest > "$work/final"
cmp "$work/initial" "$work/final" || fail 'modified fixtures'
if grep -Eq '(/tmp/|/etc/|/dev/mtd|mktemp|sysctl|uci |tee |>>|> *"/)' "$profile"; then
	fail 'potential persistent write'
fi
printf '%s\n' 'PASS: arguments, snapshots, schema, timing, wrap, privacy and read-only checks'
