# Installation, Calibration & Recovery Guide — Netlink / V-SOL HG323DAC (HW V4.1)

End-to-end guide for building, RAM-testing, persistently installing, calibrating, and rolling back OpenWrt (`realtek/rtl960x`, Linux `6.18`, `mips_24kc_musl`) on the **Netlink / V-SOL HG323DAC HW V4.1** (`RTL9607C rev C`, 128 MiB DDR2, 128 MiB **FM25S01A** SPI SLC NAND).

> **Optical & Flash Safety Notice**
> - Optical TX stays **strictly OFF by default** (`laser=0`, `epon_auto_init=0`, `tx_dis_gpio=1` on `gpio0-2`, active-low `tx-power-gpios` OFF on `gpio0-4`).
> - **Never** erase or write `mtd0`–`mtd3` (`boot`, `env`, `env2`, `config`). Blocks `0`–`5` (`boot`) use raw `2048+64` (`0x840`) preloader format with a different ECC layout than blocks `>= 6`.
> - **Never** enable forced continuous-wave (CW) TX on a live FTTH line. Bench TX tests require optical attenuation/termination and a short `tx_pulse_timeout_ms`.
> - GPON (`O1`–`O5`) is untested; this port focuses on **EPON**. FXS/VoIP (`DUSLIC XS`, `siproxd`, `baresip`) are deferred.

## 1. Release Editions

| Edition | Config Fragment | Target Role | Included Stack | Hardening |
|---|---|---|---|---|
| **`wired-router`** | [`hg323dac-wired-router.config`](../openwrt-port/config/hg323dac-wired-router.config) | Full wired router (`192.168.5.1/24`) | LuCI + `luci-app-onu`, `fw4` + `luci-app-firewall`, SQM/CAKE + LuCI, dual-stack `https-dns-proxy` + LuCI, non-NTS `chrony` (IPv4 LAN NTP), `oamd`, `pon-track`, `hg323dac-tidy`, `ubi-utils` (`ubihealthd`), `ethtool`, `iperf3`, C-only `i2c-tools`, `mtd`, `uboot-envtools` (`mosquitto` off by default) | Zero `DEVMEM`, zero debug info, zero OpenSSL/Python/`fw3`/VoIP |
| **`wifi24-router`** | [`hg323dac-wifi24-router.config`](../openwrt-port/config/hg323dac-wifi24-router.config) | Router with 2.4 GHz Wi-Fi (RTL8192FR) | Everything in `wired-router` plus `kmod-rtl8192fe`, `rtl8192fu-firmware`, `wireless-regdb`, `wpad-basic-mbedtls` and `iw` | Same hardening as `wired-router`, with USB and the 5 GHz driver excluded |
| **`dualband-router`** | [`hg323dac-dualband-router.config`](../openwrt-port/config/hg323dac-dualband-router.config) | Router with 2.4 GHz RTL8192FR and 5 GHz RTL8812FR | `wifi24-router` stack plus `kmod-rtl8812fe`, 802.11ac support and the automatically staged PCIe0 overlay | Same hardening as `wifi24-router`. Supply private radio files locally. |
| **`minimal-onu`** | [`hg323dac-minimal-onu.config`](../openwrt-port/config/hg323dac-minimal-onu.config) | Ultra-lean EPON ONU / bridge (`192.168.5.1`, static client IP) | `fw4`, minimal LuCI + `luci-app-onu`, `oamd`, `pon-track`, `ethtool`, C-only `i2c-tools`, `uboot-envtools`, `mtd`, `ubi-utils` (drops `sqm`, `https-dns-proxy`, `chrony`, `mosquitto`, `hg323dac-tidy`, `iperf3`, `ppp`, `dnsmasq`) | Zero `DEVMEM`, zero debug info, zero OpenSSL/Python/`fw3`/VoIP |

Connect over Ethernet at `192.168.5.1`. For both Wi-Fi editions, follow the [2.4 GHz setup guide](WIFI24_SETUP.md) to install the unit's 124-byte `r15-8192fe-cal.bin`. For **`dualband-router`**, also follow the [5 GHz setup guide](WIFI5_SETUP.md) to stage `rtl8812Ffw.bin` and `hg323-8812fe-cal.bin` before enabling the APs. Keep these files private and separate from the optical calibration in Section 6.

