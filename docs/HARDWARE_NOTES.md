# Hardware Notes — Netlink / V-SOL `HG323DAC` (HW V4.1)

Consolidated, public-safe hardware reference for the **Netlink / V-SOL `HG323DAC` HW V4.1** (`HG-R48080L4G`) OpenWrt port (`realtek/rtl960x`, Linux `6.18.68`, `mips_24kc_musl` big-endian, pinned snapshot `b4e9ce138397`).

> **Zero-secret notice:** This reference contains no real MAC addresses, IP addresses, LOIDs, serial numbers, credentials, PSKs, raw calibration values, or local filesystem paths. Device-specific backups and calibration blobs belong strictly outside git (`chmod 0700` dir / `0600` files).

**Related:** [README](../README.md) · [Task Tracker](../TASK.md) · [Installation & Recovery](INSTALLATION.md) · [Phase 0 Findings](PHASE0_FINDINGS.md) · [U-Boot Findings](UBOOT_FINDINGS.md) · [Phase 2 Verification](PHASE2_VERIFIED.md) · [Phase 3 Persistent NAND](PHASE3_VERIFIED.md) · [Phase 5.5 TX Debug](PHASE5_5_TX_DEBUG.md) · [Phase 6 2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md) · [Phase 6 5 GHz Plan](PHASE6_RTL8812FR_PLAN.md) · [Phase 8 FXS Plan](PHASE8_FXS_PLAN.md)

---

## 1. Core Platform Summary

| Subsystem | Verified Specification | Notes |
|---|---|---|
| **Board / Model** | Netlink / V-SOL `HG323DAC` HW V4.1 (`HG-R48080L4G`) | DT compatible: `"netlink,hg323dac-v41"`, `"realtek,rtl9607c-soc"` |
| **SoC** | Realtek **`RTL9607C rev C`** (`0x96071801`*) | *Discrepancy note: [Task Tracker](../TASK.md) records `0x96071801`; [Phase 0](PHASE0_FINDINGS.md) and [README](../README.md) log `0x96070001`, subtype `0x11` (`otp read chip_mode` -> `0x11 0x0 0x0`). OpenWrt `6.18.68` prints `Realtek RTL9607C subtype 11 rev B (6831) SoC with 128 MB`. |
| **CPU & Caches** | 4× `MIPS interAptiv (multi) V2.0` VPEs @ `1150 MHz` (`mips32r2` BE) | L1 I `64 KiB` (4-way, 32 B), L1 D `32 KiB` (4-way PIPT, 32 B), L2 `256 KiB` (8-way, 32 B) enabled natively; `RLX5281` `600 MHz` secondary core noted in U-Boot banner |
| **Clocks** | `CPU 1150 MHz`, `DDR2 525 MHz` (16-bit), `LXB 200 MHz`, `SRAM 500 MHz`, `SPIF 100 MHz` | Verified from `Bismarck Preloader 3.7` / `U-Boot 2020.01` and OpenWrt `6.18` boot logs |
| **RAM** | **`128 MiB` DDR2** (`0x08000000`) | OpenWrt sees `~117.9 MiB` `MemTotal` (`~68.8–70.3 MiB` `MemAvailable` wired-only; `63.1 MiB` with 2.4 GHz AP). PBO `no-map` windows: `pbo-us@6f00000` (`1 MiB`) and `pbo-ds@7f00000` (`1 MiB`). |
| **SPI-NAND Flash** | **`128 MiB` `FM25S01A`** (Fudan Micro, SLC, ID `0xa1:0xe4`) | Page `2048 B`, OOB `64 B` (`22 B` free in Linux / U-Boot), erase block `128 KiB` (`64` pages/block), **BCH-6 / 512 B** ECC in OOB (`4 × 10 B` syndromes at `0x18..0x3f`); `0` bad blocks across verified unit |
| **Interrupt Controller** | MIPS CM + **GIC** (`0x1fbc0000`, span `0x20000`) | `NR_IRQS: 256`; does **not** use `RTL9603CVD` custom `GISR` (`irq-rtl9603d-gisr`) |
| **Serial Console** | `ttyS0` (`16550A`), MMIO `0x18002000`, `115200 8N1` | `3.3 V` USB-TTL header; stock IRQ `39` (`GIC_SHARED 23`) |
| **Watchdog** | `realtek-otto-wdt` (`0x18003260/64/68`) | Control reg `0x18003268` (`0xE5400000` under OpenWrt; `0` while halted at `Phoebus#`) |
| **Ethernet & Switch** | 2× external GbE RJ45 (`lan1` = `port0` / `PHYAD 0`, `lan2` = `port1` / `PHYAD 1`, PHY ID `0x001cc981`) | `eth0` (`18012000.ethernet`, `IRQ 24` pinned to `CPU1`, MTU `1508`), CPU port `9`, standalone `pon0` = switch port `5` |
| **USB** | **NOT POPULATED** | **No physical USB connector is populated on HW V4.1** (silkscreen/footprint only). USB host/storage/tethering drivers are intentionally omitted from all configs. |

