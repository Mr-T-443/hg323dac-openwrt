# Phase 6 Architecture Plan — `RTL8812FR` (`5 GHz`, `10ec:f812`) `mac80211` Port

**Date:** 2026-12-25  
**Target:** Netlink / V-SOL `HG323DAC` HW V4.1 (`RTL9607C rev C`, OpenWrt `b4e9ce138397`, Linux `6.18.68`, `backports-7.2-r23`, `mips_24kc_musl` big-endian, `CONFIG_DMA_NONCOHERENT=y`, `CONFIG_WEAK_ORDERING=y`)  
**Radio:** `RTL8812FR` (`MB1TWP1 GN21`, HAL `8812FE`, `pcie0` `0x18b20000`, `0000:00:01.0`, `10ec:f812`, `GIC_SHARED 49`, `gpio1 8` active-low reset, `BAR 2` `0x1a000000-0x1a00ffff`, `BAR 0` `0x1000-0x10ff`)  
**Default Policy:** `pcie0` stays **disabled** in [`rtl9607_netlink_hg323dac-v41.dts`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts) until the driver is proven on RAM boot (`rtl9607_netlink_hg323dac-v41-wifi-test.dts`). See [`PHASE6_WIFI_RESEARCH.md`](PHASE6_WIFI_RESEARCH.md) for the PCIe/IRQ/BE baseline.

## 1. Reference Sources Audited

| Source | Role | Key Constraint / Note |
|---|---|---|
| `jameywine/GPL-for-GP3000` (`linux-5.10.x/.../rtl8192cd/`) | Read-only vendor HAL reference (`Hal8812FEGen.c`, `Hal8812FEDef.h`, `Hal8812FGen.c`, `Hal88XXFirmware.c`, `Hal88XXTxDesc.c/h`, `Hal88XXRxDesc.c`, `phydm/rtl8812f/`, `phydm/halrf/rtl8812f/`, `WlanHAL/Data/8812F/`) | Notice `Hal8812FEGen.c` still has `TODO` stubs (`StopHW8812FE`, `ResetHWForSurprise8812FE`, `TXPowerTracking_ThermalMeter_Tmp8812F`) and delegates core init to `Hal88XX` + `HALMAC` + `PHYDM` |
| `tinyredphoenix/DLink-R15-OpenWRT` (`openwrt-overlay/rtl8192fe/`, `6,673` lines) | Native Linux `6.18` MIPS BE `mac80211` driver template (`10ec:818c`, `2T2R`, `RFE3`, `25 MHz` XTAL) | Proven BE-safe `__le32` descriptor, DMA fencing, `conf_mutex`, `debugfs`, and `mac80211` lifecycle patterns |
| `sowarden/hh71vm-openwrt` (`docs/driver-reuse.md`, `docs/sources.md`, `docs/known-issues.md`) | Integration & provenance lessons (`RTL8812FE` slot 0, `RFE0` on Linux `4.14` `rtl8192cd`) | Warns not to blindly copy another board's `RFE` type, calibration layout, or private vendor `rtl8192cd` coupling |

## 2. Exact Hardware & Driver Deltas (`RTL8812FE` vs. `RTL8192FE`)