**Verified baseline** — Use **HT20 on both bands**, channel 6 on 2.4 GHz and non-DFS channel 36 on 5 GHz where permitted. On [CI image `51748868730` at `1c1ad13`](PHASE6_RTL8812FR_TESTING.md#dual-band-live-proof), both configured APs started automatically and a phone completed WPA2, DHCP and traffic on each. **VHT80 remains experimental** pending the [live width and throughput tests](OPTIMIZATION_BACKLOG.md#dual-band-iperf3-test) on CI image `51759454801`. Keep `laser=0` during Wi-Fi tests.

For initial RAM-only bring-up and low-level register diagnostics, use [`hg323dac-initramfs.config`](../openwrt-port/config/hg323dac-initramfs.config) (not a hardened release image). For Phase 5 local MQTT/WS testing, see [`hg323dac-gui-router.config`](../openwrt-port/config/hg323dac-gui-router.config).

## 2. Prerequisites & Mandatory Backups

1. **Hardware access:**
   - 3.3 V USB-TTL adapter attached to `ttyS0` (`115200 8N1`).
   - Ethernet link from host to `lan2` (GbE port 1).
   - Local TFTP server reachable by `Phoebus#` U-Boot using the board, server and subnet settings from the local `printenv` capture.
2. **Off-device stock backups (do this before any flash write):**
   - Save full read-only dumps of stock `boot` (`mtd0`), `env` (`mtd1`), `env2` (`mtd2`), `config` (`mtd3`), and stock kernel/rootfs slots (`k0`/`r0`/`k1`/`r1`) outside any git repository with `chmod 0600`.
   - Keep `fw_printenv` / `Phoebus# printenv` output private. Never commit unit identifiers or account details.
   - Verify backup checksums (`sha256sum`) and extract your device's own `rtkbosa_k.bin` offline from `mtd3` (`config` YAFFS2) for Section 6.
3. **If using prebuilt GitHub Release images:**
   - Download the image for your edition (for example, `*-wifi24-router-squashfs-sysupgrade.bin`) and the same release's `sha256sums` into an empty directory.
   - Run `sha256sum -c --ignore-missing sha256sums` there and confirm your image is listed as `OK`. The checksum file covers all four weekly editions.

## 3. Building from Scratch

Dependencies on Debian/Ubuntu match [`.github/workflows/build-initramfs.yml`](../.github/workflows/build-initramfs.yml): `build-essential`, `clang`, `ccache`, `flex`, `bison`, `g++`, `gawk`, `gcc-multilib`, `g++-multilib`, `gettext`, `git`, `libncurses-dev`, `libssl-dev`, `python3-setuptools`, `rsync`, `swig`, `unzip`, `zlib1g-dev`, `file`, `wget`, `xz-utils`, `cpio`, `zstd`, and `gh` (used by `scripts/apply-port.sh` when `luci-app-onu` is enabled).

```sh
git clone https://github.com/Mr-T-443/hg323dac-openwrt.git
cd hg323dac-openwrt

# Fetch pinned OpenWrt source (shallow)
mkdir -p openwrt
git -C openwrt init -q
git -C openwrt remote add origin https://github.com/openwrt/openwrt.git
git -C openwrt fetch --depth 1 --no-tags origin b4e9ce1383970bbc50b59e082eefb453ff5f34e3
git -C openwrt checkout -q FETCH_HEAD

# Substitute any release fragment from Section 1 or hg323dac-initramfs.config for RAM testing.
./scripts/apply-port.sh openwrt hg323dac-dualband-router.config
make -C openwrt download -j"$(nproc)"
make -C openwrt -j"$(nproc)"
```

Outputs appear under `openwrt/bin/targets/realtek/rtl960x/` (`*-squashfs-sysupgrade.bin`, `*-initramfs-kernel.bin` when enabled, `.manifest`, and `sha256sums`). Automated weekly builds for all four editions run every Monday at `03:00 UTC` via [`.github/workflows/weekly-release.yml`](../.github/workflows/weekly-release.yml).

## 4. Step 1 — RAM-Only `initramfs` Test (`Phoebus#`)

Always test `initramfs` strictly in RAM first with zero `saveenv`, `setenv`, `nand erase`, or `nand write` commands (see [`PHASE1_BOOT_VERIFIED.md`](PHASE1_BOOT_VERIFIED.md) and [`UBOOT_FINDINGS.md`](UBOOT_FINDINGS.md)):

```text
# At Phoebus# serial prompt (copy initramfs .bin to your TFTP root first)
tftpboot 0x83000000 openwrt-realtek-rtl960x-netlink_hg323dac-v41-initramfs-kernel.bin
iminfo 0x83000000
bootm 0x83000000
```

Loading at `0x83000000` avoids overlapping OpenWrt's decompressed kernel entry at `0x80100000`. Once booted to `root@OpenWrt:~#`:

1. Confirm all 4 VPEs are online (`nproc`), Ethernet link on `lan2` works, and `/sys/kernel/debug/rtl9603d-pon/status` shows `laser=0` and `tx_dis_gpio=1`.
2. Confirm `/etc/fw_env.config` uses the verified `0x4000` redundant env size (not `0x20000`):
   ```text
   /dev/mtd1 0x0 0x4000 0x20000 1
   /dev/mtd2 0x0 0x4000 0x20000 1
   ```
   Test read-only with `fw_printenv sw_active sw_commit sw_tryactive`.
3. Confirm SPI-NAND health (`mtd0`–`mtd5` show `bad=0`, `corr=0` in `dmesg` / `/proc/mtd`). Do **not** run `devmem` against unclocked PBO (`0x1bf02000`) or GPON (`0x1b700000`) regions.

## 5. Step 2 — Persistent Single-Slot SPI-NAND Install

The persistent layout reuses stock `Phoebus#` `b0` boot (`5 MiB` raw `kernel` + `109 MiB` `ubi`) while keeping `boot`, `env`, `env2`, `config`, and the top `2.5 MiB` BBT tail intact (see [`PHASE3_VERIFIED.md`](PHASE3_VERIFIED.md)):

| MTD | Offset | Size | Name | Protection / Contents |
|---|---|---|---|---|
| `mtd0` | `0x0000000` | `768 KiB` | `boot` | **Read-only** (Bismarck Preloader + U-Boot 2020.01, raw `0x840` ECC) |
| `mtd1` | `0x00c0000` | `128 KiB` | `env` | Redundant U-Boot env (`0x4000` env size) |
| `mtd2` | `0x00e0000` | `128 KiB` | `env2` | Redundant U-Boot env |
| `mtd3` | `0x0100000` | `10.5 MiB` | `config` | **Read-only** (preserves stock `config` YAFFS2 & calibration) |
| `mtd4` | `0x0b80000` | `5 MiB` | `kernel` | Raw legacy LZMA uImage (`Phoebus#` `b0` / `fl_kernel1`) |
| `mtd5` | `0x1080000` | `109 MiB` | `ubi` | Auto-attached `ubi0` (`rootfs` SquashFS + `rootfs_data` UBIFS) |
| *(tail)* | `0x7d80000` | `2.5 MiB` | *(BBT)* | Unallocated reserved tail (20 erase blocks) |

### First-Time Flash from Verified RAM Boot

The board's `sysupgrade` hook intentionally **refuses implicit writes when running from RAM `tmpfs`** (safety guard). After confirming backups and verifying `sha256sum`:

1. Extract `kernel` from the `sysupgrade.bin` tar archive on your host or `/tmp` and verify it is `<= 5 MiB`, then write **only** `kernel` (`mtd4`) first and validate `iminfo` from `Phoebus#` to prove BCH-6/512B write compatibility:
   ```sh
   # Inside OpenWrt RAM boot after transferring sysupgrade.bin to /tmp/sysup.bin
   tar -xOf /tmp/sysup.bin 'sysupgrade-netlink_hg323dac-v41/kernel' > /tmp/k.bin
   md5sum /tmp/k.bin
   mtd write /tmp/k.bin kernel
   ```
   Reboot to `Phoebus#` and verify read-back:
   ```text
   nand read 0x83000000 0xb80000 0x500000
   iminfo 0x83000000
   ```
   Confirm `Verifying Checksum ... OK` before proceeding.
2. Boot back into RAM `initramfs`, verify `sysupgrade -n /tmp/sysup.bin` triggers the RAM-boot guard cleanly, then flash persistently with `-F` (or explicitly format `mtd5` with `ubiformat /dev/mtd5 -y` and create `rootfs`/`rootfs_data`):
   ```sh
   sysupgrade -n -F /tmp/sysup.bin
   ```
3. Wait ~45–60 s for UBIFS formatting on first boot. Default LAN address is **`192.168.5.1/24`** (on `minimal-onu`, `dnsmasq` is omitted — assign an unused static host address in the same subnet to reach SSH/LuCI).

### Subsequent Upgrades (Already on Persistent NAND)

- Preserve UCI config and local calibration files (`/etc/hg323dac/rtkbosa_k.bin` and any installed `r15-8192fe-cal.bin`, `rtl8812Ffw.bin` and `hg323-8812fe-cal.bin` under `/lib/firmware/rtlwifi/`) via `/lib/upgrade/keep.d/hg323dac`:
  ```sh
  sysupgrade -v /tmp/sysup.bin
  ```
- Clean factory reset to new edition defaults (back up all local calibration files off-device first, as `-n` wipes `/overlay`):
  ```sh
  sysupgrade -n /tmp/sysup.bin
  ```

## 6. Step 3 — Stage Local `GN25L95` Calibration (`rtkbosa_k.bin`)

After a cold power cycle, the Semtech `GN25L95` BOSA reports `0x00` for live DDM words (`A2[0x60..0x69]`) until its `1024`-byte factory calibration blob is loaded into RAM tables. Calibration files are unique to each unit and are **never** distributed in firmware or git.

1. Offline on your host, extract `rtkbosa_k.bin` (`1024` bytes) from your own stock `mtd3` (`config` YAFFS2) dump.
2. Copy it securely to the router and restrict permissions:
   ```sh
   mkdir -p /etc/hg323dac
   chmod 0700 /etc/hg323dac
   # Transfer your local 1024-byte rtkbosa_k.bin here
   chmod 0600 /etc/hg323dac/rtkbosa_k.bin
   wc -c /etc/hg323dac/rtkbosa_k.bin   # must print 1024
   ```
3. Run `/etc/init.d/hg323dac-bosa start` (enabled automatically at boot as `START=98`). It feeds the file to `/sys/kernel/debug/i2c/i2c-0/0-0050/init_from_bin` with laser still OFF.
4. Verify live DDM readings appear under `/sys/class/hwmon/hwmon*` where `name` is `gn25l95` (`temp1_input`, `in0_input`, `power2_input` when fiber is attached; `curr1_input=0` and `power1_input=0` while laser is OFF).
5. `/lib/upgrade/keep.d/hg323dac` keeps `/etc/hg323dac/rtkbosa_k.bin` across `sysupgrade -v` (without `-n`).

## 7. Step 4 — Authorized EPON MAC & Opt-In Laser TX

For the upstairs BSNL test, follow the [live FTTH checklist](LIVE_FTTH_CHECKLIST.md) for pre-plug checks and rollback. Keep optical TX **OFF** until the fiber is connected and you have confirmed your ISP-authorized parameters and downstream lock.

- **`gpio0-2` (`tx-disable-gpios`, active-high):** physical `1` = laser OFF, `0` = released. Owned exclusively by `&pon` (`GPIOD_OUT_HIGH` at boot).
- **`gpio0-4` (`tx-power-gpios`, active-low):** physical `1` = TX power rail OFF, `0` = ON. Enabled only inside `sds_enable_laser()` and disabled immediately by `sds_keep_laser_off()` and safety cutoffs (see [`PHASE5_5_TX_DEBUG.md`](PHASE5_5_TX_DEBUG.md)).

1. Use a private editor to set the authorized `epon_mac` and any required `wan_mac` in `/etc/config/hg323dac`. Keep the saved setting at `laser=0` throughout staging.
   ```sh
   uci set hg323dac.pon.mode='epon'
   uci set hg323dac.pon.laser='0'
   uci commit hg323dac
   chmod 0600 /etc/config/hg323dac
   ```
2. Verify DS RX lock with laser still OFF (when fiber is connected):
   ```sh
   echo 1 > /sys/kernel/debug/rtl9603d-pon/pbo_init
   echo 1 > /sys/kernel/debug/rtl9603d-pon/epon_init
   cat /sys/kernel/debug/rtl9603d-pon/epon_status
   ```
   Confirm `signal_detect 1`, `rx_sync 1`, `rx_state 0x00000111`, and healthy `gn25l95` DDM.
3. Only after verifying fiber termination, opt in to TX and start `oamd`:
   ```sh
   # Leave this test opt-in uncommitted so a reboot returns to laser=0.
   uci set hg323dac.pon.laser='1' && /etc/init.d/oamd restart
   pon-track
   ```
   On `wired-router`, `wifi24-router` and `dualband-router`, configure your ISP's VLAN on `pon0` and PPPoE settings locally via LuCI or `/etc/config/network` (`chmod 0600`), then verify dual-stack routing, `https-dns-proxy`, and `chronyc tracking`.
4. To immediately kill optical TX at any time:
   ```sh
   echo 0 > /sys/kernel/debug/rtl9603d-pon/laser
   /etc/init.d/oamd stop
   uci set hg323dac.pon.laser='0'
   uci commit hg323dac
   ```

## 8. Rollback to Stock Firmware

Always keep your original `mtd0`–`mtd3` and stock `k0`/`r0`/`k1`/`r1` dumps off-device.

1. Interrupt boot at `Phoebus#` over serial (`115200 8N1`).
2. Leave `mtd0`–`mtd3` untouched. Check the current boot slot against the original `printenv` capture. Stop if the saved boot settings would select an unrestored slot.
3. Restore your saved stock kernel and rootfs partitions via TFTP (`tftpboot 0x83000000 <backup-file>` followed by `nand erase <offset> <size>` and `nand write 0x83000000 <offset> <size>` using the exact partition offsets from your saved stock `mtd list` / `printenv` capture).
4. Verify the restored images against the backups before rebooting. Do not run `saveenv` or change the boot environment.

## 9. Troubleshooting

### `GN25L95` Table 2 / `PW2` / Cold-Boot DDM Issues
- Check `dmesg | grep -i gn25l95` after running `/etc/init.d/hg323dac-bosa start`.
- `init_from_bin` refuses files whose size is not exactly `1024` bytes or where `T2[0xc7]` is `0xff` or lacks `PERSIST_OFF` (`0x03`).
- **`T2[0xc7] read back ff (b1=...)` or `T2[0xb1] read back ff`:** Table 2 remained locked or the `PW2` bytes (`buf[0x24d..0x250]`, written to `T2[0xcd..0xd0]`) were rejected. Verify your dump came from the exact unit's `mtd3` (`config`) partition.
- **Cold-boot blank Table 2 quirk:** On a cold power cycle, `GN25L95` Table 2 RAM is blank (`T2[0xcd..0xd0]=00 00 00 00`), so default `0xffffffff` (or `0x00000000`) unlocks Table 2. Overwriting the latch with calibration `PW2` before loading Table 2 re-locks it (`c7=0xff`, `b1=0xff`), causing `init_from_bin` to fail, `hwmon1` DDM to read all zeros, and RX to stay in LOS until unlocked properly.
- **`T2[0xb7] stayed 00 unexpectedly`:** Write/unlock did not latch into Table 2 RAM. Keep `laser=0` and re-check I2C bus wiring / `init_from_bin` status before retrying.

### `tx_safety` Latch Tripped
Check `/sys/kernel/debug/rtl9603d-pon/status` (or `epon_status`) for the `ben_cfg:` and `tx_safety:` lines:
- Automatic cutoffs trigger on `thermal_alarm` (`>= 85 °C`), `bias_overcurrent` (`>= 80 mA`), optional `pulse_timeout` (`tx_pulse_timeout_ms`), `init_error`, and `pbo_init_timeout`.
- While `tripped=1`, enabling `laser` or writing `force0`/`auto` to `tx_dis` returns `-EPERM`.
- Investigate the root cause first (cooling, calibration, fiber termination, init logs). To reset the latch **while keeping the laser OFF**:
  ```sh
  echo 0 > /sys/kernel/debug/rtl9603d-pon/laser
  ```
- Re-check `tx_safety:` shows `tripped=0 reason=none` and healthy `temp_mc`/`bias_ma` before re-authorizing TX.

### Opt-In Maintenance Helper (`hg323dac-maint`)
[`hg323dac-maint`](../openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint) is installed at `/usr/sbin/hg323dac-maint` and is **inert by default** (never added to cron automatically):
- `hg323dac-maint pon-health`: Read-only snapshot of UCI `laser`, `ben_cfg:` / `tx_safety:`, `gn25l95` DDM, `oamd -s`, and `pon-track -c`. Never enables TX.
- `hg323dac-maint ntp-check`: Queries `chronyc tracking`; safely skips when offline/no default route and triggers `burst 4/4` + `makestep` only when out of sync (`> 0.5 s` or `Not synchronised`).
- `hg323dac-maint reconnect`: Restarts `oamd` / runs `ifup wan` with lockdir and `15..300 s` exponential backoff; strict safe no-op if `hg323dac.pon.laser!=1`, `tx_safety` is tripped, or `epon_mac` is unset. Leave this helper unscheduled. It expects `state OPERATIONAL` while the bundled daemon reports `state up`, so it can interrupt a healthy session.

### Related Docs
- [`PHASE1_BOOT_VERIFIED.md`](PHASE1_BOOT_VERIFIED.md) · [`PHASE3_VERIFIED.md`](PHASE3_VERIFIED.md) · [`PHASE4_VERIFIED.md`](PHASE4_VERIFIED.md) · [`PHASE5_VERIFIED.md`](PHASE5_VERIFIED.md) · [`PHASE5_5_TX_DEBUG.md`](PHASE5_5_TX_DEBUG.md) · [`UBOOT_FINDINGS.md`](UBOOT_FINDINGS.md) · [`../README.md`](../README.md)
