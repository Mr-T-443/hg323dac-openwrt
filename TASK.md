# HG323DAC (RTL9607C) OpenWrt Port — Live Task Tracker

Updated as work progresses. `[x]` = done & verified, `[ ]` = pending. Active work is marked with `-`.

**Board:** Netlink / V-SOL HG323DAC HW V4.1 (`RTL9607C rev C`, `0x96071801`, 128 MiB DDR2, 128 MiB SPI-NAND, `GN25L95` BOSA, `RTL8192FR` 2.4 GHz, `RTL8812FR` 5 GHz, MaxLinear `SLLU4` FXS SLIC)  
**Hardware note:** No physical USB connector populated (silkscreen/footprint only) — USB drivers intentionally omitted.  
**Safety rule:** Keep optical TX strictly OFF (`laser=0`, `gpio0-2=hi`, `gpio0-4=hi`) when disconnected from fiber. Never erase/write `mtd0`–`mtd3` or run `saveenv`.

---

## Phase 1 — SoC Boot, Dual-VPE SMP, RAM, Flash & GbE
- [x] Boot OpenWrt `Linux 6.18.68` (`mips_24kc_musl` BE, pinned `b4e9ce138397`)
- [x] Persistent SPI-NAND cold boot (`109 MB` UBI, `~83.9 MB` free `/overlay`, all 6 MTDs `bad=0 corr=0`)
- [x] Dual-VPE SMP + `eth0` IRQ pinned to `CPU1`
- [x] `br-lan` (`192.168.5.1/24`), `lan1`/`lan2` routing, `ethtool`, `iperf3`, `uboot-envtools`

## Phase 2 — Optical BOSA (`GN25L95`) & Downstream EPON / PBO
- [x] `i2c_mst1` + `gn25l95` DDM telemetry (`hwmon0`, `0x50`/`0x51`)
- [x] Downstream EPON RX lock verified on BSNL FTTH (`-24 dBm`, `rx_state=0x00000111`, `51M+` frames)
- [x] `PBO` initialized (`init_done=1`), `LLID_TABLE[0]` staged

## Phase 3 — EPON OAM & Control Plane
- [x] `oamd` + `pon-track` packaged in all editions
- [x] `EPON_INTR` parity verified against working `DG-GR6011` reference
- [x] **EPON `0x8100` (`pon0.202`) PPPoE root cause solved & verified (`a66f1cb`):** mirrored `sid < 64` to `sid + 64` in `PBO_US_SIDVALID`/`SID2QID` (proven via `tools/pppoe_sid_sweep.sh` 7-step binary search); fixed `P_TX_ERR_CNT(p)` stride `0x100` (`0103a4c`); **26.6-min soak + cold-boot `us_rx_err=0`**, live BSNL dual-stack `pppoe-wan` + `wan6` PD up uninterrupted (`55+ min` uptime on `b1beffc`, `1.1.1.1` `5.99/6.23/6.56 ms`, `0%` loss)

## Phase 4 — Base Router Stack
- [x] `firewall4` (zero legacy `fw3`), `dnsmasq`, `odhcp6c`, `odhcpd-ipv6only`, `ppp`, `ppp-mod-pppoe`
- [x] Zero OpenSSL, zero Python, zero USB drivers across all editions

