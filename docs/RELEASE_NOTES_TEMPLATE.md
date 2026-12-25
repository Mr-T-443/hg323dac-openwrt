# HG323DAC v4.1 OpenWrt Release Notes — `<TAG>` (`<YYYY-MM-DD>`)

OpenWrt build for **Netlink / V-SOL HG323DAC HW V4.1** (`RTL9607C rev C`, `realtek/rtl960x`, **EPON-focused; GPON untested**).

## Editions

| Edition | Config | Highlights |
|---|---|---|
| **`wired-router`** | `hg323dac-wired-router.config` | `fw4`, LuCI + `luci-app-onu`, SQM/CAKE, `https-dns-proxy`, non-NTS `chrony`, `oamd`, `pon-track`, `ubi-utils` |
| **`wifi24-router`** | `hg323dac-wifi24-router.config` | `wired-router` + 2.4 GHz `kmod-rtl8192fe`, `rtl8192fu-firmware`, `wireless-regdb`, `wpad-basic-mbedtls` |
| **`dualband-router`** | `hg323dac-dualband-router.config` | `wifi24-router` + 5 GHz `kmod-rtl8812fe` (`&pcie0` overlay, `DRIVER_11AC_SUPPORT=y`), zero USB |
| **`minimal-onu`** | `hg323dac-minimal-onu.config` | Lean EPON ONU / bridge with `fw4`, minimal LuCI + `luci-app-onu`, `oamd`, `pon-track`, `mtd`/`ubi-utils` |

## Verify Checksums Before Flashing

Single edition:
```sh
sha256sum -c --ignore-missing sha256sums
```

All editions:
```sh
sha256sum -c sha256sums
```

## Local Calibration & Radio Firmware Staging (Never Bundled)

No vendor firmware or unit-specific calibration blobs are stored in git or release images. Extract locally from your own unit and stage with `chmod 0600`:

- **Optical BOSA calibration:** `/etc/hg323dac/rtkbosa_k.bin` (`1024 B`, `0600`) — loaded read-only at boot by `hg323dac-bosa`.
- **2.4 GHz radio calibration (`wifi24-router` / `dualband-router`):** `/lib/firmware/r15-8192fe-cal.bin` (`0600`) — see [2.4 GHz Wi-Fi Setup](WIFI24_SETUP.md).
- **5 GHz radio FW & calibration (`dualband-router`):** `/lib/firmware/rtl8812Ffw.bin` and `/lib/firmware/hg323-8812fe-cal.bin` (`0600`) — see [5 GHz Wi-Fi Setup](WIFI5_SETUP.md).

## Optical & Hardening Defaults

- Optical TX is **strictly OFF by default** (`laser=0`, `epon_auto_init=0`, `tx-disable-gpios` `gpio0-2` `ACTIVE_HIGH`, `tx-power-gpios` `gpio0-4` `ACTIVE_LOW`).
- Zero `CONFIG_DEVMEM` / `CONFIG_KERNEL_DEVMEM`, zero `CONFIG_KERNEL_DEBUG_INFO`, zero `libopenssl`, zero `python3`, zero legacy `fw3`, zero VoIP/FXS.
- Optional VoIP / SIP QoS setup is documented separately in [VoIP / SIP Setup](VOIP_SIP_SETUP.md).

## Known Limitations

- GPON mode is untested; EPON focus only.
- 5 GHz `rtl8812fe` supports non-DFS channels only (`36..48`, `149..165`); `HT20` is live-verified and `VHT80` wide-channel testing continues (see [5 GHz Wi-Fi Setup](WIFI5_SETUP.md)).
- Do not enable `laser=1` without a valid local `rtkbosa_k.bin` and verified fiber termination.

## Rollback & Recovery (`mtd0..3` Untouched)

Stock bootloader and factory partitions (`mtd0`–`mtd3`) are **never modified** by these images or maintenance scripts.

1. Keep backup copies of `mtd0`–`mtd3` offline before first install (see [Installation Guide](INSTALLATION.md)).
2. To revert persistently, flash the previous verified `sysupgrade.bin` via `sysupgrade -v <sysupgrade.bin>` or fall back to RAM-booting an initramfs image via U-Boot TFTP.
