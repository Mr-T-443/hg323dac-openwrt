# Live 2nd-Floor BSNL FTTH Reconnection Checklist

**Pending operator test.** The flashed `dualband-router` is parked at `192.168.5.1` with `laser=0`. Keep TX off on the bench, in transit and upstairs until the connected line passes the receive-only checks. Use Ethernet or serial for control. Leave both APs at the [verified HT20 baseline](PHASE6_RTL8812FR_TESTING.md#dual-band-live-proof).

> **Stop on any failed check.** Use the [rollback procedure](#5-abort-and-rollback) immediately on loss of control, optical alarm, loss of sync, rising uncorrectable errors, overheating or prolonged outage. Never force continuous-wave TX, override GPIOs, run `saveenv` or write `mtd0`–`mtd3`. Keep all unit identifiers, account details, addresses, captures and raw logs private.

## 1. Before plugging in the fiber

- [ ] Keep the known-good `DG-GR6011` and its power supply ready at the patch panel. Agree on an outage limit before moving the drop. Keep the old unit serving the line until the swap.
- [ ] Back up `/etc/config/`, the [optical calibration](INSTALLATION.md#6-step-3--stage-local-gn25l95-calibration-rtkbosa_kbin) and the private radio files off-device. Confirm the unit's 1024-byte `rtkbosa_k.bin` loaded cleanly. Disable any locally scheduled reconnect jobs for the test.
- [ ] Stage the authorized EPON identity and any distinct WAN identity privately in `/etc/config/hg323dac` with `mode=epon` and committed `laser=0`. Stage BSNL PPPoE on VLAN 202 (`pon0.202`) and DHCPv6 prefix delegation on `wan6` (`@wan`) in `/etc/config/network`. Protect both files with mode `0600`. Keep `pon0` out of the LAN bridge.
- [ ] Run this block on the router before moving it and **again upstairs after the last boot**, with the HG323DAC fiber port empty. Stopping `oamd` alone does not guarantee TX is off.

```sh
/etc/init.d/oamd stop
ifdown wan6
ifdown wan
uci -q get hg323dac.pon.laser
pidof oamd
oamd -s | grep '^state '
ifstatus wan | grep '"up"'
ifstatus wan6 | grep '"up"'
grep -E 'gpio-(2|4)[[:space:]]' /sys/kernel/debug/gpio
grep -E '^(laser |ben_cfg:|tx_safety:)' /sys/kernel/debug/rtl9603d-pon/epon_status
hg323dac-maint pon-health
cat /sys/module/rtl9603d_pon/parameters/tx_max_temp_c
cat /sys/module/rtl9603d_pon/parameters/tx_max_bias_ma
cat /sys/module/rtl9603d_pon/parameters/tx_pulse_timeout_ms
```

| Check | Required before the swap |
|---|---|
| UCI and services | `0`, no PID from `pidof oamd`, `oamd -s` reports no running daemon, both WAN interfaces report `"up": false` |
| Hardware | `gpio-2` (tx-disable) `out hi`, `gpio-4` (tx-power) `out hi ACTIVE LOW` |
| PON health | `laser_uci=0`, `epon_mac_set=1`, `laser 0`, `tx_dis_gpio=1`, `gpio0_4_dat=1`, `tripped=0` |
| GN25L95 | Valid temperature, `bias_ma=0` and `tx_power_uw=0`. Missing telemetry fails the check. |
| Cutoffs | Temperature 85 °C, bias 80 mA, `tx_pulse_timeout_ms=0` for normal EPON operation |

The [one-second pulse cutoff](PHASE5_5_TX_DEBUG.md) was tested separately on the bench. Do not run a pulse test on the BSNL line.

## 2. Connect upstairs and verify receive lock

- [ ] Power down the `DG-GR6011` and move the drop to the HG323DAC. Match connector polish, keep the ends clean and never look into a fiber or port.
- [ ] With `laser=0` and `oamd` still stopped, initialize receive operation. Stop if either write fails.

```sh
echo 1 > /sys/kernel/debug/rtl9603d-pon/pbo_init &&
echo 1 > /sys/kernel/debug/rtl9603d-pon/epon_init &&
hg323dac-pon-check
```

- [ ] Require stable `signal_detect 1`, `rx_sync 1`, `rx_state 0x00000111`, plausible RX power and no growth in `fec_uncorr` or `crc8`. The [earlier RX measurement](PHASE5_VERIFIED.md) was about −24 dBm. Confirm `curr1_input=0`, `power1_input=0` and both GPIOs still high. Run `hg323dac-maint pon-health` again and confirm `tripped=0` before opting in.

## 3. Register EPON before bringing up PPPoE

- [ ] Only on the authorized, connected line after Section 2 passes, opt in to normal EPON TX. Leave the test change uncommitted so the saved boot setting stays at zero. Avoid applying unrelated configuration during the test.

```sh
uci set hg323dac.pon.laser='1' && /etc/init.d/oamd start
grep -E 'reg_ack|laser|fec_uncorr|crc8|tx_safety' /sys/kernel/debug/rtl9603d-pon/epon_status
oamd -s | grep -E '^(state|registered|oam_complete|auth|laser) '
pon-track -c
hg323dac-maint pon-health
```

- [ ] Repeat the read-only checks as registration settles. Require a new `reg_ack`, `laser 1`, an assigned LLID (`registered 1`), operational OAM (the [bundled daemon](../openwrt-port/package/oamd/src/main.c) prints `state up` and `oam_complete 1`), no authentication failure, healthy TX/RX readings and no safety trip. Confirm WAN is still down with `ifstatus wan`. Keep WAN down if registration fails and roll back within the outage limit.
- [ ] Confirm `pppoe` on `pon0.202` and the firewall table before starting WAN. Wait for `pppoe-wan` to come up before starting `wan6`.

```sh
uci -q get network.wan.proto
uci -q get network.wan.device
nft list tables | grep 'table inet fw4'
```

- [ ] If all three values match, bring up the PPPoE session and verify the IPv4 route.

```sh
ifup wan
ifstatus wan
ip -4 route show default
```

- [ ] Once PPPoE is up, request IPv6 service.

```sh
ifup wan6
ifstatus wan6
ip -6 route show default
```

- [ ] Confirm both interfaces are up, PPPoE has an IPv4 address, IPv6 has a delegated prefix and both families have default routes. On a wired LAN client verify a global IPv6 address, DNS A and AAAA answers, and successful `ping -4 -c 3` and `ping -6 -c 3` to a known dual-stack host.

## 4. Check services and load

- [ ] Verify `chronyc tracking` reports normal sync and `chronyc sources -v` shows a selected source. Confirm `https-dns-proxy` serves ports 5053 and 5054 and dnsmasq uses `noresolv=1`. Run `hg323dac-maint ntp-check` once online. **Skip `hg323dac-maint reconnect`** during the test. The [helper](../openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint) expects `state OPERATIONAL` and could restart a healthy `oamd` reporting `state up`.
- [ ] Check SQM is enabled on `pppoe-wan` with CAKE at `90000/90000` kbit/s and both flow offload options disabled. Use the same wired client and remote endpoint for both runs. Record upload, download and loaded ping latency. Restore SQM immediately after the raw run even if the measurement fails.

```sh
# Run each stage separately, pausing for each client measurement.
uci show sqm.wan
uci -q get 'firewall.@defaults[0].flow_offloading'
uci -q get 'firewall.@defaults[0].flow_offloading_hw'
/etc/init.d/sqm stop
# Measure raw WAN throughput and loaded ping from the wired client.
/etc/init.d/sqm start
# Repeat with shaping, then check that the CAKE counters advance.
tc -s qdisc show
```

- [ ] Soak for 15–30 minutes with both HT20 APs carrying traffic alongside PPPoE and SQM. Compare `/proc/interrupts`, `dmesg`, `grep MemAvailable /proc/meminfo`, `cat /sys/class/thermal/thermal_zone0/temp` and `hg323dac-maint pon-health` before and after. Check for IRQ storms, stalls, beacon errors, memory pressure, overheating or new flash errors.
- [ ] Record the build, registration outcome, dual-stack reachability, service checks, raw and shaped rates, latency, memory, temperature and final TX state privately. At test end use Section 5 before unplugging or returning to the bench.

## 5. Abort and rollback

**Turn TX off first.** If access is lost or TX-off cannot be verified, cut power to the HG323DAC before moving the fiber. Keep it powered off until the saved setting can be checked safely.

```sh
echo 0 > /sys/kernel/debug/rtl9603d-pon/laser
/etc/init.d/oamd stop
uci set hg323dac.pon.laser='0' && uci commit hg323dac
ifdown wan6
ifdown wan
uci -q get hg323dac.pon.laser
pidof oamd
grep -E 'gpio-(2|4)[[:space:]]' /sys/kernel/debug/gpio
grep -E '^(laser |ben_cfg:|tx_safety:)' /sys/kernel/debug/rtl9603d-pon/epon_status
hg323dac-maint pon-health
```

1. Confirm saved and live `laser=0`, no daemon PID, both pins high, zero bias and zero TX power. Writing zero clears the safety latch. Investigate any earlier trip before retrying.
2. Power down the HG323DAC. Return the drop to the `DG-GR6011`, power it up and verify household PPPoE, DNS and internet access.
3. Keep diagnostics private. Service rollback requires no flashing. Treat [stock firmware recovery](INSTALLATION.md#8-rollback-to-stock-firmware) as a separate offline task.