## Phase 5 — GUI Router Edition (`hg323dac-gui-router.config`)
- [x] Lean LuCI + `luci-app-onu` dashboard
- [x] `sqm-scripts` + `kmod-sched-cake` + `luci-app-sqm`
- [x] `https-dns-proxy` (DoH) + `chrony` (non-NTS)
- [x] `mosquitto-nossl` + `libwebsockets-mbedtls` (LAN MQTT/WS)
- [x] Inert maintenance script `usr/sbin/hg323dac-maint` (`ntp-check`, `pon-health`, `reconnect`)
- [x] Disable `CONFIG_KERNEL_DEBUG_INFO*` (`db0b2d0`)
- [x] **Hardware telemetry (`4659713`):** section #6 `realtek-thermal.c` signed 19-bit Q8.10 sub-°C (`60.7–63.5 °C`) + RO sysfs (`adc_raw`, `tm_max_mc`, `tm_min_mc`, `pwron_rdy`, `pwron_raw`, `pwron_mc`), `rtl8192fe` raw `RF 0x42` debugfs (`raw=36..38`, `base=35`), `gn25l95` DDM (`hwmon1`); documented in `docs/HARDWARE_TELEMETRY.md`
- [x] **`luci-app-temp` + `tempd` ([`Mr-T-443/luci-app-temp`](https://github.com/Mr-T-443/luci-app-temp), `d0f174e`):** RAM-only 52 B-header CRC32 ring daemon + native LuCI UI (`+ucode-mod-socket`); fixed `metadata.pm` `$srcpackage{"openwrt"}` collision by flattening `openwrt/Makefile` in `scripts/apply-port.sh` (`8ee0571`, CI `51838761043` **`8.7 MiB`**); **live-verified on `192.168.5.1`** with all **7 sensors** (`cpu_thermal=60.732 °C`, `gn25l95` temp/V/mA/TX/RX, `rtl8192fe` raw `RF 0x42=37`), `luci.temp history` 5 s RAM ring (`26 KB`), and `luci-app-onu` + `onud` intact
- [x] **Live `wan_6` collision fix on `192.168.5.1`:** `network.wan.ipv6='1'` stops `autoipv6` `wan_6` crash-loop (~3×/s `ubus error: Invalid argument` triggering `https-dns-proxy` reloads); idle load dropped **`2.12 → 0.00, 0.00, 0.39`** (`99.6%` idle, `59.8 MiB` `MemAvailable`), LAN TCP jumped **`480/212 → 581/356 Mbps`** (1-s) and **`372/360 → 511/472 Mbps`** (4-s)
- [x] **Live carrier VoIP VLAN + split-DNS + QoS (zero FXS, zero creds on ONT):** isolated tagged VoIP VLAN interface + `fw4` `lan->voip` masquerade zone + dynamic hotplug routes/`dnsmasq` split-DNS (`rebind_domain`) + `CAKE diffserv4` (`Voice` tin `22.5 Mbit`) + `hg323dac_voip_qos` (`nft -c -f` OK); LAN → ONT → VoIP VLAN → SIP registrar ping **`17.39 / 17.73 / 17.98 ms` (`0%` loss)**
- [x] **`eth0` SMT-aware `RPS=c` baked into `hg323dac-tune` (`8ad09d2`):** Core 1 (`CPU2+CPU3`) only; LAN TCP 1-s **`524/289 → 718/301 Mbps`**, 4-s **`329/260 → 679/394 Mbps` (+106% fwd!)**
- [x] **Disaster-recovery backup + cached local build:** private GitHub repo `Mr-T-443/hg323dac-private-backup` (`PRIVATE`, `9900ea3`, 111 files, `SHA256SUMS.txt`, zero host passwords); local cached OpenWrt build environment on host (`b4e9ce138397`, `8.0 GB` compressed `ccache`, `shared-dl` warmed, `apply-port` verified)

## Phase 5.5 — Optical TX Root Cause, `PW2` Unlock & Safety Cutoffs
- [x] Diagnose `GN25L95` locked reads (`PW2` unlock from `buf[0x24d..0x250]`, `PERSIST_OFF` `0x03`-first guard)
- [x] Merge `fix/gn25l95-pw2-unlock` (`92ef493`) + host ASan/UBSan test `tools/test_gn25l95_init.c`
- [x] Discover active-low `tx-power-gpios` (`gpio0-4`) + `REG_BEN_TTL_OUT` requirement (`0x5c4=0x2a99/0x2a89`)
- [x] Merge `fix/pon-tx-ben-safety` (`5146833`) + DT `tx-power-gpios` (`ffd2fcd`)
- [x] Verify CI build `51673339749` (7/7 SHA-256 OK, `7.9 MiB`)
- [x] Live isolated proof on `192.168.5.1`: cold-boot `T2` readback clean, `bias=9994 uA`, `TX=1740.8–1749 uW (+2.41–2.43 dBm)`, `A2[0x6e]=0x00`
- [x] Live auto-cutoff proof: `pulse_timeout` tripped at `1.06 s`, forced `gpio0-2=hi` & `gpio0-4=hi`, `bias=0`, `tx=0`

## Phase 6a — 2.4 GHz Wi-Fi (`RTL8192FR`, `10ec:818c`, `pcie1`)
- [x] Identify `IC11` (`RTL8192FR`, `10ec:818c`) & vendor `rtl8192cd` baseline
- [x] Integrate GPL-2.0-only native `mac80211` `rtl8192fe` driver (`241472c`) + `rtl8192fu-firmware` + `wpad-basic-mbedtls`
- [x] Add dual-root `tools/gen_8192fe_cal.py` + 8/8 unit tests + `docs/PHASE6_RTL8192FR_BRINGUP.md` (`31b4b3b`)
- [x] CI build `51678399506` succeeded first try (`14m01s` compile)
- [x] Live proof on `192.168.5.1`: `pcie1` `2.5 GT/s`, FW `v7.3` (`31136 B`, `boot=20 ms`), `RFE=3 ther=35 xcap=32`, `LCK=1`, `IQK=1`, `GIC 57`, passive scan OK
- [x] Live `hostapd` WPA2-CCMP AP test (`CH 6`, `HT20`, `20.00 dBm`): `AP-ENABLED`, `bcn_ok=38` (4 s), `tx_dma_reclaimed=2`, `rx_ok=30`, `tag_err=0`, `46.0 °C`, `63.1 MiB` `MemAvailable`
- [x] Bake `kmod-cfg80211=y`, `kmod-mac80211=y`, `kmod-rtl8192fe=y`, `wireless-regdb=y` & disable `CONFIG_KERNEL_DEBUG_INFO*` (`db0b2d0`)
- [x] Document live proof, no-USB note & deferred items in `docs/PHASE6_RTL8192FR_BRINGUP.md` and `README.md` (`db0b2d0`)
- [x] Run CI rebuild of baked `=y` `hg323dac-wifi24-test.config` & flash to `192.168.5.1`
  - CI run `51683298213` PASSED (`25m54s` total, `23m13s` compile, `8.5 MiB`, 7/7 SHA-256 OK, `dl` 4s / `feeds` 1s / `ccache` 3s restores)
  - Flashed via `sysupgrade -v` (`r15-8192fe-cal.bin` & `rtkbosa_k.bin` preserved); cold boot auto-loaded `rtl8192fe`/`phy0` at `13.93 s`, `gpio-2`/`gpio-4` hi, `gn25l95` `T2` OK, `45.0 °C`, `64.9 MiB` `MemAvailable`, `83.3 MiB` `/overlay` free
- [x] Live phone/client connect test (`CH 6 HT20`, `HT40+` AP width verified; throughput pending)
  - Baked `=y` `HT40+` (`noscan=1`): `channel 6 (2437 MHz), width: 40 MHz, center1: 2447 MHz, 20.00 dBm`, `45.0 °C`, `63.7 MiB` `MemAvailable`
  - Before the cold-start guard in `890c38a`, the first `up` after boot logged `power_off TX drain timeout (0x05f8=0xeaeaeaea)` once. The second `up` initialized cleanly in `<1 s`.
- [x] Optional: promote baked 2.4 GHz Wi-Fi into a dedicated release profile (`hg323dac-wifi24-router.config` + `docs/WIFI24_SETUP.md`, zero `DEVMEM`/debug/OpenSSL/Python/`fw3`/USB/VoIP) (`58eadbb`)

## Phase 6b — 5 GHz Wi-Fi (`RTL8812FR`, `10ec:f812`, `pcie0`, Option B)
- [x] Audit `GP3000` (`5.10`) & `HH71VM` (`4.14`) sources; confirm **Option B** (separate native `mac80211` `rtl8812fe` module)
- [x] Confirm stock `v3.6` vs `GP3000` `v4.3` vs `HH71VM` `v3.3` FW headers & `RFE Type 0` hypothesis
- [x] Add `docs/PHASE6_RTL8812FR_PLAN.md` + `tools/gen_8812fe_cal_check.py` (`661d89e`)
- [x] Add `tools/test_gen_8812fe_cal_check.py` (10/10 unit tests) + `docs/PHASE6_RTL8812FR_BRINGUP.md` (`4194581`)
- [x] **M1** — Safe probe-only `10ec:f812` module + pure `48 B` TXDESC / `24 B` RXDESC / `128 B` TX page / `0x1fff` tag / `64 B` HALMAC FW header / `798 B` `F12C` cal record + 1M-iter ASan/UBSan fuzz tests + MIPS32r2 BE `.ko` compile (`2366d5b`)
- [x] **M1.5** — `rtl8812fe` conditional staging in `scripts/apply-port.sh`, 5 GHz `keep.d` paths, opt-in `hg323dac-wifi5-test.config` (`c4214d9`)
- [x] **M1.6** — Unit-local `798 B` `F12C` cal builder `tools/gen_8812fe_cal.py` + 8/8 unittest suite incl. ASan/UBSan C parser cross-check (`c7c5706`)
- [x] **M2 (offline logic)** — Pure `InitPON88XX` power-seq + MIPS 3081 FW loader (`rtl8812fe_hw.h/.c`, DMEM/IMEM/EMEM, DDMA ch0, `0xc078`, fail-closed rollback) + 50k-iter ASan/UBSan mock-MMIO tests + MIPS32r2 BE `.ko` link (`ec525c9`)
- [x] **M2b-dts** — Opt-in `&pcie0` test DTS `rtl9607_netlink_hg323dac-v41-wifi5-test.dts` (`45bc706`)
- [x] **M2b-txpage** — Pure 48 B V1 TXDESC + TXBD reserved-page DMA framing helper (`rtl8812fe_txpage.h/.c`) + 50k ASan/UBSan fuzz tests (`d0da8cf`)
- [x] **M2b-fwverify** — Local firmware validator `tools/verify_rtl8812f_fw.py` + 9/9 unittests (`d338aec`)
- [x] **M2b (live transport wired)** — Wired `rtl8812fe_hw` + `rtl8812fe_txpage` into `rtl8812fe_main.c` (`Kbuild`) behind safe default `probe_fw=0` (`probe_fw=1` enables `request_firmware` -> `pwr_on` -> `fw_load` -> fail-closed unwind, zero RF/TX); compiled cleanly to MIPS32r2 BE `rtl8812fe.ko` (`106,896 B`) (`327c815`)
- [x] **M3 (offline RX parser)** — Pure V1 RXBD (`8 B`, `0x1fff` tag) + `24 B` RXDESC completion parser (`rtl8812fe_rx.h/.c`) + 50k ASan/UBSan fuzz tests (`f3d3d1c`)
- [x] Operator bench runbook `docs/PHASE6_RTL8812FR_TESTING.md` + `README.md` status sync (`318f5cf`)
- [x] **M2b-fwcheck (real stock `v3.6`)** — Caught & fixed `IMEM_BASE` `0x00000000 -> 0x00030000` (confirmed against BOTH stock `v3.6` `138,976 B` and `GP3000 v4.3` `138,840 B` headers); `verify_rtl8812f_fw.py --cross-check-c` now reports **PASS** on all 3 segments (`DMEM=0x00200000`, `IMEM=0x00030000`, `EMEM=0x00100000`, all `xor16=OK`); private `798 B` `F12C` cal generated (`mode=0600`, `142/142` entries ready)
- [x] **M2b-dts-hook** — Wired opt-in `&pcie0` DTS overlay in `scripts/apply-port.sh` initially for `hg323dac-wifi5-test.config` (base DTS renamed in build tree to avoid self-include)
- [x] **M2b CI compile & live probe** — CI `51688520661` PASSED (`8.5 MiB`, `pcie0` `10ec:f812` & `pcie1` `10ec:818c` both UP at `2.5 GT/s`); fixed missing `CPU_DMEM_CON (0x1080) BIT(16)|BIT(8)` (`WL_PLATFORM_RST | DDMA_EN`, previously `ddma=0xeaeaeaea`); **LIVE `probe_fw=1` PASSED in `33 ms`**: `SYS_CFG1=0x0c492d38` (`chip_ver=2`, `cut_mask=0x08` `CUT_C`), **`mcufw=0xc078`**, `ddma=0x21000068`, stock `v3.6` `DMEM=11496 IMEM=28992 EMEM=98400`, `45.0 °C`, `62.3 MiB` `MemAvailable`
- [x] **M3 (live RX-only)** — **PROVEN ON LIVE `10ec:f812` (`IRQ 31`, TX off)**: promoted GPLv2 `RFE=0` `rtl8812fe_tables.h`; fixed `phydm_bb_reset_8812f()` (`0x0000 BIT(16)` when `0x1d08 BIT(0)==0`); clean masked-IRQ 5 s capture on **CH 36 (`5180 MHz`, `20 MHz`, non-DFS)**: **`irq=166 ok=166 bcn=49 ctrl=103 data=14 crc_bad=0 parse_err=0`** (exact 1:1 IRQ/packet, zero storm!), **`45.0 °C`** flat (`T0..T15`), **`64.2 MiB` `MemAvailable`**
- [x] **M4a–z (live `F12C` cal + REAL AIR `BEQ`/`MGQ`/`BCNQ` TXDMA+PTCL+SCH proven)** — `798 B` `F12C` cal validated (`pwr_ok=1`, `xcap_ok=1`), `halmac_init_8812f` `AUTO_LLT` (`0x0230/34/38/3c/40`, `0x07b0`, `BCN_VALID` `0x0204: 0x07b0->0x87b0`); **found & fixed all 3 root causes of `TXBCN0ERR` / `0x04e2=0x0020` / `0x05f8=0x0100`:** (1) `R_TXDMA_PQ_MAP (0x010c)` = `0x0000c5a1` (8812F 2-bit shifts, was 8192F 3-bit shifts), (2) `R_BCNQ1_BDNY_V1` = `0x0456` (was `0x0457`), (3) **`ODM_POST_SETTING` (`0x1c3c |= 0x03` enabling OFDM+CCK BB blocks, 3-wire `0x180c/410c`, 2T2R `0x0820=0x33`, `0x1e2c=0x0404`, `0x1002 |= 0x03`)**; live proof with `0x0103=0x00` (normal air mode): `M4W_BEQ_1c3c: idx=00010001 h0=00000010 210=0 4e2=0 5f8=0 lq=0040/0040`, `M4Z_MGQ: idx=00010001 h0=00000040 210=0 4e2=0 5f8=0 exq=0010/0010`, `M4W_BCN_1c3c: 210=0 4e2=0 5f8=0 emp=0fff` (`45.0 °C` flat)
- [x] **M5 (`mac80211` `phy1` 5 GHz 20/40/80 MHz)** — `4674275` (`51735513063`) registered `phy1` on cold boot (`cal=1`, `irq=31`, `rx_ok=21 rx_err=0 tx_ok=2`, `45.0 °C`); W2-hardened `73f3f40` (`51739176508`) + permanent `+@DRIVER_11AC_SUPPORT` (`5716859`, `51741216956`) enabled `CONFIG_DRIVER_11AC_SUPPORT=y` with `wpad-basic-mbedtls=y` (zero `libopenssl`)
- [x] **M6 (`VHT80` CH 36 AP + `bcn_ok=47 bcn_err=0`)** — Live `hostapd` **`HG323_5G_AC80`** (`channel 36 / 5180 MHz, width: 80 MHz, center1: 5210 MHz, 20.00 dBm`): **`bcn_ok=47 bcn_err=0 tx_ok=1 rx_err=0 irq=95`**, **`43.0 °C`**, **`63.1 MiB` `MemAvailable`**; fixed stale-`0xc078`/power-gated `R_CR=0xeaeaeaea` cold-start via `ensure_mac_powered_on()`

### Round W1–W4 and dual-band verification

- [x] Stage the PCIe0 DTS overlay for `hg323dac-dualband-router.config` and include `dualband-router` in weekly release CI (`f9a4bcd`).
- [x] Guard `rtl8192fe` cold starts against power-gated `0xeaea`/`0xeaeaeaea` reads (`890c38a`).
- [x] Add the offline DXS TLV validator and SPI bus-wedge guard in `tools/dxs_tlv_check.{h,c}` (`d888526`). Live FXS work remains in Phase 8.
- [x] Verify [dual-band automatic startup and client traffic](docs/PHASE6_RTL8812FR_TESTING.md#dual-band-live-proof) on `1c1ad13` (CI `51748868730`, `14m 06s`, `8.5 MiB` sysupgrade).
  - [Driver fixes](docs/PHASE6_RTL8812FR_BRINGUP.md#dual-band-client-fixes) corrected the 5 GHz TXBD stride and primary RX channel and enabled the 2.4 GHz management ACK workaround.
  - Both APs started without intervention in about 30 s at `49 °C` with `laser=0`. `MemAvailable` was `64384 kB` idle and `59892 kB` connected.
  - A phone completed WPA2 and DHCP on both HT20 APs. Channel 6 recorded 1431 RX / 186 TX packets and channel 36 recorded 319 RX / 47 TX with 4/4 ping replies.
- [x] Verify CI `51759454801` (`7508a3b`) live on `192.168.5.1`:
  - 5 GHz `HT20` reached **`144.4 MBit/s MCS 15 short GI`** (+11× TX bitrate jump vs `13.0 MBit/s` MCS 8).
  - 2.4 GHz achieved **`3.5 ms`** ping, **`-30 dBm`** signal, and **`0`** drops.
  - `HT40+`/`VHT80` logged RX **`+50`** OK, but TX remained invisible — root cause traced to `DW5` in `bcn_download_pkt` and management `tx_fill_desc`.
- [x] Verify CI `51764950633` (`c5b7170`) simultaneous dual-band live proof on `192.168.5.1`:
  - Simultaneous dual-band connected + LuCI loaded on both bands (`MemAvailable: 60392 kB` under load, `64692 kB` idle, `54 °C`, `laser=0`).
  - 5 GHz `VHT80` CH 36 (`OnePlus-Pad`, `192.168.5.203`): **`866.7 MBit/s VHT-MCS 9 80MHz short GI VHT-NSS 2`**, `bcn_ok=11995`, `bcn_err=67`, `rx_ok=35850 rx_err=0`, `tx_ok=12752`, `rx_drop_misc=520`, `last_rx_rssi=0`, `last_rx_bw=20`, `last_data_dw4=0x0400843f`, `last_data_dw5=0x03000050`, `iperf3 -P 4 -t 10` UL `18.1 Mbps` sent / `3.57 Mbps` received (`0.00 Bytes` stalled seconds, `21.6 MB` sent / `6.25 MB` rcvd), DL flat `4.61 Mbps` (`1.05 Mbps × 4` = `6 Mbps` OFDM fallback + no NAPI/A-MPDU + 64-slot ring without `stop_queue`).
  - 2.4 GHz `HT20` CH 6 (`realme-GT-5G`, `192.168.5.130`): `96.3 MB` total (`45.1 MB` RX / `51.2 MB` TX) in 59 s, `117.0 MBit/s` RX MCS 14, `last_data_tx_rate=0x13` (MCS 7), `rx_ok=45548 rx_err=0 rx_rdu=8`, `bcn_ok=12002 bcn_err=0`, `tx_bd_err=0`, `tx_stall=0`, 1 `agg-tx.c:626` warning.
  - `/proc/interrupts`: `eth0` on `CPU1`, both `rtl8192fe` (`75,617`) and `rtl8812fe` (`64,344`) on `CPU0`.
  - Release kit tools added: [`tools/check_release_configs.sh`](tools/check_release_configs.sh) + expanded [`tools/bench_wifi.sh`](tools/bench_wifi.sh) (`irq-check`, `iperf-srv`, `iperf-stop`, `iperf-lan`, `soak` summary).

### Round P6–P9 merged (`60fe22f` → `59d9705`)

- [x] Wire `rtl8812fe` `debugfs` (`stats`) + `PHYSTS` RX metadata (`cc55343`) and `rtl8812fe_h2c.{h,c}` (`h2c_ra_enable` + `Kbuild`, `95f2d34`).
- [x] Add `rtl8192fe` `retry_limit` / `ampdu_retry` `debugfs`, CCN cleanup (`14→0` warnings), `bcn_desc_busy` skip, and TX rate test [`tools/test_rtl8192fe_rates.c`](tools/test_rtl8192fe_rates.c) (`8699aee`, `95f2d34`, `80307c3`).
- [x] Fix `rtl8812fe` `backports-7.2` `ieee80211_tx_status_ni()` (`b1beffc`), add GMAC/silicon perf audits (`docs/GMAC_DATAPATH_AUDIT.md`, `docs/SILICON_PERF_RESEARCH.md`), and `tools/perf_ab.sh` (`80307c3`).
- [x] **Live automated `bpir3` LAN + `mr90x` Wi-Fi benchmark on `b1beffc`** (3 m, BSNL FTTH up):
  - LAN (`bpir3`): ping `0.45/0.60/1.10 ms`; TCP 1-s `480/212 Mbps`, 4-s `372/360 Mbps`; UDP 100M `94.0` (`5.4%` loss) / `75.8` (`0%` loss).
  - 2.4 GHz (`sta2` HT20): ping `1.18/4.24/28.33 ms`; TCP 1-s `34.3/32.8 Mbps`, 4-s `29.2/23.5 Mbps` (`last_data_tx_rate=0x13`, `c2h_rx_cnt=0`, `rx_rdu=3`, `bcn_desc_busy=18415`).
  - 5 GHz (`sta5` 80 MHz): `28 dBm` saturated RX (auth timed out); `10 dBm` connected (`rx_ok: 9→191k`, `rx_rdu=78→92`, TCP 1-s `29.2/10.7 Mbps` `h2c_ra=0`, `31.7/10.8 Mbps` `h2c_ra=1`); TX pinned at `13 Mbps` PHY due to `rtl8812fe_proto.h:427` `USERATE`.
  - Simultaneous dual-band (1-s): 2.4G `20.1/16.0` + 5G `13.5/9.75` (`33.6/25.8 Mbps` combined).
- [x] **Merged W1–W3 + Codex (`59d9705`):**
  - `rtl8812fe` (`d47afd1`): opt-in `data_use_hw_ra`, `data_vht_seed_mcs`, `H2C_RSSI_SETTING` (`0x42`), clamped `0x1d70` `igi`, RX replenish batch `16→8` + `host_idx` sync.
  - `rtl8192fe` (`906e4e4`): off-by-default `0x0421` `EN_QUEUE_RPT` (`0x1f`) init/teardown, `c2h_txrpt_active`-gated `HIMR0`/`SPE_RPT`, 2SS `tx2path` + STBC clamp, expanded 250k fuzz tests.
  - `tools/perf_ab.sh` (`ae1976a`): `HZ=100` `EINVAL` skip (`min=20000`), `/proc/uptime` centisecond DNS timing, `wan_6`/load preflight, `--profile-snap` (16/16 tests).
  - `tools/profile_ont.sh` + [`docs/DEEP_PROFILING_REPORT.md`](docs/DEEP_PROFILING_REPORT.md) (`9fedbc4`): live-verified on `192.168.5.1` (`softnet.cpu3.time_squeeze=2207`, `cpu2=824`, `cpu1=309`, `rx_rdu=92`).
- [x] Add [`docs/PHASE8_HG323_DXS_PORT_PLAN.md`](docs/PHASE8_HG323_DXS_PORT_PLAN.md) (`6526a38`).
- [x] Tighten `.github/workflows/weekly-release.yml` dual-band invariants & CI-01 audit (`9d3bfc3`).
- [x] Sync [`docs/LIVE_FTTH_CHECKLIST.md`](docs/LIVE_FTTH_CHECKLIST.md), `docs/OPTIMIZATION_BACKLOG.md`, and `docs/INSTALLATION.md` (`e3551cc`).
- [x] Add offline-tested dual-band bench automation [`tools/bench_wifi.sh`](tools/bench_wifi.sh) + [`tools/test_bench_wifi.sh`](tools/test_bench_wifi.sh).

### Remaining Wi-Fi & telemetry work

- [x] Rebuilt `hg323dac-dualband-router.config` (`8ee0571`, CI `51838761043`), confirmed both `luci-app-onu`/`onud` and `luci-app-temp`/`tempd` in manifest, flashed & live-verified all 7 sensors + RAM ring + `wan`/`wan6`/`voip` + split-DNS on `192.168.5.1`.
- [x] Live-swept `rtl8812fe` (`IGI 0x20` vs `0x46/0x54`, `data_vht_seed_mcs`, `h2c_ra_enable`) — **`13 → 195 Mbps` PHY, `10.7 → 41.9 Mbps` `-R`** — and `rtl8192fe` (`data_ht_seed_mcs=15` **`65 → 130 Mbps`**, `enable_c2h_txrpt=Y` **`c2h_rx_cnt=6232`**).
- [x] Run `tools/perf_ab.sh` live A/B (`baseline` vs `lowlat` vs `maxtput`, `HZ=100` skip verified) and `eth0` `RPS` sweep (`rps=c` **+106% 4-s**, baked in `8ad09d2`).
- [x] Flash & verify final **`3a54424`** CI build (`51848437884`, `8.7 MiB`, 9/9 critical pkgs, 0 banned): reverted `napi_alloc_skb()` → `dev_alloc_skb()` (both radios broke association after initial slots replenished under `napi_alloc_skb()`), kept `eth0 RPS=c` + `RTL8812FE_RX_RING_SIZE=256`. Live-verified:
  - Cold boot: `rps_cpus=c`, `rx_ring_sz=256`, `58.7 MiB` `MemAvailable`, all **7 `tempd` sensors** + 5 s RAM ring (`26 KB`), `onud` online, `wan` + `voip` UP (`1.1.1.1` `6.0 ms`, `0%` loss), DNS OK, `CAKE` active.
  - `bpir3` LAN (`eth0 RPS=c`, concurrent FTTH/VoIP/CAKE/dual-band): TCP 1-s **`596 / 301 Mbps`**, 4-s **`563 / 423 Mbps`**.
  - `mr90x` `sta2` (`2.4 GHz`): joined in **3 s**, **`33.5/31.6 Mbps`** FWD / **`36.2/36.0 Mbps`** REV (`0` retr, `0%` ping loss, `MCS 7/15`, `rx_rdu=1`).
  - `mr90x` `sta5` (`5 GHz`, 10/10 dBm): joined in **5 s**, **`43.4/40.2 Mbps`** FWD / **`11.6/10.7 Mbps`** REV (`0` retr, `1.46/1.70/2.29 ms`, `0%` loss, **`rx_rdu=7`** over `35,148` frames vs `47` on 128-slot ring).
- [ ] Future driver follow-ups: `rtl8192fe` `C2H_88XX_TX_REPORT (0x03)` parser + `data_use_hw_ra` H2C RA; `rtl8812fe` RX path attenuation (`-84` vs `-19 dBm`) & reducing `CPU2`/`CPU3` `90-100%` softirq ceiling.
- [ ] Optional: add `siproxd` package (non-FXS, OpenSSL-free) from `telephony` feed for LAN/Wi-Fi softphone proxying (VoIP VLAN + split-DNS + `diffserv4` + `hg323dac_voip_qos` already verified live).

## Phase 7 — Release Editions & CI Build Speed
- [x] `hg323dac-wired-router.config` + `hg323dac-minimal-onu.config` (zero `DEVMEM`/debug/OpenSSL/Python/`fw3`/USB/VoIP) (`a1de69e`)
- [x] `.github/workflows/weekly-release.yml` (Monday `03:00 UTC` + `workflow_dispatch`, `actionlint` 0 errors) (`a1de69e`)
- [x] `docs/INSTALLATION.md` (`a1de69e`)
- [x] Decouple `dl` cache key to `hg323-dl-v3-${OPENWRT_COMMIT}` across both workflows + add `docs/CI_BUILD_SPEED.md` (`e70d41e`)
- [x] Measure CI build speedup after `CONFIG_KERNEL_DEBUG_INFO=n` + `hg323-dl-v3`
  - Run `51683298213`: cache restores `dl` 4s / `feeds` 1s / `tc` 41s / `ccache` 3s; `23m13s` compile (`25m54s` total) because baking `=y` Wi-Fi + `wireless-regdb` + `CONFIG_KERNEL_DEBUG_INFO=n` changed kernel config (next warm run will show steady-state)
- [x] Dry-run `workflow_dispatch` on `weekly-release.yml` (`publish_release=false`) to confirm `wired-router` and `minimal-onu` compile green
  - Run `51683353432`: `minimal-onu` = SUCCESS, `wired-router` = SUCCESS, `prune-caches` = SUCCESS, `release` = skipped (`22m42s`)
- [ ] Evaluate dropping `build_dir/host*` from `hg323-tc-v1` — exact `du -sh` telemetry (`c5b7170`): `build_dir/host=3.8G`, `build_dir/hostpkg=698M`, `staging_dir/host=1.2G`, `staging_dir/hostpkg=83M`, `staging_dir/toolchain=312M`, `dl=1.5G`, `.ccache=513M`.
- [x] Merge `feat/p6-wifi-8192fr` -> `main` (retiring the 2.4 GHz branch name; `[skip ci]` before dispatching `hg323dac-wifi5-test.config`)

## Deferred — Last Priority
- [x] Consolidate public-safe `docs/HARDWARE_NOTES.md` (incl. no physical USB port note) & read-only `docs/PHASE8_FXS_PLAN.md` (`412fca5`)
- [x] **Live 2nd-floor BSNL FTTH test (`a66f1cb` / `b1beffc`):** fiber live, `oam_complete=1`, `llid 0x002b`, VLAN `202` dual-stack IPv4/IPv6 PPPoE + PD verified (`1.1.1.1` `5.99/6.23/6.56 ms`, `0%` loss, `us_rx_err=0` cold boot, `wan_6` collision fixed, `55+ min` uptime)
- [ ] **Phase 8 — FXS / VoIP (`IC12` MaxLinear `SLLU4` `DUSLIC XS`):** **Deferred — Last of Last Priority.** SLIC bring-up + `rtkfxs` + `baresip` (plan in [`docs/PHASE8_HG323_DXS_PORT_PLAN.md`](docs/PHASE8_HG323_DXS_PORT_PLAN.md); SIP/VoIP over LAN/Wi-Fi QoS documented in [`docs/VOIP_SIP_SETUP.md`](docs/VOIP_SIP_SETUP.md); only after Phases 6–7 & live PPPoE are finalized).
