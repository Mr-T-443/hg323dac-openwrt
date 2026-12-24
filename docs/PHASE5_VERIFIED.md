# Phase 5 Verification — GUI Router Stack, Live `PONPBO`, EPON Signal Lock & `pon-track`

**Date:** 2026-12-25  
**Verified Live Build:** GitHub Actions run `51652503189` (commit `95abe8e`, OpenWrt `b4e9ce138397`, Linux `6.18.68`, `mips_24kc_musl`)  
**Prior Baseline:** Run `51646675245` (`f5fe0fd`, cold LuCI/feeds build)  
**Default LAN IP:** `192.168.5.1/24` (avoids collisions with `192.168.1.1` / `192.168.3.1`).  
**Scope:** LuCI (`luci-app-onu`, `luci-app-firewall`), `fw4`, `sqm-scripts` + `cake` (`90/90`), `https-dns-proxy` + LuCI, non-NTS `chrony` (IPv4-only LAN NTP), `mosquitto-nossl` + `libwebsockets-mbedtls` (disabled until creds set), `hg323dac-tidy`, `oamd`, and `pon-track`. **FXS and VoIP (`siproxd`, `baresip`, `DUSLIC XS`) are deferred (lowest priority).** Zero OpenSSL, zero Python, zero `fw3`.

## 1. CI Build & Artifact Audit (`95abe8e` / Run `51652503189`)

- **Build duration:** `14m31s` total (`12m13s` compile step on warm caches); `sha256sums` 7/7 OK.
- **`squashfs-sysupgrade.bin`:** `8,253,713 B` (`7.9 MiB`, `kernel` `3,521,395 B` + `root` `4,718,596 B`, SHA-256 `32303d114ab1e1194caee17246002383b1977b6b78f442fc1b262c0d01795b74`).
- **`initramfs-kernel.bin`:** `7,951,635 B` (`7.6 MiB`).
- **Packages:** `133` total (`chrony 4.9-r2`, `firewall4`, `hg323dac-tidy 1.0.0-r1`, `https-dns-proxy 2026.05.06-r1`, `kmod-sched-cake`, `libwebsockets-mbedtls23 5.1.0-r1`, `luci-app-firewall`, `luci-app-https-dns-proxy`, `luci-app-onu 1.0.0-r4`, `luci-app-sqm`, `mosquitto-nossl 2.0.23-r2`, `oamd 24.0-r1`, `onud 1.0.0-r4`, `pon-track 1.0.0-r1`, `sqm-scripts 1.8.0-r1`). Zero OpenSSL, zero Python, zero `fw3`, zero VoIP/FXS.

## 2. Live Verification on Hardware (`192.168.5.1/24`, Laser Strictly OFF)

Upgraded live via `sysupgrade -v` (keeping config + `/etc/hg323dac/rtkbosa_k.bin` via `/lib/upgrade/keep.d/hg323dac`):

- **Resources & NAND:** `UBIFS (ubi0:1)` `/overlay` `88.5M` total / `83.9M` free (`0%`), `/rom` `4.5M`, `MemAvailable` `~68.8–70.3 MiB`, all 6 MTDs `0/0` bad/corrected blocks, `ubihealthd` running.
- **`GN25L95` cold-boot DDM (`hwmon1`):** `/etc/hg323dac/rtkbosa_k.bin` (`1024 B`, mode `0600`, kept off git) preserved and auto-loaded via `S98hg323dac-bosa` (`25.5 °C`, `3.29 V`, **`4 uW` / `-24.0 dBm` RX**, `curr1=0`, `power1=0`, `gpio-2 tx-disable` `out hi`).
- **Cold-boot `PONPBO` (`0x1800063c`):** `0x00000010` → **`0x02000030`** (`BIT(5) | BIT(25)`, `pktbuf=1`, matching `dal_rtl9607c_switch.c:493-526`), `PBO_INIT_RC=0`, `US_CTL=0x07`/`US_STS=0x01`, `DS_CTL=0x85`/`DS_STS=0x01`, `INBW_L=0x00FDA000`, `pbo_sidvalid0=0x100`, `tcont_en=0x01`.
- **Live EPON RX lock (`epon_init`, `laser=0`):** `sds_cfg=0x0c`, `signal_detect=1`, `rx_sync=1`, `rx_state=0x00000111`, `disc=608`, `pon0 rx 796 (drop 302)`, **`fec_corr=0`, `fec_uncorr=0`, `crc8=0`**.
- **`pon-track` UAF fix:** `-h` (`RC=0`), `-c` (`RC=0`), pre-init & post-init full output (`RC=0`), auto-detecting `hwmon1` (`gn25l95`) cleanly with zero `SIGSEGV`.
- **`eth0` IRQ `24` pinning:** Tested live (`echo 2 > /proc/irq/24/smp_affinity`, `rps_cpus=0`); `CPU1` increments cleanly with `ERR:0`. Persisted via `10-hg323dac-irq` hotplug and `hg323dac-tune`.
- **Services & defaults:** `uhttpd` (`:80`), `dropbear` (`:22`), `table inet fw4` (fail-closed), `https-dns-proxy` (`127.0.0.1:5053/5054`, `noresolv=1`, `notrack_dns=0`), `sqm` (`1`, `90000/90000`, `cake`, `flow_offloading=0`), `chronyd` (`0.0.0.0:123` IPv4-only, `deny ::/0`, `sysntpd` disabled), `mosquitto` (disabled until creds set, `192.168.5.1:1883/9001`, mode `0600`), `hg323dac-tidy` (`*/15` cron), `ubihealthd` (enabled). Unused daemons disabled (`i2c_poe`, `hwmon_fancontrol`, `rtl9607c_sw_commit`, `ustpd`, `packet_steering`, `onud`).
- **Permissions:** `/etc/config/{dropbear,hg323dac,network}`, `/etc/hg323dac/rtkbosa_k.bin`, and `/etc/mosquitto/{mosquitto.conf,passwd}` all mode `0600`.

## 3. Next Steps (Phase 5.5)

1. Stage authorized `epon_mac` (and distinct `wan_mac` if required) locally in `/etc/config/hg323dac` (never commit or log).
2. Run `pbo_init` + `epon_init`, enable opt-in `laser=1` + `oamd`, and verify CTC OAM reaches `OPERATIONAL` with healthy TX/RX power and zero errors in `pon-track`.
3. Configure VLAN `202` PPPoE (dual-stack IPv4 + IPv6 PD) with real credentials locally, verify DoH and `chronyc` sync, and benchmark raw vs. SQM/CAKE `90/90` throughput.
