# Phase 2 Verification — Netlink HG323DAC (HW V4.1)

**Date:** 2026-12-24  
**CI Build:** GitHub Actions run `51616894667` (commit `56d4195`, OpenWrt `b4e9ce138397`, Linux `6.18.68`, `mips_24kc_musl`)  
**Boot Mode:** Strictly RAM-only (`tftpboot 0x83000000 hg323-p2.bin` + `iminfo` CRC OK + `bootm 0x83000000`). Zero flash writes, erases, `saveenv`, or `setenv` commands were executed.

## 1. CI Build Speed & Artifact Audit

- **Warm build time:** **`180 s` (`3m 00s`)** build step (`5m 13s` total job) on 4 vCPUs with `dl` (`657 MB`), `feeds/packages` (`32 MB`), host+toolchain (`1.39 GB`), and `ccache` (`140 MB`, `9,192 / 15,640` = **`58.77%` hit rate**). Total cache footprint: `2.22 GB / 10 GB`.
- **Image:** `openwrt-realtek-rtl960x-netlink_hg323dac-v41-initramfs-kernel.bin`
  - Size: `5,320,467 B` (`5.07 MiB`) compressed / `13.17 MiB` decompressed (`0x80100000`–`0x80e2b48c`)
  - SHA-256: `37aa6e1ca5123d449a413487174f4f7844d1d137e003de5d572703dbfce2817c`
  - Legacy uImage header OK (`load=0x80100000`, `ep=0x80100000`, LZMA), DTB `10,764 B` (`gpio-leds`, `gpio-keys`, `led-pon`, `led-los`, `reset`, `wps`, all 11 MTDs `read-only;`).
  - Manifest: `58` packages, **zero OpenSSL**, **zero Python**.
- **TFTP boot:** `835.9 KiB/s` (`3625` blocks @ `blksize=1468`), boot-to-shell **`14.2 s`**, zero panics/oops.
- **Memory:** `117,876 kB` `MemTotal`, `92,248 kB` `MemFree`, `68,372 kB` `MemAvailable`.

## 2. Verified Hardware Bring-Up Results

### A. Redundant U-Boot Environment (`/etc/fw_env.config`)
Auto-provisioned via `99-hg323dac` uci-default (`0x4000` env size, `0x20000` erase sector on `mtd1`/`mtd2`). `fw_printenv` succeeded out of the box with zero CRC warnings:
- `sw_active=1`, `sw_commit=1`, `sw_tryactive=2`
- `sw_version0=V3.2.02-231123`, `sw_version1=V3.2.02-240423`

### B. LEDs & `gpio-keys` Buttons
Registered cleanly in sysfs and GPIO debugfs (optical TX pins `gpio0 2`, `gpio0 4`, `gpio1 30` and SLIC reset `gpio0 28` untouched):
- LEDs: `/sys/class/leds/green:power` (`gpio1 28`), `green:status` (`gpio0 10`), `red:indicator` (`gpio0 21`) — all active-low outputs.
- Keys (`gpio-button-hotplug`): `reset` (`gpio1 5`, IRQ `28`, active-low) and `wps` (`gpio1 2`, IRQ `29`, active-low). *(Physical front-panel press/visual check remains recommended once case is open/in view.)*

### C. Both PCIe Wi-Fi Radios Enumerated Cleanly!
Enabled via `realtek,rtl9607c-pcie` + `rtl9607c-vb.dtsi` `revB` PHYs:
- **`pcie0` (`18b20000.pcie`, reset `gpio1 8` = GPIO 40):** `0000:00:00.0` (`10ec:8196` Root Port) -> **`0000:00:01.0` (`10ec:f812`, `RTL8812FE` 5 GHz)**, BAR 2 `mem 0x1a000000-0x1a00ffff`, BAR 0 `io 0x1000-0x10ff`.
- **`pcie1` (`18b00000.pcie`, reset `gpio1 7` = GPIO 39, `2.5 GT/s`):** `0001:00:00.0` (`10ec:8196` Root Port) -> **`0001:00:01.0` (`10ec:818c`, `RTL8192F` 2.4 GHz)**, BAR 2 `mem 0x19000000-0x1900ffff`, BAR 0 `io 0x11000-0x110ff`.
- **Thermal observation:** Die temp rose from **`47.0 °C` -> `57.0 °C` (+10 °C)** with both PCIe Wi-Fi radios powered up without wireless drivers. Consider keeping `pcie0`/`pcie1` disabled in headless/wired-only builds until Wi-Fi drivers are integrated.
- **IRQ note:** Both endpoints currently show `irq=255` prior to driver `pci_enable_device()`; revisit `interrupt-map` in Phase 6 (Wi-Fi research).

### D. SPI-NAND BCH-6/512B & Optical I2C
- All 11 read-only partitions (`boot`..`app`): **`bad=0`, `corr=0`, `oob_avail=22`, `ecc=6/512`**.
- OpenWrt `b4e9ce13`'s `022-v7.0-mtd-nand-realtek-ecc-relax-OOB-size-check-to-minimum.patch` explicitly documents **Netlink HG323DAC** (`24 B` free OOB + `40 B` BCH-6 parity), matching our `Phoebus#` `nand dump.oob` captures verbatim.
- `i2c-0` `GN25L95` (`0x51` big-endian SFF-8472 words read via SMBus little-endian `i2cget w`): `0xca1c -> 0x1cca` (`28.79 °C`), `0x3081 -> 0x8130` (`3.307 V`), `0x0600 -> 0x0006` (`0.012 mA` bias, laser off).

### E. Ethernet PHY IDs
- Both `lan1` (`user_mii:00`, `PHYAD 0`) and `lan2` (`user_mii:01`, `PHYAD 1`) report internal PHY ID `0x001cc981`.
- `lan2` verified `1000Mb/s Full` (`300/291 Mbps` single-stream `iperf3`, `0` errors/drops) in Phase 1. *(Plug cable into `Port_1` to confirm `lan1` link physically.)*
