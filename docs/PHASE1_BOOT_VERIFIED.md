# Phase 1 & Initial Phase 2 Verification — HG323DAC (HW V4.1)

**Date:** 2026-12-24  
**CI Build:** GitHub Actions run `51611975833` (commit `5062e27`, OpenWrt `b4e9ce138397`, Linux `6.18.68`, `mips_24kc_musl`)  
**Boot Mode:** Strictly RAM-only (`tftpboot 0x83000000 hg323.bin` + `iminfo` CRC OK + `bootm 0x83000000`). Zero flash writes, erases, `saveenv`, or `setenv` commands were executed.

## 1. CI Build & Artifact Verification

- **Warm CI duration:** `762 s` (`12m 42s`) build step on 4 vCPUs (`dl`, `feeds/packages`, and host+toolchain caches restored; `ccache` seeded `140 MB` for future rebuilds).
- **Image:** `openwrt-realtek-rtl960x-netlink_hg323dac-v41-initramfs-kernel.bin`
  - Size: `5,320,626 B` (`5.07 MiB`) compressed / `13,808,157 B` (`13.17 MiB`) decompressed (`0x80100000`–`0x80e2b21d`)
  - SHA-256: `5e770bc90c6ac3b4a2c15ab49d099362dedf0904984f25d4a6f9a4903639ad7b`
  - Legacy uImage header: `magic=0x27051956`, `hcrc=OK`, `dcrc=OK`, `load=0x80100000`, `ep=0x80100000`, `os=Linux`, `arch=MIPS`, `type=Kernel`, `comp=LZMA`, name `MIPS OpenWrt Linux-6.18.68`
  - Appended DTB: offset `0xd28a80`, `10,141 B` (`netlink,hg323dac-v41`)
- **Manifest:** `58` packages, **zero OpenSSL**, **zero Python** (`busybox 1.38.0-r7`, `dropbear 2026.95-r2`, `ethtool 7.2-r1`, `i2c-tools 4.4-r2`, `iperf3 3.22.2-r1`, `kmod-gpio-button-hotplug 6.18.68-r8`, `libi2c 4.4-r2`, `libmbedtls21 3.6.8-r2`, `mtd 30`, `ubi-utils 2.3.1-r1`, `uboot-envtools 2026.10-r9`).
- **TFTP transfer:** `847.7 KiB/s` (`5,320,626 B`, `3625` blocks @ `blksize=1468`) over `LUNA GMAC` into `0x83000000` (leaves `35.5 MiB` gap above decompressed kernel end).

## 2. Boot, CPU, Caches, Clocks & Memory

