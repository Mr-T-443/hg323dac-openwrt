#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Generate OpenWrt UCI wireless commands for Netlink / V-SOL HG323DAC v4.1.
# Never auto-applies config, never hardcodes PSKs/MACs, and never takes raw
# passwords on argv (reads PSKs from named env vars or emits <PSK>).
set -eu

PATH_2G='platform/18b00000.pcie/pci0001:00/0001:00:01.0'
PATH_5G='platform/18b20000.pcie/pci0000:00/0000:00:01.0'

COUNTRY=""
SSID_2G=""
SSID_5G=""
PSK2G_ENV=""
PSK5G_ENV=""
CH_2G="6"
HT_2G="HT20"
CH_5G="36"
HT_5G="HT20"
BAND="both"
WMM_VO=0
NO_STALE_RADIO0=0

usage() {
	cat <<'HELP'
Usage: tools/gen_wifi_config.sh [options]

Options:
  --country CC           ISO 3166-1 alpha-2 country code (e.g. IN, US, DE)
  --band both|2g|5g      Radio band(s) to emit (default: both)
  --ssid2g NAME          2.4 GHz SSID (1..32 safe chars)
  --ssid5g NAME          5 GHz SSID (1..32 safe chars)
  --psk2g-env VAR        Env var holding 2.4 GHz WPA2 PSK (8..63 chars); else <PSK>
  --psk5g-env VAR        Env var holding 5 GHz WPA2 PSK (8..63 chars); else <PSK>
  --ch2g N               2.4 GHz channel 1..13 (default: 6)
  --ht2g HT20|HT40+      2.4 GHz width (default: HT20)
  --ch5g N               Non-DFS 5 GHz channel: 36|40|44|48|149|153|157|161|165 (default: 36)
  --ht5g HT20|HT40+|VHT80 5 GHz width (default: HT20)
  --wmm-vo               Emit optional low-latency VoIP WMM note
  --no-stale-radio0      Emit guard note/delete for stale unbound radio0 template
  -h, --help             Show this help

This script only prints UCI commands to stdout; review before running on a router.
HELP
}

die() {
	printf 'error: %s\n' "$*" >&2
	exit 2
}

require_arg() {
	[ "$#" -ge 2 ] || die "missing value for $1"
}

validate_safe_text() {
	label="$1"
	val="$2"
	min_len="$3"
	max_len="$4"
	len=${#val}
	[ "$len" -ge "$min_len" ] && [ "$len" -le "$max_len" ] || \
		die "$label length must be ${min_len}..${max_len} characters"
	# shellcheck disable=SC1003
	case "$val" in
		*"'"*|*'"'*|*'`'*|*'$'*|*'\'*|*';'*|*'|'*|*'&'*|*'<'*|*'>'*|*'('*|*')'*|*'
'*)
			die "$label contains disallowed shell metacharacters"
			;;
	esac
}

validate_env_name() {
	label="$1"
	name="$2"
	case "$name" in
		''|[0-9]*|*[!A-Za-z0-9_]*)
			die "$label must be a valid POSIX env var name"
			;;
	esac
}

read_psk_env() {
	var_name="$1"
	label="$2"
	if [ -z "$var_name" ]; then
		printf '<PSK>'
		return 0
	fi
	validate_env_name "$label" "$var_name"
	# POSIX indirect env expansion after strict [A-Za-z_][A-Za-z0-9_]* check.
	eval "val=\${$var_name+x}"
	[ "$val" = "x" ] || die "env var $var_name is not set"
	psk=""
	eval "psk=\${$var_name}"
	validate_safe_text "$label" "$psk" 8 63
	printf '%s' "$psk"
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		--country)
			require_arg "$@"
			COUNTRY="$2"
			shift 2
			;;
		--band)
			require_arg "$@"
			BAND="$2"
			shift 2
			;;
		--ssid2g)
			require_arg "$@"
			SSID_2G="$2"
			shift 2
			;;
		--ssid5g)
			require_arg "$@"
			SSID_5G="$2"
			shift 2
			;;
		--psk2g-env)
			require_arg "$@"
			PSK2G_ENV="$2"
			shift 2
			;;
		--psk5g-env)
			require_arg "$@"
			PSK5G_ENV="$2"
			shift 2
			;;
		--ch2g)
			require_arg "$@"
			CH_2G="$2"
			shift 2
			;;
		--ht2g)
			require_arg "$@"
			HT_2G="$2"
			shift 2
			;;
		--ch5g)
			require_arg "$@"
			CH_5G="$2"
			shift 2
			;;
		--ht5g)
			require_arg "$@"
			HT_5G="$2"
			shift 2
			;;
		--wmm-vo)
			WMM_VO=1
			shift
			;;
		--no-stale-radio0)
			NO_STALE_RADIO0=1
			shift
			;;
		-h|--help)
			usage
			exit 0
			;;
		*)
			die "unknown argument: $1"
			;;
	esac
done

case "$COUNTRY" in
	[A-Z][A-Z]) ;;
	*) die "--country must be a 2-letter uppercase ISO code (e.g. IN, US, DE)" ;;
esac

