# Phase 5 Verification — GUI Router Stack, Live `PONPBO` & EPON Signal Lock

**Date:** 2026-12-25  
**Base Verified Build:** GitHub Actions run `51646675245` (commit `f5fe0fd`, OpenWrt `b4e9ce138397`, Linux `6.18.68`, `mips_24kc_musl`)  
**Default LAN IP:** `192.168.5.1/24` (avoids collisions with `192.168.1.1` / `192.168.3.1`).  
**Scope:** LuCI (`luci-app-onu`, `luci-app-firewall`), `fw4`, `sqm-scripts` + `cake` (`90/90`), `https-dns-proxy` + LuCI, non-NTS `chrony` (IPv4-only LAN NTP), `mosquitto-nossl` + `libwebsockets-mbedtls` (disabled until creds set), `hg323dac-tidy`, `oamd`, and `pon-track`. **FXS and VoIP (`siproxd`, `baresip`, `DUSLIC XS`) are deferred (lowest priority).** Zero OpenSSL, zero Python, zero `fw3`.

## 1. CI Build & Artifact Audit (`f5fe0fd`)

- **`squashfs-sysupgrade.bin`:** `~7.9 MiB` (`kernel` `3,521,056 B` / `3.36 MiB`, `root` `4,718,596 B` / `4.50 MiB`), `sha256sums` OK.
- **Packages:** `133` total (`chrony 4.9-r2`, `firewall4`, `hg323dac-tidy 1.0.0-r1`, `https-dns-proxy 2026.05.06-r1`, `kmod-sched-cake`, `libwebsockets-mbedtls23 5.1.0-r1`, `luci-app-firewall`, `luci-app-https-dns-proxy`, `luci-app-onu 1.0.0-r4`, `luci-app-sqm`, `mosquitto-nossl 2.0.23-r2`, `oamd 24.0-r1`, `onud 1.0.0-r4`, `pon-track 1.0.0-r1`, `sqm-scripts 1.8.0-r1`).
- **Live persistent resources:** `UBIFS (ubi0:1)` `/overlay` `88.5M` total / `83.9M` free (`0%`), `MemAvailable` `71,960–73,460 kB` (`~70.3–71.7 MiB`), all 6 MTDs `0/0` bad/corrected blocks.

## 2. Live Hardware Findings & Verification (Laser Strictly OFF)

1. **`GN25L95` cold-boot DDM (`hwmon1`):**
   - Local `/etc/hg323dac/rtkbosa_k.bin` (`1024 B`, mode `0600`, kept off git) auto-loads via `S98hg323dac-bosa`.
   - Live DDM verified with fiber attached and `laser=0`: `25.195 °C`, `3.299 V`, **`4 uW` (`~-23.8 dBm`) RX**, `curr1=0`, `power1=0`, `gpio-2 tx-disable` `out hi`.
2. **`RTL9607C rev C` `PONPBO` enable fix (`0x1800063c`):**
   - Enabling **only** `BIT(25)` left `BIT(5)` cleared (cold-boot `0x1800063c = 0x00000010`), causing a bus hang on `0x1bf02000` MMIO access (matching `dal_rtl9607c_switch.c` lines `493–526`, which sets **both** `BIT(5)` and `BIT(25)`).
   - Setting **`BIT(5) | BIT(25)`** (`0x02000030`) unlocked `PONPBO` cleanly; runtime `echo 1 > /sys/kernel/debug/rtl9603d-pon/pbo_init` succeeded:
     - `pbo_us_stat=0x00000001` (`init_done=1`), `pbo_ds_stat=0x00000001` (`init_done=1`)
     - `US_CTL=0x07`, `DS_CTL=0x85`, `US_BASE=0x06F00000`, `DS_BASE=0x07F00000`, `US_IO0=0x90101070`, `DS_IO0=0x90081070`
     - `US_DSCCFG=0x1FFF007F`, `DS_DSCCFG=0x1FFF001F`, `pbo_sidvalid0=0x100`, `qmap0=0xff`, `tcont_en=0x1`, `PON_INBW_L=0x00FDA000`
3. **Live EPON signal lock (`epon_init`, `laser=0`):**
   - `sds_cfg=0x0c`, `signal_detect=1`, `rx_sync=1`, `rx_state=0x00000111`, `local_time` running, `disc=4`, **`fec_corr=0`, `fec_uncorr=0`, `crc8=0`**.
4. **Services & defaults:**
   - `uhttpd` (`:80`), `dropbear` (`:22`), `table inet fw4` (`policy drop`, fail-closed), `https-dns-proxy` (`127.0.0.1:5053/5054`, `noresolv=1`, `notrack_dns=0`), `sqm` (`1`, `90000/90000`, `cake`, `flow_offloading=0`), `chronyd` (`0.0.0.0:123` only, `deny ::/0`, `sysntpd` disabled), `mosquitto` (disabled by default, listeners `192.168.5.1:1883/9001`, mode `0600`), `hg323dac-tidy` (`*/15` cron, `OK: MemAvailable=73460 kB`).
5. **Bugs fixed in this commit:**
   - `rtl9603d-pon-regs.h` & `rtl9603d_pon.c`: `RTL9603D_SYSCTL_BLOCK_EN_PKTBUF` now sets and checks **both `BIT(5) | BIT(25)`** in `0x1800063c` (enabling `BIT(5)` then `BIT(25)` before PBO MMIO).
   - `pon_track.c`: fixed use-after-free in `find_gn25l95_hwmon()` (`snprintf(..., de->d_name)` moved before `closedir(d)`) and moved `parse_args()` ahead of sysfs scanning.

## 3. Next Steps

1. Flash the rebuilt image carrying the `BIT(5)|BIT(25)` + `pon-track` fixes (`sysupgrade -n` or `-k` keep config, keeping `/etc/hg323dac/rtkbosa_k.bin` safe), verify `pon-track` prints calibrated `gn25l95` DDM and `pbo_init` works straight from cold boot (`0x00000010` → `0x02000030`).
2. When ready to test live OLT registration (with authorized `epon_mac` staged locally in `/etc/config/hg323dac`, never in git): enable `epon_init`, `pbo_init`, `oamd`, and opt-in `laser=1`, then test PPPoE / IPv6 PD / SQM / DoH / Chrony live over fiber.
