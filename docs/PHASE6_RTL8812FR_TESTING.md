# Phase 6 — `RTL8812FR` (`5 GHz`, `10ec:f812`, `pcie0`) Live Bench Runbook (`M2b -> M6`)

Use this runbook to stage the opt-in test image, check 5 GHz AP operation and measure client performance. Sections 4–7 cover the original probe, RX and TX milestones. For the current `mac80211` driver, use the [M5 and M6 checks](#8-m5-and-m6-checks) after staging and reviewing the TX safety gates.

> **Safety & privacy baseline:**
> - Optical TX stays strictly OFF (`laser=0`, `gpio0-2` high, `gpio0-4` high, `epon_auto_init=0`).
> - Keep `pcie0` **disabled** in the default DTS (`rtl9607_netlink_hg323dac-v41.dts`). Use the opt-in overlay [`rtl9607_netlink_hg323dac-v41-wifi5-test.dts`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi5-test.dts) strictly for RAM-boot tests.
> - **Never** commit `rtl8812Ffw.bin`, `hg323-8812fe-cal.bin`, HS XML exports, MAC addresses, IP addresses, LOIDs, or credentials. Keep all unit-local files at `chmod 0600`.
> - **Never** erase/write `mtd0`–`mtd3` or run `saveenv`.

**Related:** [RTL8812FR Plan](PHASE6_RTL8812FR_PLAN.md) · [RTL8812FR Checklist (`M1 -> M6`)](PHASE6_RTL8812FR_BRINGUP.md) · [Hardware Notes](HARDWARE_NOTES.md) · [Phase 2 PCIe](PHASE2_VERIFIED.md) · [Phase 5 Baseline](PHASE5_VERIFIED.md) · [Task Tracker](../TASK.md)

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
- **Pass criteria:** Valid `PHYSTS` RSSI from neighboring non-DFS 5 GHz APs, `rx_ok > 0`, `rx_recovery == 0`, zero kernel unaligned traps, and no `eth0` or `pon0` regression.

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

### Recheck startup and beaconing

1. Load `rtl8812fe` with `modprobe`. Check `iw dev` and `iw phy phy1 info` for the 5 GHz radio. Verify the PHY mapping after each reload.
2. Follow the [5 GHz setup guide](WIFI5_SETUP.md) with local credentials. Confirm `AP-ENABLED` in `logread`, check channel width with `iw dev` and inspect the driver stop counters in `dmesg` after bringing down the AP.
3. Repeat after a soft reboot on a build containing `5962fdd` and `f11e0a2`. A stale `0xc078` can survive while the MAC is power-gated (`R_CR=0xeaeaeaea`). The first commit added `ensure_mac_powered_on()` for this case. The second extracted `load_cal_once()` to keep `load_fw_and_cal()` at `CC <= 10`. Both changes still need verification on a rebuilt image.

### Client and dual-band checklist

- [x] The user saw **`HG323_5G_AC80` on a phone** during the channel 36 test.
- [ ] Associate a 5 GHz client and confirm it appears in `iw dev <ap5g-ifname> station dump`. Run `iperf3 -s` on a wired LAN host. From the Wi-Fi client, run `iperf3 -c <wired-host>` and repeat with `-R`. Record both rates and channel width. Keep station identifiers private.
- [ ] Repeat under simultaneous traffic on the `phy0` (2.4 GHz) and `phy1` (5 GHz) APs for 15–30 minutes in the closed enclosure. Check both clients stay connected and record temperature, `MemAvailable` and beacon errors.
- [ ] Add the `dualband-router` overlay selection to `apply-port.sh` and the edition to `weekly-release.yml` after the coexistence test.

---

## 9. Clean Rollback

- **Runtime stop** — Bring down the [5 GHz AP](WIFI5_SETUP.md#7-rollback) before running `modprobe -r rtl8812fe`.
- **Exit RAM-boot test:** Power cycle — persistent SPI-NAND remains untouched.
- **Persistent revert (if ever flashed):** Flash a verified `wired-router` or `wifi24-test` `sysupgrade` image (`pcie0` disabled) and remove unused 5 GHz blobs from `/lib/firmware/rtlwifi/` if desired.
