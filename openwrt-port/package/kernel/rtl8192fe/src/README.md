# Native `rtl8192fe` `mac80211` PCIe Driver (`10ec:818c`)

Native Linux `6.18` / OpenWrt `backports-7.2` `mac80211` driver for the Realtek `RTL8192FE` (`10ec:818c`, B-cut, TSMC, `2T2R`, RFE type `3`, `25 MHz` XTAL) 2.4 GHz radio on D-Link R15 A1 (`pcie1`), written cleanly with `SPDX-License-Identifier: GPL-2.0-only` and big-endian-safe (`__le32` / `cpu_to_le32` / `le32_to_cpu`) DMA descriptors.

## Module Architecture

| File | Responsibility |
|---|---|
| `main.c` | PCIe bind (`10ec:818c`), balanced `pci_enable_device`/`pci_disable_device` (`error_detected` quiesces IRQs/NAPI/`rtl92fe_dma_quiesce`/`rtl92fe_sync_submitters` even on `pci_channel_io_perm_failure`, `slot_reset` checks `rtl92fe_dma_fenced()` & `rtl92fe_reset_dirty_hw` before `rtl92fe_dma_free_tx_skbs`, `resume`), `rtl92fe_stop` + `rtl92fe_remove` DMA fencing/quarantine, deferred `HIMR0` unmask after `request_irq()`, `!running`/`pci_channel_offline` guards across ops, strict R15 ODM MAC lookup (`-EPROBE_DEFER` preserved), `ieee80211_hw` (`2 GHz` `CH 1..13` HT20/40, `MFP_CAPABLE`), `IEEE80211_CONF_CHANGE_POWER`, `rtl92fe_sync_submitters()` across channel/BW retuning, multi-VIF (`AP->port 0` / `STA->port 1` with Port 1 STA TSF update, `MBIDCAM`, `synchronize_irq()` + `cancel_work_sync`), STA `macid` bitmap, `ampdu_action` (`AMPDU_TX_STOP_FLUSH*` -> `rtl92fe_tx_flush_rings`), EDCA, 64-bit wrap-safe `TSF` readback |
| `fw.c` | `InitPON8192FE` (failing `-ETIMEDOUT` on `0x20000` timeout) + PCIe `card_enable` / checked `rtl92fe_power_off()` & `rtl92fe_reset_dirty_hw()`, `0x4000` SRAM firmware download + full payload byte-tail verification (`ramcodesize` bounds check, `rtlwifi/rtl8192fufw.bin`), and validated `124 B` unit calibration blob loader (`rtlwifi/r15-8192fe-cal.bin`, required at `start()`, CRC32 + bounds checked) |
| `phy.c` | RFE type `3` MAC/PHY/AGC/RadioA/RadioB register programming, `BB_PATH_AB` 2T2R TRX setup, smooth `XCAP` ramp (`0x0024`/`0x0028`), checked `LCK`, scan-aware `TXPAUSE` (`0x5f`, preserving bits `5`/`7`) + checked `0x05f8` drain poll (`100 * 20 us`) in `rtl92fe_set_channel_bw()`, CSI spur masking, `IN`/`ETSI`-clamped 20/40 MHz TXAGC programming with single `0.5 dB` `tx_pwr_atten` scaling, and OEM RFE3 `RF 0x42` periodic thermal TX-power tracking |
| `iqk.c` | Checked 2T2R Path A / Path B LOK & TX/RX IQ imbalance calibration (`0xe28..0xecc`) with per-round validity gating (`valid[]`) before candidate comparison (`0xc80`/`0xc88`/`0xc14`/`0xc1c`) |
| `dma.c` | `InitMAC88XX`, `InitLLT_Table88XX` (`0xf6`), `rtl92fe_dma_quiesce()`/`rtl92fe_dma_stop()`/`rtl92fe_sync_submitters()`/`rtl92fe_dma_free_tx_skbs()`, `skb_linearize()` + `ieee80211_hdrlen()` checks + ring-lock `running`/`retuning`/`pci_channel_offline`/`ieee80211_stop_queue` race fix + exact `(u32)dma` TXBD readback (`tx_bd_err_cnt`), `0x3030` HW rate fallback, bounds-checked `RXBD` with `ieee80211_restart_hw()` recovery (`rx_recovery` on `0xffff`/`>= ring`/`RXTAG` mismatch), `RX_DW2_C2HPKT` firmware packet filter, guarded NAPI RX/TX completion (`if (budget)`), `PHYSTS` page 0/1 RSSI decode, and oversized-beacon drop in `BCNQ` offload |
| `debugfs.c` | `conf_mutex` + `hw_started`/`running`/`pci_channel_offline`/`0xffff` guarded runtime `debugfs` telemetry (`stats`, `cal`) under `<debugfs>/ieee80211/<phy>/rtl8192fe/` for live counters (`tx_bd_err`, `rx_err`, `lck_ok`, `iqk_ok`, `txpower`), DMA pointers, `XCAP`, IQK matrices, and `IN`/ETSI TXAGC register readback |
| `reg.h`, `rtl8192fe.h`, `tables.h` | Register offsets, descriptor layouts, driver state, and RFE3 init arrays |