case "$BAND" in
	both|2g|5g) ;;
	*) die "--band must be one of: both, 2g, 5g" ;;
esac

if [ "$BAND" = "both" ] || [ "$BAND" = "2g" ]; then
	[ -n "$SSID_2G" ] || die "--ssid2g is required for --band $BAND"
	validate_safe_text "--ssid2g" "$SSID_2G" 1 32
	case "$CH_2G" in
		1|2|3|4|5|6|7|8|9|10|11|12|13) ;;
		*) die "--ch2g must be in 1..13" ;;
	esac
	case "$HT_2G" in
		HT20|HT40+) ;;
		*) die "--ht2g must be HT20 or HT40+" ;;
	esac
	if [ "$HT_2G" = "HT40+" ] && [ "$CH_2G" -gt 9 ]; then
		die "--ch2g $CH_2G does not support HT40+ (use 1..9 or HT20)"
	fi
	PSK_2G=$(read_psk_env "$PSK2G_ENV" "2.4 GHz PSK")
fi

if [ "$BAND" = "both" ] || [ "$BAND" = "5g" ]; then
	[ -n "$SSID_5G" ] || die "--ssid5g is required for --band $BAND"
	validate_safe_text "--ssid5g" "$SSID_5G" 1 32
	case "$CH_5G" in
		36|40|44|48|149|153|157|161|165) ;;
		*) die "--ch5g must be a non-DFS channel (36,40,44,48,149,153,157,161,165)" ;;
	esac
	case "$HT_5G" in
		HT20|HT40+|VHT80) ;;
		*) die "--ht5g must be HT20, HT40+, or VHT80" ;;
	esac
	if [ "$CH_5G" = "165" ] && [ "$HT_5G" != "HT20" ]; then
		die "--ch5g 165 supports HT20 only"
	fi
	PSK_5G=$(read_psk_env "$PSK5G_ENV" "5 GHz PSK")
fi

cat <<EOF
# HG323DAC v4.1 OpenWrt UCI wireless commands (review before running!)
# Never auto-applied. Confirm radio path mapping with 'iw phy' and 'uci show wireless'.
# Country: ${COUNTRY} | Band: ${BAND}
EOF

if [ "$NO_STALE_RADIO0" -eq 1 ]; then
	cat <<'EOF'
# Optional cleanup: remove stale unbound radio0 template if present
# uci -q delete wireless.default_radio0 || true
# uci -q delete wireless.radio0 || true
EOF
fi

if [ "$BAND" = "both" ] || [ "$BAND" = "2g" ]; then
	cat <<EOF

# 2.4 GHz — RTL8192FR (10ec:818c) on pcie1
uci set wireless.radio_2g=wifi-device
uci set wireless.radio_2g.type='mac80211'
uci set wireless.radio_2g.path='${PATH_2G}'
uci set wireless.radio_2g.band='2g'
uci set wireless.radio_2g.channel='${CH_2G}'
uci set wireless.radio_2g.htmode='${HT_2G}'
uci set wireless.radio_2g.country='${COUNTRY}'
uci set wireless.radio_2g.disabled='0'

uci set wireless.ap_2g=wifi-iface
uci set wireless.ap_2g.device='radio_2g'
uci set wireless.ap_2g.network='lan'
uci set wireless.ap_2g.mode='ap'
uci set wireless.ap_2g.ssid='${SSID_2G}'
uci set wireless.ap_2g.encryption='psk2+ccmp'
uci set wireless.ap_2g.key='${PSK_2G}'
EOF
fi

if [ "$BAND" = "both" ] || [ "$BAND" = "5g" ]; then
	cat <<EOF

# 5 GHz — RTL8812FR (10ec:f812) on pcie0 (requires local rtl8812Ffw.bin + hg323-8812fe-cal.bin)
uci set wireless.radio_5g=wifi-device
uci set wireless.radio_5g.type='mac80211'
uci set wireless.radio_5g.path='${PATH_5G}'
uci set wireless.radio_5g.band='5g'
uci set wireless.radio_5g.channel='${CH_5G}'
uci set wireless.radio_5g.htmode='${HT_5G}'
uci set wireless.radio_5g.country='${COUNTRY}'
uci set wireless.radio_5g.disabled='0'

uci set wireless.ap_5g=wifi-iface
uci set wireless.ap_5g.device='radio_5g'
uci set wireless.ap_5g.network='lan'
uci set wireless.ap_5g.mode='ap'
uci set wireless.ap_5g.ssid='${SSID_5G}'
uci set wireless.ap_5g.encryption='psk2+ccmp'
uci set wireless.ap_5g.key='${PSK_5G}'
EOF
fi

if [ "$WMM_VO" -eq 1 ]; then
	cat <<'EOF'

# Optional low-latency VoIP WMM note (see docs/VOIP_SIP_SETUP.md):
# Keep WMM enabled (mac80211 default) and classify SIP/RTP with DSCP EF/CS3
# so voice frames traverse AC_VO; use tools/gen_voip_qos.sh for nft/SQM rules.
EOF
fi

cat <<'EOF'

# Apply manually once verified:
# uci commit wireless && wifi reload
EOF
