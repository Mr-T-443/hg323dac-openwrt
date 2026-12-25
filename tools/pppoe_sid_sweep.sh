#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# PPPoE upstream SID binary sweep and PBO/VLAN diagnostic matrix helper.
# Safe by default: refuses to run without --live or --dry-run, never enables
# the laser, and always parks laser=0 on EXIT/INT/TERM.

set -eu

DBG="/sys/kernel/debug/rtl9603d-pon"
IFACE="pon0.202"
PING_TARGET="ff02::1"
PING_COUNT=2
PING_TIMEOUT=1
SETTLE_SEC=0
MIN_SID=9
MAX_SID=127
MODE=""
DO_SWEEP=1
DO_MATRIX=1
DO_SDK_EXTRA=0
DO_TAG2_SWEEP=0
PROBE_CMD=""
PBO_DIAG_CMD=""
TAG2_PARAM="/sys/module/tag_rtl8_4ap/parameters/pon_tx_tag2"
TAG2_VALUES="0x00b2 0x00a2 0x0090 0x0f90 0x0032"
START_OAMD=0
OAMD_BIN="/usr/sbin/oamd"
OAMD_WAIT=2

# Default group 3 mask from rtl9603d_pbo_init: SIDs 9..127 (0..8 live in g0..2).
DEFAULT_MASK3="fffffe00 ffffffff ffffffff ffffffff"

OAMD_PID=""
AER_DIRTY=0
VLAN_DIRTY=0
MASK3_DIRTY=0
TAG2_DIRTY=0
TAG2_ORIG=""
SDK_EXTRA_APPLIED=""
CLEANUP_DONE=0

usage() {
	cat <<'EOF'
Usage: pppoe_sid_sweep.sh (--live | --dry-run) [options]

Required mode (mutually exclusive):
  --live              Run against live debugfs and ping6 on the OpenWrt target
  --dry-run           Run without ping6 unless --probe-cmd is provided

Options:
  --dbg-dir <path>    Debugfs directory (default: /sys/kernel/debug/rtl9603d-pon)
  --iface <name>      Interface for ping6 -I (default: pon0.202)
  --probe-cmd <path>     Executable hook invoked instead of ping6
  --pbo-diag-cmd <path>  Executable hook invoked instead of writing pbo_diag
  --min-sid <0..127>     Lower SID bound for sweep (default: 9)
  --max-sid <0..127>     Upper SID bound for sweep (default: 127)
  --count <n>            ping6 packet count (default: 2)
  --timeout <sec>        ping6 -W timeout in seconds (default: 1)
  --settle <sec>         Optional sleep after each probe (default: 0)
  --start-oamd           Start oamd for the run and stop it on exit
  --oamd-bin <path>      oamd executable path (default: /usr/sbin/oamd)
  --oamd-wait <sec>      Seconds to wait after starting oamd (default: 2)
  --sdk-extra            Append sid64, io0_sdk, probe6 to pbo_diag matrix
  --tag2-sweep           Sweep pon_tx_tag2 across 0x00b2 0x00a2 0x0090 0x0f90 0x0032
  --tag2-param <path>    pon_tx_tag2 sysfs path (default: /sys/module/tag_rtl8_4ap/parameters/pon_tx_tag2)
  --no-sweep             Skip Feature 1 SID binary search
  --no-matrix            Skip Feature 2 pbo_diag matrix
  -h, --help             Show this help
EOF
}

die() {
	printf 'ERROR: %s\n' "$*" >&2
	exit 1
}

is_uint() {
	case "$1" in
		""|*[!0-9]*) return 1 ;;
		*) return 0 ;;
	esac
}

cleanup_pbo_diag() {
	if [ -n "$PBO_DIAG_CMD" ]; then
		"$PBO_DIAG_CMD" "$1" >/dev/null 2>&1 || true
	elif [ -e "$DBG/pbo_diag" ]; then
		printf '%s\n' "$1" > "$DBG/pbo_diag" 2>/dev/null || true
	fi
}