| Area | `RTL8192FE` (`10ec:818c`, `2.4 GHz`) | `RTL8812FE` / `RTL8812FR` (`10ec:f812`, `5 GHz`) | Porting Impact |
|---|---|---|---|
| **PCIe `InitPON` & power sequence** | `InitPON8192FE`: sets `REG_RSV_CTRL=0`, XTAL ref (`REG_AFE_CTRL5`), runs `rtl8192F_card_enable_flow`, polls `REG_SYS_PW_CTRL` `0x20000`, toggles `APS_FSMCO`, clears `BIT_FEN_CPUEN`, writes `REG_LDO_SWR_CTRL` (`0xc3`/`0x83`) | `hal_Associate_8812FE()` binds `InitPON88XX` (HALMAC `halmac_pre_init_system_cfg` + `halmac_mac_power_switch(ON)`). Standalone `InitPON8812FE()` writes `REG_RSV_CTRL=0` twice (first-IO workaround note), sets `0x10C2 \|= BIT(1)`, and runs `rtl8812F_card_enable_flow` (`Hal8812FPwrSeqCmd.c`) | New `fw8812.c` power-on/off flows; confirm whether `0x10C2` and first-write `REG_RSV_CTRL` quirk apply on `RTL9607C` `pcie0` |
| **MCU & firmware format** | **8051** MCU: `rtl8192Ffw.bin` (`30,602 B`), `32 B` header (`sig=0x92f1`, `ver=5.0.0`), direct SRAM download at `0x4000` via `REG_8051FW_CTRL` (`0x0080`) | **MIPS 3081 WCPU**: `rtl8812Ffw.bin` (`138,840 B`), **`64 B` `RTL88XX_MIPS_FW_HDR`** (`sig=0x8812`, `ver=4.3.0`, `2021-05-30`, `TOTAL_DMEM_SZ=0x80200000`, `FW_CFG_SZ=11,384`, `IROM=65,536`, `IRAM=29,600`, `ERAM=97,768`). Note `rtl8812FfwMP.bin` (`77,264 B`) is an older 2016 MP image with `sig=0x8822`, `ver=7.0.0` | **Complete rewrite** of FW loader in `fw8812.c` using `InitMIPSFirmware88XX` flow: `TXDMA -> TXPKTBUF -> DDMA` (`0x1200..0x12ff`, `InitDDMA88XX`) in `0x8000` (`32 KiB`) blocks with `8 B` checksum dummy trailer into `OCPBASE_DMEM`/`OCPBASE_IMEM` + `ERAM` check |
| **MAC / LLT / TXPKTBUF** | `InitMAC88XX` + `InitLLT_Table88XX` (`256` pages) | `InitMAC88XX` + **`InitLLT_Table88XX_V1`** (shared V1 path with `8814A`/`8822B`/`8821C`/`8822C`, verifying `TXPKTBUF_LLT_PAGECNT_V1` + `TX_PAGE_CNT_RSV_V1` against `TXPKTBUF_TOTAL_PAGECNT_V1`) | Verify exact `8812F` total page count from `HALMAC` / live `pcie0` register read before finalizing LLT table setup |
| **TX/RX descriptors & BD layout** | `SIZE_TXDESC_88XX = 40 B` (`10 dwords`), `SIZE_RXDESC_88XX = 24 B`, `FillTxDesc88XX`, `FillBeaconDesc88XX` | **`SIZE_TXDESC_88XX_V1 = 48 B`** (`12 dwords`), `SIZE_RXDESC_88XX = 24 B`, `FillTxDesc88XX_V1`, `FillBeaconDesc88XX_V1`, `QueryRxDesc88XX_V1`, `UpdateRXBDInfo88XX` | Parameterize `TXDESC_SIZE` (`48` vs `40`) and extend `__le32` TX descriptor struct to `dw[12]` with VHT rate/BW/NSS fields and BE-safe readback |
| **Register tables (`Data/8812F/` vs `Data/8192F/`)** | `MAC_REG_8192Fmp` (`1,477 B`), `PHY_REG_8192Fmp` (`17,947 B`), `AGC_TAB_8192Fmp` (`4,853 B`), `RadioA_8192Fmp` (`6,922 B`), `RadioB_8192Fmp` (`3,750 B`) | `MAC_REG_8812Fmp` (`2,244 B`), `PHY_REG_8812Fmp` (`13,930 B`, `_hp` `24,698 B`), `AGC_TAB_8812Fmp` (`4,561 B`, `_hp` `10,940 B`), `RadioA_8812Fmp` (`4,909 B`), `RadioB_8812Fmp` (`3,787 B`), `TxPowerTrack_AP_8812Fmp` (`2,768 B`) | Replace `tables.h` completely with `tables8812.h` generated/parsed cleanly from the matching `RFE` variant (verify `iPA` vs `ePA`/`_hp` first!) |
| **Band, channel & `80 MHz` VHT BW** | `2.4 GHz` CH `1..13`, HT20/40 (`0x800` `RFMOD`, N-series regs) | `5 GHz` CH `36..177` (sub-bands in `RF 0x18[18:17]`: `00` `<=5320`, `01` `>=CH80`, `10` `>CH144`, plus `BIT(16)\|BIT(8)`). `0x454 BIT(7)` CCK check, `0x1c80[29:24]=0x22` CCA mask, `0x808[6:4]=0x3` TX DFIR. BW20/40/80 via **`0x9b0`** (`[3:0]=0x0/0x5/0xa`, `[15:8]` pri ch), **`0x9b4`** (`[10:8]` DAC, `[22:20]` ADC), `0x810` RX DFIR, `RF 0x18[13:12]`, `RF 0xee/0x33/0x3f` (`0x18`/`0x10`/`0x8` RXBB), `0xcbc[21]` pilot smoothing, `0x88c[15:12]` subtune (`0x1`/`0x1`/`0x6`), `0x1a00[4]` (40M) | New `phy8812.c` implementing `5 GHz` `ieee80211_supported_band`, `HT20/40` + `VHT80` channel defs, `config_phydm_switch_channel_8812f` / `switch_bandwidth_8812f` sequences, and `NBI` spur handling (`CH151/153/155`) |
| **RF calibration (`IQK`/`LCK`/`DPK`/`TSSI`)** | `iqk.c`: 2T2R N-series LOK + IQK (`0xe28..0xecc`), checked `LCK`, thermal tracking via `RF 0x42` | Dedicated `phydm/halrf/rtl8812f/` stack: `halrf_iqk_8812f.c` (`NCTL`, CFIR clean, `RF 0xb0` workaround), `halrf_dpk_8812f.c` (digital pre-distortion for VHT linearity), `halrf_tssi_8812f.c` (closed-loop TX power DCK/DE), `halrf_rfk_init_8812f.c`; note `Hal8812FEGen.c` marks `TXPowerTracking_ThermalMeter_Tmp8812F` as temporary | Stage `iqk8812.c` incrementally: start with `LCK` + basic `IQK` at low fixed TX power; defer `DPK`, closed-loop `TSSI`, and SU/MU `TxBF` (`0x14c0`, `0x1680..0x168e`) until basic 5 GHz TX/RX is stable |
| **`TXAGC` power tables** | Direct N-series BB writes (`0xe00..0xe1c`, `0x830..0x86c`) | `config_phydm_write_txagc_8812f()` updates per-path array `TXAGC_IDX_8812F[path][hw_rate]` spanning OFDM, HT `MCS0..15`, and **`VHT 1SS/2SS MCS0..9`** (`ODM_RATEVHTSS2MCS9`) | Implement AC/VHT TXAGC writer and `PHY_REG_PG_8812Fmp_Type*` mapping matched to the unit's verified `RFE` type |
| **`RFE` type & `HW_WLAN0_*` XML schema** | `RFE3` (`HW_WLAN1_*` schema, compact 2.4 GHz arrays) | `Data/8812F/` ships `Type0..Type14` (`PHY_REG_PG` and `TXPWR_LMT`); `phydm_hal_api8812f.c` branches on `rfe_type` `1,2,3,4,6,7,9,11` (`HH71VM` uses `RFE0`). `HG323DAC` Luna XML holds **`97` `HW_WLAN0_*` keys** (see Section 4) | **Do not guess `RFE` type.** Inspect stock `3.18.24` boot log/RF switch GPIOs or `eFuse` before picking `iPA` vs `ePA` tables (`hh71vm-openwrt` explicitly warns wrong `RFE` causes poor or unsafe RF behavior) |
| **Beamforming / `MU-MIMO`** | Not supported (`802.11n`) | `Hal8812FEGen.c` includes SU/MU VHT TxBF (`0x14c0`, `0x167c..0x168e`, `0x6f4`, `0x71b`) | Disable `TxBF` / `MU-MIMO` in v1 bring-up to reduce risk and complexity |

