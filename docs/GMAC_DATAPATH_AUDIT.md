# RTL9607C `rtl960x_gmac` Datapath & RFC 4638 Audit

**Status:** Audit complete; **no patch applied** (`scripts/patch-openwrt-board.py` left untouched — no section `#7` and no `tools/test_gmac_patch.py`).
**Target:** Netlink HG323DAC HW V4.1 (`RTL9607C rev C`, 2 cores / 4× MIPS interAptiv VPEs @ 1150 MHz, 32 B L1/L2 cache lines, `CONFIG_CPU_BIG_ENDIAN=y`, `CONFIG_DMA_NONCOHERENT=y`, `CONFIG_DMA_NEED_SYNC=y`, `CONFIG_HZ=100`, 128 MiB DDR2 / `115,632 KiB` (`112.92 MiB`) Linux `MemTotal` in Flash SquashFS baseline per [`RAM_CPU_AUDIT.md`](RAM_CPU_AUDIT.md); `117,880 KiB` (`115.12 MiB`) in initramfs per [`PHASE1_BOOT_VERIFIED.md`](PHASE1_BOOT_VERIFIED.md) — prompt cites `115.6 MiB`).
**Baseline:** `main@4659713` (OpenWrt Linux `6.18`, `CONFIG_NET_RTL960X_GMAC=y`, `CONFIG_NET_DSA_RTL960X=y`, `CONFIG_NET_DSA_TAG_RTL8_4AP=y`).

## Executive Verdict

None of the candidate datapath optimizations are both silicon-verified on HG323DAC and low-risk without live hardware measurement, because no target build tree or live board session was executed for this audit. Section `#7` of [`scripts/patch-openwrt-board.py`](../scripts/patch-openwrt-board.py) is intentionally omitted.

| Area | Safety Verdict | Key Blocker / Risk | Est. Impact (unmeasured) |
|---|---|---|---|
| TX `ipcs` / `l4cs` HW checksum offload | **UNSAFE (blocked)** | Conflicts with `IO_CMD_EN_EARLY_TX` (`rtl960x_gmac.c:23`) and `GMAC_CPUTAGCR=0` (`:229`) with inline 8 B `0x8899` tag | ~3–6% CPU saved at GbE TX only if HW parses `0x8899` + `0x8100` + `0x8864` |
| RX `ipv4csf` / `l4csf` -> `CHECKSUM_UNNECESSARY` | **UNVERIFIED** | `CMD_RXCHKSUM` is enabled (`:219`) but ignored (`:284-360`); unset semantics on non-IP/IPv6/fragment/`0x8899`+`0x8100`+`0x8864` undocumented | ~3–8% CPU saved on RX TCP/UDP verification (after live corrupt-packet test) |
| `DMA_ATTR_SKIP_CPU_SYNC` | **UNSAFE (do not use)** | `CONFIG_DMA_NONCOHERENT=y` + `CONFIG_DMA_NEED_SYNC=y` (`rtl960x/config-6.18:55-56`) -> silent RX/TX corruption | Invalid without explicit manual `dma_sync_single_*` |
| `tx_timer` / `TX_TIMER_DELAY` (10 ms) | **MEDIUM (A/B)** | 1 jiffy at `CONFIG_HZ=100`; `mod_timer`/`timer_delete` churn on every poll (`:393-396`); `TU` unit undocumented | Lower timer overhead & cleaner reclaim; watch SKB hold time under stalls |
| `napi_poll` weight (`64` -> `32`?) | **LOW–MEDIUM (A/B)** | `64 × 1538 B ≈ 98 KiB` (~3× 32 KiB L1 D, ~38% 256 KiB L2); smaller weight raises reschedule count | Possible L1 locality / Wi-Fi co-existence jitter improvement |
| `prefetch()` on RX | **LOW (A/B)** | Must prefetch cached `struct sk_buff` (not uncached `rx_ring`) and never `skb->data` before `dma_unmap_single` | Minor (~1–3% CPU at high PPS) |
| `napi_build_skb` / `page_pool` vs `netdev_alloc_skb` | **MEDIUM (A/B)** | Currently invalidates full `1600 B` (50 lines) twice per RX packet (map + unmap) even on 64 B ACKs | Potentially largest safe CPU + ~240 KiB slab gain at high PPS |
| `RX_RING_SIZE` (`1024` -> `512`) / `TX_RING_SIZE` (`2048`) | **MEDIUM (A/B)** | `RX` ring costs ~2.21–2.24 MiB (~2% of `MemTotal`); check live RDU misses first | `RX=512` frees ~1.11 MiB (holds ~344 µs @ 64 B / ~6.3 ms @ 1518 B at 1 Gbps) |
| IRQ mitigation (`RX_INT_4PKTS`, `RXOKINT_MSK_128B`, `TX_INT_28PKTS`) | **MEDIUM (A/B)** | `REG_INI_TMR_SEL` `TU` duration undocumented; `IO_CMD1_RXOKINT_MSK_128B=0` drops short-frame immediate IRQ | Cuts IRQ rate (`4 -> 12` pkts) at potential micro-latency cost |
| `GMAC_RXCPU_DES_NUM` (`0x1430`) & `0x142c` | **BUG / DOC MISMATCH** | `CPU_DES_NUM` never updated in `rtl960x_gmac_rx`; `0x142c` mask disagrees with register docs | Fixes/enables HW pause flow control once layout verified live |
| RFC 4638 (`eth0=1516`, `pon0=1508`, `pppoe-wan=1500`) | **VERIFY LIVE** | `1538 B` wire frame fits `RX_MAX_FRAME_LEN=1598` and `ACCEPT_MAX_LEN(9)=1542` (`eth0=1516`), **but exceeds documented `rwt=1536 B` by 2 B**; `TX_JUMBO` is `0` | Mandatory functional gate before enabling RFC 4638 on WAN |