---

## 2. Optical / BOSA Subsystem (`Semtech GN25L95`, EPON-First)

| Item | Specification / State |
|---|---|
| **Transceiver / BOSA** | **Semtech `GN25L95`** on `i2c_mst1` (`i2c-0`, `0x50` EEPROM + `0x51` SFF-8472 DDM / LUT tables) |
| **PON Hardware Block** | `realtek,rtl9607c-pon` (`serdes 0x1b040000`, `gpon 0x1b700000`, `pbo 0x1bf02000`), switch port `5` (`pon0`), `SDS_CFG=0x1b000270` (`0x0c` = EPON), `PONPBO` enable reg `0x1800063c` (`BIT(5)\|BIT(25)`) |
| **Cold-Boot Calibration** | Unit-specific `rtkbosa_k.bin` (`1024 B`, extracted offline from `mtd3:config` YAFFS2, stored mode `0600`, preserved by `keep.d/hg323dac`, never committed) loaded via `S98hg323dac-bosa` -> `init_from_bin` |
| **`PW2` Unlock Sequence** | `gn25l95.c` unlocks Table 2 by trying default `0xffffffff` first (on cold power cycle, Table 2 RAM is blank `T2[0xcd..0xd0]=00 00 00 00`, so `0xffffffff` or `0x00000000` unlocks it; overwriting with calibration `PW2` before loading Table 2 re-locks `c7=0xff`/`b1=0xff` and leaves `hwmon1` DDM at all zeros / RX in LOS), then calibration `PW2` (`buf[0x24d..0x250]`, written to `T2[0xcd..0xd0]`), then `0x00000000`. Enforces `PERSIST_OFF`-first guard (`T2[0xc7]=0x03`), `0xc4` clear/restore, `T0`/`T2[0x80..0xf7]` bounds cap, and read-back verification |
| **`tx-disable` GPIO** | **`gpio0-2`** (`GPIO_ACTIVE_HIGH` — physical `1` = laser OFF, `0` = released). Owned exclusively by `&pon`; initialized `GPIOD_OUT_HIGH` |
| **`tx-power` GPIO** | **`gpio0-4`** (`GPIO_ACTIVE_LOW` — physical `1` = TX power rail OFF, `0` = ON; matches stock `CONFIG_TX_POWER_TURN_ON_FEATURE`). Enabled only inside `sds_enable_laser()` and forced OFF by `sds_keep_laser_off()` and safety cutoffs |
| **`REG_BEN_TTL_OUT`** | `SDS_ANA_COM_REG17` (`0x5c4`), `BIT(0)` (`REG_BEN_TTL_OUT`). **Required to be `1`** for optical bias/TX on `HG323DAC` (`0x2a99` / `0x2a89` drive `~10 mA` / `+2.41–2.43 dBm`; `0x2a88` with `TTL=0` produces zero TX) |
| **Default Laser Policy** | `laser=0`, `epon_auto_init=0`, `gpio0-2` HIGH, `gpio0-4` HIGH. Automatic cutoffs trip on `thermal_alarm` (`>= 85 °C`), `bias_overcurrent` (`>= 80 mA`), optional `pulse_timeout`, `init_error`, and `pbo_init_timeout`. GPON (`O1`–`O5`) is untested. |
| **Devmem Warning** | Never read unclocked PBO (`0x1bf02000`) or GPON (`0x1b700000`) windows via raw `devmem` on `RTL9607C`. |

---

## 3. Wireless Radios (PCIe)

