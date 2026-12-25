# `RTL8812FE` H2C Rate Adaptation & C2H TX-Report Design

This document describes the pure C11 codec in
[`rtl8812fe_h2c.h`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_h2c.h) /
[`rtl8812fe_h2c.c`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_h2c.c)
and the next-round integration plan for `rtl8812fe_mac80211.c`.

> **Safety / staging note:** `rtl8812fe_h2c.c` is intentionally not wired into
> `Kbuild` yet so `main` stays conflict-free until the driver integration pass.

## Why `c5b7170` (`51764950633`) Sees Flat `4.61 Mbps` Downlink

On `51764950633` (`VHT80` CH 36, `OnePlus-Pad`), the peer negotiated
`866.7 MBit/s VHT-MCS 9 80MHz short GI VHT-NSS 2` (`last_data_dw4=0x0400843f`,
`last_data_dw5=0x03000050`), yet `iperf3 -P 4 -t 10` downlink stayed flat at
`4.61 Mbps` (`1.05 Mbps × 4`). Three factors combine to cause this ceiling:

1. **`6 Mbps` OFDM fallback ceiling:** `rtl8812fe_tx_data_dw345()` currently
   programs `DATA_FB = 6 Mbps` in DW4 (`0x0400843f`) with `USERATE=1` and no
   per-station H2C `MACID_CFG` or C2H TX-status feedback to `minstrel_ht`.
   Any retry immediately drops to `6 Mbps` OFDM.
2. **No NAPI / no A-MPDU:** RX runs through a workqueue (`rx_work`) instead of
   budgeted NAPI, and `.ampdu_action` / `IEEE80211_HW_AMPDU_AGGREGATION` are
   not wired yet.
3. **64-slot TX ring without `ieee80211_stop_queue()`:** Bursty TCP streams
   drop or stall when the 64-slot ring fills.

## Next-Round Wiring Guide (`rtl8812fe_mac80211.c`)

1. **H2C mailbox (`0x1320..0x132c`):**
   - `RTL8812FE_H2C_BASE` (`0x1320`) holds the 8-byte H2C packet
     (`H2C_CMD_MACID_CFG = 0x40`, `H2C_CMD_RSSI_SETTING = 0x42`,
     `H2C_CMD_AP_REQ_TXRPT = 0x44`).
   - Poll `RTL8812FE_H2C_COUNT` (`0x1328`) / `RTL8812FE_H2C_INDEX` (`0x132c`)
     before writing the next slot (4 slots round-robin, `0..3`).
   - Serialize writes with a dedicated mutex/spinlock outside IRQ context.
2. **`sta_add` / `sta_remove`:**
   - Assign a per-station `macid` (`1..127`; reserve `0` for BMC/self).
   - Call `rtl8812fe_h2c_select_raid()` and `rtl8812fe_h2c_rate_mask()` using
     the peer's `vht_cap`/`ht_cap`, NSS (`1..2`), and channel width (`20/40/80`).
   - Encode with `rtl8812fe_h2c_encode_macid_cfg()` and send to the H2C mailbox.
   - Update peer RSSI periodically via `rtl8812fe_h2c_encode_rssi()`.
3. **C2H TX-report -> `minstrel_ht`:**
   - Decode incoming C2H frames with `rtl8812fe_c2h_decode()` (strict bounds,
     length, and command checks).
   - Feed `tx_ok`, `retry_cnt`, and `final_rate` into `ieee80211_tx_status()`
     instead of reporting synthetic ACKs on DMA reclaim.
4. **Hardware rate / retry / aggregation registers to tune:**
   - `DARFRC` / `RARFRC` (`0x0430..0x043c`): raise fallback tables above 6 Mbps.
   - `RETRY_LIMIT` (`0x042a`): bound data retries so stalled frames do not hold queues.
   - `AMPDU` (`0x0456` / `0x0458`) + `vht_max_mcs`: enable A-MPDU density and max
     aggregation once C2H reports verify Block Ack delivery.

## Target Outcome

Pairing H2C `MACID_CFG` + C2H `minstrel_ht` feedback with budgeted NAPI,
A-MPDU aggregation, and `ieee80211_stop_queue()` removes the `6 Mbps` fallback
ceiling and unlocks 200–400+ Mbps VHT80 throughput on the HG323DAC 5 GHz radio.