---

## 1. Reference Sources & Bit-Order Convention

All line numbers below refer to the read-only target/reference files in the Realtek `6.18` OpenWrt tree and RTL9607C register notes:

- `files-6.18/drivers/net/ethernet/realtek/rtl960x_gmac.c` (744 lines)
- `files-6.18/drivers/net/ethernet/realtek/rtl960x_gmac.h` (248 lines)
- `files-6.18/drivers/net/dsa/rtl960x/rtl960x_dsa.c` (1,397 lines)
- `files-6.18/net/dsa/tag_rtl8_4ap.c` (221 lines)
- `files-6.18/drivers/net/ethernet/realtek/rtl838x_eth.c` (sibling reference, lines 666, 704, 1223–1228, 1244)
- `realtek/rtl960x/config-6.18` and `generic/config-6.18`
- `realtek-registers/cputag-rtl9607c.csv` (67 lines)
- `realtek-registers/docs/RTL9607C/nic-dma/index.md` (1,406 lines; note line 12 explicitly cautions that `NIC_*` bitfields were approximately reconstructed from `apollo_regField_list.c` and `re8686_rtl9607c.h`)
- `realtek-registers/docs/RTL9607C/cputag/index.md` (84 lines)

**Descriptor word-0 (`opts1`) bit numbering:** `cputag-rtl9607c.csv` indexes `opts1` from MSB to LSB (`0` = `BIT(31)`). Cross-checked against `rtl960x_gmac.h:215-220`:

| CSV Field | CSV LSB (width) | `opts1` Bit(s) | `rtl960x_gmac.h` Macro |
|---|---:|---|---|
| `rx/tx,own` | 0 (1) | `BIT(31)` | `DESC_OWN` (`:215`) |
| `rx/tx,eor` | 1 (1) | `BIT(30)` | `DESC_EOR` (`:216`) |
| `rx/tx,fs` | 2 (1) | `BIT(29)` | `DESC_FS` (`:217`) |
| `rx/tx,ls` | 3 (1) | `BIT(28)` | `DESC_LS` (`:218`) |
| `rx,crcerr` / `tx,ipcs` | 4 (1) | `BIT(27)` | *undefined* |
| `rx,ipv4csf` / `tx,l4cs` | 5 (1) | `BIT(26)` | *undefined* |
| `rx,l4csf` / `tx,tpid_sel` | 6 (1) | `BIT(25)` | *undefined* |
| `rx,rcdf` / `tx,stag_aware` | 7 (1) | `BIT(24)` | *undefined* |
| `rx,ipfrag` / `tx,crc` | 8 (1) | `BIT(23)` | `TX_DESC_CRC` (`:220`) |
| `rx,pppoetag` | 9 (1) | `BIT(22)` | *undefined* |
| `rx,rwt` | 10 (1) | `BIT(21)` | *undefined* |
| `rx,data_length` | 18 (14) | `GENMASK(13, 0)` | `DESC_LEN_MASK` is `GENMASK(11, 0)` (`:219`) — 12 b only (max 4095 B) |
| `tx,data_length` | 15 (17) | `GENMASK(16, 0)` | `DESC_LEN_MASK` is `GENMASK(11, 0)` (`:219`) — 12 b only (max 4095 B) |

---

## 2. Detailed Line-by-Line Datapath Audit

### 2.1 TX Checksum Offload (`ipcs` / `l4cs`) — **UNSAFE (Blocked)**

