# Phase 6 — `RTL8812FR` (`5 GHz`, `10ec:f812`, `pcie0`) Bring-Up Checklist (Option B: `M1 -> M6`)

**Status (`main @ 4674275`):** **M1–M4a–z live-verified** (`mcufw=0xc078` in `33 ms`, CH 36 RX `166/166 ok`, normal-air `BEQ`/`MGQ`/`BCNQ` proven) · **M5 patched in `4674275`** (`b905f6c` CI `51698687333` PASS `15m42s`, `cfg80211` `max_interfaces=2` fix awaiting CI `51735513063`) · **M6 pending**.  
**Related:** [Phase 6 RTL8812FR Plan](PHASE6_RTL8812FR_PLAN.md) · [Phase 6 Live Testing Runbook](PHASE6_RTL8812FR_TESTING.md) · [Live FTTH Checklist](LIVE_FTTH_CHECKLIST.md) · [Phase 2 PCIe Verification](PHASE2_VERIFIED.md) · [Phase 5 Verification](PHASE5_VERIFIED.md) · [Phase 6 Wi-Fi Feasibility](PHASE6_WIFI_RESEARCH.md) · [`tools/gen_8812fe_cal_check.py`](../tools/gen_8812fe_cal_check.py) · [`tools/test_gen_8812fe_cal_check.py`](../tools/test_gen_8812fe_cal_check.py) · [`tools/verify_rtl8812f_fw.py`](../tools/verify_rtl8812f_fw.py) · [Default DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts) · [5 GHz Test DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi5-test.dts) · [Experimental Wi-Fi DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi-test.dts)

> **Safety & privacy baseline:** Keep `pcie0` **disabled** in the default DTS (`rtl9607_netlink_hg323dac-v41.dts`) and keep optical laser defaults unchanged (`TX_DISABLE` asserted HIGH, `epon_auto_init=0`, `laser=0`). `scripts/apply-port.sh` stages `rtl9607_netlink_hg323dac-v41-wifi5-test.dts` **only** for `hg323dac-wifi5-test.config`. Never commit stock XML dumps, raw calibration values, MAC addresses, IP addresses, PSKs, or proprietary firmware binaries (`rtl8812Ffw.bin`).

## Hardware Target Summary

- **PCIe slot & ID:** `pcie0` (`0x18b20000`), Root Port `0000:00:00.0` (`10ec:8196`) -> endpoint `0000:00:01.0` (`10ec:f812`, `RTL8812FR`, HAL `8812FE`, `2.5 GT/s`)
- **Reset & IRQ:** `gpio1 8` (GPIO `40`, active-low), `GIC_SHARED 49` (live Linux `IRQ 31`)
- **Windows:** `BAR 2` `0x1a000000-0x1a00ffff` (`64 KiB` MEM), `BAR 0` `0x1000-0x10ff`
- **Target ABI:** OpenWrt Linux `6.18.68`, `mips_24kc_musl` big-endian, `CONFIG_DMA_NONCOHERENT=y`, `CONFIG_WEAK_ORDERING=y`
- **Silicon ID (live readback):** `SYS_CFG1=0x0c492d38` (`chip_ver=2`, `cut_mask=0x08`, `CUT_C`)

---

## Verified Progress Snapshot (`main @ 4674275`)

| Milestone | Status | Key Commits / CI | Verified Evidence |
|---|---|---|---|
| **M1 / M1.5 / M1.6** | **DONE** | `2366d5b`, `c4214d9`, `c7c5706` | Safe `10ec:f812` probe module, pure descriptor/header/cal tests, `apply-port.sh` staging, `hg323dac-wifi5-test.config`, `798 B` `F12C` cal builder (`142/142` entries ready, private `0600`) |
| **M2 / M2b** | **DONE (live)** | `ec525c9`, `45bc706`, `d0da8cf`, `d338aec`, `327c815`, `1fa9f30`, `e5e40d0`, `ed627e8` · CI `51688520661` | `IMEM_BASE=0x00030000`, `CPU_DMEM_CON` `0x1080` `BIT(16)\|BIT(8)`, stock v3.6 **`mcufw=0xc078` in `33 ms`**, `ddma=0x21000068`, `45.0 °C`, `62.3 MiB` `MemAvailable` |
| **M3 (RX-only)** | **DONE (live)** | `f3d3d1c`, `d653cb1` | `RFE=0` BB/RF tables, `phydm_bb_reset_8812f` `0x0000 BIT(16)`, CH 36 (`5180 MHz`, `20 MHz`, TX off): **`166/166 ok, crc_bad=0, parse_err=0, 45.0 °C`**, `64.2 MiB` `MemAvailable` |
| **M4a–z (cal + real-air TX)** | **DONE (live)** | `fda5cac`, `b905f6c` | `F12C` cal validated (`pwr_ok=1`, `xcap_ok=1`), `0x010c=0xc5a1`, `0x0456`, `ODM_POST_SETTING` (`0x1c3c\|=0x03`, `0x180c/410c`, `0x0820=0x33`, `0x1e2c=0x0404`), `halmac_init_8812f` clk/PTCL/EOF regs; normal air (`0x0103=0x00`): **`BEQ lq=0040/0040`, `MGQ exq=0010/0010`, `BCNQ emp=0fff`, `210=0`, `4e2=0`, `5f8=0`**, `45.0 °C` |
| **M5 (`mac80211` `phy1`)** | **IN PROGRESS** | `fda5cac`, `b905f6c`, `4674275` · CI `51698687333` (PASS), `51735513063` (awaiting) | `b905f6c` CI `51698687333` PASS (`15m42s`), `kmod-rtl8812fe` `25K` probed `0000:00:01.0`, caught `cfg80211` `max_interfaces=1` `-22` (`WARN_ON`); fixed in `4674275` (`max_interfaces=2`), awaiting CI `51735513063` |
| **M6 (AP + soak + release)** | **PENDING** | — | Live `phy1` scan, `hostapd` 5 GHz AP, `TXBCN0OK`, `VHT40`/`VHT80` non-DFS stability, DFS/`no-IR` refusal check, dual-radio thermal/RAM soak, release profile decision |