cleanup() {
	rc=$?
	if [ "$CLEANUP_DONE" -ne 0 ]; then
		exit "$rc"
	fi
	CLEANUP_DONE=1
	trap '' INT TERM

	if [ -n "$OAMD_PID" ]; then
		kill "$OAMD_PID" 2>/dev/null || true
		wait "$OAMD_PID" 2>/dev/null || true
		OAMD_PID=""
	fi

	if [ "$TAG2_DIRTY" -ne 0 ] && [ -n "$TAG2_ORIG" ] && [ -e "$TAG2_PARAM" ]; then
		printf '%s\n' "$TAG2_ORIG" > "$TAG2_PARAM" 2>/dev/null || true
		TAG2_DIRTY=0
	fi

	if [ "$AER_DIRTY" -ne 0 ]; then
		cleanup_pbo_diag "aer0"
		AER_DIRTY=0
	fi
	if [ "$VLAN_DIRTY" -ne 0 ]; then
		cleanup_pbo_diag "vlan 1 1"
		VLAN_DIRTY=0
	fi
	if [ "$MASK3_DIRTY" -ne 0 ] && [ -e "$DBG/cnt_mask3" ]; then
		printf '%s\n' "$DEFAULT_MASK3" > "$DBG/cnt_mask3" 2>/dev/null || true
		MASK3_DIRTY=0
	fi

	if [ -n "$SDK_EXTRA_APPLIED" ]; then
		printf 'WARN: --sdk-extra applied (%s); no generic pbo_diag restore op\n' "$SDK_EXTRA_APPLIED" >&2
		SDK_EXTRA_APPLIED=""
	fi

	if [ -e "$DBG/laser" ]; then
		printf '0\n' > "$DBG/laser" 2>/dev/null || true
	fi
	exit "$rc"
}

write_mask3() {
	MASK3_DIRTY=1
	printf '%s\n' "$1" > "$DBG/cnt_mask3" || die "failed to write $DBG/cnt_mask3"
}

write_pbo_diag() {
	if [ -n "$PBO_DIAG_CMD" ]; then
		export DBG
		"$PBO_DIAG_CMD" "$1" || die "failed to write '$1' to $DBG/pbo_diag"
	else
		printf '%s\n' "$1" > "$DBG/pbo_diag" || die "failed to write '$1' to $DBG/pbo_diag"
	fi
}

# Returns 0 on success, 2 when rejected with EINVAL (skip), dies on other errors.
try_write_pbo_diag() {
	tw_cmd=$1
	tw_rc=0
	if [ -n "$PBO_DIAG_CMD" ]; then
		export DBG
		tw_err=$("$PBO_DIAG_CMD" "$tw_cmd" 2>&1 >/dev/null) || tw_rc=$?
	else
		tw_err=$(printf '%s\n' "$tw_cmd" 2>&1 > "$DBG/pbo_diag") || tw_rc=$?
	fi
	if [ "$tw_rc" -eq 0 ]; then
		return 0
	fi
	case "$tw_err" in
		*[Ii]"nvalid argument"*|*EINVAL*)
			return 2
			;;
	esac
	if [ "$tw_rc" -eq 22 ]; then
		return 2
	fi
	die "failed to write '$tw_cmd' to $DBG/pbo_diag: ${tw_err:-exit $tw_rc}"
}

write_tag2() {
	TAG2_DIRTY=1
	printf '%s\n' "$1" > "$TAG2_PARAM" || die "failed to write '$1' to $TAG2_PARAM"
}

# Build "%08x %08x %08x %08x" for SID range [lo..hi] nibble-by-nibble so
# 32-bit signed shell arithmetic on MIPS BusyBox ash never overflows.
range_to_mask3() {
	r_lo=$1
	r_hi=$2
	r_out=""
	for r_w in 0 1 2 3; do
		r_word=""
		for r_n in 7 6 5 4 3 2 1 0; do
			r_val=0
			for r_k in 0 1 2 3; do
				r_sid=$(( r_w * 32 + r_n * 4 + r_k ))
				if [ "$r_sid" -ge "$r_lo" ] && [ "$r_sid" -le "$r_hi" ]; then
					r_val=$(( r_val + (1 << r_k) ))
				fi
			done
			case "$r_val" in
				0|1|2|3|4|5|6|7|8|9) r_hex=$r_val ;;
				10) r_hex=a ;;
				11) r_hex=b ;;
				12) r_hex=c ;;
				13) r_hex=d ;;
				14) r_hex=e ;;
				15) r_hex=f ;;
			esac
			r_word="${r_word}${r_hex}"
		done
		if [ -n "$r_out" ]; then
			r_out="${r_out} ${r_word}"
		else
			r_out="$r_word"
		fi
	done
	printf '%s\n' "$r_out"
}