- **Code locations:**
  - `rtl960x_gmac.c:21-31` enables `IO_CMD_EN_EARLY_TX` (`BIT(28)`).
  - `rtl960x_gmac.c:229-230` zeros `GMAC_CPUTAGCR` (`0x48`) and `GMAC_CPUTAG1CR` (`0x50`).
  - `rtl960x_gmac.c:480-486` writes `d->addr`, `d->opts4 = 0`, and `d->opts1 = DESC_OWN | DESC_FS | DESC_LS | TX_DESC_CRC | len | eor`; `d->opts2`/`d->opts3` are zeroed once in `init_rings()` (`:186-187`) and never touched again in `start_xmit()`.
  - `rtl960x_gmac.c:638-646` never sets `NETIF_F_IP_CSUM`, `NETIF_F_IPV6_CSUM`, or `NETIF_F_HW_CSUM` in `dev->features`/`hw_features`.
  - `cputag-rtl9607c.csv:32-33` defines `tx,ipcs` (CSV bit 4 = `BIT(27)`) and `tx,l4cs` (CSV bit 5 = `BIT(26)`).
- **Why it is blocked with 8 B `rtl8_4ap` + 802.1Q + PPPoE:**
  1. **Direct hardware rule violation:** `nic-dma/index.md:1339` explicitly states for `EN_EARLY_TX` (bit 28): `"Disable early tx by GAMC while tx command descriptor.IPCS, UDPCS or TCPCS are set to high"`. Enabling `ipcs`/`l4cs` while `IO_CMD_EN_EARLY_TX` is set risks premature FIFO launch before checksum insertion completes (corrupt packets on the wire).
  2. **Unparsed inline CPU tag:** `tag_rtl8_4ap.c:118-128` pushes an 8-byte `0x8899` EtherType header at offset 12 (after SA), while `GMAC_CPUTAGCR=0` (`rtl960x_gmac.c:229`) disables NIC CPU-tag parsing and `NIC_VLAN`/`NIC_VLAN1` (`0x64`/`0x68`) are never programmed. The GMAC parser has not been shown to skip an unparsed `0x8899` tag plus optional `0x8100` C-tag plus `0x8864` PPPoE header to locate IPv4/IPv6/L4 headers.
  3. **Safety note on `start_xmit()`:** If `ipcs`/`l4cs` are ever trialed on a test branch, `IO_CMD_EN_EARLY_TX` must be cleared, `d->opts2 = 0; d->opts3 = 0;` must be written per frame, `skb_checksum_help()` must fallback for unsupported encapsulations (or validate `CHECKSUM_PARTIAL` strictly), and corrupt-header tests must pass over `eth0` -> `pon0.202` -> `pppoe-wan`.

### 2.2 RX Checksum Offload (`ipv4csf` / `l4csf`) — **UNVERIFIED**

- **Code locations:**
  - `rtl960x_gmac.c:219` writes `GMAC_CMD = CMD_RXCHKSUM | CMD_RXJUMBO` (`BIT(1) | BIT(3)`).
  - `rtl960x_gmac.c:312-345` parses only `DESC_FS`, `DESC_LS`, and 12-bit `DESC_LEN_MASK`; it never inspects `crcerr` (`BIT(27)`), `ipv4csf` (`BIT(26)`), `l4csf` (`BIT(25)`), `rcdf` (`BIT(24)`), `ipfrag` (`BIT(23)`), `pppoetag` (`BIT(22)`), or `rwt` (`BIT(21)`).
  - `rtl960x_gmac.c:638-646` does not advertise `NETIF_F_RXCSUM`, so the kernel always recomputes RX checksums in software while HW runs `CMD_RXCHKSUM` anyway (contrast with sibling `rtl838x_eth.c:1223-1228`).
  - `tag_rtl8_4ap.c:194` calls `skb_pull_rcsum(skb, RTL8_4_TAG_LEN)`, which preserves `CHECKSUM_UNNECESSARY` if set (safe only if the engine genuinely verified the L3/L4 checksum).
- **Why not enabled now:** `nic-dma/index.md` and `cputag/index.md` do not confirm whether `ipv4csf=0`/`l4csf=0` means "checksum verified valid" or "parser skipped / not checked" when `GMAC_CPUTAGCR=0` (`0x8899` header at offset 12), nor for `ipfrag=1`, IPv6, `0x8100`, or `0x8864` PPPoE frames. Misinterpreting "not checked" as `CHECKSUM_UNNECESSARY` silently disables Linux L3/L4 checksum validation.
- **Extra defect noted:** `rtl960x_gmac.c:313-314` does not check `crcerr` (`BIT(27)`) or `rcdf` (`BIT(24)`) or `rwt` (`BIT(21)`). `RCR_ACCEPT_ERR` is `0` (`:115`), which should keep CRC-bad frames out of RX DMA, but `rcdf`/`rwt` are completely invisible during bring-up.
- **Est. impact once verified:** ~3–8% CPU reduction on single-VPE GbE/PPPoE RX (eliminates software IPv4/TCP/UDP checksum fold over payload lines).

### 2.3 `tx_timer` / `TX_TIMER_DELAY` vs IRQ-Driven TX Completion — **MEDIUM (A/B)**