---

## M1 — Safe Probe-Only & Pure Protocol Tests (DONE)

- [x] Host calibration schema validator + synthetic unit tests (`tools/gen_8812fe_cal_check.py`, `tools/test_gen_8812fe_cal_check.py`, 10/10 pass) and unit-local `798 B` `F12C` cal builder (`tools/gen_8812fe_cal.py`, 8/8 pass, private output `mode=0600`, `142/142` entries ready).
- [x] Pure C protocol/descriptor structs (`48 B` `TXDESC_V1`, `24 B` `RXDESC`, `128 B` TX page, `0x1fff` tag, `64 B` HALMAC FW header, `798 B` `F12C` cal record) verified with 1M-iter ASan/UBSan fuzz tests and MIPS32r2 BE `.ko` compile (`2366d5b`).
- [x] Conditional `rtl8812fe` staging in `scripts/apply-port.sh`, 5 GHz `keep.d` paths, and opt-in `hg323dac-wifi5-test.config` (`c4214d9`).
- [x] Live `pcie0` enumeration verified (`10ec:f812` at `2.5 GT/s`, `BAR 2` `64 KiB` MEM, `IRQ 31`, zero oops or unaligned traps).

---

## M2 / M2b — `InitPON88XX` & MIPS 3081 Firmware Loader (DONE — Live Verified)

- [x] Offline `InitPON88XX` power sequence + MIPS 3081 DDMA loader (`rtl8812fe_hw.h/.c`, DMEM/IMEM/EMEM, DDMA ch0, `0xc078`, fail-closed rollback) with 50k-iter ASan/UBSan mock-MMIO tests (`ec525c9`).
- [x] Pure `48 B` V1 TXDESC + TXBD reserved-page DMA framing helper (`rtl8812fe_txpage.h/.c`, 50k ASan/UBSan fuzz tests, `d0da8cf`) wired into `rtl8812fe_main.c` behind default `probe_fw=0` (`327c815`).
- [x] Local firmware validator `tools/verify_rtl8812f_fw.py` + 9/9 unit tests (`d338aec`).
- [x] **Fix 1 — `IMEM_BASE` (`1fa9f30`):** Changed `0x00000000 -> 0x00030000`, confirmed against both stock `v3.6` (`138,976 B`) and `GP3000 v4.3` (`138,840 B`) headers. `verify_rtl8812f_fw.py --cross-check-c` passes all 3 segments (`DMEM=0x00200000`, `IMEM=0x00030000`, `EMEM=0x00100000`, all `xor16=OK`).
- [x] **Fix 2 — Opt-in `&pcie0` DTS hook (`45bc706`, `1fa9f30`):** `scripts/apply-port.sh` overlays `rtl9607_netlink_hg323dac-v41-wifi5-test.dts` exclusively for `hg323dac-wifi5-test.config` (zero effect on default or release profiles).
- [x] **Fix 3 — BCNQ doorbell & `cut_mask` (`e5e40d0`):** Configured 4-seg/32-bit `0x0382`, rang `BCNQ` doorbell `0x0383 BIT(4)`, and auto-detected `cut_mask` from `REG_SYS_CFG1` (`0x00f0`).
- [x] **Fix 4 — `CPU_DMEM_CON` power-gate exit (`ed627e8`):** Added `RSV_CTRL` (`0x001c = 0`), `CPU_DMEM_CON` (`0x1080 |= BIT(16)|BIT(8)`, `WL_PLATFORM_RST | DDMA_EN`), and `CR_EXT_HI` (`0x1103` low nibble `0x0c`) matching HALMAC `pre_init_system_cfg_8812f` + `init_system_cfg_8812f` (previously `ddma=0xeaeaeaea`).
- [x] **Live verification (CI `51688520661`, `8.5 MiB`):**
  - `pcie0` (`10ec:f812`) and `pcie1` (`10ec:818c`) both UP at `2.5 GT/s`.
  - `probe_fw=1` loaded stock `v3.6` (`DMEM=11496 IMEM=28992 EMEM=98400`) in **`33 ms`**.
  - Readbacks: `SYS_CFG1=0x0c492d38` (`chip_ver=2`, `cut_mask=0x08`, `CUT_C`), **`mcufw=0xc078`**, `ddma=0x21000068`, `45.0 °C`, `62.3 MiB` `MemAvailable`.

