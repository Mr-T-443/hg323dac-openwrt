# Phase 5.5 — RTL9607C EPON TX/BEN Audit, Safety Cutoffs & Opt-In Maintenance

**Scope:** Read-only audit against Realtek `RTL9607C` SDK (`dal_rtl9607c_ponmac.c`, `dal_rtl9607c_epon.c`) and `regfieldlist-rtl9607c.csv`, plus hardened TX-disable safety cutoffs in `rtl9603d_pon.c` and inert maintenance helper `hg323dac-maint`.  
**Default Safety State:** Optical TX stays strictly OFF (`laser=0`, `epon_auto_init=0`, `tx_dis_gpio=1`). `gpio0-4` (`TXPWR_PIN`) is **read-only** pending stock `vmlinux` confirmation.

## 1. Verified Symptom Baseline

On `HG323DAC` (`RTL9607C rev C`, OpenWrt `6.18.68`, commit `95abe8e`):

- Downstream RX lock verified (`rx_state=0x111`, `PONPBO` enabled with `BIT(5)|BIT(25)`).
- Upstream 1310 nm TX currently measures zero output (`bias=0..12 uA`, `TX_power=0.0 uW`, `reg_ack=0`, `oam_rx=0`).
- `gpio0-4` (`TXPWR_PIN=4` in stock `insert_europa.sh`) reads `dir=0` (input), `dat=1` (high) at boot.

## 2. Register Delta Audit (`RTL9607C` SDK vs. `rtl9603d_pon.c` vs. `GR6011`)

Offsets and bit positions verified against `reglist-rtl9607c.csv` and `regfieldlist-rtl9607c.csv`.