- **Code locations:**
  - `rtl960x_gmac.c:45`: `#define TX_TIMER_DELAY msecs_to_jiffies(10)` — `generic/config-6.18` sets `CONFIG_HZ=100` (10 ms/tick), so `TX_TIMER_DELAY` equals exactly **1 jiffy** (`(0, 10] ms` jitter, ~5 ms mean).
  - `rtl960x_gmac.c:27-30`: HW already enables `INTR_TOK` (unmasked via `INTR_NAPI` at `rtl960x_gmac.h:58`, `:271`) with `IO_CMD_TX_INT_28PKTS` (`7` = 28 packets) and `IO_CMD_TX_PKT_TMR_7TU` (`7` TU).
  - `rtl960x_gmac.c:393-396`: Every NAPI poll executes either `mod_timer(&priv->tx_timer, jiffies + TX_TIMER_DELAY)` (when any TX descriptor is pending) or `timer_delete(&priv->tx_timer)` (when idle), while holding `priv->tx_lock`.
  - `rtl960x_gmac.c:451`: `start_xmit()` also calls `rtl960x_gmac_tx_reclaim()` inline on every TX packet; `:490-491` arms `mod_timer()` on `tx_empty` while holding `tx_lock`.
  - `rtl960x_gmac.c:433-438`: Timeout handler simply calls `napi_schedule(&priv->napi)`.
- **Findings:**
  - Re-arming `mod_timer()` inside `rtl960x_gmac_poll()` (`:393-394`) on every single active poll adds timer-wheel churn (and shifts the deadline forward continuously during sustained TX rather than acting as a stalled-IRQ watchdog).
  - Because `TU` duration for `REG_INI_TMR_SEL=3` (`nic-dma/index.md:1349`) is undocumented, live `TOK` IRQ rate vs `tx_timer` callback count must be measured before lengthening `TX_TIMER_DELAY` (e.g., `msecs_to_jiffies(100)` or `timer_reduce()` only when not already pending).
  - If `INTR_TOK` misses for bursts `< 28` packets and `7 TU` fails to fire, a `10 ms` tick holds up to 27 SKBs (~40 KiB) per burst.

### 2.4 RX/TX Hot-Path Microarchitecture, DMA Sync, SKB Alloc & Rings

#### (a) `DMA_ATTR_SKIP_CPU_SYNC` — **UNSAFE (Do Not Use)**
- `rtl960x/config-6.18:55-56` enables `CONFIG_DMA_NONCOHERENT=y` and `CONFIG_DMA_NEED_SYNC=y` with `CONFIG_MIPS_L1_CACHE_SHIFT=5` (32 B lines).
- Calling `dma_map_single`/`dma_unmap_single` with `DMA_ATTR_SKIP_CPU_SYNC` skips L1/L2 cache invalidation/writeback around DMA, risking stale dirty-line evictions overwriting RX payloads or un-flushed TX payloads hitting the wire.
- **Hidden cost discovered:** At `rtl960x_gmac.c:326` and `:336`, `dma_map_single` and `dma_unmap_single` invalidate the **entire `RX_BUF_SIZE = 1600 B` (50 × 32 B cache lines) twice** per received frame (`~100` cacheline ops even for a 64 B TCP ACK or DNS reply). Replacing full-buffer unmap/map with `page_pool` + `dma_sync_single_for_cpu(..., len, DMA_FROM_DEVICE)` (mirroring `rtl838x_eth.c:1244`) avoids syncing untouched tail bytes.

#### (b) `prefetch()` — **LOW Risk (A/B)**
- `rtl960x/config-6.18:28` enables `CONFIG_CPU_HAS_PREFETCH=y`, yet `rtl960x_gmac_rx()` (`:284-360`) issues no `prefetch()` calls.
- **Strict safety rules on non-coherent MIPS:**
  - Do **NOT** prefetch `&priv->rx_ring[next]` (allocated via `dmam_alloc_coherent()` at `:680`, uncached KSEG1 on non-coherent MIPS).
  - Do **NOT** prefetch `skb->data` *before* `dma_unmap_single(..., DMA_FROM_DEVICE)` (`:336`); only prefetch `priv->rx_skb[next]` (cached `struct sk_buff` pointer) or `skb->data + RX_SHIFT` *after* `dma_unmap_single()`.

#### (c) `napi_poll` Weight — **LOW–MEDIUM (A/B)**
- `rtl960x_gmac.c:715` calls `netif_napi_add(dev, &priv->napi, rtl960x_gmac_poll)` (default `NAPI_POLL_WEIGHT = 64`).
- On `MIPS interAptiv` (`32 KiB` L1 D, `256 KiB` shared L2 — [`HARDWARE_NOTES.md`](HARDWARE_NOTES.md)):
  - `64` max-size frames (`1538 B`) ≈ `98 KiB` (~3× L1 D, ~38% L2).
  - `32` frames (`netif_napi_add_weight(..., 32)`) ≈ `49 KiB` (~1.5× L1 D, ~19% L2).
- Smaller weight can reduce burst latency for co-scheduled softirqs (`rtl8192fe`/`rtl8812fe`/CAKE) while slightly increasing NAPI reschedule overhead; A/B test `64` vs `32`.