---

## M3 — RX-Only Bring-Up & Thermal Check (DONE — Live Verified)

- [x] Pure V1 RXBD (`8 B`, `0x1fff` tag) + `24 B` RXDESC completion parser (`rtl8812fe_rx.h/.c`, 50k ASan/UBSan fuzz tests, `f3d3d1c`).
- [x] Promoted GPLv2 **`RFE=0`** BB/RF tables (`rtl8812fe_tables.h`, `d653cb1`).
- [x] Fixed `phydm_bb_reset_8812f()` (`0x0000 BIT(16)` when `0x1d08 BIT(0)==0`).
- [x] **Live masked-IRQ 5 s capture on non-DFS `CH 36` (`5180 MHz`, `20 MHz`, `IRQ 31`, TX off):**
  - **`irq=166 ok=166 bcn=49 ctrl=103 data=14 crc_bad=0 parse_err=0`** (exact 1:1 IRQ/packet ratio, zero IRQ storm).
  - SoC die temperature flat at **`45.0 °C`** (`T0..T15`), `MemAvailable` **`64.2 MiB`**.

---

## M4a–z — `F12C` Calibration & Real-Air `BEQ`/`MGQ`/`BCNQ` TXDMA/PTCL/SCH Proof (DONE — Live Verified)

- [x] Validated unit-local `798 B` `F12C` cal record (`pwr_ok=1`, `xcap_ok=1`, staged strictly offline mode `0600`).
- [x] Ran `halmac_init_8812f` `AUTO_LLT` (`0x0230/0x0234/0x0238/0x023c/0x0240`, `0x07b0`, `BCN_VALID` `0x0204: 0x07b0 -> 0x87b0`).
- [x] Initial `MGQ` (`0x0310`) proof (`fda5cac`): `M4H_MGQ: mg_ok=1 rw0=0x00000000 rw1=0x00010001`.
- [x] Diagnosed and resolved all root causes of `TXBCN0ERR` / `0x04e2=0x0020` / `0x05f8=0x0100` in **`b905f6c`**:

| Subsystem / Register | Previous / Buggy State | Fixed Value (`b905f6c`) | Root Cause / Purpose |
|---|---|---|---|
| `R_TXDMA_PQ_MAP` (`0x010c`) | RTL8192F 3-bit shifts | **`0x0000c5a1`** | `HALMAC_RQPN_PCIE_8812F` uses 2-bit queue fields + `BIT_RXDMA_ARBBW_EN` |
| `R_BCNQ1_BDNY_V1` | `0x0457` | **`0x0456`** | Corrected `8812F` BCNQ1 boundary offset |
| `ODM_POST_SETTING` (`0x1c3c`) | Bits `[1:0]` cleared | **`0x1c3c \|= 0x03`** | Enables OFDM + CCK BB blocks required for air TX completion |
| 3-wire RF paths (`0x180c`, `0x410c`) | Unset | **`\|= BIT(28) \| 0x03`** | Enables Path A/B 3-wire RF control |
| 2T2R TX path (`0x0820`) | Default | **`0x33`** (mask `0xff`) | Selects 2T2R TX path configuration |
| BB TX/path config (`0x1e2c`) | Default | **`0x0404`** (mask `0xffff`) | Completes `ODM_POST_SETTING` BB path setup before `bb_reset()` |
| `halmac_init_8812f` clk / PTCL / EOF | Missing (`init_mac_clk_and_ptcl()`) | `0x1002 \|= 0x03`, `0x1103` low `0x0c`, `0x0024 &= ~(BIT(20)\|BIT(21))`, `0x055c=80`, `0x0638=80`, `0x0577 \|= 0x0b`, `0x0525 \|= 0x07`, `0x045e \|= BIT(2)`, `0x05f1 \|= BIT(0)`, `0x0c98` (`BIT(31)\|(0x20<<24)`), `0x0574=0x00`, EOF/PTCL clears `0x0484/0x0488/0x04d0/0x04d4/0x1450..0x145c=0`, `0x04e2=0xffff` W1C | BB macro, `PHY_REQ_DELAY`, MAC `80 MHz` clk, PTCL/EOF clear, plus `R_TCR \|= 0x0000f23c`, 16-bit `R_TXPAUSE=0x0000`, `0x0210=0xffffffff` clear, and `B_BCNDMAINT0` (`BIT(20)`) beacon reload in `r8812f_isr()` |

