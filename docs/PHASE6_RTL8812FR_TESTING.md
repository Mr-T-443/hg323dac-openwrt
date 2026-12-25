# Phase 6 — `RTL8812FR` (`5 GHz`, `10ec:f812`, `pcie0`) Live Bench Runbook (`M2b -> M6`)

For the dual-band sysupgrade image, follow the [setup guide](WIFI5_SETUP.md), review the TX safety gates in section 7 and use the [M5 and M6 checks](#8-m5-and-m6-checks). Sections 1–3 cover the separate RAM-boot test image. Sections 4–7 document the original probe, RX and TX milestones.

> **Safety & privacy baseline:**
> - Optical TX stays strictly OFF (`laser=0`, `gpio0-2` high, `gpio0-4` high, `epon_auto_init=0`).
> - Keep `pcie0` **disabled** in the default DTS (`rtl9607_netlink_hg323dac-v41.dts`). Use the opt-in overlay [`rtl9607_netlink_hg323dac-v41-wifi5-test.dts`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi5-test.dts) for `wifi5-test` and `dualband-router` only.
> - **Never** commit `rtl8812Ffw.bin`, `hg323-8812fe-cal.bin`, HS XML exports, MAC addresses, IP addresses other than the documented bench addresses, LOIDs, or credentials. Replace client identifiers with `<CLIENT_MAC>` and keys with `<PSK>` in shared results. Keep all unit-local files at `chmod 0600`.
> - **Never** erase/write `mtd0`–`mtd3` or run `saveenv`.

**Related:** [RTL8812FR Plan](PHASE6_RTL8812FR_PLAN.md) · [RTL8812FR Checklist (`M1 -> M6`)](PHASE6_RTL8812FR_BRINGUP.md) · [Hardware Notes](HARDWARE_NOTES.md) · [Phase 2 PCIe](PHASE2_VERIFIED.md) · [Phase 5 Baseline](PHASE5_VERIFIED.md) · [Task Tracker](../TASK.md) · [`tools/bench_wifi.sh`](../tools/bench_wifi.sh)

---

## 1. Host Pre-Flight — Validate Local Firmware & Generate Unit Calibration

### A. Structural Firmware Check (`tools/verify_rtl8812f_fw.py`)
Run [`tools/verify_rtl8812f_fw.py`](../tools/verify_rtl8812f_fw.py) against your owner-extracted stock `rtl8812Ffw.bin` (never committed; `v3.6` stock `138,976 B` vs `GP3000` `v4.3` `138,840 B` vs `HH71VM` `v3.3` `138,528 B` — do not substitute `rtl8812FfwMP.bin`, signature `0x8822`):

```sh
python3 tools/verify_rtl8812f_fw.py <local-fw-dir>/rtl8812Ffw.bin --cross-check-c
```
- **Pass criteria:** `RTL8812F firmware check: PASS`, `sig_ok=True` (`0x8812`), `DMEM`/`IMEM` (and `EMEM` if present) `size_ok=True`, `even=True`, `in_window=True`, `xor16=OK`, and `cross_check_c: PASS`.
- Prints metadata and `PASS`/`FAIL` only — never dumps payload bytes.

### B. Schema Check & Unit Calibration (`798 B` `F12C` v1)
Validate your offline HS XML first, then generate `hg323-8812fe-cal.bin` (`chmod 0600`) using [`tools/gen_8812fe_cal_check.py`](../tools/gen_8812fe_cal_check.py) and [`tools/gen_8812fe_cal.py`](../tools/gen_8812fe_cal.py):

```sh
python3 tools/gen_8812fe_cal_check.py <private-hs.xml>
python3 tools/gen_8812fe_cal.py <private-hs.xml> -o <local-cal-dir>/hg323-8812fe-cal.bin
ls -l <local-cal-dir>/hg323-8812fe-cal.bin   # expect 798 bytes, -rw-------
```
- Confirm `FAIL=0` on the schema check and `mode=0600` on the generated `798 B` `F12C` v1 record. (Record only key counts/statuses, never raw values.)

---

## 2. Build Opt-In `hg323dac-wifi5-test.config` with `wifi5-test.dts`

[`hg323dac-wifi5-test.config`](../openwrt-port/config/hg323dac-wifi5-test.config) keeps `kmod-rtl8812fe=m` as an opt-in loadable module while preserving the 2.4 GHz baseline. [`apply-port.sh`](../scripts/apply-port.sh) stages the PCIe0 overlay automatically for this profile. It renames the base DTS and rewrites the overlay include in the OpenWrt tree. A manual copy would undo that rewrite.

```sh
# 1. Stage the port and test overlay
./scripts/apply-port.sh <openwrt-dir> hg323dac-wifi5-test.config

# 2. Build initramfs-kernel.bin (RAM-boot test only)
make -C <openwrt-dir> -j"$(nproc)"
```
*(Remember to keep the default `rtl9607_netlink_hg323dac-v41.dts` untouched in git; when measuring isolated `pcie0` thermal draw, also test `&pcie1` disabled vs enabled.)*

Boot the resulting `initramfs-kernel.bin` strictly in RAM at `Phoebus#`:
```text
tftpboot 0x83000000 openwrt-realtek-rtl960x-netlink_hg323dac-v41-initramfs-kernel.bin
iminfo 0x83000000
bootm 0x83000000
```

---

## 3. Stage Firmware & Calibration Offline (`0600`)

The test profile builds `kmod-rtl8812fe` separately (`=m`). Install the matching module package from the same build on the RAM-booted board before using `modprobe`.

```sh
# From host (replace <router-ip> and local dirs)
scp -O <local-fw-dir>/rtl8812Ffw.bin root@<router-ip>:/lib/firmware/rtlwifi/rtl8812Ffw.bin
scp -O <local-cal-dir>/hg323-8812fe-cal.bin root@<router-ip>:/lib/firmware/rtlwifi/hg323-8812fe-cal.bin

# On router
chmod 0600 /lib/firmware/rtlwifi/rtl8812Ffw.bin /lib/firmware/rtlwifi/hg323-8812fe-cal.bin
ls -la /lib/firmware/rtlwifi/rtl8812Ffw.bin /lib/firmware/rtlwifi/hg323-8812fe-cal.bin
```
`/lib/upgrade/keep.d/hg323dac` lists both paths so they can survive persistent `sysupgrade -v` later if desired.

---

## 4. `M2b` — `probe_fw=0` vs. `probe_fw=1` Checks

These historical checks apply only to the M2b probe module. The current driver registers a radio and has no `probe_fw` parameter.

### A. Safe Default Bind (`probe_fw=0`)
```sh
modprobe rtl8812fe
lspci -nn -vv -s 0000:00:01.0
dmesg | grep -iE 'rtl8812|f812|pcie0' | tail -n 30
cat /proc/interrupts | grep -iE 'pcie|rtl8812|gpio'
```
- **Pass criteria:** `10ec:f812` enumerates on `pcie0` (`BAR 2` `64 KiB` MEM; record link speed `2.5` vs `5.0 GT/s`), `rtl8812fe` prints `(probe_fw=0)` and returns `-ENODEV` with **zero MMIO / bus-mastering / firmware activity**. Unload cleanly: `modprobe -r rtl8812fe`.

### B. Opt-In MIPS 3081 FW Boot (`probe_fw=1`, RF/TX Still OFF)
```sh
modprobe rtl8812fe probe_fw=1
dmesg | grep -iE 'rtl8812|f812|FW loaded|pwr_on|fw_load|fence' | tail -n 40
cat /proc/interrupts | grep -iE 'pcie|rtl8812|eth0|gpio'
```
- **Pass criteria:**
  - `dmesg` shows `FW loaded (RF/TX off)` with `ver`/`sub`/`build`/`dmem`/`imem`/`emem` matching `verify_rtl8812f_fw.py`.
  - Zero DDMA errors, zero checksum failures, zero oops/unaligned traps, zero change to `&pon` optical laser pins (`gpio0-2`/`gpio0-4` remain high).
  - Unload cleanly: `modprobe -r rtl8812fe` (confirm `dmesg` shows no `pwr_off` warning and no retained-DMA fence error).
- **Failure check:** If `pwr_on` or `fw_load` fails, confirm `dmesg` reports `res=` / `step=` / `state=` and fails closed cleanly without hanging the bus.

---

## 5. `M2b -> M3` — `pcie0` Thermal Delta Test (`pcie0` Off vs. On)

Compare steady-state SoC die temperatures after **15 minutes idle stabilization** in the closed enclosure:

```sh
cat /sys/class/thermal/thermal_zone0/temp
free -m
```

| State | Expected / Reference |
|---|---|
| `pcie0` off, `pcie1` off (wired-only) | `47.0 °C` idle (`49.0 °C` early persistent check; [Phase 5](PHASE5_VERIFIED.md)) |
| `pcie0` off, `pcie1` on (`RTL8192FR` AP) | `46.0 °C` idle, `63.1 MiB` `MemAvailable` (`CI 51678399506`) |
| Both `pcie0` + `pcie1` on (no wireless drivers) | `57.0 °C` (`+10.0 °C` delta; [Phase 2](PHASE2_VERIFIED.md)) |
| `pcie0` on (`probe_fw=1`, RF/TX off) | Record live delta vs baseline (`critical` trip `105 °C`) |

---

## 6. `M3` — RX-Only Verification

The M3 capture on channel 36 recorded `irq=166 ok=166 crc_bad=0 parse_err=0` with TX off.

```sh
iw reg set <COUNTRY>   # e.g. IN or ETSI
iw dev <ifname> set type monitor
ip link set <ifname> up
iw dev <ifname> set channel 36    # UNII-1 non-DFS (also test CH 149 if permitted)
```
- **Pass criteria:** `rx_ok > 0`, `rx_recovery == 0`, zero kernel unaligned traps, and no `eth0` or `pon0` regression.

---

## 7. `M4` — Non-DFS `20 MHz` Controlled TX Safety Gates

Do **not** enable RF TX or hostapd beaconing until every gate below passes:

1. **`RFE Type 0` verified:** Match stock `3.18.24` logs, RF-switch GPIOs, and `HW_WLAN0_11N_{PA_TYPE,TRSWITCH,TRSWPAPE_C9,TRSWPAPE_CC}` before loading `PHY_REG_PG` / `TXPWR_LMT` tables.
2. **Minimal calibration only:** Checked `LCK` + basic 2T2R Path A/B `IQK` at conservative low power; keep `DPK`, closed-loop `TSSI`, `TxBF`, and `MU-MIMO` **disabled**.
3. **Power clamping:** Enforce `min(unit_cal, regdb_max_eirp, txpwr_lmt_type)` (with `-3 dB` 2-stream/CDD margin where required).
4. **Non-DFS `20 MHz` only:** Start on `UNII-1` (`CH 36/40/44/48`) or `UNII-3` (`CH 149..165` where allowed by `wireless-regdb`). Keep DFS bands (`UNII-2A` `CH 52..64`, `UNII-2C` `CH 100..144`) marked `no-IR` / disabled until radar detection, 60 s CAC, and channel-switch are verified.
5. **Thermal guard:** Log `thermal_zone0` throughout the test; abort immediately if die temp rises unexpectedly.

---

## 8. M5 and M6 checks

### Reference results on the bench

| CI image | Revision | Live result |
|---|---|---|
| `51735513063` | `4674275` | Cold boot registered `phy1`. Startup reported `cal=1`, `irq=31`. Traffic counters were `rx_ok=21 rx_err=0 tx_ok=2` at `45.0 °C`. |
| `51739176508` | `19c0ca5` | After W2 hardening (`73f3f40`), `rmmod rtl8812fe` followed by `modprobe rtl8812fe` completed cleanly. |
| `51741216956` | `5716859` | The `+@DRIVER_11AC_SUPPORT` fix enabled a VHT80 AP on channel 36 (5180 MHz, center 5210 MHz, 20.00 dBm). The board recorded `bcn_ok=47 bcn_err=0 tx_ok=1 rx_err=0 irq=95`, `43.0 °C` and `63.1 MiB` of `MemAvailable`. |

### Dual-band live proof

CI run `51748868730` at `1c1ad13` built the `8.5 MiB` sysupgrade image for [`hg323dac-dualband-router.config`](../openwrt-port/config/hg323dac-dualband-router.config) in `14m 06s`. Its SHA-256 was `4e213adb5c8b50e5f85214249297cb6b8f9da19c3fccbda9430eb2e0e0531c16`.

The manifest included `kmod-rtl8192fe`, `kmod-rtl8812fe`, `wpad-basic-mbedtls`, `wireless-regdb`, `luci-app-onu`, `iw` and `iperf3`. It contained no `libopenssl`, `python3`, USB or FXS packages.

Both configured APs started automatically in about **30 seconds** without manual intervention. `MemAvailable` was `64384 kB` idle and `59892 kB` with a client connected. The die measured `49 °C`. Optical TX stayed off with `laser=0`, `tx_dis_gpio=1`, `gpio0_4_dat=1`, `burst_oe=0` and `tx_dis_oe=0`.

On each band the phone (`<CLIENT_MAC>`) completed Open System authentication, association and the WPA2 four-way handshake (`RSN/CCMP`), then received a `DHCPACK`. Both APs used `HT20` at `20 dBm`. Both station dumps reported `tx_retries=0` and `tx_failed=0`.

| Band and interface | Channel | LAN lease | RX / TX packets at AP | Station readings |
|---|---|---|---|---|
| 2.4 GHz · `phy0-ap0` | 6 | `192.168.5.130` | 1431 / 186 | RX `78.0 MBit/s`, signal `-31 dBm` |
| 5 GHz · `phy1-ap0` | 36 | `192.168.5.203` | 319 / 47 | TX `13.0 MBit/s` (MCS 8) |

The 2.4 GHz AP recorded `bcn_ok=188 bcn_err=0` and an earlier sample of `bcn_ok=5391 bcn_err=0`. The 5 GHz phone answered **4/4** pings with **0% loss** (minimum `6.883 ms`, average `133.8 ms`).

On CI image `51759454801` (`7508a3b`), live testing improved both bands on `HT20`:
- **5 GHz `HT20`:** **`144.4 MBit/s MCS 15 short GI`** (+11× TX bitrate jump vs `13.0 MBit/s` MCS 8).
- **2.4 GHz `HT20`:** **`3.5 ms`** ping, **`-30 dBm`** signal, **`0`** drops.
- **`HT40+`/`VHT80`:** RX **`+50`** OK, but TX remained invisible — root cause traced to `DW5` in `bcn_download_pkt` and management `tx_fill_desc`.

On CI image `51764950633` (`c5b7170`), simultaneous dual-band operation with LuCI loaded on both bands completed cleanly (`MemAvailable: 60392 kB` under load, `64692 kB` idle, `54 °C`, `laser=0`):

| Band | Client / IP | Link & counters | `iperf3 -P 4 -t 10` / Notes |
|---|---|---|---|
| **5 GHz `VHT80` CH 36** | `OnePlus-Pad` (`192.168.5.203`) | `866.7 MBit/s VHT-MCS 9 80MHz short GI VHT-NSS 2`, `bcn_ok=11995`, `bcn_err=67`, `rx_ok=35850 rx_err=0`, `tx_ok=12752`, `rx_drop_misc=520`, `last_rx_rssi=0`, `last_rx_bw=20`, `last_data_dw4=0x0400843f`, `last_data_dw5=0x03000050` | UL `18.1 Mbps` sent / `3.57 Mbps` received (`0.00 Bytes` stalled seconds, `21.6 MB` sent / `6.25 MB` rcvd); DL flat `4.61 Mbps` (`1.05 Mbps × 4` = `6 Mbps` OFDM fallback + no NAPI/A-MPDU + 64-slot ring without `stop_queue`) |
| **2.4 GHz `HT20` CH 6** | `realme-GT-5G` (`192.168.5.130`) | `117.0 MBit/s` RX MCS 14, `last_data_tx_rate=0x13` (MCS 7), `rx_ok=45548 rx_err=0 rx_rdu=8`, `bcn_ok=12002 bcn_err=0`, `tx_bd_err=0`, `tx_stall=0` | `96.3 MB` total (`45.1 MB` RX / `51.2 MB` TX) in 59 s; 1 `agg-tx.c:626` warning |

`/proc/interrupts` during `51764950633`: `eth0` on `CPU1`, **both** `rtl8192fe` (`75,617`) and `rtl8812fe` (`64,344`) on `CPU0`.

Use [`tools/bench_wifi.sh`](../tools/bench_wifi.sh) for repeatable SSH bench runs (`status`, `irq-check`, `pon-safety`, `ab-widths`, `iperf-srv`, `iperf-stop`, `iperf-lan`, `iperf-seq`, `iperf-simul`, `soak`; add `--dry-run` to preview commands). On `60fe22f` (`cc55343`), `rtl8812fe` exports read-only `/sys/kernel/debug/ieee80211/phy1/rtl8812fe/stats` and wires `PHYSTS` RX metadata.

### Channel width comparison

The 5 GHz runs on `1c1ad13` measured counter changes over different intervals.

| Mode | Interval | `rx_ok` | `tx_ok` | `bcn_ok` | `bcn_err` |
|---|---:|---:|---:|---:|---:|
| `VHT80` | 15 s | +19 | +7 | +156 | 0 |
| `HT20` | 10 s | +128 | +10 | +92 | 0 |
| `HT40+` | 10 s | +4 | +0 | +89 | 0 |

Use **HT20** as the reference for client tests. All three modes sent beacons without errors, but HT40+ showed no TX progress and VHT80 received fewer frames even over a longer interval. Reliable wide-channel operation and full AC80 throughput remain open.

### Recheck startup and beaconing

1. On a configured dual-band image, let both APs start without issuing `modprobe` or `wifi reload`. On the separate RAM-boot image, load the installed test module with `modprobe rtl8812fe`. Check the PHY mapping with `iw dev` and `iw phy phy1 info`.
2. Confirm `AP-ENABLED` for both radios in `logread` and check channel width with `iw dev`. On each band, verify the WPA2 handshake and DHCP lease, inspect `iw dev <ap-ifname> station dump` locally and ping the client. Check the driver stop counters in `dmesg` after testing.
3. Repeat after a soft reboot to check recovery from a stale `0xc078` while the MAC is power-gated (`R_CR=0xeaeaeaea`). Record this separately from the automatic startup result.

### Client and dual-band checklist

- [x] Confirm channel 36 VHT80 SSID visibility on a phone (`51741216956`).
- [x] Verify automatic startup of both APs and HT20 client association, DHCP and traffic on each band (`51748868730`).
- [x] Verify CI `51759454801` (`7508a3b`) `HT20` TX bitrate jump (`144.4 MBit/s MCS 15 short GI` on 5 GHz; `3.5 ms` ping / `-30 dBm` / `0` drops on 2.4 GHz).
- [ ] Run `iperf3 -s` on a wired LAN host or use [`tools/bench_wifi.sh`](../tools/bench_wifi.sh) (`iperf-seq` / `iperf-simul`). From a Wi-Fi client on each band, run `iperf3 -c <wired-host>` and repeat with `-R`. Record both rates and channel width. Repeat the 5 GHz comparison (`bench_wifi.sh ab-widths 10`) after fixing `DW5` in `bcn_download_pkt` and management `tx_fill_desc`.
- [ ] Repeat under simultaneous traffic on the `phy0` (2.4 GHz) and `phy1` (5 GHz) APs for 15–30 minutes in the closed enclosure (`bench_wifi.sh soak 900`). Check both clients stay connected and record temperature, `MemAvailable` and beacon errors.

---

## 9. Clean Rollback

- **Runtime stop** — Bring down the [5 GHz AP](WIFI5_SETUP.md#7-rollback) before running `modprobe -r rtl8812fe`.
- **Exit RAM-boot test:** Power cycle — persistent SPI-NAND remains untouched.
- **Persistent revert:** Flash a verified `wired-router` or `wifi24-test` `sysupgrade` image (`pcie0` disabled) and remove unused 5 GHz blobs from `/lib/firmware/rtlwifi/` if desired.