#### (d) `netdev_alloc_skb()` vs `napi_alloc_skb()` / `napi_build_skb()` — **MEDIUM (A/B)**
- `rtl960x_gmac.c:161,321` calls `netdev_alloc_skb(dev, RX_BUF_SIZE)`.
- Switching to `napi_alloc_skb(&priv->napi, RX_BUF_SIZE)` is a minimal change that leverages the per-NAPI SKB/frag cache.
- Moving to `napi_build_skb()` / `build_skb()` (with raw `void *rx_buf[]` or `page_pool`, like `rtl838x_eth.c:666,704`) eliminates `1024` cold `struct sk_buff` allocations sitting idle in the RX ring (~`192–256 KiB` slab saved) and allocates `sk_buff` hot in L1 right before `eth_type_trans()`.

#### (e) Ring Sizing, `RX_BUF_SIZE` Alignment & Headroom
- `RX_BUF_SIZE = 1600` (`:40`) is an exact multiple of 32 B (`50 × 32 B`, `CONFIG_MIPS_L1_CACHE_SHIFT=5`).
- With `RX_SHIFT = 2` (`:41`), header offsets are 4-byte aligned on strict-alignment MIPS interAptiv:
  - Untagged + 8 B `rtl8_4ap`: `2 + 14 + 8 = 24 B` (IP header 4 B aligned).
  - + 4 B 802.1Q: `28 B` (4 B aligned).
  - + 8 B PPPoE/PPP: `36 B` (4 B aligned).
- **Memory footprint (32-bit MIPS estimates):**

| Ring / Allocation | Math | Size | Notes |
|---|---|---:|---|
| `rx_ring` (`RX_RING_SIZE=1024`) | `1024 × 16 B` (`rtl960x_gmac.h:233-238`) | `16 KiB` | Coherent uncached; 2 descriptors per 32 B line |
| `rx_skb[]` + `rx_buf_dma[]` | `1024 × (4 + 4) B` (`:61-62`) | `8 KiB` | Cached inside `struct rtl960x_gmac` |
| RX buffers (`netdev_alloc_skb(1600)`) | `1024 × ~1952–2048 B` (`1600 + 32 pad + ~320 shinfo`) | `~2.00 MiB` | `16` frags per 32 KiB slab or 2 KiB align |
| RX `struct sk_buff` heads | `1024 × ~192–224 B` | `~192–224 KiB` | Slab (`skbuff_head_cache`) |
| **Total RX ring** | | **`~2.21–2.24 MiB`** | `~2.0%` of `112.92 MiB` Flash `MemTotal` |
| `tx_ring` (`TX_RING_SIZE=2048`) | `2048 × 20 B` (`rtl960x_gmac.h:240-246`) | `40 KiB` | **Non-power-of-two 20 B stride** crosses 32 B cacheline boundaries (works live with `IO_CMD1_DESC_FMT_APOLLO=3` despite `nic-dma:631` stating 16 B CDO increment) |
| `tx_skb[]` | `2048 × 4 B` (`:68`) | `8 KiB` | Static; up to `~3.0 MiB` SKBs dynamically pinned when full |

  - Shrinking `RX_RING_SIZE` `1024 -> 512` frees **`~1.11 MiB`** (burst buffer: `~344 µs` of 64 B min frames or `~6.3 ms` of 1518 B frames at 1 Gbps). Check `GMAC_RDU_MISS_PKT_CNT` (`0x2a`) and `INTR_RDU` before shrinking.

#### (f) Additional Hot-Path Code Findings in `rtl960x_gmac.c`
- **MMIO read on every TX packet (`:498-499`):** `regmap_write_bits(priv->map32, GMAC_IO_CMD, IO_CMD_TX_POLL, IO_CMD_TX_POLL)` executes a synchronous uncached LXB-bus MMIO read + modify + write while holding `priv->tx_lock`. Caching `u32 io_cmd` in `priv` and calling `regmap_write()` drops one MMIO read stall per TX frame.
- **MMIO read in hard IRQ (`:423`):** `rtl960x_gmac_mask_irqs()` calls `regmap_clear_bits(priv->map16, GMAC_IMR, INTR_NAPI)` (read-modify-write). Because `GMAC_IMR` only toggles between `INTR_NAPI` and `0`, `regmap_write(priv->map16, GMAC_IMR, 0)` avoids a redundant uncached read in `rtl960x_gmac_isr()`.
- **Uncached `d->addr` read + `dev_consume_skb_any` under `tx_lock` (`:374-379`):** `tx_reclaim()` reads `d->addr` from uncached coherent `tx_ring` (instead of a cached `tx_buf_dma[]` mirror) and frees SKBs inside `tx_lock`. Using `napi_consume_skb(skb, budget)` in poll context (or collecting/freeing after unlock) reduces lock hold time against cross-VPE `start_xmit()`.
- **No cacheline separation in `struct rtl960x_gmac` (`:63-72`):** `rx_head` sits adjacent to `tx_ring`/`tx_lock`, risking false sharing between `CPU1` (NAPI RX poll) and other VPEs calling `start_xmit()`.
- **`napi_gro_receive()` on `ETH_P_REALTEK` (`:344`):** `eth_type_trans()` sees EtherType `0x8899` (the inline 8 B `rtl8_4ap` tag), which has no registered GRO offload handler in `tag_rtl8_4ap.c`, so `napi_gro_receive()` likely performs an unsuccessful GRO lookup before delivering each frame. Needs profiling to compare against `netif_receive_skb()`.
- **Stale comment (`:457-458`):** `"DSA trailer (pulled off below)"` is left over from the older `rtl_otto` design (`717-net-ethernet-add-rtl960x-gmac-probe-driver.patch:12`).