- [x] **Live normal-air proof (`0x0103=0x00`, `45.0 °C` flat):**
  - `BEQ`: `M4W_BEQ_1c3c: idx=00010001 h0=00000010 210=0 4e2=0 5f8=0 lq=0040/0040`
  - `MGQ`: `M4Z_MGQ: idx=00010001 h0=00000040 210=0 4e2=0 5f8=0 exq=0010/0010`
  - `BCNQ`: `M4W_BCN_1c3c: 210=0 4e2=0 5f8=0 emp=0fff`

---

## M5 — Native `mac80211` `phy1` (`5 GHz` Non-DFS `20/40/80 MHz`) (IN PROGRESS)

*(Milestone numbering note: `TASK.md` tracks the native `mac80211` `phy1` driver bring-up as **M5** and live AP/soak/release checks as **M6**.)*

- [x] Added native `rtl8812fe_mac80211.c` (`fda5cac`): non-DFS `CH 36–48` / `CH 149–165`, `HT20/40` + `VHT20/40/80` 2SS, `F12C` unit cal loader, `mac80211` software crypto (`SECCFG=BIT(5)`), masked-IRQ RX, 6 TX rings (`lizard -C 10` and `cppcheck` clean).
- [x] Patched `rtl8812fe_mac80211.c` with all M4a–z fixes (`b905f6c`): `0x010c=0xc5a1`, `0x0456`, `ODM_POST_SETTING`, `init_mac_clk_and_ptcl()`, and `B_BCNDMAINT0` beacon reload.
- [x] **CI `51698687333` (`b905f6c`) PASSED (`15m42s`):** `kmod-rtl8812fe` **`25K`** built cleanly; flashed & booted (`laser=0`, `68 MiB` `MemAvailable`, `45.0 °C`).
- [x] **Live probe diagnostic:** Probed `0000:00:01.0` and created `ieee80211 phy1`, catching `cfg80211` `WARN_ON` **`-22` (`-EINVAL`)** at `net/wireless/core.c:733` because `r8812f_combs` declared `max_interfaces = 1 < 2`.
- [x] **Fix committed (`4674275`):** Split `r8812f_limits` (`STATION max=1`, `AP max=1`) and updated `r8812f_combs` to `max_interfaces = 2`, `num_different_channels = 1`, `beacon_int_infra_match = true` (matching `rtl8192fe`).
- [ ] **CI `51735513063` (`4674275`):** Awaiting CI completion, flash, and clean `phy1` registration (zero `cfg80211` `WARN_ON`).

---

## M6 — Live `phy1` AP, `VHT40`/`VHT80`, Regulatory/DFS & Release Packaging (PENDING)

- [ ] Confirm clean `phy1` boot with zero `-EINVAL` warnings, passive scan on non-DFS `CH 36–48` / `CH 149–165`, and `hostapd` WPA2-CCMP `20 MHz` AP + `TXBCN0OK` + client association / `iperf3`.
- [ ] Test `VHT40` (`HT40+`/`HT40-`) then `VHT80` (center `CH 42` / `CH 155` where allowed by `wireless-regdb`); confirm `0x9b0`, `0x9b4`, `0x810`, `RF 0x18`, `0x88c`, and `0x1a00[4]` channel/BW transitions and `NBI` spur behavior (`CH 151/153/155`).
- [ ] Confirm **DFS bands** (`UNII-2A` `CH 52..64`, `UNII-2C` `CH 100..144`) stay flagged `no-IR` / `radar detection` and refuse AP beaconing (vendor `TXPWR_LMT_8812Fmp_Type0.txt` lacks an `IN` column — clamp via OpenWrt `wireless-regdb`).
- [ ] Run a 15–30 min sustained dual-radio (`pcie0` + `pcie1`) traffic thermal and RAM soak in the closed fanless enclosure, logging `thermal_zone0`, RF thermal delta, and `MemAvailable` against the Phase 5 baseline (`~68.8–70.3 MiB`, `83.9 MiB` free UBI).
- [ ] Finalize release packaging (`=m` opt-in vs dedicated Wi-Fi profile, keeping `pcie0` disabled in wired-only default DTS) and verify zero firmware/cal/secret leakage in git or release artifacts.
- [ ] Rollback check: `wifi down`, `ip link set <ifname> down`, `rmmod rtl8812fe`, or flash verified wired-only `sysupgrade` image (`pcie0` disabled).