## 3. Native `mac80211` vs. `rtl8192cd` Forward-Port Trade-Off

- **Recommended path — Native `mac80211` `rtl8812fe` (modeled on `DLink-R15-OpenWRT/rtl8192fe`):**
  - Clean Linux `6.18` / `backports-7.2` `cfg80211`/`nl80211` integration, works natively with OpenWrt `wpad-basic-mbedtls` (zero OpenSSL) and `iw`/`luci`.
  - Enforces big-endian `__le32`, `dma_wmb()`, and 32-byte non-coherent cache sync from day one.
  - Lower RAM footprint (`~4–10 MiB` est. vs `~10–24 MiB` for monolithic `rtl8192cd`).
- **Rejected fallback — Monolithic `rtl8192cd` forward-port:**
  - High Linux `3.18`/`5.10` -> `6.18` API churn (timers, NAPI, procfs, `dev_addr`, GCC 14/15 strictness), pervasive `kseg1`/`virt_to_bus()` shortcuts, reversed BE bitfields, private ioctls (`0x89f2`), and large static MIB tables. Only useful as a read-only reference for register sequences.

### Proposed File Map (`drivers/net/wireless/realtek/rtl8812fe/`)

| File | Origin | Responsibility |
|---|---|---|
| `main.c` | Reuse skeleton from `rtl8192fe/main.c` | PCIe probe (`10ec:f812`), balanced error recovery/DMA fencing, `ieee80211_hw` (`5 GHz` band, HT20/40 + VHT80, `MFP_CAPABLE`), `macid` bitmap, VIF/AP/STA callbacks, calibration loader hook |
| `dma.c` | Reuse & widen from `rtl8192fe/dma.c` | TXBD/RXBD rings, NAPI RX/TX completion, `InitLLT_Table88XX_V1`, **48-byte `TXDESC_V1`**, `BCNQ` offload, `PHYSTS` AC/VHT RSSI decode, `RX_DW2_C2HPKT` filter |
| `debugfs.c` | Reuse from `rtl8192fe/debugfs.c` | `conf_mutex`-guarded `stats` / `cal` views (`tx_bd_err`, `rx_recovery`, `lck_ok`, `iqk_ok`, `fw_ver`, `rfe_type`, `temp`, `txagc`) |
| `rtl8812fe.h` | New (derived from `rtl8192fe.h`) | Driver private state, `48 B` TXDESC V1 structs, `5 GHz` calibration struct (`2T2R` Path A/B), module params |
| `reg8812.h` | New (derived from `reg.h` + `8812_reg.h`) | Shared 88XX regs + `DDMA` (`0x1200..0x12ff`), `0x9b0`/`0x9b4`/`0x1a00`/`0x1c80`, `V1` BD/LLT offsets |
| `fw8812.c` | **New** | `InitPON8812FE` / power-off, `64 B` MIPS FW header validation, `TXDMA->TXPKTBUF->DDMA` chunked DMEM/IMEM/ERAM loader, H2C/C2H ack helpers, local calibration blob loader |
| `phy8812.c` | **New** | `5 GHz` `MAC`/`PHY`/`AGC`/`RadioA`/`RadioB` init, `RFE` pinmux/TRX table, `XCAP` ramp, `CH 36..177` + `BW20/40/80` switch, `VHT` `TXAGC` with `IN`/`ETSI` limits, thermal tracking |
| `iqk8812.c` | **New** | Checked `LCK` + `2T2R` Path A/B `5 GHz` `IQK` (`halrf_iqk_8812f` flow); `DPK`/`TSSI` deferred behind opt-in flag after Stage 3 |
| `tables8812.h` | **New** | Compact init tables for the verified `HG323DAC` `RFE` variant (do not bundle all 15 `Type*` variants) |