### 2.5 Interrupt Mitigation, Coalescing & Register Discrepancies (`nic-dma/`)

Current values programmed by `rtl960x_gmac.c:21-35` and `rtl960x_gmac_init_hw()` (`:236-266`):

| Register (Offset) | Driver Setting | `nic-dma/index.md` Reference | Audit Finding / Discrepancy |
|---|---|---|---|
| `GMAC_RXCDO_AND_SIZE` (`0x13f4`) | `RX_SIZE_L` `[15:8]`, `RX_SIZE_H` `[3:0]` (`:236-240`) | `RXRINGSIZE` `[27:16]` (`:1238`) | **Doc mismatch:** Split layout works live (`1023 = 0x3ff`), do not change without live readback |
| `GMAC_RX_PSE_DES_THRES_H` (`0x142c`) | `FC_DEASSERT_THRES_H` `[15:8]` (`:253-255`) | `DES_OFF_TH_11_8` `[27:24]`; `[9:4]` = `SET_D_TXC`/`TXC_OUT_PH_SEL` (`:1301-1304`) | **Risk:** Writes `0` into `[15:8]` (`threshold_off_h=0`), clobbering `[9:4]` if bootloader set them |
| `GMAC_RXCPU_DES_NUM` (`0x1430`) | Written once at init (`:246-251`), **never updated in RX** | `CPU_DES_NUM` `[31:24]`/`[7:4]` returned-to-IO counter (`:1318-1322`) | **Bug/limitation:** `FC_ASSERT=16`/`DEASSERT=48` pause tracking stays frozen at `1023` after ring wrap |
| `GMAC_IO_CMD` (`0x1434`) | `MAX_DMA_128B` (`BIT(31)` only) | `00:16DW`, `01:32DW`, `10:64DW` (`:1336`) | Verify whether `BIT(31)` = 64 DW (256 B) vs 32 DW (128 B) burst on LXB |
| `GMAC_IO_CMD` (`0x1434`) | `RX_INT_4PKTS` (`1`), `RX_PKT_TMR_4TU` (`1`), `RX_FIFO_64B` (`2`) | 1/4/8/12/16/20/24/28 pkts (`:1348`); `RX_PKT_TMR` `TU` (`:1346`) | Increasing `4 -> 8` or `12` cuts RX IRQs 2–3× under bulk load; `TU` unit **undocumented** (`:1349`) |
| `GMAC_IO_CMD` (`0x1434`) | `TX_INT_28PKTS` (`7`), `TX_PKT_TMR_7TU` (`7`), `TX_FIFO_1024B` (`3`) | Same packet/timer encodings (`:1340,1344-1345`) | `TX_FIFO_1024B` delays launch on `<1024 B` frames until complete packet or threshold (good for under-run safety) |
| `GMAC_IO_CMD` (`0x1434`) | `INI_TMR_SEL=3` (bits `[7:6]`) | `REG_INI_TMR_SEL`: `"RXPktTimer, TXPktTimer Unit. (TU)"` (`:1349`) | **Undocumented unit duration** — blocks offline timer tuning |
| `GMAC_IO_CMD1` (`0x1438`) | `RXOKINT_MSK_128B=0` (`:33-35`) | `0`: no RXOK IRQ for `<128 B` pkts; `1`: assert (`:1371`) | Live ICMP RTT (`0.45–0.74 ms` in [`PHASE1_BOOT_VERIFIED.md`](PHASE1_BOOT_VERIFIED.md)) proves `4 TU` still wakes quickly, or polarity differs |

**Live context:** [`PHASE1_BOOT_VERIFIED.md`](PHASE1_BOOT_VERIFIED.md) recorded `299–303 Mbps` RX / `286–291 Mbps` TX single-stream CPU-bound local `iperf3` termination on `eth0` (IRQ `24` pinned to `CPU1`, `0` errors/drops across `411k/412k` frames).

---

## 3. RFC 4638 MTU & `rtl960x_dsa.c` Overhead Audit

