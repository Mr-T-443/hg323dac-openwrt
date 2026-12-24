# Phase 3 Verification — Persistent Single-Slot OpenWrt 6.18.68 on SPI-NAND

**Date:** 2026-12-24  
**CI Build:** GitHub Actions run `51621711888` (commit `1eecd44`, OpenWrt `b4e9ce138397`, Linux `6.18.68`, `mips_24kc_musl`)  
**Flash Mode:** Single-slot persistent layout reusing stock `Phoebus#` `b0` path (`boot` blocks `0–5`, `config` YAFFS2, and top `2.5 MiB` BBT tail untouched; zero bootloader changes).

## 1. CI Build & Artifact Verification

- **Warm CI build time:** `552 s` (`9m 12s`) build step on 4 vCPUs (`65.37%` `ccache` hit rate, `2.29 GB / 10 GB` total cache).
- **`squashfs-sysupgrade.bin`:** `6,369,553 B` (`6.07 MiB`)
  - `CONTROL`: `BOARD=netlink_hg323dac-v41`
  - `kernel`: `3,478,027 B` (`<= 5 MiB`, MD5 `ff1cbcba8877bf3f49bf5eb401e1e094`, legacy LZMA uImage, load/ep `0x80100000`, CRCs OK)
  - `root`: `2,883,588 B` (SquashFS 4.0 LE, MD5 `856fe85d847e530dee5a0495b3ec6808`)
- **`initramfs-kernel.bin`:** `6,167,867 B` (`5.88 MiB`, CRCs OK, `DTB=10,372 B`)
- **Manifest:** `83` packages, **zero OpenSSL**, **zero Python**, **zero `fw3`** (`firewall4`, `nftables-json`, `dnsmasq`, `odhcp6c`, `odhcpd-ipv6only`, `ppp`/`ppp-mod-pppoe`, `ubi-utils`, `mtd`, `uboot-envtools`, `i2c-tools`, `iperf3`, `ethtool`, `dropbear`, `busybox`).

## 2. Final Flash Map (`125 MiB` Allocated + `2.5 MiB` BBT Tail)

| MTD | Offset | Size | Name | Access / Contents |
|---|---|---|---|---|
| `mtd0` | `0x0000000` | `768 KiB` | `boot` | `read-only;` (Bismarck Preloader + U-Boot 2020.01, raw `0x840` ECC) |
| `mtd1` | `0x00c0000` | `128 KiB` | `env` | Writable redundant U-Boot env (`0x4000` / `0x20000`) |
| `mtd2` | `0x00e0000` | `128 KiB` | `env2` | Writable redundant U-Boot env |
| `mtd3` | `0x0100000` | `10.5 MiB` | `config` | `read-only;` (preserves stock `rtkbosa_k.bin` & factory XMLs) |
| `mtd4` | `0x0b80000` | `5 MiB` | `kernel` | Raw legacy LZMA uImage (`Phoebus#` `b0` / `fl_kernel1`) |
| `mtd5` | `0x1080000` | `109 MiB` | `ubi` | Auto-attached `ubi0` (`vol 0`: `rootfs` SquashFS, `vol 1`: `rootfs_data` UBIFS) |
| *(tail)* | `0x7d80000` | `2.5 MiB` | *(BBT)* | Unallocated reserved tail (20 blocks) |

## 3. Write Compatibility & Cold-Reboot Persistence

- **Step 3A (`k0` write proof):** `mtd write /tmp/k.bin kernel` succeeded (`WR_RC=0`), Linux readback MD5 matched `ff1cbcba8877bf3f49bf5eb401e1e094`, `mtd0`–`mtd5` stayed `0/0`, and `Phoebus#` `nand read 0x83000000 0xb80000 0x360000; iminfo 0x83000000` returned `3538944 bytes read: OK` and `Verifying Checksum ... OK`.
- **Step 3B (`ubi` install):** `ubiformat /dev/mtd5 -y` formatted `872` PEBs (`0` bad, `0` corrupted, `20` reserved). `ubi0_0` (`rootfs`, `23` LEBs / `2.7 MiB`) verified MD5 `856fe85d847e530dee5a0495b3ec6808`. `ubi0_1` (`rootfs_data`) expanded across the remaining `825` LEBs (`99.9 MiB` raw / `90.4 MiB` UBIFS).
- **Hands-free cold NAND boots:** Verified across **3 consecutive cold boots** (`procd: - init -` at `~10 s`, UBIFS overlay switched at `9.06 s`, UUID `2360425D-0595-40C8-9488-5D6C16FD3083`). Persistence marker `/etc/hg323-persist-test` (`PERSIST_CHECK_OK`) survived cold reboot #3 and was removed cleanly.
- **U-Boot env:** `sw_active=0`, `sw_commit=0`, `sw_tryactive=2` (reuses stock `b0` path).

## 4. Verified Live NAND Baseline

| Metric | Value |
|---|---|
| Root / Overlay | `/dev/root` SquashFS `/rom`, `/dev/ubi0_1` UBIFS `/overlay` (`90.4M` total, `36.0K` used, `85.7M` avail, `0%`) |
| `ubi0` health | `872` LEBs (`105.5 MiB`), `0` bad PEBs, `20` reserved, `max_ec=1` |
| Memory | `117,828 kB` total, `82,700 kB` free, `62,120 kB` available |
| CPUs / Temp | `4` VPEs online, **`49.0 °C`** (PCIe off — down `8 °C` from `57.0 °C` idle PCIe) |
| MTD `bad/corr` | `boot:0/0`, `env:0/0`, `env2:0/0`, `config:0/0`, `kernel:0/0`, `ubi:0/0` |
| LEDs | `green:power`, `green:status`, `red:indicator` |
| `i2c-0` BOSA (`0x51`) | Temp `~24.8 °C` (`0xd618`), VCC `3.299 V` (`0xe280`), Bias `0.010 mA` (`0x0500`, laser off) |
