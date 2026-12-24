# Phase 6 — `RTL8812FR` (`5 GHz`, `10ec:f812`, `pcie0`) Bring-Up Checklist (Option B: `M1 -> M6`)

**Status:** Pre-hardware checklist for the staged native `mac80211` `rtl8812fe` port.  
**Related:** [Phase 6 RTL8812FR Plan](PHASE6_RTL8812FR_PLAN.md) · [Phase 2 PCIe Verification](PHASE2_VERIFIED.md) · [Phase 5 Verification](PHASE5_VERIFIED.md) · [Phase 6 Wi-Fi Feasibility](PHASE6_WIFI_RESEARCH.md) · [`tools/gen_8812fe_cal_check.py`](../tools/gen_8812fe_cal_check.py) · [`tools/test_gen_8812fe_cal_check.py`](../tools/test_gen_8812fe_cal_check.py) · [Default DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts) · [Experimental Wi-Fi DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi-test.dts)

> **Safety & privacy baseline:** Keep `pcie0` **disabled** in the default DTS (`rtl9607_netlink_hg323dac-v41.dts`) and keep optical laser defaults unchanged (`TX_DISABLE` asserted HIGH, `epon_auto_init=0`). Run all early milestones via **RAM boot** using a single-radio overlay (`pcie0` enabled, `pcie1` disabled first). Never commit stock XML dumps, raw calibration values, MAC addresses, IP addresses, PSKs, or proprietary firmware binaries (`rtl8812Ffw.bin`).

## Hardware Target Summary

- **PCIe slot & ID:** `pcie0` (`0x18b20000`), Root Port `0000:00:00.0` (`10ec:8196`) -> endpoint `0000:00:01.0` (`10ec:f812`, `RTL8812FR`, HAL `8812FE`)
- **Reset & IRQ:** `gpio1 8` (GPIO `40`, active-low), `GIC_SHARED 49` (stock IRQ `65`)
- **Windows:** `BAR 2` `0x1a000000-0x1a00ffff` (`64 KiB` MEM), `BAR 0` `0x1000-0x10ff`
- **Target ABI:** OpenWrt Linux `6.18.68`, `mips_24kc_musl` big-endian, `CONFIG_DMA_NONCOHERENT=y`, `CONFIG_WEAK_ORDERING=y`

---

## M1 — Safe Probe-Only & Pure Protocol Tests

**Goal:** Prove host-side schema/protocol logic and safe `pcie0` PCIe bind without powering RF TX or touching persistent SPI-NAND.

- [ ] Run host calibration schema checks and synthetic unit tests:
  ```sh
  python3 -m py_compile tools/gen_8812fe_cal_check.py tools/test_gen_8812fe_cal_check.py
  python3 -m unittest -v tools/test_gen_8812fe_cal_check.py
  ```
- [ ] Run host-side pure C protocol/descriptor tests (for example `tools/test_rtl8812fe_proto.c` once merged) covering `48 B` `TXDESC_V1` / `24 B` `RXDESC` `__le32` packing, `64 B` MIPS FW header parsing, and bounds guards.
- [ ] Run the read-only validator offline against the unit's local XML dump and confirm `FAIL=0` (never copy or paste raw output if any value is sensitive; only record key counts/statuses):
  ```sh
  python3 tools/gen_8812fe_cal_check.py <local-private-hs.xml>
  ```
- [ ] RAM-boot with a test DTS enabling `pcie0` only (set `&pcie1` back to `status = "disabled";` in the experimental overlay before building):
  ```sh
  lspci -nn -vv -s 0000:00:01.0
  cat /proc/interrupts | grep -iE 'pcie|rtl8812|gpio'
  dmesg | grep -iE 'pcie|rtl8812|f812|firmware'
  ```
- **Pass criteria:**
  - `10ec:f812` enumerates on `pcie0` with `BAR 2` (`64 KiB` MEM) and recorded link speed (`2.5` vs `5.0 GT/s`).
  - `GIC_SHARED 49` binds cleanly without `irq=255` after `pci_enable_device()` and without colliding with `gpio1`/WPS interrupts.
  - Probe-only mode keeps RF TX off and produces zero oops, bus errors, or unaligned traps.

---

## M2 — `InitPON88XX` & MIPS 3081 Firmware Loader

**Goal:** Power on the MAC/WCPU via `InitPON88XX` / `InitPON8812FE` and load a user-staged stock v3.6 `rtl8812Ffw.bin` cleanly over `TXDMA -> TXPKTBUF -> DDMA`.

- [ ] Stage the owner-extracted stock v3.6 firmware strictly offline (never committed to git; mode `0600`):
  ```sh
  scp -O <fw-dir>/rtl8812Ffw.bin root@<router-ip>:/lib/firmware/rtlwifi/rtl8812Ffw.bin
  ssh root@<router-ip> "chmod 0600 /lib/firmware/rtlwifi/rtl8812Ffw.bin && ls -l /lib/firmware/rtlwifi/rtl8812Ffw.bin"
  ```
