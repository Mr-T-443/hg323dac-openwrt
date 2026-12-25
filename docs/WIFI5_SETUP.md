# 5 GHz & Dual-Band Wi-Fi Setup Guide (`RTL8812FR` / `hg323dac-dualband-router.config`)

Setup guide for staging and enabling the 5 GHz `RTL8812FR` (`10ec:f812`, `pcie0`, `HAL 8812FE`) radio alongside the built-in 2.4 GHz `RTL8192FR` (`10ec:818c`, `pcie1`) radio on **Netlink / V-SOL `HG323DAC` HW V4.1** using [`hg323dac-dualband-router.config`](../openwrt-port/config/hg323dac-dualband-router.config).

> **Live status** — A phone saw the channel 36 VHT80 AP on `phy1`. The `dualband-router` profile remains opt-in while 5 GHz association, throughput and coexistence with the 2.4 GHz AP on `phy0` await testing. The profile still needs the PCIe0 overlay in `apply-port.sh` and inclusion in `weekly-release.yml`.
>
> Optical laser TX stays off by default (`laser=0`, `gpio0-2` and `gpio0-4` high). Never commit `rtl8812Ffw.bin`, `hg323-8812fe-cal.bin`, `r15-8192fe-cal.bin`, stock HS XML exports, MAC addresses, IP addresses, LOIDs, credentials, or Wi-Fi passphrases. HW V4.1 has **no physical USB connector** populated (USB drivers are intentionally omitted).

**Related:** [2.4 GHz Wi-Fi Setup](WIFI24_SETUP.md) · [Installation & Recovery](INSTALLATION.md) · [Phase 6 RTL8812FR Bring-Up](PHASE6_RTL8812FR_BRINGUP.md) · [Phase 6 RTL8812FR Bench Runbook](PHASE6_RTL8812FR_TESTING.md) · [Phase 6 RTL8812FR Plan](PHASE6_RTL8812FR_PLAN.md) · [Phase 5 Verification](PHASE5_VERIFIED.md) · [Phase 2 PCIe Verification](PHASE2_VERIFIED.md) · [Hardware Notes](HARDWARE_NOTES.md) · [`tools/gen_8812fe_cal.py`](../tools/gen_8812fe_cal.py) · [`tools/gen_8812fe_cal_check.py`](../tools/gen_8812fe_cal_check.py) · [`tools/verify_rtl8812f_fw.py`](../tools/verify_rtl8812f_fw.py) · [`rtl9607_netlink_hg323dac-v41-wifi5-test.dts`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi5-test.dts)

---

## 1. Profile & DTS Staging (`hg323dac-dualband-router.config`)

