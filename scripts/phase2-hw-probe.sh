#!/bin/sh
# Read-only Phase 2 verification helper for Netlink HG323DAC v4.1 (OpenWrt 6.18)
# Does NOT touch flash, U-Boot env, or optical TX GPIOs.

echo "=== BOARD / KERNEL ==="
cat /tmp/sysinfo/model 2>/dev/null
cat /tmp/sysinfo/board_name 2>/dev/null
uname -a
uptime
free -m

echo "=== U-BOOT ENV (fw_printenv) ==="
if [ -f /etc/fw_env.config ]; then
	fw_printenv sw_active sw_commit sw_tryactive sw_version0 sw_version1 2>&1
else
	echo "MISSING /etc/fw_env.config"
fi

echo "=== LEDS & INPUT KEYS ==="
ls -la /sys/class/leds/ 2>&1
ls -la /sys/class/input/ 2>&1
cat /proc/bus/input/devices 2>&1 || true

echo "=== PCIE ENUMERATION ==="
if [ -d /sys/bus/pci/devices ]; then
	for d in /sys/bus/pci/devices/*; do
		[ -e "$d" ] || continue
		echo "$d vendor=$(cat "$d/vendor" 2>/dev/null) device=$(cat "$d/device" 2>/dev/null) class=$(cat "$d/class" 2>/dev/null)"
	done
else
	echo "No /sys/bus/pci/devices"
fi
dmesg | grep -iE 'pci|pcie|10ec|f812|818c|gpio-keys|leds-gpio|probe.*fail' | tail -n 30

echo "=== ETHERNET / PHY ==="
for p in lan1 lan2; do
	echo "--- $p ---"
	ethtool "$p" 2>&1 | grep -E 'Speed|Duplex|PHYAD|Link detected'
done

echo "=== MTD HEALTH (READ-ONLY) ==="
for m in /sys/class/mtd/mtd[0-9] /sys/class/mtd/mtd10; do
	[ -d "$m" ] && echo "$(cat "$m/name"): bad=$(cat "$m/bad_blocks") corr=$(cat "$m/corrected_bits") oob_avail=$(cat "$m/oobavail") ecc=$(cat "$m/ecc_strength")/$(cat "$m/ecc_step_size")"
done
