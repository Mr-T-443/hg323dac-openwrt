# Phase 4 — XPON Bring-Up (EPON First, Laser-OFF Bench Mode)

**Date:** 2026-12-24  
**Scope:** Port `GN25L95` optics (`hwmon`), `pon0` (switch port `5`), `realtek,rtl9607c-pon` (`/dev/pon0epon` + debugfs), `oamd`, `pon-track`, `hg323dac-bosa`, and `hg323dac-pon-check` onto Netlink HG323DAC HW V4.1 (`RTL9607C rev C`).

## Safety Defaults (No-Fiber Bench Mode)

- **Optical laser TX stays strictly OFF:** `tx-disable-gpios = <&gpio0 2 GPIO_ACTIVE_HIGH>` is asserted HIGH exclusively by `&pon`, `laser=0` and `laser_auth=false`.
- **`epon_auto_init=0` default:** Because RTL9603CVD SerDes tuning values (`SDS_EXT_REG15=0x1562`, `SDS_REG7=0x4059`) are not yet verified on live RTL9607C fiber, probe registers `pon0`, `/dev/pon0epon`, and debugfs **without** rewriting SerDes/MAC/PBO registers or starting polling work until explicitly opted in.
- **No vendor calibration blobs in git or images:** `hg323dac-bosa` checks for a locally staged `/etc/hg323dac/rtkbosa_k.bin` (`1024 B`, extracted offline from stock YAFFS2 `mtd3:config`) and exits cleanly with laser OFF if absent.
- **`oamd` inert until configured:** Refuses to start unless `hg323dac.pon.epon_mac` (or fallback `gr6011.pon.epon_mac`) is explicitly configured.
- **GPON remains untested / experimental** (EPON only is targeted here).

## Verified RTL9607C vs RTL9603CVD Register Adaptations

Every delta applied in `drivers/net/pon/rtl9603d-pon-regs.h`, `rtl960x_dsa.c`, and `tag_rtl8_4ap.c` was verified against `reglist-rtl9607c.csv` (1,795 entries) and live HG323DAC `/proc/rtl8686gmac/dev_port_mapping`:

| Register / Port | RTL9603CVD | RTL9607C (`HG323DAC`) |
|---|---|---|
| `PORT_PON` / `PORT_CPU` | `4` / `5` | `5` / `9` |
| `IO_GPIO_EN` | `0x00003c` | `0x000038` |
| `SERDES_PON_CTRL` (`SDS_CFG`) | `0x000200` | `0x000270` |
| `PORT_ABILITY` (`P_ABLTY`) | `0x0001c0` | `0x000200` |
| `CPU_TAG_INSERT` / `AWARE` | `0x02303c` / `0x023040` | `0x0230f4` / `0x0230f8` |
| `OAM_P_CTRL_0/1/EN` | `0x0171ac/b0/b4` | `0x0170ec/f0/f4` |
| `OAM_CTRL_0` | `0x01c254` | `0x01c2ec` |
| `RMA_CTRL01/02` | `0x01c064/68` | `0x01c0c8/cc` |
| `PON_TRAP_CFG` | `0x0110ec` | `0x011144` |
| `PONIP_CTL_US` / `DRN_CMD` / `PON_SIDVALID` | `0xf020ec/f8/18c` | `0xf020e8/f4/188` |
| `PON_TCONT_EN` / `WFQ_TYPE` / `WFQ_WEIGHT` | `0xf025fc/600/614` | `0xf02664/668/67c` |
| `PON_SID_STOP/GLB/RPV_TH` | `0xf026c0/c4/c8` | `0xf02728/2c/30` |
| `PONIP_DBG_CTRL_US` | `0xf026e8` | `0xf02930` |
| `PONIP_CTL_DS` / `DSC_USAGE_DS` / `IPSTS_DS` | `0xf0a0c0/d4/d8` | `0xf0a0bc/cc/d0` |
| `EPON_*` (`0x036000..0x036188`), `WSDS_*`, `EPON_CNT_*` | Match | Match |

## Next Bench Verification After CI Build

1. Download verified Phase 4 `sysupgrade.bin` + `initramfs`, verify `sha256sums` & manifest (`oamd`, `pon-track`, zero OpenSSL/Python/`fw3`).
2. Test in RAM (`initramfs`) first via `Phoebus#` or `sysupgrade -n` once verified: confirm `dmesg` shows `gn25l95` hwmon DDM, `pon0` interface created (standalone, not in `br-lan`), `/dev/pon0epon`, `RTL9607C PON safe bench probe: ... (epon_auto_init=0, laser OFF)`, and `hg323dac-pon-check` / `pon-track` output.
3. Live EPON optical registration (`epon_auto_init=1`, `epon_mac`, `laser=1`) requires attaching an EPON fiber line or optical attenuator and verifying RTL9607C `SDS_EXT_REG15`/`SDS_REG7` init values.
