# 2.4 GHz Wi-Fi Setup Guide (`RTL8192FR` / `hg323dac-wifi24-router.config`)

Concise setup guide for enabling the built-in 2.4 GHz `RTL8192FR` (`IC11`, `10ec:818c`, `pcie1`) AP on **Netlink / V-SOL `HG323DAC` HW V4.1** using [`hg323dac-wifi24-router.config`](../openwrt-port/config/hg323dac-wifi24-router.config).

> **Safety & privacy:** Optical laser TX stays off by default (`laser=0`, `gpio0-2` and `gpio0-4` high). Never commit stock HS XML exports, `r15-8192fe-cal.bin`, MAC addresses, IP addresses, or Wi-Fi passphrases. Note that HW V4.1 has **no physical USB connector** populated (USB drivers are intentionally omitted).

**Related:** [Installation & Recovery](INSTALLATION.md) · [Phase 6 2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md) · [Hardware Notes](HARDWARE_NOTES.md) · [`tools/gen_8192fe_cal.py`](../tools/gen_8192fe_cal.py) · [`tools/test_gen_8192fe_cal.py`](../tools/test_gen_8192fe_cal.py)

---

## 1. What `hg323dac-wifi24-router.config` Includes

- **Hardened release profile:** zero `DEVMEM` (`CONFIG_DEVMEM`, `CONFIG_KERNEL_DEVMEM`, `CONFIG_BUSYBOX_CONFIG_DEVMEM` all off), zero `CONFIG_KERNEL_DEBUG_INFO*`, zero OpenSSL, zero Python, zero legacy `fw3`, zero USB, zero VoIP/FXS, zero `initramfs`.
- **Router stack:** Lean LuCI + `luci-app-onu`, `firewall4`, `sqm-scripts` + `kmod-sched-cake`, dual-stack `https-dns-proxy`, non-NTS `chrony`, `oamd`, `pon-track`, `hg323dac-tidy`, `ubi-utils` (`ubihealthd`), `ethtool`, `iperf3`, C-only `i2c-tools`.
- **Baked 2.4 GHz Wi-Fi:** `kmod-cfg80211=y`, `kmod-mac80211=y`, `kmod-rtl8192fe=y` (`clk_mhz=25` default), `wireless-regdb=y`, `rtl8192fu-firmware=y`, `wpad-basic-mbedtls=y`, `iw=y`. (`kmod-rtl8812fe` 5 GHz stays off.)

---

## 2. Generate Unit-Local Calibration (`r15-8192fe-cal.bin`, Mode `0600`)

`rtl8192fe` refuses to start RF without your unit's `124`-byte `R15C` v1 calibration blob (`-ENOENT` fail-closed). Extract your own stock HS XML from `mtd3` (`config` YAFFS2) strictly offline, then run [`tools/gen_8192fe_cal.py`](../tools/gen_8192fe_cal.py) on your host:

```sh
# Optional host sanity test (synthetic fixtures only)
python3 -m unittest -v tools/test_gen_8192fe_cal.py

# Generate unit-local calibration blob (atomic mode 0600; never commit XML or .bin)
python3 tools/gen_8192fe_cal.py <private-hs.xml> -o <local-cal-dir>/r15-8192fe-cal.bin
ls -l <local-cal-dir>/r15-8192fe-cal.bin   # expect 124 bytes, -rw-------
```

---

## 3. Stage Calibration to `/lib/firmware/rtlwifi/`

After flashing and booting `hg323dac-wifi24-router.config` (see [Installation & Recovery](INSTALLATION.md)):

```sh
# From host (replace <router-ip> and <local-cal-dir> locally)
scp -O <local-cal-dir>/r15-8192fe-cal.bin root@<router-ip>:/lib/firmware/rtlwifi/r15-8192fe-cal.bin

# On router
chmod 0600 /lib/firmware/rtlwifi/r15-8192fe-cal.bin
ls -la /lib/firmware/rtlwifi/rtl8192fufw.bin /lib/firmware/rtlwifi/r15-8192fe-cal.bin
```

`/lib/upgrade/keep.d/hg323dac` preserves `/lib/firmware/rtlwifi/r15-8192fe-cal.bin` across `sysupgrade -v` (without `-n`).