## 4. `HG323DAC` `HW_WLAN0_*` XML Schema Summary

Verified read-only against the unit's Luna XML using [`tools/gen_8812fe_cal_check.py`](../tools/gen_8812fe_cal_check.py) (zero raw values or secrets dumped). Total: **`97` `HW_WLAN0_*` keys**.

- **5 GHz per-channel base power (`csv[196]`):** `HW_WLAN0_TX_POWER_5G_HT40_1S_{A,B,C,D}` — Paths `A`/`B` populated (`142` non-zero entries each, matching `2T2R`); `C`/`D` all zero.
- **5 GHz TSSI tables (`csv[196]`):** `HW_WLAN0_TX_POWER_TSSI_5G_HT40_1S_{A,B,C,D}` — Paths `A`/`B` populated (`142` non-zero entries each); check `C`/`D` stay zero.
- **5 GHz BW/NSS power-diff arrays (`csv[14]`):** `HW_WLAN0_TX_POWER_DIFF_5G_{20BW1S_OFDM1T,40BW2S_20BW2S,40BW3S_20BW3S,40BW4S_20BW4S,RSVD_OFDM4T,80BW1S_160BW1S,80BW2S_160BW2S,80BW3S_160BW3S,80BW4S_160BW4S}_{A..D}` (all zero in the inspected unit dump — confirm whether stock applies `PHY_REG_PG` deltas instead).
- **2.4 GHz legacy placeholder arrays (`csv[14]`):** `HW_WLAN0_TX_POWER_{CCK,HT40_1S}_{A..D}`, `HW_WLAN0_TX_POWER_DIFF_{20BW1S_OFDM1T,40BW2S_20BW2S,40BW3S_20BW3S,40BW4S_20BW4S,OFDM2T_CCK2T,OFDM3T_CCK3T,OFDM4T_CCK4T}_{A..D}`, plus `DIFF_{OFDM,HT20,HT40_2S}`.
- **Scalar RF/reg keys:** `HW_WLAN0_11N_THER`, `THER_2`, `XCAP`, `XCAP_2`, `PA_TYPE`, `TSSI1`, `TSSI2`, `TRSWITCH`, `TRSWPAPE_C9`, `TRSWPAPE_CC`, `TARGET_PWR`, `REG_DOMAIN`, `COUNTRYCODE`, `COUNTRYSTR`.

