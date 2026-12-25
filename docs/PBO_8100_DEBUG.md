# RTL9607C `0x8100` -> `RX_ERR_CNT_US` Root-Cause Analysis

**Target:** Netlink HG323DAC HW V4.1 (`RTL9607C rev C`, `PORT_PON=5`, `PORT_CPU=9`)

**Baseline:** `main@c8b8ba4` (laser strictly OFF; read-only SDK/register audit, no live hardware writes performed)

## Observed Baseline (`c8b8ba4`)

| Layer | Observed State |
|---|---|
| `pbo_mac` / `pbo_nic` defaults | `PON_US_FIFO_CTL` (`0xF02100`) = `0x0`, `TX_CFG_US` (`0xF04040`) = `0x0`, `RX_CFG_US` (`0xF04044`) = `0x5f` (`AER=0`), `CFG_US` (`0xF0404C`) = `0x2000007f`, `PON_DSC_CFG_US` (`0xF021A8`) = `0x1fff007f`, `DSCRUNOUT_US` (`0xF020F0`) = `0x1ef00078`, `IO_CMD_0_US` (`0xF05434`) = `0x90101070`, `IO_CMD_1_US` (`0xF05438`) = `0x08000100` |
| `sw_vlan` snapshot | `aft=0` (`0x13000`), `ing=0` (`0x13004`), `ctrl=0x1` (`0x13008`: `VLAN_FILTERING=1`, `CFI_KEEP=0`), `svlan=0` (`0x1403C`), `pb45=0` (`0x13014`), `egr5=1` (`0x2A014`, `KEEP`), `egr9=1` (`0x2A024`, `KEEP`), `mlen5=1526` (`0x1103C`), `txerr5=0` (invalid offset — see [Section 1.5](#15-switch-port-5-tx-mac---internal-gmii---ponnic_us---pbo_us)), `misc=0x0e460e00` (`0x230FC`) |
| Untagged `pon0` | `8899 0420 00b2 0000 86dd` (118–1362 B) enters `PBO_US` with `SID=0` (`rx[1,2]` +5/5; passes with `oam_up=1`) |
| Tagged `pon0.202` | `8899 0420 00b2 0000 8100 00ca 8863/86dd` (verified on `eth0`) increments `RX_ERR_CNT_US` (`0xF0204C`) 8-for-8, `rx[0..8]=+0`, `bad[0..8]=0`, `pbo_nic.err=0` (`0xF04014`), `pbo_nic.miss=0` (`0xF04018`), `txerr5=0` (invalid offset) |

> **Reference convention:** Switch offsets are relative to `0x1B000000`; PBO offsets (`0xF02xxx`–`0xF05xxx`) are relative to `0x1B000000` (mapped at `0x1BF02000` in [rtl9603d-pon-regs.h](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d-pon-regs.h#L295)). External references cite SDK/CSV paths relative to their trees (`sdk/src/dal/rtl9607c/...`, `realtek-registers/...`, `files-6.18/...`).

## Executive Summary (Top 3 Findings)

1. **`PBO_US` is initialized out of order with unconfigured FIFO / `PONNIC_US` registers (`fifo=0x0`, `us_rx=0x5f` [`AER=0`], `us_cfg=0x2000007f`, `us_tx=0x0`, `io0=0x90101070`).** SDK `dal_rtl9607c_pbo_init()` (`sdk/src/dal/rtl9607c/dal_rtl9607c_pbo.c:2466-2772`) disables `IO_CMD_0_US.GMII_RX_EN/TX_EN` and `PONIP_CTL_US.CFG_PBUF_EN`, sets `PON_US_FIFO_CTL=0x13`, `PON_DSC_CFG_US`, and `IO_CMD_1_US`, enables `CFG_PBUF_EN=1`, then sets `CFG_US|=0x04030000`, `TX_CFG_US=0x0c03`, `RX_CFG_US.AER=1`, and finally `IO_CMD_0_US=0x90081070`. Our [rtl9603d_pbo_init()](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c#L2650-L2695) leaves `PON_US_FIFO_CTL`, `CFG_US`, `TX_CFG_US`, and `RX_CFG_US` at hardware defaults and writes `0x90101070` (`TX_FIFO_THR=2`) instead of SDK `0x90081070` (`TX_FIFO_THR=1`).
2. **EPON `SID+64` mirroring and `CNT_MASK_US` coverage for SIDs `32..127` are missing.** RTL9607C SDK explicitly mirrors every `sid < 64` to `sid + 64` in both `PON_SID2QID` (`sdk/src/dal/rtl9607c/dal_rtl9607c_ponmac.c:571-579`) and `PON_SIDVALID` (`sdk/src/dal/rtl9607c/dal_rtl9607c_ponmac.c:7963-7971`). [rtl9603d_pon.c](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c#L544-L584) neither mirrors `sid + 64` nor sets `CNT_MASK_US` words 1–3 (`SID 32..127`) in groups 0–2 (`rtl9603d_pon.c:2686-2690`), and `oam_dump` omits `RX_SID_*_CNT_US[3,4]`. Any `0x8100`-remapped or `0x40`-prefixed SID (or `CFG_US.RX_SID=0x7f`) is invisible in `pbo_g012`.
3. **`txerr5=0` in `c8b8ba4` is a false negative due to a register-stride bug.** [rtl9603d-pon-regs.h](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d-pon-regs.h#L117) defines `RTL9603D_SW_P_TX_ERR_CNT(p)` as `0x020000U + 4U * (p)`. Per `realtek-registers/reglist-rtl9607c.csv:276-278,956,1555`, `0x20000..0x20034` is a packed per-port MAC register block, so `0x20000 + 4 * 5 = 0x20014` actually reads `SC_P_CTRL_0` (port 0 congestion timer), **not** `P_TX_ERR_CNT(5)`. Port 5 TX MAC CRC errors on `0x8100` are therefore **not** yet ruled out.

> **Important scope note:** Realtek GPL DAL source does not include RTL/ASIC micro-architecture equations. Statements about hardware-internal behavior below strictly distinguish **SDK/CSV-proven facts** from **unverified silicon hypotheses** to be settled by the live matrix in [Section 4](#4-ranked-live-test-matrix).

---

## 1. Exact Packet Path: CPU Port 9 -> Switch Port 5 -> `PBO_US`

```mermaid
flowchart LR
    CPU["CPU netdev (pon0 / pon0.202)"] --> TAG["tag_rtl8_4ap.c: 8B proto-4 tag (0x00b2)"]
    TAG --> GMAC["GMAC0 TX DMA (CPUTAGCR=0, opts4=0)"]
    GMAC --> P9["Port 9 Parser/HSB (CPU_TAG_AWARE=1)"]
    P9 --> ALE["ALE: VLAN / CF / OAM_MUX / HSA"]
    ALE --> P5["Port 5 TX MAC (EGR_TAG=1, maxLen=1526)"]
    P5 --> PONNIC["PONNIC_US (0xF04xxx / 0xF05xxx, AER=0)"]
    PONNIC --> PBO["PBO_US (0xF02xxx, FIFO_CTL=0, SIDVALID/SID2QID)"]
```

### 1.1 DSA Tag Injection (`pon0` vs `pon0.202`)

[scripts/patch-openwrt-board.py](../scripts/patch-openwrt-board.py#L79-L175) patches `files-6.18/net/dsa/tag_rtl8_4ap.c:91-116` so frames egressing `pon0` (port 5) carry the 8-byte Realtek protocol-4 header immediately after SA:

| Word | Bits | Value | `cputag-rtl9607c.csv` Field | `tag_rtl8_4ap.c` Name |
|---|---|---|---|---|
| `tag16[0]` | `15:0` | `0x8899` | EtherType | `ETH_P_REALTEK` |
| `tag16[1]` | `15:8` / `7:0` | `0x04` / `0x20` | proto `4` / `tx_portmask[7:0]` | `BIT(5)` = `PORT_PON` |
| `tag16[2]` | `15:13` | `0` | `rsvd1` (CSV) / `TX_PORTMASK_HIGH` (DSA) | `0` |
| `tag16[2]` | `11` / `10:8` | `0` / `0` | `aspri` / `cputag_pri` | `PRI_EN=0`, `PRI=0` |
| `tag16[2]` | `7` | `1` | `keep` | `KEEP=1` |
| `tag16[2]` | `5` | `1` | `dislrn` | `LEARN_DIS=1` |
| `tag16[2]` | `4` | `1` | `cputag_psel` | `PSEL=1` |
| `tag16[2]` | `3:2` | `0` | `gmac_id` | marked `X` in `tag_rtl8_4ap.c` |
| `tag16[2]` | `1` | `1` | `l34_keep` | `DIRTX=1` |
| `tag16[3]` | `15:13` / `12:11` / `10:7` / `6:0` | `0` / `0` / `0` / `0` | `extspa` / `tx_pppoe_action` / `tx_pppoe_idx` / `tx_dst_stream_id` | `0` (`SID=0`) |

By contrast, OAM TX in [rtl9603d-pon-regs.h](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d-pon-regs.h#L409-L413) and [rtl9603d_pon.c](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c#L983-L990) defaults `oam_tx_tag2` to `0x0f90` (`PRI_EN=1`, `PRI=7`, `KEEP=1`, `PSEL=1`, omitting `LEARN_DIS` and `DIRTX`) to match stock RTL9603CVD `rt_epon_oam_tx_impl`.

After the 8-byte CPU tag, `pon0` carries `86dd` (untagged IPv6), whereas `pon0.202` carries `8100 00ca 8863/86dd` (C-tag TPID `0x8100`, PCP=0, CFI/DEI=0, VID=202).

### 1.2 GMAC0 TX DMA

`files-6.18/drivers/net/ethernet/realtek/rtl960x_gmac.c:229,465-486` sets `GMAC_CPUTAGCR=0`, `GMAC_CPUTAG1CR=0`, and `d->opts4=0`, so the NIC DMA engine does **not** add, strip, or parse CPU tags (and does not touch `tx_cvlan_action`/`tx_svlan_action`, which exist only in the descriptor path, not the 8-byte wire tag — `realtek-registers/docs/RTL9607C/cputag/index.md`). `skb_put_padto(skb, 60)` only affects frames `< 60 B`; both test sets exceed 60 B and leave `eth0` verbatim with CRC appended by `TX_DESC_CRC`.

### 1.3 Port 9 CPU-Tag Parser & HSB

`files-6.18/drivers/net/dsa/rtl960x/rtl960x_dsa.c:41-42,241-245` enables `CPU_TAG_INSERT_CTRL` (`0x230F4` bit 0) and `CPU_TAG_AWARE_CTRL` (`0x230F8` bit 0, `sdk/src/dal/rtl9607c/dal_rtl9607c_cpu.c:172,273`). Port 9 strips `8899 0420 00b2 0000` and populates the HSB fields (`sdk/src/dal/rtl9607c/dal_rtl9607c_hwmisc.c:759-855,1277-1375`):

- **Common:** `cputag_pon_sid=0`, `cputag_dirtx=1`, `cputag_psel=1`, `cputag_dislrn=1`, `cputag_keep=1`, `cputag_prisel=0`, `cputag_pri=0`, `tx_portmask=0x20`.
- **Untagged `pon0`:** `ctag_if=0`, `stag_if=0`, `ether_type=0x86dd`.
- **Tagged `pon0.202`:** `ctag_if=1`, `ctag=0x00ca` (PCP=0, CFI=0, VID=202), `stag_if=0`, `ether_type=0x8863` or `0x86dd`.

This is the **first stage** where `pon0` and `pon0.202` diverge inside the switch core.

### 1.4 Switch ALE (VLAN, Classifier, OAM Mux, HSA)

| Stage / Register | Offset | Live / Driver Value | SDK Reference | Difference on `0x8100` |
|---|---|---|---|---|
| `VLAN_PORT_ACCEPT_FRAME_TYPE` | `0x13000` | `0` (admit all) | `dal_rtl9607c_vlan.c:1116-1155` | None (admits tagged & untagged) |
| `VLAN_INGRESS` | `0x13004` | `0` (disabled) | `dal_rtl9607c_vlan.c:1315-1335`; `rtl960x_vlan.c:313` | None (ingress filter off) |
| `VLAN_CTRL` | `0x13008` | `0x1` (`VLAN_FILTERING=1`, `CFI_KEEP=0`, `VID_0_TYPE=0`, `VID_4095_TYPE=0`) | `dal_rtl9607c_vlan.c:417-424,1236,2853,2949-2955`; `rtl960x_vlan.c:334` | Enables egress VLAN check; `CFI_KEEP=0` leaves `0x00ca` untouched (CFI=0) |
| `VLAN_PB_VID(4,5)` | `0x13014` (`0x1300C` + 2×4, 12b/port) | `0` | `realtek-registers/reglist-rtl9607c.csv:809`; `rtl960x_vlan.c:328` | Untagged uses VID 0; `0x8100 00ca` uses VID 202 |
| `SVLAN_CTRL` | `0x1403C` | `0` | `realtek-registers/docs/RTL9607C/register/SVLAN_CTRL/index.md` | `VS_FILTERING=0`, `VS_UNTAG=0` (only relevant if SVLAN active) |
| `VLAN` table (type 1, 4096 entries) | indirect via `TBL_ACCESS_CTRL` | VID 0: `member=all, untag=all`; VID 1..4083 (incl. 202): `member=user\|cpu, untag=0, ivl=1` | `rtl960x_vlan.c:140-156,271-302`; `realtek-registers/docs/RTL9607C/table/VLAN/index.md` | Must verify `VLAN[202]` actually includes `BIT(5)` on live silicon |
| `CF_CFG` / `CF_EN` / `CF_ACTION_US` | `0x16004` / `0x16048` / table type 5 | **Not programmed or dumped** (SDK default: `CF_EN=0`, `CF_US_PERMIT=0`) | `dal_rtl9607c_classify.c:1006-1093,1235-1285,2550-2576` | **Unverified live!** Rules can match `IF_CTAG=1` & `OUTER_TAG` and rewrite `ASSIGN_IDX` (7b SID/QID) |
| `EPON_LLID_SIDMAP_CTRL` | `0x1C2A4` (2b × 8) | **Not programmed or dumped** | `realtek-registers/reglist-rtl9607c.csv:960` | Maps internal priority 0..7 to 2-bit QID table index |
| `OAM_P_CTRL_1` (`OAM_MUX`) | `0x170F0` bit 5 | Cleared (`FWD`) by [patch-openwrt-board.py](../scripts/patch-openwrt-board.py#L62) & [rtl9603d_pon.c](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c#L1145-L1146) | `realtek-registers/docs/RTL9607C/register/OAM_P_CTRL_1/index.md` | Non-OAMPDUs forward when bit 5 = 0 (`oam_up=1`) |
| `VLAN_EGRESS_TAG(5)` / `(9)` | `0x2A014` / `0x2A024` (stride +4 verified by `0x2A000+11×4=0x2A02C`) | `1` (`KEEP`) / `1` (`KEEP`) | `dal_rtl9607c_vlan.c:2738-2770`; `rtl960x_vlan.c:171-176,325` | Keeps ingress tag format on egress |

The switch hands the resulting `HSA` fields (`sdk/src/dal/rtl9607c/dal_rtl9607c_hwmisc.c:1821-1834,2038,2579-2592,2796` — notably `dbghsa_epcom_keep`, `dbghsa_epcom_cpukeep`, `dbghsa_epcom_c_tag_if/pri/cfi/vid`, and **`dbghsa_epcom_ponsid`**) to port 5 TX MAC.

### 1.5 Switch Port 5 TX MAC -> Internal GMII -> `PONNIC_US` -> `PBO_US`

- **`ACCEPT_MAX_LEN_CTRL(5)`** (`0x1103C`, stride +4 verified by `0x11028 + 11×4 = 0x11054`) = `1526` (set by `rtl960x_port_change_mtu` in `rtl960x_dsa.c:1230`; SDK `dal_rtl9607c_ponmac.c:3715,7310` sets `2031`). Both untagged (118–1362 B) and `+4 B` tagged frames fit with margin.
- **`CFG_MAC_MISC`** (`0x230FC`) = `0x0e460e00`:
  - `[27] CFG_RX_USE_DSC_EN=1`, `[26] CFG_TX_FIFO_RST=1`, `[25] CFG_RX_FIFO_RST=1`
  - `[24:15] RSVPG_BEFORE_FCDROP=140` (`0x8c`)
  - `[14] CHECK_MIN_IPG_RXDV=0`, `[13:9] LIMIT_IPG_CFG=7`, `[8] RX_IOL_MAX_LENGTH_CFG=0`, `[7] RX_IOL_ERROR_LENGTH_CFG=0`, `[5:0] RX_DV_CNT_CFG=0`.
- **Bug in `txerr5` diagnostic (`c8b8ba4`):** [rtl9603d-pon-regs.h](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d-pon-regs.h#L117) computes `0x020000U + 4U * 5 = 0x20014`. In `realtek-registers/reglist-rtl9607c.csv:276-278,766,864,956,1034-1036,1059,1520,1553-1555`, the `PER_PORT_MAC` bank spans `0x20000..0x20034` (`P_TX_ERR_CNT` at `+0x00`, `P_MISC` at `+0x04`, `P_CUR_RATE` at `+0x08`, `EEE_EEEP_PORT_CTRL` at `+0x0C`, `IGR_BWCTRL_P_CTRL` at `+0x10`, **`SC_P_CTRL_0` at `+0x14`**, ..., `RSVD_PER_PORT_MAC` at `+0x34`). Thus `txerr5=0` read `SC_P_CTRL_0(0)`, **not** `P_TX_ERR_CNT(5)`. Because the inter-port stride of `PER_PORT_MAC` is not recorded in `reglist-rtl9607c.csv` or the GPL DAL headers (which index via `reg_array_field_read`), do not assume `+0x40` or `+0x100` without verifying on silicon or against the real `rtk_reg_t` table.
- **`PONNIC_US` (`0xF04xxx` / `0xF05xxx`) -> `PBO_US` (`0xF02xxx`):** Frames cross the internal GMII interface into `PONNIC_US` (configured with `IO_CMD_0_US=0x90101070`, `IO_CMD_1_US=0x08000100`, `TX_CFG_US=0x0`, `RX_CFG_US=0x5f`, `CFG_US=0x2000007f`) and then into `PBO_US` (`PON_US_FIFO_CTL=0x0`, `PON_DSC_CFG_US=0x1fff007f`, `DSCRUNOUT_US=0x1ef00078`, `PON_SID2QID` at `0xF02108`, `PON_SIDVALID` at `0xF02188`, `CNT_MASK_US[0..3]` at `0xF020A4 + 0x10*g`).
- **Missing EPON `SID+64` mirroring:** `sdk/src/dal/rtl9607c/dal_rtl9607c_ponmac.c:571-579` (`_rtl9607c_ponMacSidToQueueMap_set`) and `7963-7971` (`dal_rtl9607c_ponmac_sidValid_set`) both execute:
  ```c
  /* for epon mode must mapping sid 64~127 to queue 0~63 */
  if (PONMAC_MODE_EPON == ponMode && sid < 64)
      sid = sid + 64;
  ```
  [rtl9603d_pon.c](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c#L544-L584) writes only `sid` (`0..7`, `8`, `9`), leaving `SID 64..127` unmapped and invalid. It also writes only word 0 (`SID 0..31`) of `CNT_MASK_US` groups 0–2 (`rtl9603d_pon.c:2686-2690`: group 0=`BIT(8)`, group 1=`0xff`, group 2=`BIT(0)`), leaving group 3 and words 1–3 (`SID 32..127`) at `0`.

---

## 2. Can CPU-Tag Flags, VLAN Settings, or `PON_SID` Classification Drop/Remap `0x8100`?

| Knob | Current Value | Proven Effect (SDK / CSV) | Can It Drop or Remap SID on `0x8100`? | `tag2` Value to Isolate |
|---|---|---|---|---|
| `KEEP` (`tag16[2]` bit 7) | `1` | Keeps original packet format (no VLAN/remarking modification) — `cputag/index.md` | **Unlikely to drop alone**, but interacts with egress tag modification on `0x8100`. Worth clearing once. | `0x0032` (clear `KEEP`) |
| `DIRTX` / `l34_keep` (`tag16[2]` bit 1) | `1` | L34/modifier bypass; **omitted** by stock OAM TX (`0x0f90`) — `cputag-rtl9607c.csv:59`, `rtl9603d-pon-regs.h:406-413` | **Possible (medium):** bypasses switch L34/VLAN post-processing; untagged `86dd` passes, tagged `8100` untested without `DIRTX`. | `0x00b0` (clear `DIRTX`) |
| `LEARN_DIS` (`tag16[2]` bit 5) | `1` | Disables L2 SA learning; **omitted** by stock OAM TX (`0x0f90`) | **Low:** should not touch VLAN or SID, but test alongside `DIRTX=0` to match stock flags. | `0x0092` (no `LEARN_DIS`); `0x0090` (no `LEARN_DIS`, no `DIRTX`) |
| `PSEL` (`tag16[2]` bit 4) | `1` | Selects `tag16[3][6:0]` (`SID=0`) as PON stream ID / LLID index when port 5 is targeted — `cputag/index.md` | **High diagnostic value:** proves whether explicit `PSEL=1` vs switch-assigned SID (`PSEL=0`) behaves differently on `0x8100`. | `0x00a2` (upstream `tag_rtl8_4ap.c` default, `PSEL=0`); `0x0010` (`PSEL` only); `0x0000` (all clear) |
| `PRI_EN` / `PRI` (`tag16[2]` bits 11, 10:8) | `0` / `0` | Forces internal priority when `PRI_EN=1`; stock OAM uses `PRI_EN=1, PRI=7` (`0x0f90`) | **Low–Medium:** `EPON_LLID_SIDMAP_CTRL` (`0x1C2A4`) maps priority to QID table index if `PSEL` is ignored or combined. | `0x0fb2` (`PRI_EN=1, PRI=7` + `0x00b2`); `0x0f90` (stock OAM TX) |
| `VLAN_EGR_TAG(5)` (`0x2A014`) | `1` (`KEEP`) | Keeps ingress tag format regardless of `VLAN.UNTAG` — `dal_rtl9607c_vlan.c:2738-2770` | **Low:** `rtl960x_vlan.c:140-156` leaves `untag=0` on VID 202, so `0` (`ORI`) also preserves `0x8100`. Test `0` only if `tag2` and PBO init fail to explain it. | N/A (switch reg `0x2A014`) |
| `VLAN_CTRL.VLAN_FILTERING` (`0x13008` bit 0) | `1` | Enables VLAN ingress/egress filtering (`VLAN_INGRESS=0` disables ingress check; `CFI_KEEP=0` does not alter `0x00ca`) | **Cannot explain `RX_ERR_CNT_US` alone:** an egress VLAN drop happens inside the switch ALE before port 5 / `PBO_US`, so it would **not** increment `0xF0204C`. Still verify `VLAN[202]` contains `BIT(5)`. | N/A (switch reg `0x13008` / table `VLAN[202]`) |
| `PON_SID` classification (`CF_EN`, `CF_CFG`, `CF_ACTION_US`) | **Unknown** (never read/written) | `CF_ACTION_US` (`table/CF_ACTION_US`) matches `IF_CTAG=1` & `OUTER_TAG` and can set `SID_ACT=0/1` + 7-bit `ASSIGN_IDX` (`0..127`) — `dal_rtl9607c_classify.c:1006-1093` | **Yes — can remap `0x8100` to an invalid/unmasked SID** (especially `>= 32` or `64..127` where `PON_SIDVALID=0` and `CNT_MASK_US[0..2]=0`). | Test with `CNT_MASK_US[3]` sweep and read `0x16004`/`0x16048` |

---

## 3. `RX_ERR_CNT_US` vs `PKT_ERR_CNT_US` vs `RX_SID_BAD_CNT_US` & PBO Default Gaps

### 3.1 Counter Semantics & Architectural Placement

| Register | Offset | Block / CSV Feature | Scope & Filtering | Exact Meaning (CSV / SDK) | What `c8b8ba4` Observed |
|---|---|---|---|---|---|
| `RX_ERR_CNT_US` | `0xF0204C` | `PON_MAC_SCHEDULING_CONFIG` (`reglist-rtl9607c.csv:1063`, `dal_rtl9607c_pbo.c:1205-1259`) | **Global** 32-bit (`W1C`), **NOT** masked by `CNT_MASK_US` | "PBO RX Error packet counters for PBO upstream" — sits **downstream** of `PONNIC_US` inside `PBO_US` | **+8 for 8 tagged packets** |
| `PKT_ERR_CNT_US` | `0xF04014` | `PONNIC_CTRL` (`reglist-rtl9607c.csv:1156`, `dal_rtl9607c_pbo.c:1280-1365`) | Global 16+16-bit: `[31:16] TX_ERR_CNT`, `[15:0] RX_ERR_CNT` | `RX_ERR_CNT`: "CRC error packets (should be larger than 8 bytes) and missed packets" at the `PONNIC_US` GMII front-end facing switch port 5 | **`0`** (`PKT_MISS_CNT_US` `0xF04018` also **`0`**) |
| `RX_SID_BAD_CNT_US[0..4]` | `0xF02050..0xF02060` | `PON_MAC_SCHEDULING_CONFIG` (`reglist-rtl9607c.csv:1064`, `dal_rtl9607c_pbo.c:1389-1495`) | Per-group 32-bit (`0..4`; `0..3` masked by `CNT_MASK_US[0..3]` at `0xF020A4 + 0x10*g`; group 4 has no mask reg, `dal_rtl9607c_pbo.c:1106`) | "PBO RX bad packet counters for PBO upstream" for SIDs selected by each group mask | `bad[0..2]=0` (groups 3–4 and SIDs `9..127` were **not** monitored!) |

**Key implication of `RX_ERR_CNT_US += 8` with `PKT_ERR_CNT_US = 0` and `PKT_MISS_CNT_US = 0`:**

The tagged frames were **not** dropped for a FIFO miss or standard `PONNIC_US` RX CRC error (>8 B) counted by `0xF04014`. Either:
- **(a)** `PONNIC_US` passed them cleanly into `PBO_US` (verifiable immediately via `PKT_OK_CNT_US[15:0]` at `0xF04010`), where `PBO_US` rejected them — either with an unmasked/invalid SID (e.g. `SID >= 32`, `SID = 64`, or `SID = 127`) or before SID classification (e.g. malformed framing/descriptor due to `PON_US_FIFO_CTL=0`), **or**
- **(b)** `RX_ERR_CNT_US` also latches an error strobe forwarded from `PONNIC_US` (for instance when `RX_CFG_US.AER=0` flags a port-5 error or `PON_US_FIFO_CTL=0` misaligns start/space) that `PKT_ERR_CNT_US` does not count.

*(Note: `rtl9603d_pon.c:2835-2848` only prints `pbo_g012` = groups 0, 1, 2, covering SIDs `{8}`, `{0..7}`, `{0}`. `CNT_MASK_US[3]` at `0xF020D4..0xF020E0` and `RX_SID_*_CNT_US[3,4]` are unread on `c8b8ba4`.)*

### 3.2 Hardware Defaults vs SDK `dal_rtl9607c_pbo_init()`

| Register | Offset | Live Default (`c8b8ba4`) | SDK Target | Exact SDK Source & Init Phase | Relevance to `0x8100` -> `RX_ERR_CNT_US` |
|---|---|---|---|---|---|
| `PON_US_FIFO_CTL` | `0xF02100` | `0x0` (`SPACE=0, START=0`) | `0x13` (`SPACE=1, START=3`) | `dal_rtl9607c_pbo.c:2540,2546` — **before `CFG_PBUF_EN=1`** (`GMII_RX/TX_EN=0`) | **High:** uninitialized US FIFO start/spacing between `PONNIC_US` and `PBO_US`; writing post-`INIT_DONE` (as `8350ce0` did) violates SDK order |
| `RX_CFG_US` | `0xF04044` | `0x5f` (`AFLOW=1, AER=0, AR/AB/AM/APM/AAP=1`) | `0x7f` (`AER=1`) | `dal_rtl9607c_pbo.c:2694` — `/* Accept CRC error for all US from switch */` (after `CFG_PBUF_EN=1`, before `GMII_RX/TX_EN=1`) | **High if CRC/err strobe is involved** (cannot rule out port-5 CRC error until real `P_TX_ERR_CNT(5)` is checked) |
| `CFG_US` | `0xF0404C` | `0x2000007f` (`RFF_SIZE_SEL=2`, `RX_SID=0x7f`) | `0x2403007f` (`E_EN_RFF_AFULL=1` [b26], `EN_TX_STOP=1` [b17], `EN_TXE_EXTRA=1` [b16]) | `dal_rtl9607c_pbo.c:2634,2640,2646` — after `CFG_PBUF_EN=1`, before `GMII_RX/TX_EN=1` | **Medium:** missing `E_EN_RFF_AFULL` disables RX FIFO almost-full handling; note `RX_SID=0x7f` (127) is invalid in `PON_SIDVALID` if ever used as fallback |
| `TX_CFG_US` | `0xF04040` | `0x0` | `0x0c03` (`IFG=3` [12:10], `R_PREAMBLE_LEN=1` [2:1], `R_TX_PADDING=1` [0]) | `dal_rtl9607c_pbo.c:2674,2680,2686` — after `CFG_PBUF_EN=1`, before `GMII_RX/TX_EN=1` | **Low** for RX-side `0x8100` error (controls `PBO_US` TX framing toward EPON MAC), but required to match SDK |
| `IO_CMD_0_US` | `0xF05434` | `0x90101070` (`TX_FIFO_THR=2` [512 B]) | `0x90081070` (`TX_FIFO_THR=1` [256 B]) | `dal_rtl9607c_pbo.c:2466,2472` (disable GMII first), `2730-2772` (re-enable last); [rtl9603d_pon.c](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c#L2669) writes `0x90101070` | **Low–Medium:** wrong phase (never disables `GMII_RX/TX_EN` before `DRAM_BASE`/`CFG_PBUF_EN`) and `TX_FIFO_THR` differs from SDK |
| `IO_CMD_1_US` | `0xF05438` | `0x08000100` (`PRECISE_DMA_EN=1`, `R_SET_RX_P0QFLAG=1`, page=128 B) | Sets `R_RPAGE_SIZE=R_TPAGE_SIZE=0` (128 B) | `dal_rtl9607c_pbo.c:2569,2575` — before `CFG_PBUF_EN=1` | **Low:** page sizes already match 128 B (`PON_DSC_CFG_US.CFG_PAGE_SIZE=0`) |
| `DSCRUNOUT_US` | `0xF020F0` | `0x1ef00078` (`DRAM=7920, SRAM=120`) | `0x1f58007e` (`DRAM=8024, SRAM=126` for 128 B / 1 MiB) | `dal_rtl9607c_pbo.c:2279-2304` | **Benign:** hardware defaults are slightly more conservative (earlier FC), irrelevant for 8 packets |

Also note `PROBE_SELECT_US` (`0xF05400`): SDK sets `R_DBG_FUNC_SEL |= (1 << 1)` (bit 6, `realtek-registers/docs/RTL9607C/register/PROBE_SELECT_US/index.md`) between `CFG_PBUF_EN=1` and `CFG_US` (`dal_rtl9607c_pbo.c:2609-2615`).

---

## 4. Ranked Live Test Matrix

> **Safety:** Keep optical laser strictly **OFF** (`laser=0`, `tx_disable` HIGH). The debugfs names `cnt_mask3`, `pbo_diag`, and `pon_tx_tag2` are **planned/optional** diagnostic hooks (not yet present on `c8b8ba4`); raw MMIO addresses (`0x1Bxxxxxx`) are listed alongside each step. Send exactly `N=8` identical `pon0.202` frames per row and record deltas for `RX_ERR_CNT_US` (`0x1BF0204C`), `RX_DROP_CNT_US` (`0x1BF020E4`), `PKT_OK_CNT_US` (`0x1BF04010`), `PKT_ERR_CNT_US` (`0x1BF04014`), `PKT_MISS_CNT_US` (`0x1BF04018`), and `RX_SID_{GOOD,BAD,CNT}_US[0..4]`.

| Rank | Test | Action (`debugfs` / Raw MMIO) | Expected Discriminating Signal | Conclusion / Next Action |
|---|---|---|---|---|
| **1** | **Check `PKT_OK_CNT_US` + `RX_SID_*_CNT_US[3,4]` + `RX_DROP_CNT_US` + switch state** | Via `pbo_diag` (or read `0x1BF04010`, `0x1BF020E4`, `0x1BF02038..0x1BF020A0` [all 5 words], `0x1B016004` `CF_CFG`, `0x1B016048` `CF_EN`, `0x1B01C220..0x1B01C234` `STAT_PRIVATE_REASON`, `0x1B01C2A4` `EPON_LLID_SIDMAP_CTRL`, and indirect `VLAN[202]`). | `PKT_OK_CNT_US[15:0]` +8 confirms `PONNIC_US` RX accepted all 8 frames. `PKT_OK_CNT_US` +0 proves `PONNIC_US` dropped them before DMA without incrementing `PKT_ERR_CNT_US`. Non-zero `CF_EN` or missing `BIT(5)` in `VLAN[202]` flags switch ALE immediately. | Immediately splits **pre-`PONNIC_US`/GMII** vs **inside-`PBO_US`**. Check `STAT_PRIVATE_REASON` (`0x1C228[21:11]` for port 5) for any ALE drop/trap code. |
| **2** | **128-SID sweep via `cnt_mask3`** | Program `CNT_MASK_US[3]` (`0x1BF020D4..0x1BF020E0`) first to `0xffffffff` in words 0, 1, 2, 3 one at a time (32 SIDs per probe), then binary-search any hitting word (`16 -> 8 -> 4 -> 2 -> 1`). Send 8 `pon0.202` frames per probe. | **Hit in `SID 64..127` (esp. `64` or `127`):** `RX_SID_CNT_US[3]` +8 or `RX_SID_BAD_CNT_US[3]` +8. **No hit in any word:** `RX_ERR_CNT_US` fires before SID counting or on a non-SID error. | If hit at `SID 64` (i.e. `0 \| 0x40`), mirror `sid + 64` in `rtl9603d_pbo_sidvalid_set` / `sid2qid_set` per `dal_rtl9607c_ponmac.c:571-579,7963-7971`. If hit at another SID (e.g. `127`), inspect `CF_ACTION_US` / `tag2` / `CFG_US.RX_SID`. |
| **3** | **SDK-order pre-`INIT_DONE` `PBO_US` init (patch test)** | In `rtl9603d_pbo_init()`, follow `dal_rtl9607c_pbo.c:2466-2772` **exact order**: (1) `IO_CMD_0_US` clear `GMII_RX_EN/TX_EN`, (2) `PONIP_CTL_US.CFG_PBUF_EN=0`, (3) write `PON_US_FIFO_CTL=0x13` (`0xF02100`), (4) `PON_DSC_CFG_US` / `IO_CMD_1_US`, (5) `CFG_PBUF_EN=1` and poll `INIT_DONE`, (6) `PROBE_SELECT_US` bit 6, `CFG_US |= 0x04030000`, `TX_CFG_US=0x0c03`, `RX_CFG_US \|= BIT(5)` (`AER=1`), (7) `IO_CMD_0_US=0x90081070`. **Then isolate `AER=0` vs `AER=1` separately** if error disappears. | **`RX_ERR_CNT_US` drops to `+0` and `rx[1,2]` becomes `+8`:** confirms uninitialized `PON_US_FIFO_CTL` / `CFG_US` / `AER=0` / init ordering. **If `AER=1` specifically flips `+8 err` to `+8 rx` (or `+8 bad`):** a CRC/error flag is being raised on `0x8100` by port 5 TX MAC — hunt real `P_TX_ERR_CNT(5)` stride! | Remember to also determine the real `PER_PORT_MAC` stride before trusting `P_TX_ERR_CNT(5)` (do **not** trust `0x20014`). |
| **4** | **`pon_tx_tag2` isolation matrix** | Test `pon0.202` with exact `tag2` overrides (8 frames each, keep `tag16[3]=0x0000`): (a) `0x0090` (stock flags: `KEEP\|PSEL`, no `LEARN_DIS`/`DIRTX`), (b) `0x00b0` (clear `DIRTX` only), (c) `0x0092` (clear `LEARN_DIS` only), (d) `0x0032` (clear `KEEP`), (e) `0x00a2` (clear `PSEL`), (f) `0x0f90` (stock OAM TX: `PRI_EN=1, PRI=7, KEEP=1, PSEL=1`), (g) `0x0010` (`PSEL` only), (h) `0x0000` (all clear). | Flipping `DIRTX` (`0x00b0`), `KEEP` (`0x0032`), `PSEL` (`0x00a2`), or `PRI` (`0x0f90`) moves frames from `RX_ERR_CNT_US` +8 into `rx[1,2]` +8 (or changes `SID` seen in Test 2). | Pinpoints the exact CPU-tag bit causing `0x8100` divergence in `tag_rtl8_4ap.c`. |
| **5** | **Length & EtherType/TPID control** | Send untagged `pon0` frames of the same exact byte length as failing `pon0.202` frames (e.g. +4 B), plus `pon0.202` with `VID=1`, `VID=202` PCP=0 vs PCP=1, and `0x8100` carrying `0x0800`/`0x86dd`/`0x8863`. | Distinguishes **byte-length/alignment** (e.g. `4n+1` / FIFO boundary) vs **any `0x8100` C-tag** vs **VID=202 specifically** vs **EtherType `0x8863`**. | If untagged same-length passes and `VID=1` fails too, bug is tied to `0x8100` parsing/tagging itself rather than `VLAN[202]` or frame length. |
| **6** | **Port 5 `VLAN_EGRESS_TAG(5)` = `0` (`ORI`)** | Only if Tests 1–5 are inconclusive: clear `0x1B02A014` from `1` (`KEEP`) to `0` (`ORI`, follows `VLAN[202].untag=0`) and send 8 `pon0.202` frames. | If `RX_ERR_CNT_US` drops to `+0`, `VLAN_EGRESS_TAG.KEEP` interacts with `0x8100` on port 5. | Restore `0x1B02A014=1` if unchanged. |

### Quick Stop-Conditions

- If **Test 1** shows `PKT_OK_CNT_US` `+0` and **Test 3** (`AER=1` in SDK order) turns `RX_ERR_CNT_US` into valid `RX_SID_CNT_US` (or leaves CRC errors), focus on **Switch Port 5 TX MAC** (`P_TX_ERR_CNT(5)` real offset, `P_MISC(5)` `CRC_SKIP`/`SMALL_TAG_IPG` bits).
- If **Test 2** catches all 8 frames in `SID 64` (or `64..127`), update [rtl9603d_pon.c](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c#L544-L584) to mirror `sid + 64` in EPON mode and extend `CNT_MASK_US` + `oam_dump` to cover all 128 SIDs and groups 0–4.
- If **Test 4** clears `RX_ERR_CNT_US` via `DIRTX=0`, `KEEP=0`, or `PSEL=0`, update `tag_rtl8_4ap.c` via [scripts/patch-openwrt-board.py](../scripts/patch-openwrt-board.py#L79-L175) and verify untagged `pon0` + OAM (`0x8809`) still pass.
- Remember to fix `RTL9603D_SW_P_TX_ERR_CNT(p)` in [rtl9603d-pon-regs.h](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d-pon-regs.h#L117) only **after** confirming the true `PER_PORT_MAC` inter-port stride on hardware or in `rtk_reg_t`.