| Radio / Ref | Device ID & Bus | Band / Std / Driver | Reset GPIO | MMIO / IO Windows | Status & Thermal Note |
|---|---|---|---|---|---|
| **`IC11` `RTL8192FR`** (`N6DP1H1 GN27`) | `10ec:818c` on **`pcie1`** (`18b00000.pcie`, `0001:00:01.0`, `revB` Gen1x1, `2.5 GT/s`) | **2.4 GHz** 802.11n, HAL `8192FE`; native `mac80211` `rtl8192fe` (`GPL-2.0-only`) | `gpio1-7` (GPIO `39`, active-low) | `BAR 2`: `0x19000000-0x1900ffff` / `BAR 0`: `0x11000-0x110ff` | **Live-verified AP** (`CH 6` `HT20` `WPA2-CCMP`, `GIC 57`, `FW v7.3`, `46.0 °C`, `63.1 MiB` `MemAvailable`, CI `51678399506`). Unit cal blob (`r15-8192fe-cal.bin`, `124 B`, `0600`) stays off git. `HT40+` client test pending. |
| **`RTL8812FR`** (`MB1TWP1 GN21`) | `10ec:f812` on **`pcie0`** (`18b20000.pcie`, `0000:00:01.0`, `revB` Gen2x1) | **5 GHz** 802.11ac, HAL `8812FE`; planned native `mac80211` `rtl8812fe` (Option B) | `gpio1-8` (GPIO `40`, active-low) | `BAR 2`: `0x1a000000-0x1a00ffff` / `BAR 0`: `0x1000-0x10ff` | **Disabled by default** in main DTS. M1 probe-only & pure proto helpers merged; `M2`–`M6` pending (see [Phase 6 5 GHz Plan](PHASE6_RTL8812FR_PLAN.md) and [5 GHz Bring-Up](PHASE6_RTL8812FR_BRINGUP.md)). |

- **Thermal baseline:** Wired-only idle die temp is **`47.0 °C`** (`49.0 °C` early persistent check; critical trip `105 °C`). Enabling both PCIe PHYs without drivers increased idle die temp by **`+10.0 °C`** (`47.0 °C -> 57.0 °C`). Keep unused PCIe nodes disabled in wired-only editions.
- **IRQ mapping note:** Static DTS estimates predicted `pcie0` `GIC_SHARED 49` (stock `65`) and `pcie1` `GIC_SHARED 50` (stock `66`); live `RTL8192FR` bring-up on `pcie1` actually bound `GIC 57`. Always verify live `/proc/interrupts` after driver probe.

---

## 4. FXS / VoIP SLIC (`IC12`)

- **Silicon:** **`IC12` = MaxLinear `SLLU4`** (`SP5LK.0 2328 K`, `DUSLIC XS` family).
- **Stock `3.18.24` notes:** `DUSLIC XS v1.3.1.0`, `slic_id=3`, `slic_md=3`, `ZSI_ISI_PIN_MODE=0x40018c7`, char minors `40/1 CL`, `60/24 DD`, `1/1 mgr-ioc`; stock IRQ `61: aipc_irq`.
- **Status:** **Deferred / last priority** — omitted from all current configs and banned in `scripts/apply-port.sh` until live PPPoE and Phases 6–7 are complete. See [Phase 8 FXS Plan](PHASE8_FXS_PLAN.md) for the `RTL9603CVD` vs. `RTL9607C` port analysis and unresolved reset/bus/silicon checks (`gpio0-5` vs `gpio0-28`, `ZSI`/`ISI` vs standard `PCM`, `IO_MODE_EN` `[17:15]` vs `[14:13]`).

---

## 5. GPIO & Pinmux Quick Map (`RTL9607C`, `IO_GPIO_EN=0x1b000038`)

| Bank / Pin | Global GPIO | Assignment | Status |
|---|---|---|---|
| `gpio0-2` | `2` | Optical `tx-disable` (active-high, `1` = laser OFF) | Owned by `&pon` — **DO NOT repurpose** |
| `gpio0-4` | `4` | Optical `tx-power` (active-low, `1` = OFF, `0` = ON) | Owned by `&pon` — **DO NOT repurpose** |
| `gpio0-5` | `5` | Candidate SLIC `RST#` (per stock `0x801be940` `0x96070001` branch) | **Unverified** — confirm PCB continuity |
| `gpio0-10` | `10` | `green:status` (PON LED, active-low) | `gpio-leds` |
| `gpio0-21` | `21` | `red:indicator` (LOS LED, active-low) | `gpio-leds` |
| `gpio0-28` | `28` | Candidate SLIC `RST#` (generic SDK `disableSlic.sh` / Phase 2 note) | **Unverified** — untouched |
| `gpio1-2` | `34` | `wps` button (active-low, `KEY_WPS_BUTTON`) | `gpio-keys` |
| `gpio1-5` | `37` | `reset` button (active-low, `KEY_RESTART`) | `gpio-keys` |
| `gpio1-7` | `39` | `pcie1` reset (`RTL8192FR` 2.4 GHz, active-low) | Owned by `&pcie1` |
| `gpio1-8` | `40` | `pcie0` reset (`RTL8812FR` 5 GHz, active-low) | Owned by `&pcie0` |
| `gpio1-9`, `gpio1-10` | `41`, `42` | `uart0` console (`ttyS0`) | Console — **DO NOT repurpose** |
| `gpio1-28` | `60` | `green:power` (Power LED, active-low) | `gpio-leds` |
| `gpio1-30` | `62` | Optical `INTR_PIN` / untouched pin noted in Phase 0/2 | Leave untouched until confirmed |