Target RFC 4638 stack: `pppoe-wan` MTU `1500`, `pon0.202` / `pon0` MTU `1508`, `eth0` conduit MTU `1516`.

| Layer / Check | Exact Frame Size Breakdown | Configured Limit | Margin / Verdict |
|---|---:|---:|---|
| `pppoe-wan` IP payload | `1500 B` | `1500 B` | `0 B` (RFC 4638 goal) |
| `+ PPP/PPPoE` (`2 + 6 B`) | `1508 B` | `pon0` MTU `1508 B` | `0 B` (OK) |
| `+ ETH_HLEN (14) + 802.1Q (4) + FCS (4)` (port 5 wire) | **`1530 B`** | `ACCEPT_MAX_LEN(5) = 1508 + 26 = 1534 B` (`rtl960x_dsa.c:173,1236`) | **`+4 B` (OK)** |
| `+ 8 B rtl8_4ap` CPU tag (port 9 / `eth0` wire) | **`1538 B`** (`1534 B` excl. FCS) | `ACCEPT_MAX_LEN(9)` at `eth0 mtu=1516`: `1516 + 26 = 1542 B` | **`+4 B` (OK if port 9 updated)** |
| *Compare: default `eth0 mtu=1508`* | **`1538 B`** | `ACCEPT_MAX_LEN(9)` at `eth0 mtu=1508`: `1508 + 26 = 1534 B` | **`-4 B` (TOO SHORT)** |
| `rtl960x_gmac` RX buffer | **`1538 B`** (incl. FCS) | `RX_MAX_FRAME_LEN = 1600 - 2 = 1598 B` (`rtl960x_gmac.c:40-42`) | **`+60 B` (OK)** |
| `rtl960x_gmac` `dev->max_mtu` | `1516 B` | `1598 - 14 - 4 = 1580 B` (`:646`); DSA user max `1580 - 8 = 1572 B` | **`+64 B` (OK)** |
| `cputag/index.md:23` `rwt` watchdog | **`1538 B`** | `1536 B` (`0x600`) documented limit (`stop recieve engine`) | **`-2 B` — MUST TEST LIVE** |
| `GMAC_TCR`/`GMAC_CFG` `TX_JUMBO` | **`1538 B`** | Both `TX_JUMBO` bits left `0` (`nic-dma/index.md:282,353`, `rtl960x_gmac.c:220-222`) | **MUST TEST LIVE** |