## Calibration & Regulatory Rules

- Live 512 B silicon eFuse scans on R15 confirmed only PCIe/EEPROM headers (`46` non-`0xff` bytes) are burned in OTP; `THER`, `XCAP`, `RFE`, TX power, and MAC are all `0xff` in silicon.
- Generate your own `r15-8192fe-cal.bin` offline using [gen_8192fe_cal.py](../../stage2-cal/gen_8192fe_cal.py) from your router's `config_hs.xml` (see [docs/CALIBRATION.md](../../docs/CALIBRATION.md)).
- Only channels `1..13` are registered (channel `14` is excluded). All TXAGC registers are clamped to `TXPWR_LMT_92FE_type3.txt` (`ETSI`/`IN`) limits with `tx2path=1` `-3 dB` single-stream correction.

## Building

### Standalone against OpenWrt `backports-7.2` + `linux-6.18.64`
```sh
PATH=/build/openwrt/staging_dir/toolchain-mips_24kc_gcc-15.3.0_musl/bin:/build/openwrt/staging_dir/host/bin:$PATH \
STAGING_DIR=/build/openwrt/staging_dir \
make -C openwrt-overlay/rtl8192fe -j4
```

### OpenWrt `KernelPackage/rtl8192fe` (`.apk` / image integration)
Uses [package/kernel/rtl8192fe/Makefile](../package/kernel/rtl8192fe/Makefile) (`kmod-rtl8192fe`):
```sh
make package/kernel/rtl8192fe/compile CONFIG_PACKAGE_kmod-rtl8192fe=m V=s
```

## Runtime Dependencies on Target

- `/lib/firmware/rtlwifi/rtl8192fufw.bin` (from upstream `linux-firmware`, v7.3 verified redistributable)
- `/lib/firmware/rtlwifi/r15-8192fe-cal.bin` (user-extracted unit calibration)
- `kmod-mac80211`

## Verification boundaries

The historical bring-up records describe earlier commits. They are not
qualification evidence for the current driver or image.

- Fixed legacy TX frames use the lowest eligible basic rate on their own VIF.
  An explicit no-CCK flag excludes CCK and disables descriptor fallback. The
  single hardware RRSR/slot/EDCA bank has one owner: beaconing AP, then
  associated STA, then whichever configured port is available (AP first).
  Concurrent AP+STA does not imply independent EDCA or response-rate banks.
- `tx_dma_reclaimed` counts freed FIFO DMA submissions, including the
  `tx_dma_noack_requested` subset. `tx_dma_status_requested` counts the
  actual mac80211 status-request flag; it is not inferred from NO_ACK.
  Default completion does not invent air ACKs, retries or A-MPDU counts.
  For harness A/B only, the default-off `bench_mgmt_ack_on_reclaim` module
  parameter lets successful unicast Open System auth, association and
  reassociation responses report a synthetic ACK on DMA reclaim. These
  are counted in `tx_bench_assumed_ack` and are not treated as measured
  rate or retry samples. This is not a public fix or proof of firmware
  telemetry. The pinned
  firmware has no established per-frame TX reports for this port. Rate
  adaptation, throughput, management status and aggregation must be
  evaluated using the exact candidate and peer traffic, not old counters.
- A busy beacon descriptor is not modified, even on a beacon IRQ.
  `bcn_desc_busy` counts skipped updates. Return of descriptor ownership,
  continuity of beacons/TIM updates and AP teardown/re-add with a live STA
  must be verified on the exact candidate; no undocumented completion
  format is assumed.
- XCAP register mismatch stops PHY initialization. The v1 KFREE/PA/TSSI
  bytes are OEM metadata only; the driver does not program those features.
  A register match is not conducted power or EVM evidence.