*Note:* Offline calibration generator output (modeled after `r15-8192fe-cal.bin`, CRC32-protected, kept strictly outside git at `/lib/firmware/rtlwifi/`) should follow once `RFE` type and `TXPWR_LMT` mapping are confirmed from stock `3.18.24` boot state.

## 5. Firmware Sourcing & Licensing

- **No upstream `linux-firmware` blob exists** for `rtl8812fe` / `rtl8812Ffw.bin` in OpenWrt `b4e9ce138397` (`package/firmware/linux-firmware/realtek.mk`).
- Vendor source (`jameywine/GPL-for-GP3000`, `WlanHAL/Data/8812F/rtl8812Ffw.bin`, `138,840 B`, `ver 4.3.0`, `2021-05-30`) is present inside the GPL SDK drop, **not** verified redistributable via `linux-firmware`.
- **Policy for this repo:** Never commit proprietary firmware bytes (`rtl8812Ffw.bin`) or unit calibration blobs. Load `/lib/firmware/rtlwifi/rtl8812Ffw.bin` (and optional unit `cal.bin`) via `request_firmware()` with strict `64 B` header, signature (`0x8812`), and segment-size bounds checks (`FW_CFG_SZ + IRAM_SZ + ERAM_SZ`). Prefer extracting from the owner's stock firmware or obtaining a verified redistributable blob before any public release.

## 6. Regulatory (`IN` / `ETSI` 5 GHz, DFS vs. Non-DFS)

Vendor `TXPWR_LMT_8812Fmp_Type0.txt` only defines `FCC`/`ETSI`/`MKK` columns (`17 dBm` flat placeholders in `Type0`; `MKK` marks `CH149..165` `NA`). It does **not** carry a dedicated `IN` (India WPC) column or DFS logic.

- **Stage 1–3 safe channel plan (non-DFS only):** Expose `UNII-1` (`CH 36, 40, 44, 48`, center `CH42` @ 80 MHz) and `UNII-3` (`CH 149, 153, 157, 161, 165`, center `CH155` @ 80 MHz, where allowed by active `wireless-regdb` country code).
- **DFS bands (`UNII-2A` `52..64`, `UNII-2C` `100..144`):** Mark `IEEE80211_CHAN_NO_IR` / `RADAR` via `cfg80211` and **do not enable AP beaconing on DFS channels** until hardware radar pulse detection (`C2H`/BB radar flags), 60 s CAC, and `cfg80211_radar_event()` channel-switch are implemented and verified.
- **Power clamping:** Always clamp `TXAGC_IDX_8812F` to `min(unit_cal, regdb_max_eirp, txpwr_lmt_type)` for the selected country (`IN` / `ETSI`). Respect `2T2R` summed-power (`-3 dB` for 2-stream/CDD where required) before testing TX over the air.

