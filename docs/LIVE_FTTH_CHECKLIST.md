# Live 2nd-Floor BSNL FTTH Reconnection Checklist

**Status:** Deferred operator runbook (execute only after active Wi-Fi/CI gates settle).  
**Related:** [Phase 5 Verification](PHASE5_VERIFIED.md) · [Phase 5.5 TX Safety & Root Cause](PHASE5_5_TX_DEBUG.md) · [Installation & Stock Rollback](INSTALLATION.md) · [Phase 6 RTL8812FR Bring-Up](PHASE6_RTL8812FR_BRINGUP.md)

> **Safety rules (read before plugging fiber):**
> - Keep optical TX **OFF** (`laser=0`, `gpio0-2=hi`, `gpio0-4=hi`) while fiber is disconnected.
> - **Never** enable forced continuous-wave (CW) TX on a live FTTH line.
> - **Never** erase/write `mtd0`–`mtd3` or run `saveenv`.
> - Replace placeholders (`<router-ip>`, `<epon-mac>`, `<wan-mac>`, `<pppoe-user>`, `<pppoe-pass>`) locally only; never commit or paste real credentials, MACs, IPs, or LOIDs.

---

## 1. Pre-Flight (Fiber Disconnected)

- [ ] Confirm standby **`DG-GR6011`** is powered off right next to the patch panel for instant physical rollback if BSNL link fails to come up cleanly.
- [ ] Verify off-repo backup of current `/etc/config/` and `/etc/hg323dac/rtkbosa_k.bin` (`0600`), and keep an SSH/serial session open to `<router-ip>`.
- [ ] Confirm safe boot state (laser OFF, both GPIOs high, `tx_safety` unlatched):
  ```sh
  cat /sys/kernel/debug/rtl9603d-pon/status
  hg323dac-maint pon-health
  ```
  - Expect: `laser=0` (UCI and debugfs), `tx_dis_gpio=1` (`gpio0-2` `out hi`), `gpio0_4_dat=1` (`gpio0-4` `out hi`, active-low), `reg17=0x00002a99 cml=1 ttl=1 swing=4`, `tx_safety: tripped=0`.
- [ ] Confirm `gn25l95` DDM loaded cleanly (`curr1_input=0`, `power1_input=0`, `temp1_input` nominal, `dmesg | grep -i gn25l95` clean).
- [ ] Stage authorized EPON MAC (and distinct `wan_mac` if required by ISP) locally with `laser` still `0`:
  ```sh
  uci set hg323dac.pon.mode='epon'
  uci set hg323dac.pon.epon_mac='<epon-mac>'
  uci set hg323dac.pon.wan_mac='<wan-mac>'
  uci set hg323dac.pon.laser='0'
  uci commit hg323dac
  chmod 0600 /etc/config/hg323dac
  ```
- [ ] Check baseline system health before connecting fiber: `free -m`, `cat /sys/class/thermal/thermal_zone0/temp`, `df -h /overlay`.

---

## 2. Fiber Connect -> Controlled `laser=1` & Cutoff Verification

- [ ] Move the FTTH drop patch cleanly from `DG-GR6011` to `HG323DAC` (do **not** force mismatched connector polish). Keep `laser=0`.
- [ ] Initialize PBO + EPON RX-only and verify downstream optical lock:
  ```sh
  echo 1 > /sys/kernel/debug/rtl9603d-pon/pbo_init
  echo 1 > /sys/kernel/debug/rtl9603d-pon/epon_init
  hg323dac-pon-check
  ```
  - Expect: `signal_detect 1`, `rx_sync 1`, `rx_state 0x00000111`, healthy RX power (prior baseline near `-24 dBm`), `fec_uncorr=0`, `crc8=0`, `bias=0`, `power1_input=0`.
- [ ] Verify automatic TX cutoff (`pulse_timeout`) before enabling sustained TX:
  ```sh
  echo 1000 > /sys/module/rtl9603d_pon/parameters/tx_pulse_timeout_ms
  cat /sys/module/rtl9603d_pon/parameters/tx_max_temp_c    # expect 85
  cat /sys/module/rtl9603d_pon/parameters/tx_max_bias_ma   # expect 80
  echo 1 > /sys/kernel/debug/rtl9603d-pon/laser
  sleep 2
  grep -E '^(ben_cfg:|tx_safety:)' /sys/kernel/debug/rtl9603d-pon/epon_status
  ```
  - Expect: `tx_safety: tripped=1 reason=pulse_timeout trips=1`, `tx_dis_gpio=1`, `gpio0_4_dat=1`, `bias_ma=0`, re-enable blocked (`-EPERM`) while tripped.
- [ ] Clear the cutoff latch cleanly and disarm `pulse_timeout` for live operation:
  ```sh
  echo 0 > /sys/kernel/debug/rtl9603d-pon/laser
  echo 0 > /sys/module/rtl9603d_pon/parameters/tx_pulse_timeout_ms
  ```
- [ ] Perform controlled opt-in TX enable and start `oamd`:
  ```sh
  uci set hg323dac.pon.laser='1'
  uci commit hg323dac
  /etc/init.d/oamd restart
  ```

---

## 3. `reg_ack`, `oamd` `OPERATIONAL` & VLAN `202` Dual-Stack PPPoE

- [ ] Confirm EPON registration and CTC OAM reach operational state:
  ```sh
  cat /sys/kernel/debug/rtl9603d-pon/epon_status
  oamd -s
  pon-track -c
  hg323dac-maint pon-health
  ```
  - Expect: `reg_ack` / LLID registered, `oamd -s` reports `state OPERATIONAL`, healthy TX/RX power (`A2[0x6e]=0x00`, `bias` nominal ~`10 mA`, zero `fec_uncorr`, zero `crc8`).
