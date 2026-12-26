# Live FTTH Reconnection Checklist

**Start with committed `laser=0`.** Keep TX off on the bench, in transit and upstairs until the connected line passes the receive-only checks. Use Ethernet or serial for control. Leave both APs at the [verified HT20 baseline](PHASE6_RTL8812FR_TESTING.md#dual-band-live-proof).

> **Stop on any failed check.** Use the [rollback procedure](#5-abort-and-rollback) immediately on loss of control, optical alarm, loss of sync, rising uncorrectable errors, overheating or prolonged outage. Never force continuous-wave TX, override GPIOs, run `saveenv` or write `mtd0`–`mtd3`. Keep all unit identifiers, account details, addresses, captures and raw logs private.

## 1. Before plugging in the fiber

- [ ] Keep the known-good `DG-GR6011` and its power supply ready at the patch panel. Agree on an outage limit before moving the drop. Keep the old unit serving the line until the swap.
- [ ] Back up `/etc/config/`, the [optical calibration](INSTALLATION.md#6-step-3-stage-local-gn25l95-calibration-rtkbosa_kbin) and the private radio files off-device. Confirm the unit's 1024-byte `rtkbosa_k.bin` loaded cleanly. Disable any locally scheduled reconnect jobs for the test.
- [ ] With `mode=epon` and committed `laser=0`, stage **distinct MAC addresses** for `hg323dac.pon.epon_mac` (`02:xx:xx:xx:xx:ea`), the WAN VLAN (`02:xx:xx:xx:xx:eb`) and the optional VoIP VLAN (`02:xx:xx:xx:xx:ec`). Substitute only authorized unicast values. Match `hg323dac.pon.wan_mac` to the WAN device. Set explicit `macaddr` on both [VLAN devices](VOIP_SIP_SETUP.md#32-when-isp-delivers-a-dedicated-voip-vlan-pon0voip-vlan-id) to prevent voice inheriting the WAN MAC.
- [ ] Stage PPPoE on `pon0.202` (substitute the assigned WAN VLAN) and prefix delegation on explicit `wan6` (`@wan`). Set `network.wan.ipv6='1'` to avoid the competing automatic `wan_6` interface. Protect `/etc/config/hg323dac` and `/etc/config/network` with mode `0600`. Keep `pon0` and both VLANs out of the LAN bridge.
- [ ] Run this block on the router before moving it and **again upstairs after the last boot**, with the HG323DAC fiber port empty. Stopping `oamd` alone does not guarantee TX is off.

```sh
/etc/init.d/oamd stop
if uci -q get network.voip >/dev/null; then ifdown voip; fi
ifdown wan6
ifdown wan
uci -q get hg323dac.pon.laser
pidof oamd
oamd -s | grep '^state '
ifstatus wan | grep '"up"'
ifstatus wan6 | grep '"up"'
if uci -q get network.voip >/dev/null; then ifstatus voip | grep '"up"'; fi
grep -E 'gpio-(2|4)[[:space:]]' /sys/kernel/debug/gpio
grep -E '^(laser |ben_cfg:|tx_safety:)' /sys/kernel/debug/rtl9603d-pon/epon_status
hg323dac-maint pon-health
cat /sys/module/rtl9603d_pon/parameters/tx_max_temp_c
cat /sys/module/rtl9603d_pon/parameters/tx_max_bias_ma
cat /sys/module/rtl9603d_pon/parameters/tx_pulse_timeout_ms
```

| Check | Required before the swap |
|---|---|
| UCI and services | `0`, no PID from `pidof oamd`, `oamd -s` reports no running daemon, all configured uplinks report `"up": false` |
| Hardware | `gpio-2` (tx-disable) `out hi`, `gpio-4` (tx-power) `out hi ACTIVE LOW` |
| PON health | `laser_uci=0`, `epon_mac_set=1`, `laser 0`, `tx_dis_gpio=1`, `gpio0_4_dat=1`, `tripped=0` |
| GN25L95 | Valid temperature, `bias_ma=0` and `tx_power_uw=0`. Missing telemetry fails the check. |
| Cutoffs | Temperature 85 °C, bias 80 mA, `tx_pulse_timeout_ms=0` for normal EPON operation |

The [one-second pulse cutoff](PHASE5_5_TX_DEBUG.md) was tested separately on the bench. Do not run a pulse test on a live line.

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
- [ ] Check the saved settings before starting WAN. As netifd creates each VLAN device, privately compare `uci -q get hg323dac.pon.epon_mac` with the driver's `epon_mac` and each VLAN's `link/ether` (`ip link show dev pon0.202` and, if configured, `ip link show dev 'pon0.<voip-vlan-id>'`). Match the VLANs to their saved device `macaddr` values. Reject missing, mismatched or duplicate identities. Repeat after bringing interfaces up and after each reboot.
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

- [ ] Check `ubus list` for `network.interface.wan6` and no `network.interface.wan_6`. Confirm both interfaces are up, PPPoE has an IPv4 address, IPv6 has a delegated prefix and both families have default routes. On a wired LAN client verify a global IPv6 address, DNS A and AAAA answers, and successful `ping -4 -c 3` and `ping -6 -c 3` to a known dual-stack host.

## 4. Check services and load

- [ ] Verify `chronyc tracking` reports normal sync and `chronyc sources -v` shows a selected source. Confirm `https-dns-proxy` serves ports 5053 and 5054 and dnsmasq uses `noresolv=1`. Run `hg323dac-maint ntp-check` once online. Keep automatic reconnect disabled during sampling. The [helper](../openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint) accepts `state up` with registration and OAM complete, but does not check for PBO progress.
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

- [ ] Soak for at least 30 minutes with both HT20 APs carrying traffic alongside PPPoE and SQM. Compare `/proc/interrupts`, `dmesg`, `grep MemAvailable /proc/meminfo`, `cat /sys/class/thermal/thermal_zone0/temp` and `hg323dac-maint pon-health` before and after. Check for IRQ storms, stalls, beacon errors, memory pressure, overheating or new flash errors.
- [ ] Record the build, registration outcome, dual-stack reachability, service checks, raw and shaped rates, latency, memory, temperature and final TX state privately. At test end use Section 5 before unplugging or returning to the bench.

### Upstream stall and recovery

- [ ] If provisioned, bring up `voip` only after its zone and routes are ready. Check private SIP DNS, two-way audio and continued WAN connectivity. During the soak take at least three paired samples about eight seconds apart under known upstream traffic. Check the daemon PID and discard the comparison if it restarted. Keep output private.

```sh
dbg=/sys/kernel/debug/rtl9603d-pon
pidof oamd
grep -E '^pbo: us_pool=|^pbo_cnt:' "$dbg/oam_dump"
grep -E '^(signal_detect |rx_sync |oam_up |cnt_032ea8 |tx_safety:)' "$dbg/epon_status"
oamd -s | grep -E '^(state|registered|oam_complete|register_tries) '
hg323dac-maint pon-health
```

- [ ] Suspect a **PBO_US wedge** if `us_tx_sid` and `rpt0` stay frozen while `us_rx_err` rises and `us_pool` climbs (SRAM went from 4 to 13 in the incident). The accompanying `oam_up=0` registration loop showed repeated attempts about every eight seconds. Confirm rising `register_tries`. A registration loop alone can have other causes. The default `us_tx_sid` counter tracks OAM, so check WAN and voice traffic separately. Compare counters modulo 2³² across a wrap. SRAM is a gauge.
- [ ] **Only for a confirmed stall within the authorized outage window**, with stable receive lock, valid temperature and bias, no alarm or trip and local control, try `pbo_diag sdk` once. Otherwise use Section 5. This operation interrupts both directions and leaves the laser setting unchanged on success. A timeout triggers TX cutoff. Never automate retries or clear a trip to continue.

```sh
printf 'sdk\n' > /sys/kernel/debug/rtl9603d-pon/pbo_diag
```

- [ ] On write failure, timeout or trip, go directly to Section 5. On success, start a fresh sample window. Require advancing `us_tx_sid` and `rpt0`, no further error growth, SRAM settling near baseline, `oam_up=1`, `state up`, `registered 1` and `oam_complete 1`. Recheck WAN routes, DNS and any voice service. Roll back if recovery is incomplete or the stall returns.

## 5. Abort and rollback

**Turn TX off first.** If access is lost or TX-off cannot be verified, cut power to the HG323DAC before moving the fiber. Keep it powered off until the saved setting can be checked safely.

```sh
echo 0 > /sys/kernel/debug/rtl9603d-pon/laser
/etc/init.d/oamd stop
uci set hg323dac.pon.laser='0' && uci commit hg323dac
if uci -q get network.voip >/dev/null; then ifdown voip; fi
ifdown wan6
ifdown wan
uci -q get hg323dac.pon.laser
pidof oamd
grep -E 'gpio-(2|4)[[:space:]]' /sys/kernel/debug/gpio
grep -E '^(laser |ben_cfg:|tx_safety:)' /sys/kernel/debug/rtl9603d-pon/epon_status
hg323dac-maint pon-health
```

1. Confirm saved and live `laser=0`, no daemon PID, all uplinks down, both pins high, zero bias and zero TX power. Writing zero clears the safety latch. Investigate any earlier trip before retrying.
2. Power down the HG323DAC. Return the drop to the `DG-GR6011`, power it up and verify household PPPoE, DNS and internet access.
3. Keep diagnostics private. Service rollback requires no flashing. Treat [stock firmware recovery](INSTALLATION.md#8-rollback-to-stock-firmware) as a separate offline task.