# Emit: us_rx_err g1_rx g2_rx g3_rx pkt_err txerr5 has_g3
read_counters() {
	awk '
		BEGIN {
			us_rx_err = 0
			g1_rx = 0
			g2_rx = 0
			g3_rx = 0
			pkt_err = "NA"
			txerr5 = "NA"
			has_g3 = 0
		}
		/^pbo_cnt:/ {
			for (i = 2; i <= NF; i++) {
				if (index($i, "us_rx_err=") == 1)
					us_rx_err = substr($i, 11) + 0
			}
		}
		/^pbo_g012:/ {
			for (i = 2; i <= NF; i++) {
				if (index($i, "rx=") == 1) {
					split(substr($i, 4), a, ",")
					g1_rx = a[2] + 0
					g2_rx = a[3] + 0
				}
			}
		}
		/^pbo_g3:/ {
			has_g3 = 1
			for (i = 2; i <= NF; i++) {
				if (index($i, "rx=") == 1)
					g3_rx = substr($i, 4) + 0
			}
		}
		/^pbo_nic:/ {
			for (i = 2; i <= NF; i++) {
				if (index($i, "err=") == 1)
					pkt_err = substr($i, 5)
			}
		}
		/^sw_vlan:/ {
			for (i = 2; i <= NF; i++) {
				if (index($i, "txerr5=") == 1)
					txerr5 = substr($i, 8)
			}
		}
		END {
			printf "%.0f %.0f %.0f %.0f %s %s %d\n", us_rx_err, g1_rx, g2_rx, g3_rx, pkt_err, txerr5, has_g3
		}
	' "$DBG/oam_dump"
}

u32_delta() {
	awk -v b="$1" -v a="$2" 'BEGIN {
		d = a - b
		if (d < 0) d += 4294967296
		printf "%.0f\n", d
	}'
}

run_probe() {
	SWEEP_PHASE=$1
	SWEEP_CASE=$2
	SWEEP_MASK3=$3
	export DBG IFACE SWEEP_PHASE SWEEP_CASE SWEEP_MASK3

	if [ -n "$PROBE_CMD" ]; then
		"$PROBE_CMD"
	elif [ "$MODE" = "dry-run" ]; then
		printf '[dry-run] probe %s (%s): ping6 -I %s -c %s -W %s %s\n' \
			"$SWEEP_PHASE" "$SWEEP_CASE" "$IFACE" "$PING_COUNT" "$PING_TIMEOUT" "$PING_TARGET" >&2
	else
		ping6 -I "$IFACE" -c "$PING_COUNT" -W "$PING_TIMEOUT" "$PING_TARGET" >/dev/null 2>&1 || true
	fi

	if [ "$SETTLE_SEC" -gt 0 ]; then
		sleep "$SETTLE_SEC"
	fi
}

measure_pair() {
	mp_phase=$1
	mp_case=$2
	mp_mask=$3

	mp_before=$(read_counters)
	set -f
	# shellcheck disable=SC2086
	set -- $mp_before
	set +f
	b_err=$1; b_g1=$2; b_g2=$3; b_g3=$4; b_has_g3=$7
	[ "$b_has_g3" -eq 1 ] || die "missing pbo_g3: line in $DBG/oam_dump"

	run_probe "$mp_phase" "$mp_case" "$mp_mask"

	mp_after=$(read_counters)
	set -f
	# shellcheck disable=SC2086
	set -- $mp_after
	set +f
	a_err=$1; a_g1=$2; a_g2=$3; a_g3=$4; a_pkt_err=$5; a_txerr5=$6; a_has_g3=$7
	[ "$a_has_g3" -eq 1 ] || die "missing pbo_g3: line in $DBG/oam_dump"

	d_err=$(u32_delta "$b_err" "$a_err")
	d_g1=$(u32_delta "$b_g1" "$a_g1")
	d_g2=$(u32_delta "$b_g2" "$a_g2")
	d_g3=$(u32_delta "$b_g3" "$a_g3")
}