---

## 4. Enable `WPA2-CCMP` AP (`IN`, `CH 6` `HT20` -> `HT40+`)

Start with `HT20` on channel `6` and verify client connectivity before switching to `HT40+` (which runs `HT_SCAN` coexistence checks). Replace `<SSID>`, `<strong-passphrase>`, and optional `<local-mac>` with local values.

### Via UCI
```sh
uci set wireless.radio0.country='IN'
uci set wireless.radio0.channel='6'
uci set wireless.radio0.htmode='HT20'
uci set wireless.radio0.disabled='0'

uci set wireless.default_radio0.mode='ap'
uci set wireless.default_radio0.ssid='<SSID>'
uci set wireless.default_radio0.encryption='psk2+ccmp'
uci set wireless.default_radio0.key='<strong-passphrase>'
# Optional: pin a locally administered unicast MAC (otherwise random local MAC is used)
# uci set wireless.default_radio0.macaddr='<local-mac>'

uci commit wireless
wifi reload
```

Once `HT20` passes client association and throughput checks, test `HT40+`:
```sh
uci set wireless.radio0.htmode='HT40+'
uci commit wireless
wifi reload
```

### Via LuCI
Open **Network -> Wireless**, edit the `802.11bgn` radio:
1. Set **Country Code** to `IN`, **Channel** to `6`, **Width** to `20 MHz` (`HT20`).
2. Under **Interface Configuration**, set **ESSID**, **Mode** = `Access Point`, **Wireless Security** = `WPA2-PSK` (`Force CCMP (AES)`), and a strong passphrase.
3. Click **Save & Apply** and **Enable**. Repeat with `40 MHz` (`HT40+`) once `HT20` is verified.

---

## 5. Verification (`iw`, `debugfs`, `dmesg`)

```sh
iw reg get
iw dev
iw dev <ap-ifname> station dump
cat /sys/kernel/debug/ieee80211/phy0/rtl8192fe/cal
cat /sys/kernel/debug/ieee80211/phy0/rtl8192fe/stats
dmesg | grep -iE 'rtl8192fe|818c|pcie' | tail -n 30
cat /proc/interrupts | grep -iE 'rtl8192fe|pcie|eth0'
```

Expected checks (matching [Phase 6 2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md)):
- `dmesg` confirms `FW v7.3`, `RFE=3`, and `rtl8192fe` bound on `pcie1` (`2.5 GT/s`, live `GIC 57`).
- `cal` reports `cal_loaded: 1`, `lck_ok: 1`, `iqk_ok: 1`.
- `stats` reports `hw_started: 1`, `hw_failed: 0`, `running: 1`, incrementing `bcn_ok`, `tx_bd_err: 0`, `tx_stall: 0`, `tag_err: 0`.
- Default `clk_mhz=25` works directly; only override to `clk_mhz=40` if `LCK`/`IQK` fails on another unit revision.

---

## 6. Thermal & RAM Expectations

- **Live `RTL8192FR` AP baseline** (`CI 51678399506`, `CH 6` `HT20`, laser off): **`46.0 °C`** die temperature, **`63.1 MiB` `MemAvailable`**.
- **Wired-only baseline** ([Phase 5 Verification](PHASE5_VERIFIED.md)): `47.0 °C` idle, `~68.8–70.3 MiB` `MemAvailable`.
- **Critical thermal trip:** `105 °C`. Re-check `cat /sys/class/thermal/thermal_zone0/temp` and `free -m` after 15 minutes of active client load inside the closed enclosure.

---

## 7. Rollback

- **Disable Wi-Fi at runtime (keep wired LAN & PON intact):**
  ```sh
  uci set wireless.radio0.disabled='1'
  uci commit wireless
  wifi down
  ```
- **Revert to wired-only release:** Flash [`hg323dac-wired-router.config`](../openwrt-port/config/hg323dac-wired-router.config) via `sysupgrade -v <wired-sysupgrade.bin>` (leaves `r15-8192fe-cal.bin` unused or removable).
- **Clear unit calibration:** Delete `/lib/firmware/rtlwifi/r15-8192fe-cal.bin` only if retiring Wi-Fi permanently.