- **Machine:** `Netlink HG323DAC v4.1` (`Realtek RTL9607C subtype 11 rev B (6831) SoC with 128 MB`)
- **SMP:** **All 4 VPEs online automatically** (`VPE topology {2,2} total 4`, `0..3` @ `761.03` BogoMIPS, counter warp `4–5` cycles)
- **Caches:** L1 I `64 KiB` (4-way, 32 B), L1 D `32 KiB` (4-way PIPT, 32 B), **L2 `256 KiB` (8-way, 32 B) enabled natively** (no L2-bypass quirk patch required)
- **Clocks:** `CPU 1150 MHz`, `MEM 525 MHz (16 Bit DDR2)`, `LXB 200 MHz`
- **Memory (initramfs RAM boot):** `117,880 kB` `MemTotal`, `91,484 kB` `MemFree`, `67,588 kB` `MemAvailable` (vs stock Linux 3.18's `57,512 kB` `MemTotal` / `15,832 kB` `MemAvailable`). SquashFS flash boot will typically free more RAM once initramfs tmpfs is removed.
- **Boot-to-shell:** `13.6 s` to `root@OpenWrt:~#`, zero panics/oops/errors.
- **Die thermal:** `thermal_zone0` (`cpu-thermal`) steady at `47.0 °C`.
- **Watchdog:** `realtek-otto-wdt` (`0x18003268 = 0xE5400000`), petted cleanly by `procd`.

## 3. SPI-NAND BCH-6/512B OOB Read Compatibility (Proven)

Driver probed cleanly: `spi-nand spi0.0: Fudan Micro SPI NAND was found. 128 MiB, block size: 128 KiB, page size: 2048, OOB size: 64`. All 11 partitions (`boot`..`app`) reported `bad=0`, `corr=0`, `oob_avail=22`, `ecc_str=6`, `step=512`, `fl=0x0` (read-only).

| Partition | OpenWrt 6.18 MD5 vs Stock Linux 3.18 Backup | Result |
|---|---|---|
| `mtd1` (`env`) | `b69777f9585ff5ed5f29778169dc57c5` | **EXACT MATCH** |
| `mtd4` (`k0`) | `b1e5fecc848dbef4eff2a30498249c0b` | **EXACT MATCH** |
| `mtd6` (`k1`) | `e032898d032d20a6ddae6e49902ce282` | **EXACT MATCH** |
| `mtd8` (`framework1`) | `c3884e27e7eb1d425754584f2c306a09` | **EXACT MATCH** |
| `mtd9` (`framework2`) | `b51e643d1ff1a0ff1c254d96ca54749a` | **EXACT MATCH** |
| `mtd2` (`env2`) | Changed by U-Boot auto-rewrite during reboot into `Phoebus#` | Expected |
| `mtd3` (`config`) | Changed by live YAFFS2 `/var/config` writes before reboot | Expected (`bad=0`, `corr=0`) |

- **`fw_printenv` config verified:** Redundant env requires `env_size=0x4000` (`16384 B`, not `0x20000`):
  ```text
  /dev/mtd1 0x0 0x4000 0x20000 1
  /dev/mtd2 0x0 0x4000 0x20000 1
  ```
  Cleanly returned `sw_active=1`, `sw_commit=1`, `sw_tryactive=2`, `sw_version0=V3.2.02-231123`, `sw_version1=V3.2.02-240423` with zero CRC warnings.

## 4. Wired Networking (`rtl960x-gmac` + DSA) & `iperf3`

- **Topology:** `eth0` (`18012000.ethernet`, IRQ `24`, MTU `1508`, RX ring `1024` / TX ring `2048`), DSA bridge `switch` (`lan1` = `PHYAD 0`, `lan2` = `PHYAD 1`), VLAN-filtered interface **`switch.1`** carries untagged LAN traffic (`192.168.1.1/24` default).
- **Physical link:** `lan2` linked cleanly at **`1000Mb/s Full`** (`flow control rx/tx`); `lan1` had no cable attached during this run.
- **ICMP ping (`lan2` -> `switch.1`):** `4/4`, `0%` loss, `0.447 / 0.571 / 0.742 ms` (`min/avg/max`).
- **`iperf3` local TCP termination (single-stream CPU-bound, not switch L2 ceiling):**

| IRQ 24 `smp_affinity` | HOST → ONT (RX) | ONT → HOST (TX) | Retrans (RX/TX) |
|---|---|---|---|
| `CPU0` (`0x1`, default) | `300 Mbps` | `291 Mbps` | `0` / `52` |
| `CPU1` (`0x2`) | `299 Mbps` | `286 Mbps` | `0` / `44` |
| `CPU2` (`0x4`) | `303 Mbps` | `286 Mbps` | `0` / `60` |

- **Post-load counters (`411,307` RX / `412,028` TX packets, `~1.1 GiB`):** `0` errors, `0` dropped, `0` overruns, `0` CRC/align errors, `0` collisions, `dot1dTpPortInDiscards: 19`, steady `47.0 °C`.

## 5. Optical I2C (`GN25L95`) Verified Read-Only

- `i2c-0` (`1b000000.ethernet-switch:i2c@b4 SDA0`) detected `0x30..0x37` and `0x50..0x5f`.
- `0x50` EEPROM reports `VSOLBOB` / `GN25L95` / `1.0`.
- `0x51` raw SFF-8472 DDM (big-endian words): Temp `24.48 °C`, VCC `3.299 V`, Bias `0.010 mA`, TX/RX `0x0000` (laser off, no fiber).

## 6. Remaining Items Before Permanent Flash (Phase 2/3)

1. Confirm `lan1` physical link/label, LED GPIOs (candidates: `gpio0 10` PON, `gpio0 21` LOS), and reset/WPS button GPIOs.
2. Add `/etc/fw_env.config` (`0x4000` env size), explicit `cpu@2..3` DT nodes (cosmetic completeness — all 4 VPEs already boot), LEDs, and `gpio-keys` to `rtl9607_netlink_hg323dac-v41.dts`.
3. Validate SPI-NAND writes on a non-critical secondary/scratch slot (`k0`/`r0`) with rollback intact in `Phoebus#` before adopting the permanent layout (dual-bank safe staging vs single-slot `5 MiB` raw `kernel` + `109 MiB` `ubi`, always keeping `boot` blocks `0–5`, `env`/`env2`, `config`, and the `2.5 MiB` BBT tail protected).