probe_mask_g3_delta() {
	pm_label=$1
	pm_mask=$2
	write_mask3 "$pm_mask"
	measure_pair "sweep" "$pm_label" "$pm_mask"
}

run_sid_sweep() {
	s_lo=$MIN_SID
	s_hi=$MAX_SID
	s_mask=$(range_to_mask3 "$s_lo" "$s_hi")
	probe_mask_g3_delta "range:${s_lo}-${s_hi}" "$s_mask"
	printf 'sweep precheck [%d..%d] mask="%s" g3_rx_delta=%s\n' \
		"$s_lo" "$s_hi" "$s_mask" "$d_g3" >&2

	if [ "$d_g3" -eq 0 ]; then
		printf 'SID: NONE in %d..%d\n' "$MIN_SID" "$MAX_SID"
		write_mask3 "$DEFAULT_MASK3"
		MASK3_DIRTY=0
		return 0
	fi

	s_step=0
	while [ "$s_lo" -lt "$s_hi" ]; do
		s_step=$(( s_step + 1 ))
		s_mid=$(( (s_lo + s_hi) / 2 ))
		s_mask=$(range_to_mask3 "$s_lo" "$s_mid")
		probe_mask_g3_delta "step${s_step}:${s_lo}-${s_mid}" "$s_mask"
		printf 'sweep step %d [%d..%d] mask="%s" g3_rx_delta=%s\n' \
			"$s_step" "$s_lo" "$s_mid" "$s_mask" "$d_g3" >&2
		if [ "$d_g3" -gt 0 ]; then
			s_hi=$s_mid
		else
			s_lo=$(( s_mid + 1 ))
		fi
	done

	s_mask=$(range_to_mask3 "$s_lo" "$s_lo")
	probe_mask_g3_delta "confirm:${s_lo}" "$s_mask"
	printf 'sweep confirm [%d..%d] mask="%s" g3_rx_delta=%s\n' \
		"$s_lo" "$s_lo" "$s_mask" "$d_g3" >&2

	if [ "$d_g3" -gt 0 ]; then
		printf 'SID: %d (0x%02x) g3_rx_delta=%s steps=%d\n' \
			"$s_lo" "$s_lo" "$d_g3" "$s_step"
	else
		printf 'SID: NONE in %d..%d (signal lost at %d)\n' \
			"$MIN_SID" "$MAX_SID" "$s_lo"
	fi

	write_mask3 "$DEFAULT_MASK3"
	MASK3_DIRTY=0
}

print_matrix_row() {
	printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
		"$1" "$d_err" "$d_g1" "$d_g2" "$d_g3" "$a_pkt_err" "$a_txerr5"
}