- [ ] Confirm `fw8812.c` rejects wrong or truncated images before touching DMA:
  - Reject older MP image (`rtl8812FfwMP.bin`, signature `0x8822`) and any image failing `64 B` `RTL88XX_MIPS_FW_HDR` check (`sig == 0x8812`).
  - Enforce bounds check on `FW_CFG_SZ + IRAM_SZ + ERAM_SZ` against actual file length (`138,840 B` reference v4.3.0 / stock v3.6 layout documented in [Phase 6 RTL8812FR Plan](PHASE6_RTL8812FR_PLAN.md#2-exact-hardware--driver-deltas-rtl8812fe-vs-rtl8192fe)).
  - Verify `0x8000` (`32 KiB`) DDMA chunking (`0x1200..0x12ff`), `8 B` checksum dummy trailer into `OCPBASE_DMEM`/`OCPBASE_IMEM`, and `ERAM` checksum verification.
- [ ] Confirm `InitPON` hardware quirks on `RTL9607C` `pcie0`:
  - Double `REG_RSV_CTRL=0` write workaround and `0x10C2 |= BIT(1)` behavior.
  - Exact `TXPKTBUF` total page count before locking `InitLLT_Table88XX_V1`.
- [ ] Bring up loader path with RF TX disabled and verify `dmesg` + `debugfs` (`fw_ver`, DMEM/IMEM/ERAM checksum OK, H2C/C2H ack sanity).
- **Pass criteria:** Clean `InitPON` + MIPS 3081 FW boot, zero DDMA timeouts, zero stuck IRQs, repeatable load/unload (`modprobe -r rtl8812fe` -> `modprobe rtl8812fe`).

---

## M3 — RX-Only Bring-Up & Thermal Delta Check (`pcie0` Enabled vs. Disabled)

**Goal:** Decode live 5 GHz beacons/frames on non-DFS channels with TX disabled and measure isolated `pcie0` thermal impact.

- [ ] Bring interface up in RX-only / monitor mode on non-DFS `UNII-1` (`CH 36`) and `UNII-3` (`CH 149`) channels (set regulatory domain first):
  ```sh
  iw reg set <COUNTRY>   # e.g. IN or ETSI
  iw dev <ifname> set type monitor
  ip link set <ifname> up
  iw dev <ifname> set channel 36
  ```
- [ ] Inspect `dma.c` / `debugfs` counters (`rx_ok`, `rx_err`, `rx_recovery`, `PHYSTS` RSSI, unaligned traps):
  - Confirm `48 B` `TXDESC_V1` / `24 B` `RXDESC` structs and `InitLLT_Table88XX_V1` DMA ring pointers stay coherent with `dma_wmb()` and 32-byte non-coherent cache sync.
- [ ] Measure SoC die temperature (`thermal_zone0`) after 15 min idle stabilization in each configuration:
  - `pcie0` disabled, `pcie1` disabled (reference baseline: `47.0 °C` idle, critical trip `105 °C`; see [Phase 5 Verification](PHASE5_VERIFIED.md)).
  - `pcie0` enabled only, RX-only driver bound (record delta against baseline and against the `57.0 °C` dual-PCIe-no-driver reading in [Phase 2 PCIe Verification](PHASE2_VERIFIED.md)).
- [ ] Check `/proc/interrupts` and `dmesg` for spurious IRQs or RX ring stalls.
- **Pass criteria:** Valid RSSI readings on neighboring non-DFS 5 GHz APs, `rx_ok > 0`, `rx_recovery == 0`, zero kernel traps, and thermal delta recorded.

---

## M4 — Non-DFS `20 MHz` Controlled TX/AP Test & `RFE Type 0` Verification

**Goal:** Validate `RFE Type 0` RF front-end table selection, checked `LCK`/`IQK`, and low-power non-DFS `20 MHz` TX/AP stability.

- [ ] **Verify `RFE` type before enabling TX:** Compare stock `3.18.24` boot logs, RF-switch GPIOs, and eFuse indicators against `HW_WLAN0_11N_{PA_TYPE,TRSWITCH,TRSWPAPE_C9,TRSWPAPE_CC}` to confirm `RFE Type 0` (internal PA vs external PA/`_hp` tables). Do **not** guess or reuse another board's `RFE` tables.
- [ ] Verify offline-staged unit calibration blob (mode `0600`, CRC32-protected, kept outside git) matches the validated `HW_WLAN0_*` schema.
- [ ] Enable `iqk8812.c` minimal path: checked `LCK` + basic 2T2R Path A/B `IQK` at low fixed TX power. Keep `DPK`, closed-loop `TSSI`, and SU/MU `TxBF`/`MU-MIMO` **disabled**.
- [ ] Verify `TXAGC_IDX_8812F` clamps to `min(unit_cal, regdb_max_eirp, txpwr_lmt_type)` (applying `-3 dB` 2-stream/CDD margin where required).
- [ ] Bring up an isolated WPA2-CCMP (`wpad-basic-mbedtls`, strong local passphrase — never committed) `20 MHz` AP on non-DFS `CH 36/40/44/48` (`UNII-1`) or `CH 149/153/157/161/165` (`UNII-3`, if permitted by active `wireless-regdb`):
  ```sh
  iw dev <ap-ifname> station dump
  cat /sys/kernel/debug/ieee80211/<phy>/rtl8812fe/stats
  logread | grep -iE 'hostapd|wpad|rtl8812fe' | tail -n 40
  ```
- **Pass criteria:** Client associates cleanly, bidirectional `iperf3` traffic passes on `20 MHz`, `lck_ok == 1`, `iqk_ok == 1`, `tx_bd_err == 0`, `tx_stall == 0`, and `TX` power stays within conservative `20 MHz` bench limits.

---

## M5 — `VHT40` / `VHT80` & Regulatory / `no-IR` / DFS Compliance

**Goal:** Enable wider 802.11ac bandwidths on non-DFS channels only while enforcing regulatory limits and enclosure thermals.

- [ ] Test `VHT40` (`HT40+`/`HT40-`) then `VHT80` (center `CH 42` for `UNII-1`; center `CH 155` for `UNII-3` where allowed):
  - Verify `0x9b0`, `0x9b4`, `0x810`, `RF 0x18`, `0x88c`, and `0x1a00[4]` channel/BW transitions cleanly restore RX/TX without stalling DMA.
  - Check `NBI` spur behavior on `CH 151/153/155`.
- [ ] Verify regulatory enforcement (`iw reg get`, `iw phy <phy> info`):
  - Note vendor `TXPWR_LMT_8812Fmp_Type0.txt` lacks an `IN` column; enforce runtime clamping via OpenWrt `wireless-regdb` for the selected country code (`IN` / `ETSI`).
  - Confirm **DFS bands** (`UNII-2A` `CH 52..64`, `UNII-2C` `CH 100..144`) stay flagged `no-IR` / `radar detection` and refuse AP beaconing until hardware radar pulse detection, 60 s CAC, and `cfg80211_radar_event()` channel-switch are implemented and tested.
- [ ] Run a 15–30 min sustained traffic thermal soak in the closed fanless enclosure, logging `thermal_zone0` and RF thermal (`HW_WLAN0_11N_THER`) delta. Enable periodic RF thermal TX-power tracking before allowing sustained high-duty TX (and re-run with `pcie0 + pcie1` if co-enabling 2.4 GHz).
- **Pass criteria:** Stable `VHT40`/`VHT80` throughput on non-DFS channels, zero DFS/no-IR violations, and steady-state die temperature safely below critical limits (with thermal tracking verified).

---

## M6 — Release Packaging & Flash / RAM Budget Verification

**Goal:** Ship `kmod-rtl8812fe` as an opt-in module without inflating the wired-router default image or leaking proprietary assets.

- [ ] Package `KernelPackage/rtl8812fe` as a loadable module (`=m`), **never** built-in, keeping the kernel image under `5 MiB`.
- [ ] Keep `pcie0` disabled in the default wired-router DTS (`rtl9607_netlink_hg323dac-v41.dts`); expose 5 GHz Wi-Fi only through an opt-in Wi-Fi image/overlay profile.
- [ ] Verify flash and RAM deltas against the Phase 5 baseline (`~68.8–70.3 MiB` `MemAvailable`, `83.9 MiB` free UBI; see [Phase 6 RTL8812FR Plan](PHASE6_RTL8812FR_PLAN.md#7-thermal-ram--flash-budget)):
  - Target incremental budget: `~0.4–0.6 MiB` flash and `~4–10 MiB` RAM for `rtl8812fe` + FW over `mac80211` + `wpad-basic-mbedtls` (`free -m`, `df -h /overlay`, `pon-track`).
- [ ] Confirm **zero proprietary firmware bytes** (`rtl8812Ffw.bin`), calibration binaries, XML dumps, MACs, IPs, or credentials are tracked in git or release artifacts. Verify `sysupgrade` preservation rules for user-staged `/lib/firmware/rtlwifi/` files only if explicitly desired offline.
- [ ] Confirm rollback path:
  - Runtime disable: `wifi down`, `ip link set <ifname> down`, `rmmod rtl8812fe`.
  - Persistent revert: flash the verified wired-only `sysupgrade` image (`pcie0` disabled).
  - RAM-boot panic/hang: power cycle leaves SPI-NAND untouched.
