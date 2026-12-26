#!/bin/sh
# Offline regression model. Only fixture files are read, never router devices.
set -eu
export LC_ALL=C
tmp=$(mktemp -d "${TMPDIR:-/tmp}/pbo-test.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/debugfs"

# Sanitized excerpts of uci show and ip -o link show. Use the VLANs, not pon0.
mock_network() {
	cat > "$tmp/uci" <<END
hg323dac.pon.epon_mac='02:xx:xx:xx:xx:ea'
network.wan.device='pon0.101'
network.voip.device='pon0.102'
network.wan_vlan.macaddr='02:xx:xx:xx:xx:eb'
network.voip_vlan.macaddr='$1'
END
	cat > "$tmp/ip" <<END
1: pon0: <UP> link/ether 02:xx:xx:xx:xx:eb
2: pon0.101@pon0: <UP> link/ether 02:xx:xx:xx:xx:eb
3: pon0.102@pon0: <UP> link/ether $2
END
}

# One paired oam_dump, epon_status and oamd -s snapshot per observation.
sample() {
	printf 'pbo: us_pool=0x%08x(sram=%s,dram=0,vld=0) ds_pool=0x00000000\n' "$4" "$4" > "$tmp/debugfs/oam_dump"
	printf 'pbo_cnt: us_rx_good=1 us_rx_err=%s us_rx_drop=0 us_tx_sid=%s ds_rx_err=0\n' "$3" "$1" >> "$tmp/debugfs/oam_dump"
	printf 'oam_up %s loopback 0 data_hold 0\ncnt_032ea8 reg_ack=1 rpt0=%s gate0=7 reg_req=1\n' \
		"$5" "$2" > "$tmp/debugfs/epon_status"
	printf 'state %s\nregister_tries %s\n' "$6" "$7" > "$tmp/oamd"
	cat "$tmp/debugfs/oam_dump" "$tmp/debugfs/epon_status" "$tmp/oamd" >> "$tmp/series"
	echo END >> "$tmp/series"
}

detect() {
	awk '
	function field(name,    i, pair) {
		for (i = 2; i <= NF; i++) {
			split($i, pair, "=")
			if (pair[1] == name) return pair[2]
		}
		return ""
	}
	function uint32(v) { return v ~ /^[0-9]+$/ && v + 0 < 4294967296 }
	# POSIX awk double arithmetic avoids signed 32-bit shell overflow.
	function delta(a,b) { return (a - b + 4294967296) % 4294967296 }
	function valid() {
		return uint32(tx) && uint32(rpt) && uint32(err) && uint32(tries) &&
		       uint32(pool) && pool + 0 < 8192 && up ~ /^[01]$/ && state != ""
	}
	function increasing(d) { return d > 0 && d < 2147483648 }
	function wedge(dt, dr, de) {
		return !dt && !dr && increasing(de) && pool > last_pool
	}
	function reg_loop(attempts) {
		return !up && !last_up && state == "registering" && increasing(attempts)
	}
	function observe(    dt, dr, de, attempts) {
		dt = delta(tx, last_tx)
		dr = delta(rpt, last_rpt)
		de = delta(err, last_err)
		attempts = delta(tries, last_tries)
		total_tx += dt
		# SRAM is a gauge. Reject implausible counter jumps after a reset.
		stalls = wedge(dt, dr, de) ? stalls + 1 : 0
		retries = reg_loop(attempts) ? retries + 1 : 0
		healthy = (up && state == "up" && increasing(dt) && increasing(dr) && !de && pool <= last_pool)
	}
	function mac_status(    wan, voice) {
		wan = link[uci["network.wan.device"]]
		voice = link[uci["network.voip.device"]]
		if (!wan || !voice || !epon) return "MISSING"
		if (wan == voice || wan == epon || voice == epon) return "DUPLICATE"
		if (wan != uci["network.wan_vlan.macaddr"] || voice != uci["network.voip_vlan.macaddr"])
			return "UNPINNED"
		return "OK"
	}
	/^(network|hg323dac)\./ {
		gsub(/\047/, "")
		split($0, entry, "=")
		uci[entry[1]] = tolower(entry[2])
		next
	}
	/^[0-9]+: / {
		sub(/[@:].*/, "", $2)
		for (i = 3; i < NF; i++) if ($i == "link/ether") link[$2] = tolower($(i+1))
		next
	}
	/^pbo: us_pool=.*\(sram=/ { split($2, parts, /[=,]/); pool = parts[3] }
	/^pbo_cnt:/ { tx = field("us_tx_sid"); err = field("us_rx_err") }
	/^cnt_032ea8 / { rpt = field("rpt0") }
	/^oam_up / { up = $2 }
	/^state / { state = $2 }
	/^register_tries / { tries = $2 }
	/^END$/ {
		if (!valid()) invalid = 1
		if (++samples > 1) observe()
		last_tx = tx; last_rpt = rpt; last_err = err; last_pool = pool + 0
		last_tries = tries; last_up = up
		tx = rpt = err = pool = tries = up = state = ""
	}
	END {
		epon = uci["hg323dac.pon.epon_mac"]
		result = healthy ? "HEALTHY" : "INCONCLUSIVE"
		if (stalls >= 2) result = "PBO_US"
		if (retries >= 2) result = stalls >= 2 ? "PBO_US+REG_LOOP" : "REG_LOOP"
		if (invalid || samples < 2) result = "INVALID"
		print result, mac_status(), total_tx + 0
	}' "$tmp/uci" "$tmp/ip" "$tmp/series"
}

expect() {
	actual=$(detect)
	if [ "$actual" != "$2" ]; then
		printf 'FAIL %s expected [%s] got [%s]\n' "$1" "$2" "$actual" >&2
		cat "$tmp/uci" "$tmp/ip" "$tmp/series" >&2
		exit 1
	fi
	echo "PASS $1"
}

voice=02:xx:xx:xx:xx:ec
mock_network "$voice" "$voice"
sample 10 40 0 4 1 up 1
sample 14 43 0 4 1 up 1
expect 'healthy PBO, OAM and three distinct MACs' 'HEALTHY OK 4'
mock_network "$voice" 02:xx:xx:xx:xx:EB
expect 'live VLAN duplicate despite distinct UCI' 'HEALTHY DUPLICATE 4'
mock_network '' 02:xx:xx:xx:xx:eb
expect 'missing voice override inherits WAN' 'HEALTHY DUPLICATE 4'
mock_network '' "$voice"
expect 'temporary live override without persistence' 'HEALTHY UNPINNED 4'
mock_network "$voice" 02:xx:xx:xx:xx:ea
expect 'voice collides with EPON' 'HEALTHY DUPLICATE 4'
mock_network "$voice" ''
expect 'missing live voice link address' 'HEALTHY MISSING 4'
mock_network "$voice" "$voice"

: > "$tmp/series"
sample 10 40 0 4 1 up 1
sample 10 40 0 4 1 up 1
expect 'idle counters alone' 'INCONCLUSIVE OK 0'
sample 10 40 2 8 1 up 1
expect 'one transient interval' 'INCONCLUSIVE OK 0'
sample 10 40 5 13 1 up 1
expect 'stalled TX and REPORT, errors and SRAM rising' 'PBO_US OK 0'

: > "$tmp/series"
sample 10 40 0 4 1 up 1
sample 10 40 1 4 1 up 1
sample 10 40 2 4 1 up 1
expect 'rising errors without SRAM growth' 'INCONCLUSIVE OK 0'
sample 10 41 3 5 1 up 1
sample 10 42 4 6 1 up 1
expect 'REPORT progress despite stalled TX' 'INCONCLUSIVE OK 0'

: > "$tmp/series"
sample 10 40 0 4 0 registering 1
sample 11 41 0 4 0 registering 2
expect 'single registration retry' 'INCONCLUSIVE OK 1'
sample 12 42 0 4 0 registering 3
expect 'repeated registration without PBO stall' 'REG_LOOP OK 2'

: > "$tmp/series"
sample 10 40 4294967290 4 0 registering 4294967290
sample 10 40 4294967295 8 0 registering 4294967295
sample 10 40 2 13 0 registering 1
expect 'wedge plus registration loop across error and retry wrap' 'PBO_US+REG_LOOP OK 0'

# Start a fresh window after simulated SDK reinitialization.
: > "$tmp/series"
sample 0 0 0 4 1 up 1
sample 3 5 0 4 1 up 1
expect 'post-recovery progress and stable pool' 'HEALTHY OK 3'

: > "$tmp/series"
for value in 4294967290 4294967291 4294967292 4294967293 4294967294 4294967295 \
	0 1 2 3 4 5 6 7 8 9 10 11 12 13 14; do
	sample "$value" "$value" 0 4 1 up 1
done
expect 'UINT32_MAX - 5 through 20 increments' 'HEALTHY OK 20'
sample 15 15 '' 4 1 up 1
expect 'missing error count cannot imply health' 'INVALID OK 21'
