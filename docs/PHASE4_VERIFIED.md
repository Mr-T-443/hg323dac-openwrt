# Phase 4 Verification — EPON-First XPON Stack on Persistent SPI-NAND

**Date:** 2026-12-24  
**CI Build:** GitHub Actions run `51631086894` (commit `1ddd0aa`, OpenWrt `b4e9ce138397`, Linux `6.18.68`, `mips_24kc_musl`)  
**Boot Mode:** Persistent single-slot SPI-NAND (`kernel` @ `0xb80000` + `109 MiB` `ubi`), upgraded live via `sysupgrade -n -F` after RAM-boot verification & RAM-boot write-guard proof. Optical laser TX remains strictly OFF (`epon_auto_init=0`, `tx-disable` HIGH).

## 1. CI Build & Artifact Audit

- **Warm CI build time:** `425 s` (`7m 05s`) build step on 4 vCPUs (`74.27%` `ccache` hit rate).
- **`squashfs-sysupgrade.bin`:** `6,390,033 B` (`6.09 MiB`, SHA-256 `b5293039402b24125bb0d04d0e239ae774909c9bbf085e437f62905d0fecb872`)
  - `kernel`: `3,500,643 B` (`<= 5 MiB`, legacy LZMA uImage CRCs OK, MD5 `f1a52d962a4a2e380ab56e7b41f60b20`)
  - `root`: `2,883,588 B` (SquashFS LE, MD5 `f06f900a753bef943faa6769bf098ea9`)
- **`initramfs-kernel.bin`:** `6,225,598 B` (`5.94 MiB`)
- **Manifest:** `85` packages, **zero OpenSSL**, **zero Python**, **zero `fw3`** (`oamd 24.0-r1`, `pon-track 1.0.0-r1`, `firewall4`, `nftables-json`, `dnsmasq`, `odhcp6c`, `odhcpd-ipv6only`, `ppp`/`ppp-mod-pppoe`, `ubi-utils`, `mtd`, `uboot-envtools`, `i2c-tools`, `iperf3`, `ethtool`, `dropbear`, `busybox`).
- **DTB verified (`dtc`):** `"realtek,rtl9607c-pon"`, `"semtech,gn25l95"`, single exclusive `tx-disable-gpios` on `&pon`, standalone `pon0` (`port@5`), `pbo-us@6f00000`, `pbo-ds@7f00000`.

## 2. Live Verification (RAM-Boot Guard -> Persistent `sysupgrade`)

1. **RAM-boot smoke test (`hg323-p4-init.bin`):**
   - `rtl9603d-pon 1b040000.pon: RTL9607C PON safe bench probe: SerDes/MAC/PBO init deferred (epon_auto_init=0, laser OFF)`
   - `pon pon0: OMCI port pon0omci0 attached`
   - `mode=epon awake=0 pbo=0 omci=1 pondev=1 epondev=1 (laser OFF)`
   - `gpio0 2` (`tx-disable`) asserted `out hi` (`tx_dis_gpio=1`).
2. **RAM-boot write guard verified:** Running `sysupgrade -n /tmp/sysup.bin` from `tmpfs` refused cleanly (`RC=1`: `running from RAM initramfs; refusing implicit flash write`).
3. **Live persistent flash:** `sysupgrade -n -F /tmp/sysup.bin` wrote `kernel` + `ubi0` (`rootfs` + `rootfs_data`) cleanly and rebooted hands-free straight into Phase 4 on SPI-NAND.

## 3. Verified Persistent Phase 4 State

- **Overlay / UBI:** `UBIFS (ubi0:1)` mounted (`FS size: 103,104,512 B / 98 MiB`, `812` LEBs, `max 823 LEBs`, UUID `CE22D0AD-09EF-4CD7-BA31-20F21AF97F19`).
- **Optical / XPON nodes:** `/dev/pon0epon` (`10, 257`), `/dev/pon0omci0` (`253, 0`), standalone `/sys/class/net/pon0`, `/sys/class/hwmon/hwmon1` (`gn25l95`).
- **RTL9607C OAM/RMA trap verified live:** `oam_en=0x20` (`BIT(5)` = `PORT_PON=5`), `parser=0x0`, `mux=0x0`, `rma02=0x1f`, `sds_cfg=0x1f`.
- **Laser safety verified:** `laser=0`, `auth=0`, `tx_dis_gpio=1`, `dig18=0x000000c0`, `force_ben=0x00000001`.
- **`oamd` & `pon-track`:** `oamd` stays inert until `epon_mac` is configured; `pon-track` runs cleanly (`State: DOWN (oamd stopped)`, `Optical TX: OFF`, `SoC 50.0 C`).
- **Network & Firewall:** `table inet fw4` active, `br-lan` up (`192.168.1.1/24` + IPv6 ULA), `lan2` `1000Mb/s Full`.
- **Cold-boot `GN25L95` finding:** After a cold power cycle (without stock `rtkbosa` having run beforehand), `0-0050/a2` alarm limits/constants (`0x00..0x5f`) read cleanly while live DDM words (`0x60..0x69`) remain `0x00` until `/etc/hg323dac/rtkbosa_k.bin` (`1024 B`, extracted offline from `mtd3:config`) is loaded via `init_from_bin` (`hg323dac-bosa`). Do **not** read unclocked `0x1bf02000` (PBO) or `0x1b700000` (GPON) via raw `devmem` on RTL9607C.

## 4. Next Steps

1. Physical quick checks: `lan1` (`Port_1`) link, front-panel LED labels, `reset`/`wps` press IRQs (`28`/`29`).
2. **Phase 5:** Add LuCI (`luci-app-onu`, `luci-app-firewall`), `siproxd`, SQM/CAKE, `https-dns-proxy`, non-NTS `chrony`, and `mosquitto-nossl` + WebSockets (no OpenSSL).
3. **Live fiber EPON test (when fiber/attenuator attached):** Stage local `/etc/hg323dac/rtkbosa_k.bin` (`init_from_bin` -> verify `hwmon1` live DDM!), verify RTL9607C `SDS_EXT_REG15`/`SDS_REG7`, then test `epon_auto_init=1`, `epon_mac`, and opt-in `laser=1`.