| Register (Offset) | Field(s) | `RTL9607C` SDK Value | `rtl9603d_pon.c` | Live `HG323DAC` | Working `GR6011` | Notes / Delta |
|---|---|---|---|---|---|---|
| `SDS_ANA_COM_REG17` (`0x5c4`) | `REG_BEN_SEL_CML` `[4]`, `REG_BEN_SWING` `[3:1]`, `REG_BEN_TTL_OUT` `[0]` | `ponmac_init`: `cml=1, ttl=0` (`CONFIG_BEN_DIFFERENTIAL`) or `ttl=1`; V1/V2: `cml=0, ttl=1`; **V3: untouched** | Not written (now read-only via `ben_cfg`) | `0x00002a99` (`cml=1, swing=4, ttl=1`) | `0x3032` (`cml=1, swing=1, ttl=0`) | Both CML and TTL bits are set on live `HG323DAC`; wait for stock `vmlinux` verdict before writing `0x5c4` |
| `WSDS_DIG_03` (`0x03c`) | `CFG_TXDIS_SEL_DLY` `[6:4]`, `CFG_D2ANLOG_SEL` `[3:0]` | V1/V2: `txdis_dly=0x2`; **V3: untouched** | Not written (now read-only via `ben_cfg`) | — | — | Expose `txdis_dly` in `ben_cfg` before changing |
| `WSDS_ANA_00` (`0x000`) | `TX_DISABLE_OPTIC` `[13]` | Read-only status | Read-only status | — | `0x0807` | Bit 13 = `0` on working `GR6011` |
| `WSDS_DIG_18` (`0x090`) | `CFG_OPTIC_LOS_SEL_EPON` `[15]`, `BEN_OE` `[12]`, `TX_DISABLE_OPTIC_OE` `[11]`, `FRC_TX_DIS_INV` `[8]`, `FRC_TX_DIS` `[7:6]` | V3: `BEN_OE=1`; `epon_init`: `OPTIC_LOS_SEL_EPON=1` | OFF: `FRC_TX_DIS=2'b11`, `BEN_OE=0`, `TX_DIS_OE=0`; ON: `2'b10`, `BEN_OE=1`, `TX_DIS_OE=1`, `LOS_SEL=1` | `0x000000c0` (OFF) | `0x9880` (ON) | Now uses named defines instead of raw `BIT(6..8)` / `BIT(15)` |
| `WSDS_FORCE_BEN` (`0x0e4`) | `BEN_FORCE_VALUE` `[1]`, `BEN_FORCE_MODE` `[0]` | V3: `BEN_FORCE_MODE=0` | OFF: `1`; ON: `0` | `0x00000001` (OFF) | `0` (ON) | Consistent with active safety guard |
| `SDS_ANA_COM_REG09` (`0x5a4`) | `REG_RX_TIMER_BER` `[6:2]` | V3: `0x1f` | `0x1f` (`mask 0x7c`) | — | `0x2a89` | Matches V3 (`dal_rtl9607c_ponmac.c:3534`) |
| `SDS_EXT_REG13` (`0xa34`) | `SEP_CFG_NEG_GTXC` `[15]`, `LP_CNT_2` `[14:11]`, `EPON_SYNC_SM` `[10]`, `DY` `[9:0]` | V3: `0x4e6a` | `0x4e6a` | — | — | Exact match (`dal_rtl9607c_ponmac.c:3671`) |
| `SDS_EXT_REG15` (`0xa3c`) | `EPON_PWRCTL` `[15]`, `LP_CNT_1` `[14:11]`, `DIS_FECK_SPUP` `[10]`, `DX` `[9:0]` | V3: `0x1562` | `0x1562` | `0x1562` | — | Exact match (`dal_rtl9607c_ponmac.c:3678`); stale `RTL9603CVD!` comment updated to `RTL9607C rev C V3` |
| `SDS_EXT_REG16` (`0xa40`) | `SEP_CFG_DY_8B` `[15:8]`, `SEP_CFG_DX_8B` `[7:0]` | V3: `0xbd2a` | `0xbd2a` | — | — | Exact match (`dal_rtl9607c_ponmac.c:3685`) |
| `SDS_REG7` (`0x81c`) | `SP_BYP_START` `[7:4]`, `SP_BYP_END` `[3:0]` | V3: `0x0059` (`start=5, end=9`) | `0x0059` | — | — | Exact match (`dal_rtl9607c_ponmac.c:3692`) |
| `PON_INBW_LBOUND` (`0x023288`) | `LBOUND` `[23:0]` | V3: `0xfda000` | `0xfda000` | `0x00fda000` | — | Exact match (`dal_rtl9607c_ponmac.c:3758`) |
| `EPON_SCH_TIMING` (`0x036120`) | `CFG_EPON_SCH_LATENCY` | Init sets `500`, line `1969` sets final `0` | `0` | — | — | Matches final SDK value |
| `PONIP_DBG_CTRL_US` (`0x1bf02930`) | `CFG_US_EP_IPG` `[18:11]` | `0x0d` | `0x0d` | — | — | Exact match (`dal_rtl9607c_epon.c:1939`) |

Note: `dal_rtl9607c_epon.c:1947-1964` drives `CONFIG_TX_DISABLE_GPIO_PIN` LOW (`0`) during init, whereas `rtl9603d_pon.c` intentionally keeps `gpio0-2` HIGH (`1`, laser OFF) until explicit opt-in.

## 3. `TXPWR`, `TX_DIS`, and `BEN` Safety Design

- **`gpio0-2` (`RTL9603D_TX_DIS_GPIO_PIN=2`, active-high):** Owned exclusively by `&pon`, initialized `GPIOD_OUT_HIGH` (`1 = OFF`). Released (`0`) only inside `sds_enable_laser()` after explicit opt-in and safety checks.
- **`gpio0-4` (`RTL9603D_TX_PWR_GPIO_PIN=4`, active-low):** In `dal_rtl9607c_ponmac.c:7319-7354` (`_ponmac_txPower_enable()`), `0 = ON` and `1 = OFF`. Stock `insert_europa.sh` passes `TXPWR_PIN=4`. **Not driven automatically by `rtl9603d_pon.c`**; only `dir` and `dat` are sampled read-only in debugfs `ben_cfg:` inside `status` and `epon_status`.
- **`ben_cfg:` debugfs line** (in `/sys/kernel/debug/rtl9603d-pon/{status,epon_status}`): reports `reg17`, `cml`, `ttl`, `swing`, `dig03`, `txdis_dly`, `tx_dis_gpio`, `gpio0_4_dir`, and `gpio0_4_dat`.

