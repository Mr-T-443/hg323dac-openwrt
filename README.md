# Netlink / V-SOL HG323DAC (HW V4.1) — OpenWrt Port

Experimental OpenWrt (`realtek/rtl960x`, Linux 6.18, `mips_24kc_musl` BE, pinned snapshot `b4e9ce138397`) port for the **Netlink / V-SOL HG323DAC HW V4.1** (`HG-R48080L4G`, `RTL9607C rev C`, 128 MiB DDR2, 128 MiB SPI SLC NAND).

> **Wi-Fi status** — On `hg323dac-dualband-router.config` (CI `51764950633`, `c5b7170`), both bands ran **simultaneously** with LuCI loaded (`MemAvailable: 60392 kB` under load, `64692 kB` idle, `54 °C`, `laser=0`). 5 GHz `VHT80` CH 36 negotiated **`866.7 MBit/s VHT-MCS 9 80MHz short GI VHT-NSS 2`** (`bcn_ok=11995`, `bcn_err=67`, `rx_ok=35850 rx_err=0`, `tx_ok=12752`, `iperf3` DL flat `4.61 Mbps` pending H2C/RA, NAPI, and A-MPDU). 2.4 GHz `HT20` CH 6 passed `96.3 MB` in 59 s (`rx_ok=45548 rx_err=0`, `bcn_ok=12002 bcn_err=0`). See [live results](docs/PHASE6_RTL8812FR_TESTING.md#dual-band-live-proof).
>
> [5 GHz and dual-band setup](docs/WIFI5_SETUP.md) · [Optimization backlog](docs/OPTIMIZATION_BACKLOG.md) · [RAM/CPU audit](docs/RAM_CPU_AUDIT.md) · [VoIP/SIP QoS](docs/VOIP_SIP_SETUP.md) · [Live FTTH checklist](docs/LIVE_FTTH_CHECKLIST.md) · [Task tracker](TASK.md)

## Hardware Snapshot

| Subsystem | Value (Verified on Live HW V4.1) |
|---|---|
| SoC / CPU | Realtek **RTL9607C rev C** (`0x96070001`, subtype `0x11`), 4× MIPS interAptiv VPEs @ 1150 MHz |
| RAM | 128 MiB physical (`mem_size=0x08000000`); stock 3.18 sees `57,512 kB` usable due to Luna BSS + PBO carve-outs |
| Flash | 128 MiB SPI SLC NAND (**FM25S01A**, ID `0xa1:0xe4`, 2048+64 B page, 128 KiB erase block, 6-bit/512B BCH ECC in OOB, 0 bad blocks) |
| Bootloader | Bismarck Preloader 3.7 + U-Boot 2020.01 (`Phoebus#`), legacy LZMA uImage `bootm` |
| Dual-Slot Env | `sw_active` / `sw_commit` / `sw_tryactive` (`k0`/`r0` slot 0, `k1`/`r1` slot 1 active/committed) |
| Ethernet / Switch | 2× external GbE jacks (`port0 -> eth0.2`, `port1 -> eth0.3`), `pon0` WAN port 5 (`0xb8012000`, IRQ 52), CPU port 9/10 |
| Optical / BOSA | **Semtech GN25L95** (`I2C_PORT=0`, `INTR_PIN=62`, `TXDIS_PIN=2`, `TXPWR_PIN=4`) — EPON-focused; GPON untested |
| FXS / SLIC | MaxLinear **SLLU4** (`IC12`, `DUSLIC XS` family, `slic_id=3`, `slic_md=3`, `ZSI_ISI_PIN_MODE=0x40018c7`) — deferred / last priority |
| USB | No physical USB connector populated on HW V4.1 (silkscreen/footprint only); USB drivers intentionally omitted |
| 2.4 GHz Wi-Fi | **RTL8192FR** (IC11, `10ec:818c`, PCIe1, `phy0`) — channel 6 HT20 client traffic verified on `dualband-router`. Also available in `wifi24-router`. HT40+ AP width verified. |
| 5 GHz Wi-Fi | **RTL8812FR** (`10ec:f812`, PCIe0, `phy1`) — channel 36 HT20 client traffic verified. A phone also saw the VHT80 SSID. PCIe0 stays disabled in the default DTS. |
| Serial Console | `ttyS0` at `0x18002000` (IRQ 39), `115200 8N1` |

## Safety & Privacy Rules

- **Never commit** vendor firmware archives, raw MTD dumps, calibration files (`rtkbosa_k.bin`), credentials, Wi-Fi PSKs, MAC addresses, serial numbers, or `lastgood.xml`. Private backups live strictly outside this repository (`0700`/`0600`).
- **Protect blocks 0–5 (`boot`):** Realtek Luna SPI-NAND stores the preloader/bootloader in raw `2048+64` (`0x840`) format with a different ECC layout than blocks `>= 6`. Never erase or write `mtd0`–`mtd3` (`config`).
- **Keep laser TX opt-in:** Optical TX stays disabled (`laser=0`) unless connected to a live fiber line or attenuator.
- **RAM-only first (`Phoebus#`):** Test Phase 1 `initramfs` strictly in RAM with zero `saveenv`/`setenv`/`nand write`:
  ```text
  tftpboot 0x83000000 openwrt-realtek-rtl960x-netlink_hg323dac-v41-initramfs-kernel.bin
  bootm 0x83000000
  ```
  *(OpenWrt `realtek/rtl960x` kernels load/enter at `0x80100000`; `0x81c80000` avoids overlap during LZMA decompression.)*

## Layout

- [`TASK.md`](TASK.md) — Live tracker covering all phases, sub-phases, merges, and verification status.
- `.github/workflows/build-initramfs.yml` — Multi-layer cached, all-core Phase 1 `initramfs` CI build (`dl` + `feeds/packages` + host/toolchain + `ccache`, `XZ_DEFAULTS=-T0`, `ZSTD_NBTHREADS=0`, always-save caches on failure).
- [`docs/HARDWARE_NOTES.md`](docs/HARDWARE_NOTES.md) — Consolidated public-safe hardware reference (SoC, DDR2/FM25S01A, `GN25L95`, Wi-Fi, `SLLU4`, unpopulated USB note, GPIO map, safe MTD rules).
- [`docs/PHASE0_FINDINGS.md`](docs/PHASE0_FINDINGS.md) — Verified Phase 0 hardware, flash, ECC, U-Boot env, port-mapping, and backup summary.
- [`docs/UBOOT_FINDINGS.md`](docs/UBOOT_FINDINGS.md) — Captured `Phoebus#` U-Boot 2020.01 / Bismarck Preloader 3.7 specs, OOB/ECC layout, and boot command reference.
- [`docs/PHASE1_BOOT_VERIFIED.md`](docs/PHASE1_BOOT_VERIFIED.md) — Verified RAM-boot CI artifact, 4-VPE/L2/RAM stats, BCH-6/512B MD5 match, `iperf3` throughput, `fw_env.config`, and `GN25L95` I2C results.
- [`docs/PHASE2_VERIFIED.md`](docs/PHASE2_VERIFIED.md) — Verified `3m 00s` warm CI build, auto `fw_env.config`, 3 LEDs + 2 IRQ keys, `RTL8812FE` + `RTL8192F` PCIe enumeration, and `+10 °C` thermal delta.
- [`docs/PHASE3_VERIFIED.md`](docs/PHASE3_VERIFIED.md) — Verified single-slot persistent SPI-NAND install (`5 MiB` raw `kernel` + `109 MiB` `ubi`), BCH-6/512B write proof (`Phoebus#` `iminfo` OK), and cold-reboot UBIFS persistence.
- [`docs/PHASE4_XPON_PORT.md`](docs/PHASE4_XPON_PORT.md) — RTL9607C vs RTL9603CVD EPON/PBO/OAM register map and laser-OFF safety design.
- [`docs/PHASE4_VERIFIED.md`](docs/PHASE4_VERIFIED.md) — Verified Phase 4 RAM-boot guard, live `sysupgrade`, `pon0`/`/dev/pon0epon`/`gn25l95`, `oam_en=0x20`, and cold-boot `a2` DDM finding.
- [`docs/PHASE5_VERIFIED.md`](docs/PHASE5_VERIFIED.md) — Verified Phase 5 (`95abe8e` / run `51652503189`), cold-boot `PONPBO` `BIT(5)|BIT(25)` unlock, `pon-track` UAF fix, `eth0` IRQ `24` pinning, `keep.d`, and unused daemon cleanup.
- [`docs/PHASE5_5_TX_DEBUG.md`](docs/PHASE5_5_TX_DEBUG.md) — Verified Phase 5.5 (`ffd2fcd` / run `51673339749`) `GN25L95` `PW2` unlock, `gpio0-4` active-low `TXPWR`, `+2.43 dBm` pure-driver TX proof, `pulse_timeout` cutoff, and `hg323dac-maint`.
- [`docs/PHASE6_WIFI_RESEARCH.md`](docs/PHASE6_WIFI_RESEARCH.md) — Phase 6 Wi-Fi feasibility matrix (`RTL8812FR` / `RTL8192FR`), `irq=255` / GIC analysis, MIPS BE risks, and opt-in PCIe overlay DTS.
- [`docs/PHASE6_RTL8192FR_BRINGUP.md`](docs/PHASE6_RTL8192FR_BRINGUP.md) — Live-verified `HG323DAC` v4.1 2.4 GHz `RTL8192FR` proof (CI `51678399506`), driver audit, offline cal generator usage, and bring-up checklist.
- [`docs/PHASE6_RTL8812FR_PLAN.md`](docs/PHASE6_RTL8812FR_PLAN.md) — Phase 6 5 GHz `RTL8812FR` `mac80211` feasibility plan and `HW_WLAN0` schema validator notes.
- [`docs/PHASE6_RTL8812FR_BRINGUP.md`](docs/PHASE6_RTL8812FR_BRINGUP.md) — RTL8812FR milestones from firmware loading through VHT80 beaconing and dual-band client fixes.
- [`docs/PHASE6_RTL8812FR_TESTING.md`](docs/PHASE6_RTL8812FR_TESTING.md) — Dual-band image checksum, live client results, width comparison and remaining bench tests.
- [`docs/LIVE_FTTH_CHECKLIST.md`](docs/LIVE_FTTH_CHECKLIST.md) — Deferred 2nd-floor BSNL FTTH reconnection runbook (pre-flight `laser=0`, `DG-GR6011` rollback, `pulse_timeout` cutoff, `reg_ack`/`oamd`, VLAN `202` dual-stack PPPoE, `chrony`, DoH, SQM/CAKE, Wi-Fi coexistence, thermals/RAM, and abort steps).
- [`docs/CI_BUILD_SPEED.md`](docs/CI_BUILD_SPEED.md) — CI cache strategy (`hg323-dl-v3`), `CONFIG_KERNEL_DEBUG_INFO=n` savings, and build-time notes.
- [`docs/PHASE8_FXS_PLAN.md`](docs/PHASE8_FXS_PLAN.md) — Deferred read-only architectural comparison and staged port plan for `IC12` MaxLinear `SLLU4` (`DUSLIC XS`) FXS SLIC.
- [`docs/INSTALLATION.md`](docs/INSTALLATION.md) — End-to-end public build, RAM-boot test, persistent NAND install, calibration staging, rollback, and troubleshooting guide.
- `openwrt-port/config/hg323dac-initramfs.config` — Phase 1 RAM-only `initramfs` configuration (`ethtool`, `uboot-envtools`, `mtd`, `iperf3`, `i2c-tools`, `devmem`, zero OpenSSL).
- `openwrt-port/config/hg323dac-wifi24-test.config` — Built-in 2.4 GHz `RTL8192FR` Wi-Fi image config (`kmod-{cfg80211,mac80211,rtl8192fe}=y`, `wireless-regdb=y`, `wpad-basic-mbedtls`, no kernel debug info, zero OpenSSL/Python/`fw3`/USB/VoIP).
- [`hg323dac-dualband-router.config`](openwrt-port/config/hg323dac-dualband-router.config) — Both Wi-Fi drivers, `wpad-basic-mbedtls`, `wireless-regdb`, `luci-app-onu`, `iw` and `iperf3` in the `8.5 MiB` sysupgrade image. Follow the [setup guide](docs/WIFI5_SETUP.md) to stage private firmware and calibration.
- `openwrt-port/package/utils/i2c-tools-min/` — Strips Python 3 / BlueZ / OpenSSL deps from `i2c-tools`.
- `openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts` — Phase 1 DTS (all MTDs read-only, top `2.5 MiB` BBT tail preserved, PCIe disabled).
- `scripts/apply-port.sh` — Idempotent port-staging script shared by CI and local builds.

## Porting Roadmap

1. **Phase 0 (Done)** — Read-only discovery, flash/ECC/U-Boot env inspection, and verified off-repo backups.
2. **Phase 1 (Done)** — RAM-only `initramfs` boot verified (4 VPEs, 256 KiB L2, 117.9 MiB RAM, byte-exact BCH-6/512B NAND reads, `GN25L95` I2C DDM, `lan2` 1G + `iperf3`).
3. **Phase 2 (Done)** — Auto `fw_env.config`, 3 LEDs + 2 IRQ keys, both PCIe Wi-Fi radios enumerated (`10ec:f812`, `10ec:818c`), PHY IDs `0x001cc981` verified (keep `pcie0`/`pcie1` off in wired builds to save ~10 °C).
4. **Phase 3 (Done)** — Persistent single-slot SPI-NAND OpenWrt verified (`5 MiB` raw `kernel` + `109 MiB` `ubi`, `boot`/`config`/BBT protected, reboot persistence OK) (dual-bank safe staging or single-slot `5 MiB` raw `kernel` + `109 MiB` `ubi` reclaiming stock slots once verified, keeping `boot`/`env`/`env2`/`config`/BBT intact).
5. **Phase 4 (Done — RX Locked)** — XPON bring-up (`GN25L95` + local `rtkbosa_k.bin` + `PONPBO` `BIT(5)|BIT(25)` + `RTL9607C rev C V3` SerDes `rx_state=0x111`, `oamd` / `pon-track`, laser OFF). *GPON untested.*
6. **Phase 5 (Done — Live on `192.168.5.1`)** — GUI router stack (`luci-app-onu`, `fw4`, SQM/CAKE `90/90`, DoH, non-NTS IPv4 Chrony, Mosquitto MQTT+WS off, `hg323dac-tidy`, `eth0` IRQ `24` on `CPU1`, `keep.d` calibration backup).
7. **Phase 5.5 (Offline Proof Done; WAN Deferred)** — `GN25L95` `PW2` unlock and `+2.43 dBm` pure-driver TX verified offline; live EPON registration (`epon_mac`, opt-in `laser=1`, `oamd`), PPPoE 2nd-floor test, and raw vs. SQM speed tests remain deferred ([`docs/LIVE_FTTH_CHECKLIST.md`](docs/LIVE_FTTH_CHECKLIST.md)).
8. **Phase 6 (Wi-Fi)** — [`wifi24-router`](docs/WIFI24_SETUP.md) provides 2.4 GHz. Commit `f9a4bcd` wired `dualband-router` into PCIe0 overlay staging and weekly release builds. Both APs passed HT20 client checks. Next, [tune 40/80 MHz operation](docs/PHASE6_RTL8812FR_BRINGUP.md#next-steps), implement hardware ACK feedback and rate control, and measure both bands with `iperf3`.
9. **Phase 7 (`weekly-release.yml` Dry-Run PASSED)** — Release editions (`wired-router`, `minimal-onu`) verified green in `workflow_dispatch` run `51683353432` (`prune-caches` green, `release` skipped, `22m42s`), [`docs/INSTALLATION.md`](docs/INSTALLATION.md) + rollback docs, [`docs/CI_BUILD_SPEED.md`](docs/CI_BUILD_SPEED.md), and `CONFIG_KERNEL_DEBUG_INFO*` disabled across GUI/Wi-Fi configs.
10. **Deferred (Last of Last Priority)** — FXS (`IC12` MaxLinear `SLLU4` / `DUSLIC XS` / `rtkfxs`). SIP/VoIP over LAN/Wi-Fi QoS is documented in [`docs/VOIP_SIP_SETUP.md`](docs/VOIP_SIP_SETUP.md). No USB drivers (v4.1 has no populated USB connector).

## License & Credits

Repository license: **`GPL-2.0-only`** ([`LICENSE`](LICENSE), [`NOTICE`](NOTICE)). Individual files keep their own SPDX headers (e.g. devicetrees marked `GPL-2.0-or-later OR MIT`).

### Reusing This Repository
If you fork, redistribute, publish firmware images based on this port, or reuse code, scripts, or docs from this repository, please preserve all copyright and license notices (required under GPL-2.0) and credit **Mr-T-443** with a link to [`Mr-T-443/hg323dac-openwrt`](https://github.com/Mr-T-443/hg323dac-openwrt) and any issues or discussions you rely on (including [digisol-gr6011-openwrt#1](https://github.com/Mr-T-443/digisol-gr6011-openwrt/issues/1)).

### Credits & Acknowledgments
- **[imathanasia](https://github.com/imathanasia)** ([GitLab](https://gitlab.com/imathanasia)) — RTL9607C install architecture notes and hardware findings exchanged on [digisol-gr6011-openwrt#1](https://github.com/Mr-T-443/digisol-gr6011-openwrt/issues/1) (D-Link G416, `RTL9607C rev A`): dual-bank `sw_active`/`sw_commit`/`sw_tryactive` watchdog-armed trial boot flow, Bank-0 / single-bank reclaim install approach, RAM-boot write guard, offline `nandsim` validation harness design, and USB/DWC xHCI PHY register notes (`0x1814xxxx`).
- **[OpenWrt `realtek/rtl960x`](https://github.com/openwrt/openwrt)** (`b4e9ce138397`) — Upstream Linux 6.18 target, `rtl9607c-vb.dtsi`, GMAC/DSA switch, SPI-NAND, and Realtek BCH ECC drivers.
- **[DIGISOL DG-GR6011 OpenWrt Port](https://github.com/Mr-T-443/digisol-gr6011-openwrt)** — Shared `i2c-tools-min` helper and upcoming `GN25L95` BOSA, `oamd`, and `pon-track` baseline.
- **[`AndreZiviani/odi-oss`](https://github.com/AndreZiviani/odi-oss)** (`GPL-2.0`, PR #578 `d37abe14e955`) — Copyright © 2026 The `odi-oss` contributors; 12 freestanding C11 EPON OAM protocol files in `openwrt-port/package/oamd/src/` (`GPL-2.0-or-later`).
- **[`jameywine/realtek-registers`](https://github.com/jameywine/realtek-registers)** — RTL9607C register map reference (`PORT_PON=5`, PBO/OAM/RMA/SerDes deltas).
- **OpenWrt Forum RTL9607C Thread (#240741)** — `jameywine`, `ProMix0`, `plappermaul`, and `dheerajreddy_j` for upstream RTL9607C target/DTS reference work (`alphion_asee-1447`, `bt-g711ax`).
