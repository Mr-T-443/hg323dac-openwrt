#!/usr/bin/env bash
# Host-only tests. Run a copy with device paths rooted in an empty fixture.
set -euo pipefail
unset LASER MAC_SET TRACKING EXPECTED_ACTIONS UCI_FAIL OAMD_MODE WAN_UP
cd "$(dirname "$0")/.."
helper=openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint
root=$(mktemp -d "$PWD/.maint-test.XXXXXXXX")
trap 'rm -rf "$root"' EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

# Check even unexecuted branches. Only the backoff file may receive output.
if grep -Ein 'mtd(block)?[0-3]|saveenv|fw_setenv' "$helper"; then
    fail "protected flash or boot environment access"
fi
sed -E 's@(^|[[:space:]"(=])/(sys|var|tmp|etc|usr|sbin)/@\1./\2/@g' "$helper" > "$root/maint"
cd "$root"
if sed -E '/^#/d; s@>/dev/null|>\&[12]|> "[$]BACKOFF_FILE"@@g' maint |
    grep -En '(^|[[:space:]"(=])/[[:alpha:]]|>[[:space:]]*[^[:space:]=0-9]'; then
    fail "unexpected absolute path or write target"
fi

mkdir -p bin tmp sys/kernel/debug/rtl9603d-pon usr/sbin etc/init.d sbin
debug=sys/kernel/debug/rtl9603d-pon
echo 0 > "$debug/laser"
# No host PATH fallback. Only these local utilities are real.
for cmd in awk cat grep mkdir rm rmdir; do
    ln -s "$(command -v "$cmd")" "bin/$cmd"
done
cat > stub <<'STUB'
#!/bin/sh
case "${0#./} $*" in
    */logger\ *) exit 0 ;;
    'bin/uci -q get hg323dac.pon.laser')
        [ -z "${UCI_FAIL:-}" ] || exit 1
        echo "${LASER:-0}" ;;
    'bin/uci -q get hg323dac.pon.epon_mac') echo "${MAC_SET:-}" ;;
    'bin/date +%s') echo 1000 ;;
    'bin/chronyc tracking')
        [ "${TRACKING:-}" = unsynced ] || exit 1
        printf 'Leap status: Not synchronised\nStratum: 0\n' ;;
    'bin/ip -4 route show default') exit 1 ;;
    'usr/sbin/oamd -s')
        case "${OAMD_MODE:-fail}" in
            up_ok)
                printf 'state up\nregistered 1\noam_complete 1\nauth ok\n' ;;
            up_unreg)
                printf 'state up\nregistered 0\noam_complete 1\nauth ok\n' ;;
            up_no_oam)
                printf 'state up\nregistered 1\noam_complete 0\nauth ok\n' ;;
            operational)
                printf 'state OPERATIONAL\n' ;;
            down)
                printf 'state down\nregistered 0\noam_complete 0\n' ;;
            registering)
                printf 'state registering\nregistered 0\noam_complete 0\n' ;;
            garbage)
                printf 'not valid status output\nstate upx\n' ;;
            empty)
                ;;
            *)
                exit 1 ;;
        esac ;;
    'usr/sbin/pon-track -c') exit 1 ;;
    'bin/ubus call network.interface.wan status')
        if [ "${WAN_UP:-0}" = "1" ]; then
            printf '{"up":true}\n'
        else
            printf '{"up":false}\n'
        fi ;;
    'bin/jsonfilter -e @.up')
        if [ "${WAN_UP:-0}" = "1" ]; then
            echo true
        else
            echo false
        fi ;;
    'etc/init.d/oamd restart'|'sbin/ifup wan')
        echo "${0#./} $*" >> actions
        exit 1 ;;
    *) echo "$0 $*" >> unexpected; exit 1 ;;
esac
STUB
chmod +x stub
for cmd in logger date; do ln -s ../stub "bin/$cmd"; done

check() {
    local expected=$1 message=$2 rc=0 output
    shift 2
    : > actions
    output=$(PATH=bin /bin/sh ./maint "$@" 2>&1) || rc=$?
    [[ $rc == "$expected" && $output == *"$message"* ]] ||
        fail "${1:-usage} returned $rc, expected $expected and '$message', got '$output'"
    [[ ! -f unexpected ]] || fail "unexpected command: $(<unexpected)"
    [[ $(<"$debug/laser") == 0 ]] || fail "laser changed"
    [[ ! -d var/lock/hg323dac-maint.lock ]] || fail "lock leaked"
    [[ $(<actions) == "${EXPECTED_ACTIONS:-}" ]] || fail "unexpected actions: $(<actions)"
}