## 4. Automatic TX-Disable Safety Cutoffs

`rtl9603d_tx_safety_cutoff()` calls `cancel_delayed_work()` on `tx_power_work` and `tx_safety_work`, runs `sds_keep_laser_off()` (`gpio0-2=hi`, `WSDS_DIG_18` forced OFF `2'b11`, `BEN_OE=0`, `FORCE_BEN=1`), clears `laser_auth`/`laser_tx_held`, latches `tx_tripped=1`, and records the reason and monotonic `trips` count.

| Trigger | Reason String | Default Threshold / Condition | Module Param |
|---|---|---|---|
| High optical temperature | `thermal_alarm` | `>= 85 C` (`85000 mC` from `gn25l95` hwmon `temp1_input`) | `tx_max_temp_c` (`85`, `0=off`) |
| Excessive laser bias | `bias_overcurrent` | `>= 80 mA` (`curr1_input` from `gn25l95` hwmon) | `tx_max_bias_ma` (`80`, `0=off`) |
| Opt-in TX pulse timeout | `pulse_timeout` | Disabled by default; cuts off after N ms continuous ON | `tx_pulse_timeout_ms` (`0`, `0=off`) |
| Fatal SerDes/EPON init error | `init_error` | `SERDES_PON_CTRL` mode write/readback failure, GPON reset error, or `epon_auto_init` failure | Always active |
| PBO init timeout | `pbo_init_timeout` | US/DS `INIT_DONE` poll timeout in `rtl9603d_pbo_init()` | Always active |

Behavior:
- Pre-enable DDM check blocks `laser=1` / `IOC_LASER_SET(1)` if `thermal_alarm` or `bias_overcurrent` is already active, and rejects re-enable while `tx_tripped=1` (`-EPERM`).
- `tx_dis` debugfs always allows `force1`, and blocks `force0`, `force0_inv`, and `auto` while `tx_tripped=1`.
- Writing `0` or `off` to debugfs `laser` (or `IOC_LASER_SET(0)`) clears the `tx_tripped` latch while keeping the laser OFF.
- Live state is exposed in debugfs `tx_safety:` (`tripped`, `reason`, `trips`, thresholds, and last sampled `temp_mc` / `bias_ma`).

## 5. `hg323dac-maint` (Inert / Opt-In Helper)

Installed at `/usr/sbin/hg323dac-maint`; **not** registered in cron or init scripts by default.

- `hg323dac-maint ntp-check`: Reads `chronyc tracking`; safely skips if `chronyd` is unreachable or no IPv4 default route exists. Runs `chronyc burst 4/4` and `chronyc makestep` only when unsynchronized or offset exceeds `0.5 s`.
- `hg323dac-maint pon-health`: Read-only snapshot of UCI `laser`, `ben_cfg:` / `tx_safety:`, `gn25l95` DDM (`temp1_input`, `curr1_input`, TX/RX `uW`), `oamd -s`, and `pon-track -c`. Never enables `laser=1`.
- `hg323dac-maint reconnect`: Atomic lockdir (`/var/lock/hg323dac-maint.lock`) with exponential backoff (`15..300 s`) to restart `oamd` or run `ifup wan` when down. **Strict safe no-op** if `hg323dac.pon.laser!=1`, `tx_safety` is tripped, or `epon_mac` is unset.

## 6. Live Silicon Root-Cause Verification (2026-12-25)