## 7. Thermal, RAM & Flash Budget

From [`PHASE5_VERIFIED.md`](PHASE5_VERIFIED.md) and [`PHASE6_WIFI_RESEARCH.md`](PHASE6_WIFI_RESEARCH.md):

- **Baseline (wired-only, PCIe off):** `47.0 °C` idle die temp (`critical` trip `105 °C`), `~68.8–70.3 MiB` `MemAvailable`, `83.9 MiB` free UBI.
- **Measured PCIe idle delta (both PHYs enabled, no drivers):** **`+10.0 °C`** (`47.0 °C -> 57.0 °C`).
- **Expected active load (fanless enclosure):** Dual-band active TX (`pcie0 + pcie1`) will push steady-state die temps higher (likely `~65–80+ °C` depending on ambient and ASPM/power-save).
  - Test `pcie0` alone (`5 GHz` only) vs `pcie0 + pcie1` on RAM boot for 15+ minutes while logging `thermal_zone0` and `HW_WLAN0_11N_THER` delta.
  - Enable periodic RF thermal TX-power tracking before sustained high-duty TX, and keep `pcie0`/`pcie1` disabled in the default wired-router DTS/release builds until thermally characterized.
- **Flash/RAM:** Build `kmod-rtl8812fe` as a loadable `.ko` module (`=m`) so `kernel` stays below `5 MiB`. Estimated incremental delta for `rtl8812fe` + FW over `mac80211` + `wpad-basic-mbedtls` is `~0.4–0.6 MiB` flash and `~4–10 MiB` RAM (dual-radio total est. `~12–35 MiB` RAM alongside SQM/DoH/`chrony`/LuCI).

## 8. Staged Bring-Up Roadmap

1. **Stage 0 — Stock `3.18.24` read-only audit (no driver yet):** Capture `pcie0` link speed (`2.5` vs `5.0 GT/s`), `RFE` type / `PA_TYPE` / `FEM` wiring, `TXPKTBUF` page count, and `gpio1 8` reset behavior. Run [`tools/gen_8812fe_cal_check.py`](../tools/gen_8812fe_cal_check.py) against the unit's offline `config_hs.xml`.
2. **Stage 1 — Probe, `InitPON` & MIPS FW boot (TX off):** Bring up `main.c` + `fw8812.c` (`10ec:f812` bind, `BAR 2` MMIO, `GIC_SHARED 49` INTx, `InitPON`, `rtl8812Ffw.bin` DDMA load, `DMEM`/`IMEM` checksum OK, `debugfs` telemetry). Keep RF TX disabled.
3. **Stage 2 — `DMA` / `LLT_V1` / `5 GHz` RX monitor:** Implement `dma.c` (`48 B` `TXDESC_V1`, `24 B` `RXDESC`, `InitLLT_Table88XX_V1`), `phy8812.c` non-DFS `CH36/149` RX-only setup, verify beacons/frames decode with zero `rx_recovery` or unaligned traps on `MIPS interAptiv`.
4. **Stage 3 — `LCK` / `IQK` & low-power non-DFS TX:** Add `iqk8812.c` (`LCK` + `IQK`), conservative `IN`/`ETSI`-clamped `TXAGC`, `20/40/80 MHz` VHT AP/STA smoke test in shielded/low-power bench conditions, verify TXBD reclaim and IRQ stability.
5. **Stage 4 — Thermal tracking, `DPK`/`TSSI` & DFS decision:** Measure 15–30 min enclosure thermals, implement RF thermal TX-power tracking, evaluate `DPK`/`TSSI` if EVM/linearity warrants, and either implement full `cfg80211` DFS radar/CAC or keep `UNII-2` restricted.
6. **Stage 5 — Packaging & release opt-in:** Add OpenWrt `KernelPackage/rtl8812fe` (`=m`) and keep an opt-in Wi-Fi image/overlay separate from the cooler wired-router default.