**Key RFC 4638 risks to verify before production use:**
1. **`rwt` (`0x600 = 1536 B`) with `CMD_RXJUMBO=1`:** Send `1500 B` IP (`ping -M do -s 1472`) over `pppoe-wan` (1538 B on `eth0`) and confirm `opts1 & BIT(21)` (`rwt`) stays `0` and RX DMA does not halt.
2. **CPU port 9 `ACCEPT_MAX_LEN(9)` (`0x1104C`):** Verify `ACCEPT_MAX_LEN(9) >= 1538` (e.g., `1542` at `eth0 mtu=1516` or SDK's `2031` noted in [`PBO_8100_DEBUG.md`](PBO_8100_DEBUG.md)), and note `RTL960X_FRAME_OVERHEAD=26` (`rtl960x_dsa.c:173`) covers `ETH_HLEN + 2×VLAN + FCS` (so QinQ + `8 B` `rtl8_4ap` at `eth0=1516` has `0 B` spare). Confirm `ACCEPT_MAX_LEN(5)` (`0x1103C`) is updated to `>= 1534` when `pon0` moves from `1500` (`1526`) to `1508` (`1534`).
3. **1538 B TX without `TX_JUMBO`:** Verify outbound `1538 B` frames traverse `eth0` -> port 9 -> port 5 (`PBO_US` / `pon0.202`) without truncation or `GMAC_TX_ERR_CNT` (`0x14`) incrementing.
4. **Related PBO note:** Ensure the VLAN `0x8100` TX path (`pon0.202`, `a66f1cb` SID mirror) is tested alongside RFC 4638 frame lengths.

---

## 4. Recommended A/B Test Matrix & Draft Patches (Not Applied)

Run each change **one variable at a time** on a lab build (keeping `pon` laser policy unchanged and checking `RX`/`TX` counters, `dmesg`, `/proc/interrupts`, `MemAvailable`, and `iperf3` forwarding + loaded ping RTT).

### A/B Candidate 1 (Lowest Risk): `prefetch()` + Cached `io_cmd` + Fast `IMR` Mask + `napi_alloc_skb()`
Expected gain: ~2–5% CPU at high PPS, zero register-semantics risk.

```diff
--- a/drivers/net/ethernet/realtek/rtl960x_gmac.c
+++ b/drivers/net/ethernet/realtek/rtl960x_gmac.c
@@ -14,0 +15 @@
+#include <linux/prefetch.h>
@@ -54,0 +56 @@
+	u32 io_cmd;
@@ -263,0 +266 @@
+	priv->io_cmd = RTL9607C_IO_CMD_CONFIG | IO_CMD_RX_ENABLE | IO_CMD_TX_ENABLE;
@@ -265,2 +268 @@
-	regmap_write(priv->map32, GMAC_IO_CMD, RTL9607C_IO_CMD_CONFIG |
-		     IO_CMD_RX_ENABLE | IO_CMD_TX_ENABLE);
+	regmap_write(priv->map32, GMAC_IO_CMD, priv->io_cmd);
@@ -276 +278 @@
-	regmap_clear_bits(priv->map16, GMAC_IMR, INTR_NAPI);
+	regmap_write(priv->map16, GMAC_IMR, 0);
@@ -321 +323 @@
-		new_skb = netdev_alloc_skb(dev, RX_BUF_SIZE);
+		new_skb = napi_alloc_skb(&priv->napi, RX_BUF_SIZE);
@@ -337,0 +340,2 @@
+		prefetch(skb->data + RX_SHIFT);
+		prefetch(priv->rx_skb[(priv->rx_head + 1) & (RX_RING_SIZE - 1)]);
@@ -498,2 +502 @@
-		regmap_write_bits(priv->map32, GMAC_IO_CMD, IO_CMD_TX_POLL,
-				  IO_CMD_TX_POLL);
+		regmap_write(priv->map32, GMAC_IO_CMD, priv->io_cmd | IO_CMD_TX_POLL);
```

### A/B Candidate 2 (Highest Potential Gain): `page_pool` + `napi_build_skb()` + Length-Scoped DMA Sync
Mirror `rtl838x_eth.c:666,704,1244`: allocate page fragments via `page_pool` (`CONFIG_PAGE_POOL=y` is already enabled in `rtl960x/config-6.18:211`), sync only `len` bytes (`dma_sync_single_for_cpu(..., len, DMA_FROM_DEVICE)`) instead of `2 × 1600 B`, and call `napi_build_skb()`. Eliminates ~`192–256 KiB` of idle `struct sk_buff` slab and most L1/L2 invalidation waste on small packets.

### A/B Candidate 3: `RX_INT_12PKTS`, `NAPI` Weight `32`, `RX_RING_SIZE=512`, `tx_timer` Backoff
- Test `IO_CMD_RX_INT_12PKTS` vs `IO_CMD_RX_INT_4PKTS` (`rtl960x_gmac.c:24`): compare `CPU1` IRQ count, softirq %, and loaded ping p99.
- Test `netif_napi_add_weight(dev, &priv->napi, rtl960x_gmac_poll, 32)` (`:715`).
- Test `RX_RING_SIZE = 512` (`:38`) only if `GMAC_RDU_MISS_PKT_CNT` (`0x2a`) stays `0` under bidirectional `iperf3 -P 4` + Wi-Fi load (~`1.11 MiB` RAM saved).
- Test raising `TX_TIMER_DELAY` to `msecs_to_jiffies(100)` using `timer_reduce()` only if `INTR_TOK` is confirmed reliable via live debug counter.

### A/B Candidate 4 (Requires Hardware Validation First): RX Checksum Verification
Before setting `NETIF_F_RXCSUM` / `CHECKSUM_UNNECESSARY`, log `opts1` bits `[27:21]` (`crcerr`, `ipv4csf`, `l4csf`, `rcdf`, `ipfrag`, `pppoetag`, `rwt`) on live frames spanning:
- untagged IPv4 TCP/UDP (valid and deliberately corrupted checksums)
- `0x8899` + `0x8100` (VLAN 202) + `0x8864` (PPPoE) IPv4 and IPv6 TCP/UDP (valid and corrupted)
- IPv4 fragments (`ipfrag=1`)
- `1538 B` RFC 4638 frames (checking `rwt` bit 21 and RX continuation)

Only mark `skb->ip_summed = CHECKSUM_UNNECESSARY` when `ipv4csf == 0 && l4csf == 0 && ipfrag == 0` **and** silicon confirms those bits actually trigger on corrupted `0x8899`+`0x8100`+`0x8864` frames.

### A/B Candidate 5 (Live Register Verification): `0x142c` / `0x1430` Flow Control
Read `0x18012000 + 0x142c`, `0x18012000 + 0x1430`, and `0x18012000 + 0x13f4` during idle and under `lan1/lan2` saturation before altering `GMAC_FC_DEASSERT_THRES_H_MASK` or updating `GMAC_RXCPU_DES_NUM` in `rtl960x_gmac_rx()`.

---

## 5. Verification Performed (Host Audit Only)

- `scripts/patch-openwrt-board.py`: **unchanged** (no section `#7` added).
- `tools/test_gmac_patch.py`: **not created** (per task scope: only if section `#7` is added).
- See commit/run checks: `python3 tools/check_docs_links.py --privacy docs/GMAC_DATAPATH_AUDIT.md`, `python3 tools/pon_safety_audit.py`, and `git diff --check`.