- **Base & hardened invariants:** Inherits [`hg323dac-wifi24-router.config`](../openwrt-port/config/hg323dac-wifi24-router.config) with zero `DEVMEM` (`CONFIG_DEVMEM`, `CONFIG_KERNEL_DEVMEM`, `CONFIG_BUSYBOX_CONFIG_DEVMEM` off), zero `CONFIG_KERNEL_DEBUG_INFO*`, zero OpenSSL, zero Python, zero legacy `fw3`, zero USB, zero VoIP/FXS, and zero `initramfs`.
- **Retained router stack:** Lean LuCI + `luci-app-onu`, `firewall4` + `luci-app-firewall`, `sqm-scripts` + `kmod-sched-cake` + `luci-app-sqm`, dual-stack `https-dns-proxy` + `luci-app-https-dns-proxy`, non-NTS `chrony`, `oamd`, `pon-track`, `hg323dac-tidy`, `ubi-utils` (`ubihealthd`), `ethtool`, `iperf3`, and C-only `i2c-tools`.
- **Dual-band packages** — The profile adds `CONFIG_PACKAGE_kmod-rtl8812fe=y` to the 2.4 GHz stack. This includes `rtl8812fe.ko` in SquashFS with `AutoProbe`. The [driver package](#21-vht80-support-in-wpad-basic-mbedtls) selects 802.11ac support for `wpad-basic-mbedtls`.
- **DTS staging** — `scripts/apply-port.sh` copies the driver package for both `=y` and `=m`, but only `hg323dac-wifi5-test.config` automatically gets the [PCIe0 overlay](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi5-test.dts). For a local dual-band test build, apply that overlay in the scratch OpenWrt tree only. Rename the base DTS to `rtl9607_netlink_hg323dac-v41-base.dts` and update the copied overlay’s `#include` to match. Keep PCIe0 disabled in the repository’s default DTS.

---

## 2. Non-DFS 5 GHz Channels & `20/40/80 MHz` VHT 2SS Notes

The native `mac80211` driver ([`rtl8812fe_mac80211.c`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c)) exposes **non-DFS 5 GHz channels only** and uses `mac80211` software crypto (`wpad-basic-mbedtls` built with `CONFIG_DRIVER_11AC_SUPPORT=y`, `MFP_CAPABLE`, `SPECTRUM_MGMT`):

| Band | Channels (center MHz) | `20 MHz` | `40 MHz` (`HT40`/`VHT40`) | `80 MHz` (`VHT80`) |
| --- | --- | --- | --- | --- |
| `UNII-1` | `36` (`5180`), `40` (`5200`), `44` (`5220`), `48` (`5240`) | All four | `36/40`, `44/48` | Center `42` (`36–48`) |
| `UNII-3` | `149` (`5745`), `153` (`5765`), `157` (`5785`), `161` (`5805`), `165` (`5825`) | All five (if allowed by `wireless-regdb`) | `149/153`, `157/161` (`165` is `20 MHz` only) | Center `155` (`149–161`, if allowed) |

- **DFS excluded by design:** `UNII-2A` (`52–64`) and `UNII-2C` (`100–144`) are omitted from `r8812f_5g_channels[]` and cannot beacon until hardware radar pulse detection, 60 s CAC, and `cfg80211_radar_event()` channel-switch are implemented and verified.
- **2SS `HT` / `VHT` capabilities:**
  - `HT`: `SUP_WIDTH_20_40`, `SGI_20`, `SGI_40`, 2SS MCS `0–15` (`rx_mask[0..1]=0xff`), A-MPDU `64K`, density `8`.
  - `VHT`: `MAX_MPDU_LENGTH_11454`, `SHORT_GI_80`, `RXLDPC`, **2SS MCS `0–9`** (`rx_mcs_map=tx_mcs_map=0xfffa`).
  - Interface limits: `max_interfaces=2` (`1` AP + `1` STA), `num_different_channels=1`.
- **Bring-up progression:** Validate `VHT20` on channel `36` first, then `VHT40` (`36`/`40`), then `VHT80` (center `42`, or `155` in `UNII-3` where permitted). Always set a matching `country` code (`IN` or `ETSI`); because the vendor `TXPWR_LMT` table lacks an `IN` column, runtime TX power limits depend on `wireless-regdb`.
- **No `debugfs` entries yet:** Unlike `rtl8192fe`, `rtl8812fe_mac80211.c` does not currently export `/sys/kernel/debug/ieee80211/phy1/rtl8812fe/*`; use `iw`, `hostapd`/`logread`, and `dmesg` counters (Section 6).

### 2.1 VHT80 support in wpad-basic-mbedtls

On the image from CI `51735513063`, `hostapd` rejected `ieee80211ac=1` with `unknown configuration item 'ieee80211ac'`. OpenWrt gates `CONFIG_IEEE80211AC` on the hidden `DRIVER_11AC_SUPPORT` symbol. A package must select it for the setting to survive `make defconfig`.

Commit `5716859` added `+@DRIVER_11AC_SUPPORT` to `DEPENDS` in the [rtl8812fe Makefile](../openwrt-port/package/kernel/rtl8812fe/Makefile). Both the test (`=m`) and dual-band (`=y`) profiles now select 802.11ac through `kmod-rtl8812fe`. CI `51741216956` verified `CONFIG_DRIVER_11AC_SUPPORT=y` and `CONFIG_PACKAGE_wpad-basic-mbedtls=y` with no `libopenssl`.

---

## 3. Generate & Validate Local-Only Firmware and `798 B` `F12C` Calibration

Both 5 GHz blobs stay strictly offline (`chmod 0600`, never committed to git). `rtl8812Ffw.bin` is **mandatory** (the driver returns an error if missing). `hg323-8812fe-cal.bin` should always be staged for unit-specific TX power and crystal tuning (if absent or invalid, `rtl8812fe_mac80211.c` leaves `cal=0` and falls back to default crystal/TXAGC register values `0x20`). For 2.4 GHz `radio0`, also generate `r15-8192fe-cal.bin` per [2.4 GHz Wi-Fi Setup](WIFI24_SETUP.md).

```sh
# Optional host-side sanity tests (synthetic fixtures only)
python3 -m unittest -v tools/test_verify_rtl8812f_fw.py
python3 -m unittest -v tools/test_gen_8812fe_cal_check.py
python3 -m unittest -v tools/test_gen_8812fe_cal.py

# 1. Validate owner-extracted stock rtl8812Ffw.bin (never commit)
#    Reference sizes: stock v3.6 = 138976 B, GP3000 v4.3 = 138840 B, HH71VM v3.3 = 138528 B
#    Reject rtl8812FfwMP.bin (signature 0x8822)
python3 tools/verify_rtl8812f_fw.py <local-fw-dir>/rtl8812Ffw.bin --cross-check-c

# 2. Validate unit HS XML schema (read-only; prints counts/statuses only)
python3 tools/gen_8812fe_cal_check.py <private-hs.xml>

# 3. Generate 798-byte F12C v1 calibration record (atomic mode 0600)
#    Defaults: --wlan-index 0 --scalar-base hex
python3 tools/gen_8812fe_cal.py <private-hs.xml> -o <local-cal-dir>/hg323-8812fe-cal.bin
ls -l <local-cal-dir>/hg323-8812fe-cal.bin   # expect 798 bytes, -rw-------
```

Expected host checks:
- `verify_rtl8812f_fw.py` reports `RTL8812F firmware check: PASS` (`sig_ok=True`, `0x8812`, `xor16=OK`) and `cross_check_c: PASS` without printing payload bytes.
- `gen_8812fe_cal_check.py` reports `FAIL=0`.
- `gen_8812fe_cal.py` writes `798` bytes with `mode=0600` (`-rw-------`).

---

## 4. Stage Blobs into `/lib/firmware/rtlwifi/` (Mode `0600`)

Stage both 5 GHz blobs (plus `r15-8192fe-cal.bin` for 2.4 GHz if not already present) onto the booted router:

```sh
# From host (replace <router-ip> and local directory placeholders)
scp -O <local-fw-dir>/rtl8812Ffw.bin root@<router-ip>:/lib/firmware/rtlwifi/rtl8812Ffw.bin
scp -O <local-cal-dir>/hg323-8812fe-cal.bin root@<router-ip>:/lib/firmware/rtlwifi/hg323-8812fe-cal.bin

# On router
chmod 0600 /lib/firmware/rtlwifi/rtl8812Ffw.bin /lib/firmware/rtlwifi/hg323-8812fe-cal.bin
ls -la /lib/firmware/rtlwifi/rtl8192fufw.bin \
       /lib/firmware/rtlwifi/r15-8192fe-cal.bin \
       /lib/firmware/rtlwifi/rtl8812Ffw.bin \
       /lib/firmware/rtlwifi/hg323-8812fe-cal.bin
```

`/lib/upgrade/keep.d/hg323dac` preserves `/lib/firmware/rtlwifi/r15-8192fe-cal.bin`, `/lib/firmware/rtlwifi/rtl8812Ffw.bin`, and `/lib/firmware/rtlwifi/hg323-8812fe-cal.bin` across `sysupgrade -v` (without `-n`).

---

## 5. Sample Dual-Band `/etc/config/wireless`

Confirm which `radio` index maps to `2.4 GHz` vs `5 GHz` on the live board (`iw phy` and `uci show wireless`) before committing, because PCIe probe order assigns `phy0`/`phy1` (`radio0`/`radio1`). Keep the `option path` values generated by OpenWrt `wifi config`.

**Both test SSIDs and passphrases below are placeholders.** Replace them locally and keep all keys, including temporary bench passphrases, out of git.

```text
config wifi-device 'radio0'
	option type 'mac80211'
	option band '2g'
	option channel '6'
	option htmode 'HT20'
	option country 'IN'
	option disabled '0'
	# Keep the board-generated 'option path' or 'option phy' from 'uci show wireless'

config wifi-iface 'default_radio0'
	option device 'radio0'
	option network 'lan'
	option mode 'ap'
	option ssid '<SSID-2G>'
	option encryption 'psk2+ccmp'
	option key '<strong-passphrase-2g>'
	# Optional locally administered unicast MAC:
	# option macaddr '<local-mac-2g>'

config wifi-device 'radio1'
	option type 'mac80211'
	option band '5g'
	option channel '36'
	option htmode 'VHT20'
	option country 'IN'
	option disabled '0'
	# Keep the board-generated 'option path' or 'option phy' from 'uci show wireless'

config wifi-iface 'default_radio1'
	option device 'radio1'
	option network 'lan'
	option mode 'ap'
	option ssid '<SSID-5G>'
	option encryption 'psk2+ccmp'
	option key '<strong-passphrase-5g>'
	# Optional locally administered unicast MAC:
	# option macaddr '<local-mac-5g>'
```

Apply and verify `VHT20` first before stepping up channel width:

```sh
wifi reload

# After VHT20 client association & throughput pass, step up to VHT40 then VHT80:
uci set wireless.radio1.htmode='VHT40'
uci commit wireless && wifi reload

uci set wireless.radio1.htmode='VHT80'
uci commit wireless && wifi reload
```

---

## 6. Verification (`iw phy phy1 info`, `hostapd`, Temperature, `MemAvailable`)

### Live VHT80 result

On the test image from CI `51741216956` (`5716859`), `hostapd` started a 5 GHz AP on `phy1`. **The user confirmed that `HG323_5G_AC80` was visible on a phone.**

```text
channel 36 / 5180 MHz, width: 80 MHz, center1: 5210 MHz, 20.00 dBm
bcn_ok=47 bcn_err=0 tx_ok=1 rx_err=0 irq=95
```

The die temperature was `43.0 °C` with `63.1 MiB` of `MemAvailable`. This confirms beacon transmission and SSID visibility. Follow the [bench runbook](PHASE6_RTL8812FR_TESTING.md) to check association, measure throughput and test both APs under load.

### Checks on your board

```sh
# 1. Regulatory domain, 5 GHz PHY capabilities & active interfaces
iw reg get
iw phy phy1 info
iw dev
iw dev <ap5g-ifname> station dump

# 2. Driver probe, firmware/cal status & hostapd AP startup
dmesg | grep -iE 'rtl8812|f812|rtl8192|818c|pcie' | tail -n 40
logread | grep -iE 'hostapd|wpad|rtl8812fe' | tail -n 40
cat /proc/interrupts | grep -iE 'rtl8812|rtl8192|pcie|eth0'

# 3. Die temperature (millidegrees C) & memory headroom
cat /sys/class/thermal/thermal_zone0/temp
grep -E 'MemTotal|MemAvailable' /proc/meminfo
free -m
df -h /overlay
```

Expected checks:
- `iw phy phy1 info` lists Band 2 (`5 GHz`) non-DFS channels (`36–48`, `149–165`), `HT20/HT40`, `VHT` (`short GI (80 MHz)`, `RX LDPC`, 2SS MCS `0–9`), `AP` and `managed` modes, and `max <= 2`.
- `dmesg` shows `registered rtl8812fe 5GHz mac80211 radio` and `started 5GHz CH36 (cal=1 irq=<n>)` (no `fw bringup failed:` errors). When stopping the interface, `dmesg` prints `stopped (rx_ok=... rx_err=... tx_ok=... bcn_ok=... bcn_err=...)`.
- `logread` confirms `hostapd` reaches `AP-ENABLED` on both radios with zero `unknown configuration item 'ieee80211ac'`, DFS/`no-IR`, or `cfg80211 -EINVAL` warnings.

### Thermal & RAM Reference Baselines

| State | Die Temp (`thermal_zone0`) | `MemAvailable` | Source |
| --- | --- | --- | --- |
| Wired-only (`pcie0` off, `pcie1` off) | `47.0 °C` idle | `~68.8–70.3 MiB` | [Phase 5 Verification](PHASE5_VERIFIED.md) |
| 2.4 GHz AP only (`pcie0` off, `pcie1` on) | `46.0 °C` idle | `63.1 MiB` | [2.4 GHz Wi-Fi Setup](WIFI24_SETUP.md) |
| Both `pcie0` + `pcie1` on (no wireless drivers) | `57.0 °C` idle (`+10.0 °C`) | — | [Phase 2 PCIe Verification](PHASE2_VERIFIED.md) |
| `RTL8812FR` M3 RX-only (`CH 36`, TX off) | `45.0 °C` | `64.2 MiB` | `d653cb1` live bench capture |
| `RTL8812FR` VHT80 AP (channel 36) | `43.0 °C` | `63.1 MiB` | Live test on CI image `51741216956` |
| Dual-radio active AP (`radio0` + `radio1`, closed enclosure) | *Pending M6 soak* (critical trip `105 °C`) | *Pending M6 soak* | Verify after 15–30 min load |

---

## 7. Rollback

- **Disable 5 GHz at runtime (keep wired LAN, PON, and 2.4 GHz active):**
  ```sh
  uci set wireless.radio1.disabled='1'
  uci commit wireless
  wifi down radio1
  # Optional: unload the kernel module (safe once radio1 is down)
  rmmod rtl8812fe
  ```
- **Disable both radios at runtime:**
  ```sh
  uci set wireless.radio0.disabled='1'
  uci set wireless.radio1.disabled='1'
  uci commit wireless
  wifi down
  ```
- **Revert persistently (also powers down `pcie0` PHY):** Flash [`hg323dac-wifi24-router.config`](../openwrt-port/config/hg323dac-wifi24-router.config) (2.4 GHz only, `pcie0` disabled) or [`hg323dac-wired-router.config`](../openwrt-port/config/hg323dac-wired-router.config) (wired only) via `sysupgrade -v <sysupgrade.bin>`.
- **Clear 5 GHz unit-local blobs:** Remove `/lib/firmware/rtlwifi/rtl8812Ffw.bin` and `/lib/firmware/rtlwifi/hg323-8812fe-cal.bin` only if retiring 5 GHz permanently (leave `r15-8192fe-cal.bin` if keeping 2.4 GHz).