check 1 'Usage:'
check 1 'Usage:' unknown
check 0 'chronyc not installed' ntp-check
ln -s ../stub bin/chronyc
check 0 'chronyd unreachable' ntp-check
ln -s ../stub bin/ip
TRACKING=unsynced check 0 'no default route' ntp-check

check 0 $'laser_uci=0 epon_mac_set=0\ndebugfs_missing=1\nddm=absent' pon-health
check 0 'laser!=1; safe no-op' reconnect
ln -s ../stub bin/uci
ln -s ../../stub usr/sbin/oamd
ln -s ../../stub usr/sbin/pon-track
ln -s ../../stub etc/init.d/oamd
ln -s ../stub sbin/ifup
check 0 'oamd=stopped' pon-health
UCI_FAIL=1 check 0 'laser!=1; safe no-op' reconnect
LASER=1 check 0 'epon_mac unset' reconnect

export LASER=1 MAC_SET=fixture
echo 'tx_safety: tripped=1' > "$debug/status"
check 0 'tx_safety tripped; leaving laser OFF' pon-health
check 0 'tx_safety tripped; refusing reconnect' reconnect
[[ ! -e tmp/hg323dac-maint.backoff ]] || fail "backoff started during safe no-op"

# Missing ubus/jsonfilter, failed status, restart and ifup. Retry must back off.
echo 'tx_safety: tripped=0' > "$debug/status"
EXPECTED_ACTIONS=$'etc/init.d/oamd restart\nsbin/ifup wan' check 0 'bringing up wan' reconnect
check 0 'backing off (30s remaining)' reconnect

# Wire ubus/jsonfilter stubs for full OAM/WAN matrix regression tests.
ln -s ../stub bin/ubus
ln -s ../stub bin/jsonfilter

# 1. Healthy live oamd format: state up + registered 1 + oam_complete 1 + wan UP => NO restart, reset backoff
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=up_ok WAN_UP=1 check 0 'OAM healthy and wan UP; nothing to do' reconnect
[[ ! -e tmp/hg323dac-maint.backoff ]] || fail "backoff not reset on healthy session"

# 2. pon-health surfaces oam_complete line from real oamd format
OAMD_MODE=up_ok check 0 $'state up\nregistered 1\noam_complete 1\nauth ok' pon-health

# 3. Legacy compat format: state OPERATIONAL + wan UP => NO restart
OAMD_MODE=operational WAN_UP=1 check 0 'OAM healthy and wan UP; nothing to do' reconnect

# 4. state up + registered 0 + wan UP => MUST restart oamd only
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=up_unreg WAN_UP=1 EXPECTED_ACTIONS='etc/init.d/oamd restart' check 0 'restarting oamd' reconnect

# 5. state up + oam_complete 0 + wan UP => MUST restart oamd only
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=up_no_oam WAN_UP=1 EXPECTED_ACTIONS='etc/init.d/oamd restart' check 0 'restarting oamd' reconnect

# 6. state down + wan UP => MUST restart oamd only
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=down WAN_UP=1 EXPECTED_ACTIONS='etc/init.d/oamd restart' check 0 'restarting oamd' reconnect

# 7. state registering + wan DOWN => MUST restart oamd AND ifup wan
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=registering WAN_UP=0 EXPECTED_ACTIONS=$'etc/init.d/oamd restart\nsbin/ifup wan' check 0 'bringing up wan' reconnect

# 8. empty or garbage oamd output + wan UP => MUST restart oamd only
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=empty WAN_UP=1 EXPECTED_ACTIONS='etc/init.d/oamd restart' check 0 'restarting oamd' reconnect
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=garbage WAN_UP=1 EXPECTED_ACTIONS='etc/init.d/oamd restart' check 0 'restarting oamd' reconnect

# 9. Healthy OAM + wan DOWN => MUST ifup wan only (must NOT restart oamd)
rm -f tmp/hg323dac-maint.backoff
OAMD_MODE=up_ok WAN_UP=0 EXPECTED_ACTIONS='sbin/ifup wan' check 0 'bringing up wan' reconnect

# 10. Safety guard: laser=0 must remain no-op even when OAM and WAN are down
rm -f tmp/hg323dac-maint.backoff
LASER=0 OAMD_MODE=down WAN_UP=0 check 0 'laser!=1; safe no-op' reconnect
[[ ! -e tmp/hg323dac-maint.backoff ]] || fail "backoff started with laser=0"

echo 'PASS: hg323dac-maint usage, ntp-check, pon-health, reconnect, oamd format matrix and safety guards'