- [ ] Configure VLAN `202` PPPoE (`pon0.202`) + IPv6 PD (`@wan`) locally via LuCI or `/etc/config/network` (`chmod 0600`), then bring WAN up:
  ```sh
  ifup wan
  ifup wan6
  ubus call network.interface.wan status
  ubus call network.interface.wan6 status
  ```
  - Verify both IPv4 PPPoE address + default route and delegated IPv6 prefix/address + default route come up cleanly.
- [ ] Confirm `fw4` active (`nft list tables` shows `table inet fw4`), LAN client IPv4 + IPv6 internet reachability (`ping -c 3` / `ping6 -c 3`).
- [ ] Test inert maintenance commands once online (still manual / not cron-enabled unless desired):
  ```sh
  hg323dac-maint ntp-check
  hg323dac-maint reconnect    # expect "OAM OPERATIONAL and wan UP; nothing to do"
  ```

---

## 4. Services, Throughput, Wi-Fi Coexistence, RAM & Thermal Checks

- [ ] **`chrony` (IPv4 LAN NTP, non-NTS):**
  ```sh
  chronyc tracking
  chronyc sources -v
  ```
  - Expect: synchronised (`Leap status: Normal`), small offset, `sysntpd` disabled, `deny ::/0` intact.
- [ ] **`https-dns-proxy` (DoH):**
  - Confirm `https-dns-proxy` active on local stub ports `5053`/`5054` with `dnsmasq` `noresolv=1`.
  - Verify both IPv4 (`A`) and IPv6 (`AAAA`) lookups resolve from a LAN client with no plaintext upstream leak.
- [ ] **`sqm` / CAKE throughput (raw vs shaped):**
  - Measure baseline raw throughput from a wired LAN client with SQM temporarily disabled (`/etc/init.d/sqm stop`).
  - Re-enable SQM/CAKE (`/etc/init.d/sqm start`, `90000/90000`, `flow_offloading=0`), repeat throughput + loaded ping latency test, and record `tc -s qdisc` stats.
- [ ] **Dual-band Wi-Fi coexistence (skip on wired-only release):**
  - With `phy0` (`RTL8192FR` 2.4 GHz) and `phy1` (`RTL8812FR` 5 GHz non-DFS) active under live FTTH PPPoE/SQM traffic, verify zero IRQ storms (`/proc/interrupts`), zero DMA/beacon stalls (`dmesg`), and steady client throughput.
- [ ] **Memory & thermal soak (15–30 min sustained traffic):**
  ```sh
  free -m
  cat /sys/class/thermal/thermal_zone0/temp
  df -h /overlay
  hg323dac-maint pon-health
  ```
  - Compare `MemAvailable` against Phase 5 baseline (`~68.8–70.3 MiB` wired; expect lower with dual-radio Wi-Fi) and verify die temp stays well below critical (`105 °C`). Confirm zero new MTD/UBI errors.

---

## 5. Abort / Rollback Steps

Execute immediately on optical alarm, sustained `oamd` failure, `fec_uncorr` surge, thermal spike, or prolonged WAN outage:

1. **Force optical TX OFF immediately:**
   ```sh
   echo 0 > /sys/kernel/debug/rtl9603d-pon/laser
   uci set hg323dac.pon.laser='0'
   uci commit hg323dac
   /etc/init.d/oamd stop
   grep -E '^(ben_cfg:|tx_safety:)' /sys/kernel/debug/rtl9603d-pon/status
   ```
   Confirm `tx_dis_gpio=1`, `gpio0_4_dat=1`, `curr1_input=0`, and `power1_input=0`.
2. **Capture sanitized diagnostic snapshot** (store privately; strip MACs/IPs/creds before sharing):
   ```sh
   hg323dac-maint pon-health > /tmp/ftth-abort.txt
   dmesg | tail -n 80 >> /tmp/ftth-abort.txt
   ```
3. **Optional radio shutoff** (if testing dual-band Wi-Fi): `wifi down`.
4. **Restore household service:** disconnect fiber patch from `HG323DAC`, reseat into standby `DG-GR6011`, power on `DG-GR6011`, and verify BSNL FTTH/PPPoE recovers.
5. **Firmware rollback (only if needed):** follow [Installation Guide — Rollback to Stock Firmware](INSTALLATION.md#8-rollback-to-stock-firmware).

---

## 6. Test Record Template (Keep Private If Containing Unit Data)

| Check | Result / Value | Pass? |
|---|---|---|
| Date & commit / CI run | `<date> / <sha> / <run-id>` | — |
| Pre-flight `laser=0`, `gpio0-2`/`gpio0-4` hi, `tx_safety` | `<record>` | [ ] |
| `pulse_timeout` cutoff (~`1 s`) & latch clear | `<record>` | [ ] |
| `rx_state`, RX/TX optical power, `fec_uncorr`, `crc8` | `<record>` | [ ] |
| `reg_ack` & `oamd -s` state | `<record>` | [ ] |
| VLAN `202` PPPoE IPv4 / IPv6 PD | `<record>` | [ ] |
| `chronyc tracking` & `https-dns-proxy` DoH | `<record>` | [ ] |
| Raw vs SQM/CAKE Mbps & loaded ping | `<record>` | [ ] |
| Dual-band Wi-Fi coexistence (or N/A wired) | `<record>` | [ ] |
| `MemAvailable` (idle / load) & die temp (idle / load) | `<record>` | [ ] |