run_diag_matrix() {
	printf 'case\tus_rx_err_delta\tg1_rx_delta\tg2_rx_delta\tg3_rx_delta\tpkt_err\ttxerr5\n'

	measure_pair "matrix" "baseline" "$DEFAULT_MASK3"
	print_matrix_row "baseline"

	AER_DIRTY=1
	write_pbo_diag "aer1"
	measure_pair "matrix" "aer1" "$DEFAULT_MASK3"
	print_matrix_row "aer1"
	write_pbo_diag "aer0"
	AER_DIRTY=0

	AER_DIRTY=1
	write_pbo_diag "sdk"
	measure_pair "matrix" "sdk" "$DEFAULT_MASK3"
	print_matrix_row "sdk"
	write_pbo_diag "aer0"
	AER_DIRTY=0

	VLAN_DIRTY=1
	write_pbo_diag "vlan 0 1"
	measure_pair "matrix" "vlan 0 1" "$DEFAULT_MASK3"
	print_matrix_row "vlan 0 1"
	write_pbo_diag "vlan 1 1"
	VLAN_DIRTY=0

	VLAN_DIRTY=1
	write_pbo_diag "vlan 1 0"
	measure_pair "matrix" "vlan 1 0" "$DEFAULT_MASK3"
	print_matrix_row "vlan 1 0"
	write_pbo_diag "vlan 1 1"
	VLAN_DIRTY=0

	if [ "$DO_SDK_EXTRA" -ne 0 ]; then
		for m_extra in sid64 io0_sdk probe6; do
			m_rc=0
			try_write_pbo_diag "$m_extra" || m_rc=$?
			if [ "$m_rc" -eq 2 ]; then
				printf 'skip matrix %s: unsupported by kernel (EINVAL)\n' "$m_extra" >&2
				printf '%s\tSKIP(EINVAL)\t-\t-\t-\t-\t-\n' "$m_extra"
				continue
			fi
			if [ -n "$SDK_EXTRA_APPLIED" ]; then
				SDK_EXTRA_APPLIED="$SDK_EXTRA_APPLIED $m_extra"
			else
				SDK_EXTRA_APPLIED="$m_extra"
			fi
			measure_pair "matrix" "$m_extra" "$DEFAULT_MASK3"
			print_matrix_row "$m_extra"
		done
	fi
}

run_tag2_sweep() {
	printf 'tag2\tus_rx_err_delta\tg1_rx_delta\tg2_rx_delta\tg3_rx_delta\tpkt_err\ttxerr5\n'
	if [ ! -e "$TAG2_PARAM" ]; then
		printf 'skip tag2-sweep: parameter file not found: %s\n' "$TAG2_PARAM" >&2
		printf 'ALL\tSKIP(MISSING)\t-\t-\t-\t-\t-\n'
		return 0
	fi
	if [ ! -r "$TAG2_PARAM" ] || [ ! -w "$TAG2_PARAM" ]; then
		printf 'skip tag2-sweep: parameter file not readable/writable: %s\n' "$TAG2_PARAM" >&2
		printf 'ALL\tSKIP(UNWRITABLE)\t-\t-\t-\t-\t-\n'
		return 0
	fi

	TAG2_ORIG=$(cat "$TAG2_PARAM") || die "failed to read $TAG2_PARAM"
	[ -n "$TAG2_ORIG" ] || die "empty value read from $TAG2_PARAM"

	for t2_val in $TAG2_VALUES; do
		write_tag2 "$t2_val"
		measure_pair "tag2" "$t2_val" "$DEFAULT_MASK3"
		print_matrix_row "$t2_val"
	done

	write_tag2 "$TAG2_ORIG"
	TAG2_DIRTY=0
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		--live)
			[ -z "$MODE" ] || [ "$MODE" = "live" ] || { usage >&2; exit 2; }
			MODE="live"
			shift
			;;
		--dry-run)
			[ -z "$MODE" ] || [ "$MODE" = "dry-run" ] || { usage >&2; exit 2; }
			MODE="dry-run"
			shift
			;;
		--dbg-dir)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			DBG=$2
			shift 2
			;;
		--iface)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			IFACE=$2
			shift 2
			;;
		--probe-cmd)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			PROBE_CMD=$2
			shift 2
			;;
		--pbo-diag-cmd)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			PBO_DIAG_CMD=$2
			shift 2
			;;
		--min-sid)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			MIN_SID=$2
			shift 2
			;;
		--max-sid)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			MAX_SID=$2
			shift 2
			;;
		--count)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			PING_COUNT=$2
			shift 2
			;;
		--timeout)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			PING_TIMEOUT=$2
			shift 2
			;;
		--settle)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			SETTLE_SEC=$2
			shift 2
			;;
		--start-oamd)
			START_OAMD=1
			shift
			;;
		--oamd-bin)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			OAMD_BIN=$2
			shift 2
			;;
		--oamd-wait)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			OAMD_WAIT=$2
			shift 2
			;;
		--sdk-extra)
			DO_SDK_EXTRA=1
			shift
			;;
		--tag2-sweep)
			DO_TAG2_SWEEP=1
			shift
			;;
		--tag2-param)
			[ "$#" -ge 2 ] || { usage >&2; exit 2; }
			TAG2_PARAM=$2
			shift 2
			;;
		--no-sweep)
			DO_SWEEP=0
			shift
			;;
		--no-matrix)
			DO_MATRIX=0
			shift
			;;
		-h|--help)
			usage
			exit 0
			;;
		*)
			printf 'ERROR: unknown option: %s\n' "$1" >&2
			usage >&2
			exit 2
			;;
	esac
