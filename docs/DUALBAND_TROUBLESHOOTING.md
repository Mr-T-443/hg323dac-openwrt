# HG323DAC v4.1 Dual-Band & FTTH Troubleshooting Playbook

Field guide distilling real hardware, driver, `mac80211`, and maintenance bugs diagnosed and fixed on **Netlink / V-SOL HG323DAC HW V4.1** (`RTL9607C rev C`, `RTL8192FR` 2.4 GHz on `pcie1`, `RTL8812FR` 5 GHz on `pcie0`). All examples use generic placeholders only—no MAC addresses, PSKs, or unit-specific calibration data.

See also [5 GHz Wi-Fi Setup](WIFI5_SETUP.md), [2.4 GHz Wi-Fi Setup](WIFI24_SETUP.md), and [VoIP / SIP Setup](VOIP_SIP_SETUP.md).

## Quick Reference Matrix

| Issue | Fix Commit | Primary Symptom |
|---|---|---|
| [`0xeaeaeaea` cold-start power gate](#1-0xeaeaeaea-cold-start-power-gate) | `890c38a` | `rtl8192fe` reads `0xeaea`/`0xeaeaeaea` on cold boot |
| [`ensure_mac_powered_on()` soft-reboot recovery](#2-ensure_mac_powered_on-soft-reboot-recovery) | `5962fdd` | `rtl8812fe` hits stale `0xc078` after warm reboot |
| [`DRIVER_11AC_SUPPORT` missing](#3-driver_11ac_support-missing-in-wpad-basic-mbedtls) | `5716859` | `hostapd` rejects `ieee80211ac=1` |
| [`max_interfaces=2` `-EINVAL`](#4-max_interfaces2-cfg80211--einval) | `4674275` | `phy1` registration fails with `-EINVAL` |
| [`BIT(12)` 4-segment TXBD stride](#5-bit12-4-segment-txbd-stride) | `e5e40d0` / `1c1ad13` | Silent TX stall or truncated beacon/data DMA |
| [`cur_pri_ch` vs `center_ch`](#6-cur_pri_ch-vs-center_ch-mismatch) | `1c1ad13` | Primary RX channel misaligned on 40/80 MHz |
| [Inverted `pri_idx_from_chandef()`](#7-inverted-pri_idx_from_chandef) | `0efb173` | Wrong `txsc` subchannel index on `HT40+`/`VHT80` |
| [`DW5` `DATA_SC`/`TX_ANT` on `bcn`/`mgmt`](#8-dw5-data_sc-tx_ant-on-bcn-mgmt) | `ec2f4ca` | RX `+50` OK on wide channels, TX invisible |
| [`bench_mgmt_ack_on_reclaim`](#9-bench_mgmt_ack_on_reclaim-join-ack) | `1c1ad13` | 2.4 GHz STA join stalls awaiting management ACK |
| [`CPU0` IRQ pile-up](#10-cpu0-irq-pile-up) | _tuning_ | High `si`/`hi` load on `CPU0` during throughput runs |
| [`6 Mbps` fallback ceiling](#11-6-mbps-fallback-ceiling) | `0efb173` / `2babc06` | Bulk TX stuck at low legacy rate |
| [`agg-tx.c:626` warning](#12-agg-txc626-kernel-warning) | _observed_ | `WARN_ON` from `mac80211` AMPDU teardown |
| [`oamd` `state up` vs `OPERATIONAL`](#13-oamd-state-up-vs-operational) | `0b2a489` | `hg323dac-maint reconnect` restarts healthy FTTH |

---

## 1. `0xeaeaeaea` cold-start power gate

- **Symptom:** On cold boot, `rtl8192fe` register reads return `0xeaea` / `0xeaeaeaea` sentinels instead of real MAC state.
- **Root cause:** The PCIe Wi-Fi MAC remains power-gated until wake/reset registers settle on a fresh power cycle.
- **Fix commit:** `890c38a` (`fix(rtl8192fe): handle 0xeaea/0xeaeaeaea power-gated sentinel on cold start`).
- **Diagnostic:**
  ```sh
  dmesg | grep -iE 'rtl8192|eaea' | tail -n 30
  ```

## 2. `ensure_mac_powered_on()` soft-reboot recovery

- **Symptom:** After a soft reboot, `rtl8812fe` reads stale `0xc078` MAC state and fails to start beaconing.
- **Root cause:** Warm reboot leaves partial MAC power state across PCIe reset without executing the full cold-start un-gate sequence.
- **Fix commit:** `5962fdd` (`fix(rtl8812fe): un-gate MAC via ensure_mac_powered_on() on stale 0xc078`).
- **Diagnostic:**
  ```sh
  dmesg | grep -iE 'rtl8812|c078|ensure_mac' | tail -n 30
  ```

## 3. `DRIVER_11AC_SUPPORT` missing in `wpad-basic-mbedtls`

- **Symptom:** `hostapd` fails with `unknown configuration item 'ieee80211ac'` when starting `VHT80` / 802.11ac AP on 5 GHz.
- **Root cause:** OpenWrt gates `CONFIG_IEEE80211AC` on hidden symbol `DRIVER_11AC_SUPPORT`; nothing selected it in the dual-band profile until added to `rtl8812fe/Makefile`.
- **Fix commit:** `5716859` (`+@DRIVER_11AC_SUPPORT` directly in `openwrt-port/package/kernel/rtl8812fe/Makefile`).
- **Diagnostic:**
  ```sh
  grep -E 'CONFIG_(DRIVER_11AC_SUPPORT|PACKAGE_wpad-basic-mbedtls)=' /usr/lib/os-release 2>/dev/null || true
  logread | grep -i 'ieee80211ac' | tail -n 20
  ```

## 4. `max_interfaces=2` `cfg80211` `-EINVAL`

- **Symptom:** `rtl8812fe` probe fails during `ieee80211_register_hw()` with `-EINVAL`.
- **Root cause:** `iface_combinations` omitted/misaligned `max_interfaces=2` (`1` AP + `1` STA, `num_different_channels=1`).
- **Fix commit:** `4674275`.
- **Diagnostic:**
  ```sh
  iw phy | grep -A 8 -E 'Wiphy|valid interface combinations'
  ```

## 5. `BIT(12)` 4-segment TXBD stride

- **Symptom:** Beacon or data frames fail to leave the DMA ring (`bcn_ok` stuck at `0` or corrupted descriptors).
- **Root cause:** Hardware TXBD descriptor stride/segment mode requires 4-segment 32-bit mode (`0x0382`, `BIT(12)` doorbell/stride alignment) matching `RTL8812FR` silicon.
- **Fix commit:** `e5e40d0`, `1c1ad13`.
- **Diagnostic:**
  ```sh
  cat /sys/kernel/debug/ieee80211/phy1/rtl8812fe/status 2>/dev/null || true
  ```

## 6. `cur_pri_ch` vs `center_ch` mismatch

- **Symptom:** On `HT40+` or `VHT80`, clients fail to receive replies or association frames on the primary 20 MHz channel.
- **Root cause:** Driver programmed RX/MAC channel using `center_ch` instead of `cur_pri_ch` (primary 20 MHz channel).
- **Fix commit:** `1c1ad13`.
- **Diagnostic:**
  ```sh
  iw dev wlan1 info
  ```

## 7. Inverted `pri_idx_from_chandef()`

- **Symptom:** Wide-channel (`HT40+`/`VHT80`) beacons/frames transmit on the wrong 20 MHz subchannel.
- **Root cause:** Primary 20 MHz subchannel index mapping (`txsc`) in `pri_idx_from_chandef()` was inverted relative to hardware register encoding.
- **Fix commit:** `0efb173`.
- **Diagnostic:**
  ```sh
  iw dev wlan1 info
  cat /sys/kernel/debug/ieee80211/phy1/rtl8812fe/status 2>/dev/null || true
  ```

## 8. `DW5` `DATA_SC` / `TX_ANT` on `bcn` / `mgmt`

- **Symptom:** `HT40+`/`VHT80` RX counters climb (`+50`), but AP TX beacons/probe responses remain invisible to clients.
- **Root cause:** `bcn_download_pkt` and management `tx_fill_desc` left `DW4`/`DW5` (`DATA_SC`/`TX_ANT`) unaligned for 40/80 MHz transmission.
- **Fix commit:** `ec2f4ca`.
- **Diagnostic:**
  ```sh
  cat /sys/kernel/debug/ieee80211/phy1/rtl8812fe/status 2>/dev/null || true
  ```

## 9. `bench_mgmt_ack_on_reclaim` join ACK

- **Symptom:** 2.4 GHz STA association hangs or retries endlessly during auth/assoc handshake.
- **Root cause:** Management frames reclaimed from the TX ring did not report default join ACK status to `mac80211` unless enabled.
- **Fix commit:** `1c1ad13` (default join ACK enabled in `rtl8192fe`).
- **Diagnostic:**
  ```sh
  logread | grep -iE 'hostapd|assoc|auth' | tail -n 30
  ```

## 10. `CPU0` IRQ pile-up

- **Symptom:** During simultaneous Ethernet + Wi-Fi throughput tests, `CPU0` saturates in `softirq`/`irq` while secondary cores sit idle.
- **Root cause:** Default IRQ affinity pins PCIe and Ethernet interrupts to `CPU0`.
- **Mitigation:** Monitor `/proc/interrupts` and balance RPS/IRQ affinity only after measuring baseline with `tools/bench_wifi.sh`.
- **Diagnostic:**
  ```sh
  cat /proc/interrupts | grep -iE 'rtl8812|rtl8192|pcie|eth0'
  ```

## 11. `6 Mbps` fallback ceiling

- **Symptom:** Bulk TCP/UDP throughput caps near legacy `6 Mbps` instead of ramping into HT/VHT MCS rates.
- **Root cause:** Bulk TX descriptors lacked HW rate fallback / AMPDU retry seeding, leaving frames pinned to base rate.
- **Fix commit:** `0efb173` (`rtl8812fe`), `2babc06` (`rtl8192fe`).
- **Diagnostic:**
  ```sh
  iw dev wlan1 station dump | grep -E 'signal|tx bitrate|rx bitrate'
  ```

## 12. `agg-tx.c:626` kernel warning

- **Symptom:** Occasional `WARNING: ... net/mac80211/agg-tx.c:626` trace when stopping or tearing down an A-MPDU TX session.
- **Root cause:** Driver/mac80211 state race during TX aggregation stop/reclaim under disconnect churn.
- **Diagnostic:**
  ```sh
  dmesg | grep -n -C 3 'agg-tx.c:626' | tail -n 20
  ```

## 13. `oamd` `state up` vs `OPERATIONAL`

- **Symptom:** `hg323dac-maint reconnect` restarts a healthy live EPON/FTTH session.
- **Root cause:** `hg323dac-maint` previously matched `^state OPERATIONAL`, while bundled `/usr/sbin/oamd -s` emits `state up`, `registered 1`, and `oam_complete 1`.
- **Fix commit:** `0b2a489` (accepts both `state up` + `registered 1` + `oam_complete 1`, and legacy `state OPERATIONAL`).
- **Diagnostic:**
  ```sh
  /usr/sbin/oamd -s | grep -E '^(state|registered|oam_complete|auth) '
  ```