1. **Stock `3.18.24` confirmation:** `CONFIG_TX_POWER_TURN_ON_FEATURE` is compiled into HG323DAC stock (`_ponmac_txPower_enable` drives `gpio0-4` OUTPUT LOW = ON, HIGH = OFF). Pin getters return `TXDIS=2`, `TXPWR=4`.
2. **Isolated live proof on `192.168.5.1` (`rx=0`, `PW2` unlocked, `T2[0xc7]=0x03`, `pbo_init` + `epon_init`):**
   - `gpio0-4` LOW + `epon_init` + `0x5c4=0x2a99` (current default): **`bias=9818..10042 uA`, `TX=1744.6 uW (+2.42 dBm)`, `A2[0x6e]=0x00` (zero fault).**
   - `gpio0-4` LOW + `epon_init` + `0x5c4=0x2a89` (`CML=0, TTL=1`): **`bias=9770..10042 uA`, `TX=1740.8 uW (+2.41 dBm)`, `A2[0x6e]=0x00`.**
   - `gpio0-4` LOW + `epon_init` + `0x5c4=0x2a88` (`TTL=0`): `bias=12 uA`, `TX=0.0 uW` — confirms `REG_BEN_TTL_OUT` (`BIT(0)`) is required.
   - Restored cleanly to `laser=0`, `gpio0-2=hi`, `bias=0`, `TX=0`.
3. **Fix wired into repo:**
   - `gn25l95.c`: `PW2` unlock from `buf[0x24d..0x250]`, `PERSIST_OFF`-first guard, `0xc4` clear/restore, `T0`/`T2[0x80..0xf7]` cap, read-back checks.
   - `rtl9607_netlink_hg323dac-v41.dts` + `rtl9603d_pon.c`: optional `tx-power-gpios = <&gpio0 4 GPIO_ACTIVE_LOW>` (boot default OFF = physical HIGH; enabled only inside `sds_enable_laser()` and disabled inside `sds_keep_laser_off()` / safety cutoffs).
4. **Flashed & verified live (`ffd2fcd` / GH Actions `51673339749`, `7.9 MiB`, `133` pkgs, `7/7` SHA-256 OK):**
   - Cold-boot `dmesg`: `gn25l95 0-0050: initialized from 1024B calibration (T2 a0=6a a5=53 a8=b8 b1=0c b7=40 bb=19 c0=de c7=03 d1=a3, laser untouched)` (`T2[0xa9..0xac]` stayed `00` benignly with warning).
   - Cold-boot safe GPIOs: `gpio-2` (`tx-disable`) `out hi`, `gpio-4` (`tx-power`) `out hi ACTIVE LOW`; `ben_cfg:` reports `reg17=0x00002a99 cml=1 ttl=1 swing=4 txdis_dly=4 tx_dis_gpio=1 gpio0_4_dir=1 gpio0_4_dat=1`.
   - Pure-driver TX (`echo 1 > laser` with `tx_pulse_timeout_ms=1000` + `EPON_TX_CTRL=8`, zero manual `gpio0-4` `devmem`): **`bias=9994 uA`, `TX=1740.8–1749 uW (+2.41–2.43 dBm)`, `A2[0x6e]=0x00`**, `temp_mC=24477`.
   - Auto-cutoff fired at **`1.06 s`** (`pulse_timeout`, `trips=1`): forced `gpio0-2=hi`, `gpio0-4=hi`, `bias=0`, `tx=0`, blocked re-enable while tripped, cleared cleanly on `echo 0 > laser`.
   - `hg323dac-maint` (`ntp-check`, `pon-health`, `reconnect` no-op when `laser!=1`) verified. `MemAvailable=69.5 MiB`, `/overlay=83.9M free (0%)`, `eth0` IRQ `24` on `CPU1`, all 6 MTDs `bad=0 corr=0`.
5. **Next:** Reconnect to BSNL FTTH for `reg_ack` + `oamd` `OPERATIONAL` + VLAN `202` dual-stack PPPoE.