done

if [ -z "$MODE" ]; then
	printf 'ERROR: refusing to run without --live or --dry-run\n' >&2
	usage >&2
	exit 2
fi

is_uint "$MIN_SID" && is_uint "$MAX_SID" && [ "$MIN_SID" -le 127 ] && [ "$MAX_SID" -le 127 ] && [ "$MIN_SID" -le "$MAX_SID" ] || {
	printf 'ERROR: --min-sid/--max-sid must be integers 0..127 with min <= max\n' >&2
	exit 2
}
is_uint "$PING_COUNT" && [ "$PING_COUNT" -ge 1 ] || {
	printf 'ERROR: --count must be >= 1\n' >&2
	exit 2
}
if ! is_uint "$PING_TIMEOUT" || ! is_uint "$SETTLE_SEC" || ! is_uint "$OAMD_WAIT"; then
	printf 'ERROR: --timeout/--settle/--oamd-wait must be non-negative integers\n' >&2
	exit 2
fi

if [ -n "$PROBE_CMD" ] && [ ! -x "$PROBE_CMD" ]; then
	printf 'ERROR: --probe-cmd is not executable: %s\n' "$PROBE_CMD" >&2
	exit 2
fi
if [ -n "$PBO_DIAG_CMD" ] && [ ! -x "$PBO_DIAG_CMD" ]; then
	printf 'ERROR: --pbo-diag-cmd is not executable: %s\n' "$PBO_DIAG_CMD" >&2
	exit 2
fi
if [ -z "$TAG2_PARAM" ]; then
	printf 'ERROR: --tag2-param must be non-empty\n' >&2
	exit 2
fi

if [ "$MODE" = "live" ] && [ -z "$PROBE_CMD" ]; then
	command -v ping6 >/dev/null 2>&1 || die "ping6 not found"
fi

[ -d "$DBG" ] || die "debugfs directory not found: $DBG"
[ -r "$DBG/oam_dump" ] || die "missing readable $DBG/oam_dump"
[ -e "$DBG/laser" ] || die "missing $DBG/laser"
if [ "$DO_SWEEP" -ne 0 ]; then
	[ -e "$DBG/cnt_mask3" ] || die "missing $DBG/cnt_mask3"
fi
if [ "$DO_MATRIX" -ne 0 ]; then
	[ -e "$DBG/pbo_diag" ] || die "missing $DBG/pbo_diag"
fi

trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

if [ "$START_OAMD" -ne 0 ]; then
	if [ "$MODE" = "dry-run" ] && [ "$OAMD_BIN" = "/usr/sbin/oamd" ]; then
		printf '[dry-run] skipping real %s\n' "$OAMD_BIN" >&2
	else
		[ -x "$OAMD_BIN" ] || die "oamd binary not executable: $OAMD_BIN"
		"$OAMD_BIN" >/dev/null 2>&1 &
		OAMD_PID=$!
		if [ "$OAMD_WAIT" -gt 0 ]; then
			sleep "$OAMD_WAIT"
		fi
	fi
fi

if [ "$DO_MATRIX" -eq 0 ] && [ "$DO_SDK_EXTRA" -ne 0 ]; then
	printf 'WARN: --sdk-extra ignored because --no-matrix was specified\n' >&2
fi

if [ "$DO_SWEEP" -ne 0 ]; then
	run_sid_sweep
fi

if [ "$DO_MATRIX" -ne 0 ]; then
	run_diag_matrix
fi

if [ "$DO_TAG2_SWEEP" -ne 0 ]; then
	run_tag2_sweep
fi