*Critical `IO_MODE_EN` (`0x1b023014`) note:* On `RTL9607C`, bits `[14:13]` are `I2C_EN` (used by `GN25L95` `i2c_mst1`), whereas SLIC modes sit at `[17]` (`SLIC_PCM_EN`), `[16]` (`SLIC_ZSI_EN`), and `[15]` (`SLIC_ISI_EN`). Never apply `RTL9603CVD` `GENMASK(14,13)` bit masks here.

---

## 6. Flash Layout (`FM25S01A`) & Safe MTD Rules

| MTD (OpenWrt) | Offset | Size | Label | Protection / Contents |
|---|---|---|---|---|
| **`mtd0`** | `0x0000000` | `768 KiB` | `boot` | **READ-ONLY — NEVER TOUCH.** Bismarck Preloader 3.7 + `U-Boot 2020.01` (`Phoebus#`), raw `0x840` (`2048+64`) ECC on blocks `0..5` (incompatible with standard Linux MTD ECC; triggers `ECDEAD07`) |
| **`mtd1`** | `0x00c0000` | `128 KiB` | `env` | **DO NOT ERASE/WRITE.** Redundant U-Boot env (`env_size=0x4000`, `erase=0x20000`) |
| **`mtd2`** | `0x00e0000` | `128 KiB` | `env2` | **DO NOT ERASE/WRITE.** Redundant U-Boot env (note: U-Boot auto-updates `env2` on cold boot — expected) |
| **`mtd3`** | `0x0100000` | `10.5 MiB` | `config` | **READ-ONLY — NEVER TOUCH.** Stock YAFFS2 `/var/config` holding unit `rtkbosa_k.bin` (`1024 B`) & factory XMLs |
| `mtd4` | `0x0b80000` | `5 MiB` | `kernel` | OpenWrt raw legacy LZMA uImage (`Phoebus#` `b0` / `fl_kernel1`, load/ep `0x80100000`) |
| `mtd5` | `0x1080000` | `109 MiB` | `ubi` | Auto-attached `ubi0` (`vol 0`: `rootfs` SquashFS, `vol 1`: `rootfs_data` UBIFS) |
| *(unallocated)* | `0x7d80000` | `2.5 MiB` | *(BBT tail)* | Top 20 erase blocks reserved for flash-based BBT — keep unallocated |

### Mandatory Flash & Bootloader Safety Rules
1. **Never erase, write, or reformat `mtd0`–`mtd3`** (`boot`, `env`, `env2`, `config`). Blocks `0..5` use a raw `0x840` preloader format; writing standard Linux MTD data to `mtd0` can brick the board without an external SPI programmer.
2. **Never run `saveenv` or `otp write`** during normal operation or RAM-boot tests (note `U-Boot` itself refreshes `env2` automatically on cold boot).
3. **Use `/etc/fw_env.config` with `0x4000` env size** (not `0x20000`) for read-only `fw_printenv` inspection of `mtd1`/`mtd2`.
4. **Always RAM-boot `initramfs` first** at `0x83000000` (`tftpboot 0x83000000 ...; iminfo 0x83000000; bootm 0x83000000`) so it does not overlap the decompressed kernel entry at `0x80100000`. The board's `sysupgrade` hook intentionally refuses implicit writes from `tmpfs` unless explicitly overridden with `-F`.
5. **Keep full off-device backups** (`mtd1`–`mtd3` + stock `k0`/`r0`/`k1`/`r1` + `rtkbosa_k.bin`) strictly outside git (`0700`/`0600`).
