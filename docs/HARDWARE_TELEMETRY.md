# HG323DAC V4.1 hardware telemetry

**Six environmental and optical readings have board evidence and standard Linux interfaces** on the
Netlink / V-SOL HG323DAC HW V4.1. Collect the RTL9607C rev C die temperature
once and the five Semtech GN25L95 optical diagnostics after initialization.
Only the optics supply and laser bias have voltage and current units. Neither
measures the whole router. The RF meters provide tracking codes.

This audit covers the [board DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts)
and port at `a66f1cb`, [OpenWrt RTL960x configuration](https://github.com/openwrt/openwrt/blob/b4e9ce1383970bbc50b59e082eefb453ff5f34e3/target/linux/realtek/rtl960x/config-6.18)
at `b4e9ce138397`, the [RTL9607C register catalog](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register)
at `8da7fc7` and GP3000 GPL sources at `5090fbcb`. **Live** means a
measurement in the linked HG323DAC test records. This was a source audit
without new hardware access. **Code** means an implementation without a
confirmed sample here. **Map** means field documentation only.

## Master sensor table

**Calibrated** means the interface assumes engineering units after device
setup. No traceable accuracy claim follows. **Raw Uncalibrated** preserves
codes or flags. **Derived** identifies decoded, filtered or calculated values.
**Not Present / Unsupported** covers absent hardware and channels with no
established readout on this target. A dash means no supported value or limit.
Ranges describe encodings, never safe operating limits. `S` is the switch
syscon base `0x1b000000`. `A2` denotes a byte offset at 7-bit I²C address
`0x51`. `R` rounds to nearest with ties away from zero. `u` is a big-endian
unsigned 16-bit word and `s` its signed interpretation.

| Channel and class | Source and driver | Conversion, step and representable range | Limits and board evidence |
|---|---|---|---|
| Die, **Derived** | `S+0x178`, `realtek-thermal`, `cpu-thermal` | `1000 × ((word >> 10) & 255)` m°C, 1 °C, 0–255 °C output | Critical 105 °C, hysteresis 2 °C. [Live 47 → 57 °C](PHASE2_VERIFIED.md) with both PCIe radios powered |
| Die, **Derived** vendor alternative | Same field `[18:0]`, switch DAL | [Signed decode and optional trim](#die-temperature), nominal 1/1024 °C, returned in tenths | Code only. No verified board trim or independent sensor |
| Sample, **Raw Uncalibrated** | `S+0x178[19]`, `TM_SAMPLE` | 1 bit, 0/1, semantics unspecified | — Map |
| Thermal ADC, **Raw Uncalibrated** | `S+0x17c[21:0]`, `ADC_OUT` | 1 count, 0–4,194,303 | — Map |
| Peak and trough, **Raw Uncalibrated** | `S+0x180` `TM_MAX` and `S+0x184` `TM_MIN`, both `[18:0]` | Each 1 count, 0–524,287 | — Map, retention unknown |
| Power-on snapshot, **Raw Uncalibrated** | `S+0x188`, `PWRON_TM_SENSOR_OUT[21:0]` and ready bit 22 | 1 count, 0–4,194,303 and 0/1 | — Map, no live polling semantics |
| Thermal alarms, **Raw Uncalibrated** | `S+0x1d010[14]` and logical `S+0x1d014[63:60]` | One summary bit and four status bits | Map, two high and two low settings below |
| BOSA temperature, **Calibrated** | A2 `0x60`, `gn25l95/temp1_input` | `R(s × 1000 / 256)` m°C, 1/256 °C, −128 to +127.99609375 °C | A2 limits `0x00`, TX cutoff 85 °C. [Live 25.5 °C](PHASE5_VERIFIED.md) |
| BOSA VCC, **Calibrated** | A2 `0x62`, `gn25l95/in0_input` | `R(u / 10)` mV, 0.1 mV, 0–6553.5 mV | A2 `0x08`. [Live 3.29 V](PHASE5_VERIFIED.md) |
| Laser bias, **Calibrated** | A2 `0x64`, `gn25l95/curr1_input` | `R(u / 500)` mA, 2 µA, 0–131.070 mA | A2 `0x10`, TX cutoff 80 mA. [Live 9.994 mA](PHASE5_5_TX_DEBUG.md) before rounding |
| Optical TX, **Calibrated** | A2 `0x66`, `gn25l95/power1_input` | `R(u / 10)` µW, 0.1 µW, 0–6553.5 µW | A2 `0x18`. [Live 1740.8–1749 µW](PHASE5_5_TX_DEBUG.md) during pulse |
| Optical RX, **Calibrated** | A2 `0x68`, `gn25l95/power2_input` | `R(u / 10)` µW, 0.1 µW, 0–6553.5 µW | A2 `0x20`. [Live 4 µW](PHASE5_VERIFIED.md) |
| Optical TX and RX in dBm, **Derived** | Both hwmon power inputs, `pon-track` | `10 log10(µW / 1000)` for positive power, approximate 0.1 dB display, −30.0 to +8.2 dBm from integer 1–6554 µW | — [Live RX −24.0 dBm](PHASE5_VERIFIED.md) |
| Optics flags, **Raw Uncalibrated** | A2 `0x6e`, `0x70–71`, `0x74–75`, GN25L95 debugfs | [Individual bits](#optical-diagnostics), 0/1 | Live status byte during TX, alarm and warning transitions unverified |
| Extra laser temperature and TEC current, **Not Present / Unsupported** | Generic A2 `0x6a` and `0x6c`, no GN25L95 channel | — | — No board evidence |
| Signal, sync and LOS, **Derived** | `S+0x40a74`, GPON `S+0x701040`, `rtl9603d_pon` | [Bit tests](#pon-status), 0/1 each | [Live EPON lock](PHASE5_5_TX_DEBUG.md), GPON unverified |
| ONU state, **Derived** | `rtl9603d_pon`, EPON `S+0x36044[15]`, GPON `S+0x701010[3:0]` | EPON entry 0 valid → O5, otherwise O1. GPON O1–O7, invalid → O1 | — Code, separate from optical lock |
| EPON timing and error status, **Raw Uncalibrated** | `rtl9603d-pon/epon_status`, [registers below](#pon-status) | Integer clock and drift fields, individual flags | — Code, timing units unverified |
| TX interlock, **Derived** | `rtl9603d_pon`, `tx_safety`, GPIO0 lines 2 and 4 | Command and trip states 0/1, reason and count | [Live timeout](PHASE5_5_TX_DEBUG.md), thermal and bias trip tests unconfirmed |
| Optical error counts, **Raw Uncalibrated** | `S+0x32e84/88/8c/9c`, EPON MIB | One block, violation or frame per count, 32 bits each | — Map and driver, error injection unverified |
| LAN state, **Derived** | `user_mii:00/01`, DSA/phylib, `S+0x200/204` | Link and duplex bits, 10/100/1000 Mb/s codes | [Live both IDs, lan2 gigabit full duplex](PHASE2_VERIFIED.md) |
| LAN errors, **Raw Uncalibrated** | `S+0x32600 + 0x80 × port`, switch RX MIB | 32-bit CRC/alignment and symbol counts, step 1 | — Code, individual fields unverified |
| Cable fault and length, **Derived** | Each PHY, page `0xa42`, registers 17/27/28, port DAL | Four pairs, classification and `floor(data / 80)`, 0–819 for 16-bit data, unit unspecified | Code only, disruptive, link down |
| PHY temperature, supply, current, SNR and passive length, **Not Present / Unsupported** | Both internal GPHYs, no established MDIO fields | — | — No validated channels |
| RTL8192FR thermal, **Raw Uncalibrated** | PCIe1, `rtl8192fe` RF A `0x42[15:10]` | `(rf >> 10) & 63`, 1 count, 0–63, zero skipped | — Code, no confirmed meter trace |
| RTL8192FR `ther_cur` and offsets, **Derived** | `rtl8192fe/cal` in debugfs | [Weighted mean](#wi-fi), 1–63, table index 0–29 | Code, no °C trip |
| RTL8812FR thermal, **Raw Uncalibrated** | PCIe0, vendor HALRF A/B `0x42[6:1]` | `(rf >> 1) & 63` per path, 1 count, 0–63 | — Vendor code only, absent from `rtl8812fe` |
| RTL8812FR TSSI feedback, **Raw Uncalibrated** | HALRF BB `0x28a4/0x45a4` | 32-bit DE readback with finish flag, [vendor transform](#wi-fi) | — Vendor code only, no board power calibration verified |
| RTL8192FR RSSI, **Derived** | RX PHYSTS bytes 1/2, `rtl8192fe` | Selected 7-bit PWDB − 110, 1 dB, −110 to +17 dBm | [Live −31 and −30 dBm](PHASE6_RTL8812FR_TESTING.md), accuracy unverified |
| RTL8812FR RSSI, **Derived** | RX PHYSTS bytes 1/2, `rtl8812fe` | Selected PWDB − 110, clamped to −100…−10 dBm, 1 dB | [Live missing-value marker](PHASE6_RTL8812FR_TESTING.md), valid level unverified |
| Wi-Fi supply, current, absolute temperature, measured TX watts, noise and SNR, **Not Present / Unsupported** | Neither port exports such measurements | — | — No board verification |
| Radio activity and errors, **Raw Uncalibrated** | [8192FE stats](../openwrt-port/package/kernel/rtl8192fe/src/debugfs.c) and [8812FE stats](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_debugfs.c) | RX, DMA and beacon counts, one event per count, e.g. unsigned 64-bit and target 32-bit `rx_ok` respectively | — [Live on both](PHASE6_RTL8812FR_TESTING.md). DMA completion alone cannot confirm an air ACK |
| SPI NAND health, **Raw Uncalibrated** | `spi0.0`, Linux MTD per partition, bad blocks and corrected/failed ECC counts | Whole blocks, corrected bits and failures, counters from zero. No wear percentage | BCH-6 per 512 bytes. [Live zero bad blocks and corrections](PHASE2_VERIFIED.md) |
| DDR regulator debug, **Raw Uncalibrated** | `S+0x194[15:0]`, `S+0x198[7:0]` | Read bus 0–65535, debug 0–255, one code each | — Map, no voltage units |
| Chip test, **Raw Uncalibrated** | `S+0x1c4[19:0]` | `DSS_COUNT_OUT` 0–1,048,575, step 1, bit 20 ready, bit 21 `DSS_WSORT_GO` | — Map, no frequency or temperature scale |
| PHY and switch faults, **Raw Uncalibrated** | `S+0x1a4/1a8`, `S+0x1d014`, `S+0x230d0` | Per-bit flags, 0/1, [details below](#internal-ethernet-phys) | — Map, fault injection unverified |
| Power-loss and reset flags, **Raw Uncalibrated** | `S+0x1d010[13]`, `0x1fc[0]`, `0x705184` | [Discrete states](#other-registers), no voltage scale | Map, comparator trip voltage unknown |
| LX monitor and self-test results, **Raw Uncalibrated** | `S+0xf0000c…0xf00060` and BIST banks | 16-bit codes and individual test flags respectively | — Map, diagnostic only |
| Router input, SoC rails, total current/power, ambient temperature and fan speed, **Not Present / Unsupported** | No identified transducer or driver | — | — No board evidence |
| IC12 DC/DC fault and Vbat, **Not Present / Unsupported** | SLLU4, no bound DXS driver or verified register | — | — [Deferred, last priority](#ic12) |

## Die temperature

The board inherits `rtl9607c-vb.dtsi` → [rtl960x.dtsi](https://github.com/openwrt/openwrt/blob/b4e9ce1383970bbc50b59e082eefb453ff5f34e3/target/linux/realtek/dts/rtl960x.dtsi#L475-L490).
The switch is the parent syscon. The `realtek,rtl9607-thermal` sensor is
polled every 1000 ms with coefficients `<1000 0>` and a critical trip of
105000 m°C with 2000 m°C hysteresis. It measures the shared die. The
[47 °C idle record](PHASE1_BOOT_VERIFIED.md) and [dual-band results](RAM_CPU_AUDIT.md)
do not measure individual cores or radio temperatures.

### Register evidence

Offsets follow the [HW_MISC_ index](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/HW_MISC_) and its linked field pages.
Control words are configuration. No write or sampling procedure is implied.

| Register | Offset from S | Meaning established by the map or code |
|---|---|---|
| `THERMAL_CTRL_0` | `0x150` | `REG_PPOW[29]` enables the meter. Reset `[28]`, calibration `[25]`, hold `[24]`, bias, chop, clock, filter and current selection, `ADCCKSEL[7:5]`, `DSR[4:2]` and `RESOL[1:0]` are controls. No resolution table supplied |
| `THERMAL_CTRL_1` | `0x154` | `REG_OFFSET[21:0]` |
| `THERMAL_CTRL_2` | `0x158` | `REG_B[21:0]` |
| `THERMAL_CTRL_3` | `0x15c` | `REG_S[22:0]` |
| `THERMAL_CTRL_4` | `0x160` | `REG_R[23:0]` |
| `THERMAL_CTRL_5` | `0x164` | `REG_A[28:0]` |
| `THERMAL_CTRL_6` | `0x168, 0x16c` | Two 32-bit entries, `CMP_HIGH_EN[19]` and `HIGH_THRESHOLD[18:0]` |
| `THERMAL_CTRL_7` | `0x170, 0x174` | Two 32-bit entries, `CMP_LOW_EN[19]` and `LOW_THRESHOLD[18:0]` |
| [`THERMAL_STS_0`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/THERMAL_STS_0) | `0x178` | `TM_SAMPLE[19]`, `TM_SENSOR_OUT` sign 18, integer 17–10, fraction 9–0 |
| [`THERMAL_STS_1`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/THERMAL_STS_1) | `0x17c` | `ADC_OUT[21:0]`, no reference, input mux, scale or equation |
| [`THERMAL_STS_2`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/THERMAL_STS_2) | `0x180` | `TM_MAX[18:0]`, no format or reset interval |
| [`THERMAL_STS_3`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/THERMAL_STS_3) | `0x184` | `TM_MIN[18:0]`, same limitation |
| [`THERMAL_STS_4`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/THERMAL_STS_4) | `0x188` | `PWRON_TM_SENSOR_RDY[22]` and `PWRON_TM_SENSOR_OUT[21:0]`, power-on context only |

The four later status pages give field names and widths only. Neither the
OpenWrt getter nor the four audited DAL files converts them. In particular,
matching widths do not prove that extrema share the `STS_0` encoding.
Keep all four raw, keep readiness alongside the boot snapshot and calculate
window minima/maxima from timestamped valid die readings when needed.
No transfer function from ADC or A/B/S/R to degrees or rail voltage was found.

The [interrupt registers](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/INTERRUPT) have a thermal mask
`INTR_IMR[14]` at `0x1d00c`, status `INTR_IMS[14]` and the four-bit
`INTR_STAT_THERMAL` field. Thresholds are 19-bit codes. Ordering of the
four indications, units and configured values are unverified. OpenWrt's
critical trip is device-tree policy. The driver does not program these comparators.

### What the two getters actually compute

[OpenWrt `rtl9607_thermal_init` and `rtl9607_get_temp`](https://github.com/openwrt/openwrt/blob/b4e9ce1383970bbc50b59e082eefb453ff5f34e3/target/linux/realtek/files-6.18/drivers/thermal/realtek-thermal.c#L254-L282)
set only `REG_PPOW` and extract `GENMASK(17,10)` before multiplying by the
slope and adding the offset. Bit 18 and all ten fractional bits are discarded.
There is no `TM_SAMPLE` check. The adjacent `rtl9310_get_temp` sign-extension
code belongs to a different compatible.

[Vendor switch initialization](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_switch.c#L3125-L3224)
sets A to `0x081123d7`, B to `0x003718a3` and the full control word 0 to
`0x3446c3a4`. The single-bit alternative there is compiled out. It also
reads eFuse patch entry 253. The following reproduces
[`dal_dal9607c_switch_thermal_get`](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_switch.c#L4604-L4749)
with `I` in degrees and `F` in millionths of a degree.

1. Take `r = word & 0x7ffff`. If bit 18 is set, use `sign = −1` and
   `m = (−(r & 0x3ffff)) & 0x3ffff`. Otherwise use `sign = +1` and `m = r`.
   Set `I = sign × (m >> 10)`.
2. For each set bit 0 through 9 of `m` sum the corresponding weights
   `[977, 1953, 3906, 7813, 15625, 31250, 62500, 125000, 250000, 500000]`
   and multiply by `sign` to obtain `F`. Before trim and rounding the
   magnitude reaches 255.999024 °C. The rounded bit weights differ slightly
   from exact binary fractions. The extreme code `0x40000` produces zero
   under the vendor's 18-bit magnitude mask.
3. For patch word `e`, apply a correction only if bit 15 is set. Use
   `q = (−(e & 0xfff)) & 0xfff` for **both** signs. Let `k = −1` if
   bit 12 is set, else `+1`. Add `k × (q >> 4)` to `I` and
   `k × (q & 15) × 62500` to `F`. Carry or borrow one degree when
   `F ≥ 1000000` or `F ≤ −1000000`, adjusting `F` oppositely.
4. With C division toward zero, take `n = trunc(F / 100000)`,
   `rem = F − 100000 × n`. Increment `n` if `rem ≥ 50000`, decrement
   only if `rem < −50000`. Return `I` and `100000 × n`. There is no
   second carry. Combine the signed parts arithmetically as `I + n / 10`
   in real degrees. A negative half-tie rounds toward zero.

Synthetic examples assume no valid trim and identical input words.

| Input field | Vendor result | OpenWrt result |
|---|---:|---:|
| `47 × 1024 + 512` | 47.5 °C | 47000 m°C |
| `2^19 − 1536` | −1.5 °C | 254000 m°C |

Thus the tested warm readings lose sub-degree information, and negative codes
can become large positive readings. Neither the trim on this unit nor the
initial state left by its bootloader is established by these examples.

## Optical diagnostics

The board enables `i2c_mst1` on bus 0. [`gn25l95.c`](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c)
binds A0h at `0x50` and reserves A2h at `0x51`. `gn25l95_a2_word` reads
each word in one locked SMBus transaction and swaps the bytes. The five
reads are separate in time. `gn25l95_hwmon_scale` assumes internal SFF-8472
calibration, skips A0 byte 92 and applies no external coefficients. Its
comment about measured calibration constants concerns a different module.
On this board [cold boot](PHASE4_VERIFIED.md) can leave all five inputs
zero despite readable limits until [unit-specific initialization](INSTALLATION.md).
Treat that state as unavailable. With valid temperature and supply, zero
bias and TX can be expected with emission off. A few µA also round to zero.

The driver's `a2` debugfs summary rereads the five coherent words. Its
temperature uses the same rounding, VCC displays `floor(u / 10)` mV in
volts, bias is `2u` µA and both power values are `u / 10` µW with one
decimal place. These are alternate representations of the same channels.
For collection prefer hwmon and keep per-input validity. The current
`pon-track` reader marks DDM available from temperature alone.

### Limits and the zero critical value

`GN25L95_A2_LIMIT` uses `8 × channel + 2 × limit`. Each entry below is the
hex offset of the **first** byte of a two-byte read using the corresponding
input conversion. The driver publishes all twenty limits read-only. Actual settings depend
on the unit.

| hwmon prefix | `_crit` high alarm | `_lcrit` low alarm | `_max` high warning | `_min` low warning |
|---|---|---|---|---|
| `temp1` | `00` | `02` | `04` | `06` |
| `in0` | `08` | `0a` | `0c` | `0e` |
| `curr1` | `10` | `12` | `14` | `16` |
| `power1` TX | `18` | `1a` | `1c` | `1e` |
| `power2` RX | `20` | `22` | `24` | `26` |

**`temp1_crit=0` means a successful GN25L95 read returned zero at A2
bytes 0–1.** The smallest nonzero magnitude already rounds to 4 m°C.
A bus error propagates as an error. `gn25l95_write_a2_safe` copies
`0x00–0x4f` from the calibration image starting at offset `0x100` during
`init_from_bin`. Probe supplies no replacement limit. A blank or zero
provisioned alarm word can therefore coexist with a working live sensor.
The evidence does not establish why that unit's word was zero, whether the
alarm was intentionally disabled, or the other nineteen actual limits.
Treat the zero as an unverified limit. Do not substitute a cutoff value into it.

The [Linux SFP definitions](https://github.com/torvalds/linux/blob/v6.18/include/linux/sfp.h#L444-L482)
give standard positions for `0x6e` TX disable, soft disable, TX fault and
RX LOS at bits 7, 6, 2 and 1. For alarms at `0x70` and warnings at `0x74`,
high/low pairs occupy bits 7/6, 5/4, 3/2 and 1/0 in temperature, VCC,
bias and TX order. RX uses bits 7/6 of the next byte in each case.
These are reference assignments. The GN25L95 driver exposes the limits
without hwmon alarm flags. [Pulse testing](PHASE5_5_TX_DEBUG.md) recorded
clear status. No independent fault validation or extra SFP channels follow.

[`pt_uw_to_dbm_x10`](../openwrt-port/package/utils/pon-track/src/pon_track.c)
approximates the logarithm using powers of ten and two and linear interpolation
over 16 bins, then rounds to tenths. Nonpositive input returns sentinel
`−999` displayed as `no-signal`. At the raw word level the exact relation
is `10 log10(u / 10000)` dBm for `u > 0`. A hwmon value of zero can include
0.1–0.4 µW. Preserve the measured unit and precision.

### PON status

[`rtl9603d_pon.c`](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c) binds the RTL9607C PON node.
[Register definitions](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d-pon-regs.h) distinguish switch offsets,
SerDes base `0x1b040000` and GPON base `0x1b700000`.

- `rtl9603d_ddm_fault_reason` compares **valid** `temp1_input ≥ 1000 × tx_max_temp_c`
  and `curr1_input ≥ tx_max_bias_ma` before enable and during TX. Defaults
  are 85 °C and 80 mA. Zero disables each check. The bias comparison uses
  integer mA, so 79.5 mA already rounds to 80. The lookup searches hwmon
  indices 0–7 by name. Missing samples skip their comparisons. Check
  `temp_ok` and `bias_ok` in `tx_safety` alongside the cached values.
- The monitor normally runs every 1000 ms. A positive `tx_pulse_timeout_ms`
  changes the work delay to the timeout clamped to 50–1000 ms. Timeout is
  disabled by default. The [bench record](PHASE5_5_TX_DEBUG.md) verifies
  timeout cutoff and latching. GPIO0 line 2 high disables TX and line 4
  low enables TX supply. Readbacks indicate control state only.
  `gn25l95_level_search` separately rejects zero TX or raw bias above 20000
  (40 mA) during optical level adjustment, targeting `p0 >> mode` for
  modes 1 and 2. This is a local search guard.
- In [`SDS_EXT_REG29`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/SDS_EXT_REG29) at SerDes `+0xa74`,
  `signal_detect` is bit 8. The PON class and [PON MAC DAL](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_ponmac.c#L7712-L7739)
  report LOS when it clears. The EPON watcher, ioctl and [EPON DAL](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_epon.c#L4315-L4341)
  use `((rx >> 4) & 15) != 1`. Debugfs `rx_sync` shows bit 4 only,
  `rx_sync_bit9` shows `SEP_LECSYNC_REAL`, and `[3:0]` is `SEP_SYNCOK_REAL`.
  A set bit 4 alone cannot prove the full nibble equals one. GPON status
  requires an awake block and uses [GPON offset `0x1040`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS)
  bit 8 (optic LOS). Bit 10 is a separate CDR LOS input, map only.
- The debugfs `rtl9603d-pon/epon_status` view includes sync times
  (`0x36024`, two 16-bit fields), laser on/off timing (`0x36028`,
  bits 11–6 and 5–0), local time (`0x360f4`, 32 bits), drift
  (`0x36138`, two 8-bit fields) and receive drift, timestamp sync and
  FEC mask errors (`0x36144`, bits 4, 2 and 0). Keep the fields raw.
  The view also includes identifying information. Retain only counters
  and flags.
- [EPON statistics](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/STATISTIC_COUNTERS) at `0x32e84`,
  `0x32e88`, `0x32e8c` and `0x32e9c` respectively count corrected blocks,
  uncorrectable blocks, coding violations and CRC-8 errors. The status
  reader shows corrected, uncorrectable and CRC-8 counts alongside discovery,
  registration and gate/report counters. Use counter differences only across
  known continuous intervals. No optical SNR conversion is established.

## Internal Ethernet PHYs

The DTS assigns Clause 22 addresses 0 and 1 to switch ports 0 and 1.
[Phase 2](PHASE2_VERIFIED.md) identifies `lan1` at `user_mii:00` and
`lan2` at `user_mii:01`, both `0x001cc981`. The PON and CPU fixed links
on ports 5 and 9 add no copper sensors.

- [`P_ABLTY`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/P_ABLTY) at `S+0x200 + 4p` reports link bit 4,
  full duplex bit 2, TX/RX pause bits 6/5, autonegotiation fault bit 9,
  master bit 8, LPI bits 11/10 and EEE bit 15. The [port DAL](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_port.c#L342-L386)
  combines speed as `4 × field[13:12] + field[1:0]`. Codes 0/1/2 mean
  10/100/1000 Mb/s. Interpret negotiated speed only with carrier.
- [`rtl960x_dsa.c`](https://github.com/openwrt/openwrt/blob/b4e9ce1383970bbc50b59e082eefb453ff5f34e3/target/linux/realtek/files-6.18/drivers/net/dsa/rtl960x/rtl960x_dsa.c#L108-L157)
  has ethtool counters at TX base `S+0x32000 + 0x80p` and RX base
  `S+0x32600 + 0x80p`, including RX CRC/alignment at `+8` and symbol
  errors at `+12`. The [RX map](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/STAT_PORT_RX_MIB) describes
  the latter for 100 Mb/s. Errors alone cannot establish SNR or cable length.
- [`GPHY_IND_WD/CMD/RD`](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/INTERFACE) at `0/4/8` transport
  16-bit data. `GPHY_AFE_DBG_CFG` at `0x298` enables RTT debug pads.
  `CFG_GPHY_POLLING_SEL` at `0x23060` selects a page/register,
  `CFG_PHY_REG_CHK_CTRL_GPHY` at `0x23068` configures checks, and
  `SMI_PHY_REG_CHK_DATA_RSLT` at `0x230d0` has five result bits.
  The crash status words at `0x1a4` and `0x1a8` contain PHY fatal
  bits 8–4, buffer reset flags 3–0, RX descriptor errors 26–16 and
  TX ESD failure bits 10–0 respectively. Logical `INTR_STAT[52:48]`
  identifies GPHY interrupts. These flags have no analog scale.
- [Switch DAL voltage routines](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_switch.c#L1375-L1535)
  program drive strength via `PHY_GDAC_IB_10M/100M/1000M` at
  `0x1f068/0x1f07c/0x1f090` and apply a common-mode patch. The
  [ADC duty and bias fields](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_switch.c#L2193-L2197)
  on pages `0xbca/0xbcc/0xbcd` are tuning settings. Neither those routines
  nor the port DAL or [PHY register map](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/PHY_SERDES) supplies a
  per-port temperature, volts, amps, SNR, MSE-to-dB or passive distance decoder.
  This leaves undocumented silicon capabilities open.

### Cable diagnostics

[`dal_rtl9607c_port_rtct_start` and `rtctResult_get`](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_port.c#L2124-L2311)
implement Realtek Cable Test (RTCT). **Exclude it from polling.** The DAL
rejects link-up and normal traffic stops during testing. Page `0xa42`
register 17 uses bit 0 for start, bits 7–4 for pairs and bit 15 for done.
Even result retrieval writes an indirect selector to register 27 before
reading register 28. For pair index `i = 0…3` the documented code does the following.

| Selector | Result |
|---|---|
| `0x802b + 4i` | `0x0048` open, `0x0050` short, `0x0042` or `0x0044` mismatch. Other values set none of these flags |
| `0x802d + 4i` | Unsigned integer `data / 80` in `channelLen[i]`. The routine supplies no physical unit or accuracy |

The switch's `INTR_IMS` bit 6 is named `IMS_DBGO` and described as cable
diagnostic completion. The DAL checks the PHY done bit. The
[OpenWrt multiport PHY code](https://github.com/openwrt/openwrt/blob/b4e9ce1383970bbc50b59e082eefb453ff5f34e3/target/linux/realtek/files-6.18/drivers/net/phy/realtek/realtek_multiport.c#L1502-L1640)
uses different selectors (`0x802a/0x802c + 4i`) and a masked length in
centimetres. Its internal RTL8218B ID is `0x001cca40`, while `0x001cc981`
is shared among models. The pinned RTL960x configuration leaves
`CONFIG_REALTEK_PHY_MULTIPORT` unset. Neither a working `ethtool --cable-test`
on these ports nor that other length scale is established here.

## Wi-Fi

The [board inventory](HARDWARE_NOTES.md) and [dual-band testing](PHASE6_RTL8812FR_TESTING.md)
establish the FR silicon and operation with FE drivers on selected images.
A working AP alone cannot validate a meter.

### RTL8192FR on PCIe1

[`rtl92fe_thermal_track`](../openwrt-port/package/kernel/rtl8192fe/src/phy.c#L512-L593) requires running hardware,
a loaded nonzero reference and no scan. First it triggers RF path A
`0x42[17:16] = 3`. Later passes read mask `0xfc00` via the path A window
`0x2800 + 4 × 0x42 = 0x2908`, retrigger and ignore zero.
[`main.c`](../openwrt-port/package/kernel/rtl8192fe/src/main.c) schedules the first work after 1 s and repeats
after 4 s while active.

For a new nonzero code `v`, insert it in the four-slot circular history.
Let `N` count nonzero slots and `T` be their sum **including v**.
`ther_cur = floor((T + 4v) / (N + 4))`. The signed difference from
`cal.ther` selects positive or negative RFE3 tables with index
`min(abs(ther_cur − cal.ther), 29)`. At or above reference, use positive
entries, otherwise negate negative-table entries. A/B and CCK/OFDM
have separate offsets. The tables span −7…+4 OFDM and −8…+8 CCK
index steps. [`fw.c`](../openwrt-port/package/kernel/rtl8192fe/src/fw.c#L465-L475) accepts reference
codes 7–50. These are calibration bounds. No slope to °C is specified.

[Debugfs `rtl8192fe/cal`](../openwrt-port/package/kernel/rtl8192fe/src/debugfs.c#L192-L224) shows `ther` when loaded
and `ther_cur` plus `ther_ofs_ofdm` and `ther_ofs_cck` when live. Zero
can be reset state, and a skipped update can leave a stale average.
There is one sampled path for both chains. The reported TX power setting
and gain corrections are configuration. [AP verification](PHASE6_RTL8192FR_BRINGUP.md)
reports die temperature, without a separate RF temperature reference.

### RTL8812FR on PCIe0

The [vendor header](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/wireless/realtek/rtl8192cd/phydm/halrf/rtl8812f/halrf_8812f.h#L29-L30) defines
`RF_T_METER_8812F = 0x42` and an average count of four.
[`configure_txpower_track_8812f`](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/wireless/realtek/rtl8192cd/phydm/halrf/rtl8812f/halrf_8812f.c#L1161-L1176)
uses those definitions. [`_dpk_thermal_read_8812f`](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/wireless/realtek/rtl8192cd/phydm/halrf/rtl8812f/halrf_dpk_8812f.c#L994-L1007)
toggles bit 19 through 1 → 0 → 1, waits 15 µs and extracts mask `0x0007e`.
The [AP tracking branch](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/wireless/realtek/rtl8192cd/phydm/halrf/halrf_powertracking_ap.c#L1276-L1287)
also triggers paths A and B via bit 19. Copying the 8192FR mask would
extract unrelated bits.

[`halrf_tssi_get_de_8812f`](https://github.com/jameywine/GPL-for-GP3000/blob/5090fbcb6ba743dd7b1314811ef557bad0460147/linux-5.10.x/drivers/net/wireless/realtek/rtl8192cd/phydm/halrf/rtl8812f/halrf_tssi_8812f.c#L1418-L1476)
polls bit 16 at BB `0x28a4` (A) or `0x45a4` (B), then reads the word.
If bit 8 is set it clears bit 8 and sets bit 7. The loop can time out and
still read the word. The same file builds TX tracking codewords and writes
thermal adjustment tables through `0x18f4/0x41f4`. TSSI is TX feedback,
with no verified conversion here to absolute radiated power or °C.

In the current [`rtl8812fe` sources](../openwrt-port/package/kernel/rtl8812fe/src/), `rf_read` supports generic
RF access through bases `0x3c00/0x4c00` plus four times the RF index,
[`struct rtl8812fe_cal`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_proto.h#L204-L214)
contains `ther` and debugfs reports RF `0x18`. No thermal sampling loop,
TSSI readout or thermal hwmon export was found. [H2C opcode `0x42`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_h2c.h)
means RSSI setting in a different address space. Treat both HALRF signals
as **source-confirmed, hardware-unverified**.

### Receiver signal

For PHYSTS of at least eight bytes the page is the low nibble of byte 0.

- [8192FE DMA](../openwrt-port/package/kernel/rtl8192fe/src/dma.c#L1402-L1442) uses byte 1 masked with `0x7f` on
  page 0 and the larger of masked bytes 1 and 2 on page 1. Missing or
  unsupported metadata sets `RX_FLAG_NO_SIGNAL_VAL`.
- [8812FE RX](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.c#L107-L162) rejects values above 127,
  considers only byte 1 on page 0 and takes the largest valid byte 1/2
  on pages 1–5. Both drivers subtract 110. On missing RSSI, the
  [8812FE mac80211 path](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c#L1087-L1091) supplies
  −60 dBm and writes zero to `last_rx_rssi`. Neither fallback is a sample.
  The [recorded zero](PHASE6_RTL8812FR_TESTING.md) cannot validate a
  receive level. Neither parser provides a measured noise floor for SNR.

## Other registers

A search of register names, fields and descriptions across the RTL9607C
catalog also found these possible sources of confusion. All offsets are
relative to `S`. None has a verified temperature, voltage or current scale.

| Register family | Evidence and interpretation |
|---|---|
| [HW_MISC_](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/HW_MISC_) | `DDRSWR_CTRL_0/1` at `0x18c/190` are controls. `DDRSWR_STS_0/1` provide `ANARDBUS_DDRSWR[15:0]` and `DBGO_DDRSWR[7:0]`. `DDS_CHIP_CTRL_0` at `0x1c0` selects test parameters. `DDS_CHIP_STS_0` reports a count and ready flags |
| [Chip information](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/CHP_INFORMATION) and [power saving](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/POWER_SAVING) | `MISCELLANEOUS_CONFIGURE0[0]` at `0x1c8` enables ADCCKI. `CFG_GETPWRCTRL` at `0x54` contains an address and bit selection. `PHY_POW_PLL` at `0x1f0a4`, `SW_PWRSAV_CTRL` at `0x2cc`, `SW_PWRSAV_CTRL_1` at `0x23124`, SerDes LDO, EEE and clock gating fields control operation |
| Power events | `ROUTER_UPS_CFG.SOFTSTART` reports cold/warm as 0/1. `DYNGASP_CTRL` at `0x29c` sets polarity, outputs and timing. `INTR_IMS[13]` indicates dying gasp. [GPON upstream](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/register/GPON_GTC_US_DG) bit 8 indicates dying gasp, bits 7–4 count messages (0–15), bits 3–0 set the count threshold |
| [PON_LX_MON](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/PON_MAC_SCHEDULING_CONFIG) | `SAMPLE/PERIOD/STSCTRL` at `0xf00000/04/08` select operations, period, latch and clear. `STS_0…21` at `0xf0000c + 4i` each have bits 15–0, range 0–65535. The fields group LT, PA and ST statistics for ACC/TDN/IDN. No optical scaling or timebase documented there |
| [BIST/BISR](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/BIST_BISR) | `SW_BIST_RSLT` at `0x310ec`, GPON MAC `0x700280` and US/DS/ES `0xf02034/0xf0a01c/0xf12100` have done, fail and DRF flags in bits 0–4. Switch repair status uses 5–9. SRAM power/reset controls and self-tests supply no environmental readings |
| [TEMP_REGISTER](https://github.com/jameywine/realtek-registers/tree/8da7fc70581e0d0be1adb1dde863e67c0b48692d/docs/RTL9607C/feature/TEMP_REGISTER) | Groups version, reserved and miscellaneous registers. Its name alone gives no temperature channel. Traffic meters count or police traffic |

## IC12

The MaxLinear SLLU4 (DUSLIC XS) remains **last priority**. The
[FXS plan](PHASE8_FXS_PLAN.md) and [DXS port assessment](PHASE8_HG323_DXS_PORT_PLAN.md)
describe a candidate VoIP SPI controller at `0x18009000–0x1800901c` and a
proposed DC/DC fault latch. Those addresses belong to the controller.
No HG323DAC SLIC mailbox address, Vbat scale, threshold or fault test is
verified. A future fault bit would report converter state and Vbat would
refer to the line supply. Neither provides router input voltage. Keep FXS
powered down and outside the collector.

## OpenWrt compatibility

| Facility | HG323DAC V4.1 applicability |
|---|---|
| [hwmon](https://docs.kernel.org/hwmon/sysfs-interface.html) | Enabled. Discover `/sys/class/hwmon/hwmon*/name` equal to `gn25l95`. Read the five inputs separately. The thermal driver's hwmon mirror duplicates the die |
| `thermal_zone` | Enabled. Match `/sys/class/thermal/thermal_zone*/type` to `cpu-thermal` and read `temp` in m°C. Enumeration can change |
| [coretemp](https://docs.kernel.org/hwmon/coretemp.html) | Intel x86 digital sensors. Inapplicable to this MIPS SoC |
| [k10temp](https://docs.kernel.org/hwmon/k10temp.html) | AMD processor sensors. Inapplicable here |
| `mt76` | MediaTek radio support. Neither onboard radio matches |
| `ath10k` / `ath11k` | Qualcomm radio support. No matching device |
| [ina2xx](https://docs.kernel.org/hwmon/ina2xx.html) | Needs a supported monitor and shunt. None identified in board evidence or DTS |
| [pwm-fan](https://docs.kernel.org/hwmon/pwm-fan.html) | Fanless board, no declared PWM fan or tachometer |
| `sfp` | Fixed BOSA serviced by `gn25l95`. Shared SFF-8472 units, no declared SFP cage or second owner for the two I²C addresses |

## Compact RAM ring

Sizing proposal only. For a fixed interval `t` seconds, a 24-hour circular
buffer needs `86400 / t` slots at the intervals below. Each data column is
bytes per sensor per day except the final column. A shared monotonic start
time and slot index allow implicit timestamps. Retain missing slots and use
a validity bit per sensor. Repeated reads do not increase device precision.

| Interval | Slots | 2 B value | 4 B value | 8 B timestamped sample | Six inputs, 13 B per slot |
|---:|---:|---:|---:|---:|---:|
| 1 s | 86,400 | 172,800 | 345,600 | 691,200 | 1,123,200 |
| 5 s | 17,280 | 34,560 | 69,120 | 138,240 | 224,640 |
| 10 s | 8,640 | 17,280 | 34,560 | 69,120 | 112,320 |
| 30 s | 2,880 | 5,760 | 11,520 | 23,040 | 37,440 |

For the last column pack six 16-bit values and one shared validity byte,
without padding. Store die whole degrees, optical temperature in signed
1/256 °C units, then unsigned mV, mA and two µW values. The original
temperature code is recoverable as `R(temp1_input × 256 / 1000)` because
hwmon rounding loses at most 0.5 m°C. Voltage, bias and power have already
lost their subunit detail in hwmon. Store arbitrary m°C or 19/22-bit raw
channels in 32 bits. The 8-byte option pairs a 32-bit value with a 32-bit
time offset. Add headers, alignment if applicable, and any separate validity
storage to the payload budget. At 10 s the packed six-input ring uses about
110 KiB plus metadata, entirely in RAM. Keep limits as configuration and
avoid logging identity-bearing debugfs output or calibration data.
