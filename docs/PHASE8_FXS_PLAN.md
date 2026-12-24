# Phase 8 Plan — FXS / VoIP (`IC12` MaxLinear `SLLU4` / `DUSLIC XS`) on `RTL9607C`

> **Priority & Status:** **DEFERRED — LAST PRIORITY.** Do **not** start Phase 8 implementation, enable FXS Kconfig symbols, or modify `scripts/apply-port.sh` until Phases 6–7 and the live 2nd-floor BSNL FTTH test (`reg_ack`, `oamd` `OPERATIONAL`, and dual-stack VLAN `202` PPPoE) are complete and stable.
>
> **Safety & Legal Notice:** Zero proprietary SLIC firmware blobs (e.g., `fw_dxs-*.bin`, `IBB12_*.BIN`) or raw calibration payloads may be committed to git. If brought up later, firmware must be extracted by the owner from their own stock backup into `/lib/firmware/dxs/` (`mode 0600`) and loaded strictly via `request_firmware()`. During ringing, an energized RJ11 tip/ring pair drives `~50–70 Vrms` AC (`25 Hz`, `REN <= 1`); keep FXS disabled by default and keep hands clear of exposed lines.

**Related:** [Hardware Notes](HARDWARE_NOTES.md) · [Phase 0 Findings](PHASE0_FINDINGS.md) · [Phase 2 Verification](PHASE2_VERIFIED.md) · [Phase 4 XPON Port](PHASE4_XPON_PORT.md) · [Phase 5 Verification](PHASE5_VERIFIED.md) · [Task Tracker](../TASK.md)

---

## 1. Reference Stack Audited (Read-Only from `digisol-gr6011-openwrt`)

The sibling `DIGISOL DG-GR6011` (`RTL9603CVD` / `RTL9601D-VD`, chip ID `0x96032000`, `64 MiB` DDR2, `16 MiB` SPI-NOR) port implements an experimental, clean-room, GPL-2.0-only FXS stack on Linux `6.18.68` (`mips_24kc_musl` BE):

| Layer / File (`digisol-gr6011-openwrt`) | Interface & Role | Status on `RTL9603CVD` (`DG-GR6011`) | Portability to `RTL9607C` (`HG323DAC`) |
|---|---|---|---|
| `drivers/misc/rtl9603d_pcm.c` (`834-misc-add-rtl9603d-pcm.patch`) | Platform driver (`"realtek,rtl9603d-pcm"`), `0x18008000..0x180080e0`, DMA-coherent ping-pong ch0 (`160 B` = `10 ms` @ `8 kHz` 16-bit linear, `PCMBSIZE=0x27`), debugfs `/sys/kernel/debug/rtl9603d-pcm/{regs,status,enable}`, exports `struct rtl9603d_pcm_ops` | Live-verified PCM DMA + `1 kHz` loopback (`0` errors, `100 Hz` cadence) | **Requires SoC parameterization** — `IO_MODE_EN` bits, `SDS_CFG` offset, IRQ controller (`GIC` vs `GISR`), `ip_en_rst` gating, and forbidden GPIO lists differ |
| `drivers/misc/rtl9603d_dxs.c` + `dxs_proto.{h,c}` (`835-misc-add-rtl9603d-dxs.patch`) | Platform driver (`"realtek,rtl9603d-dxs"`), dedicated VoIP HW SPI (`0x18009000..0x1800901c`), polling mode (`nIrqNum=-1`), `<= 4 B` payload per `DXS_REG_MBX_DATA` (`0x14`), runtime `request_firmware()` loader, debugfs `mbx_raw` / `bbd_cal` / `status`, exports `struct rtl9603d_dxs_ops` | `bbd_cal standby` PASS (`198 ms`, skipping `fw_dl`); `v42` loopback `997–998/1000` | **Needs `RTL9607C` bus & `SLLU4` verification** — confirm HW SPI base/clocks, `fw_dl` behavior, `ZSI`/`ISI` vs standard PCM mode, and `SLLU4` vs `PEF32001` ID/BBD |
| `drivers/misc/rtl9603d_rtkfxs.c` + `fxs_fsm.{h,c}` (`836-misc-add-rtl9603d-rtkfxs.patch`) + `uapi/linux/rtkfxs.h` | Composite `rtkfxs.o` misc char dev `/dev/rtkfxs0` (`0600`, single-open), 6-level lock hierarchy (`ioctl_mutex -> dxs->lock -> pcm->lock -> fsm_lock -> dma_lock -> wait_queue_head_t.lock`), 6 fixed-size ioctls, deterministic FSM (`5000 ms` cal timeout, `10000 ms` ring cap, `2500 ms` bench cap), India/BSNL tone & cadence descriptors (`400 Hz` dial/busy/ringback, `25 Hz` ring) | Registered & tested passively + `rtkfxs_selftest --loopback` PASS; **marked experimental** | **Highly reusable** — hardware-agnostic glue and UAPI ABI (`_Static_assert` across MIPS32r2 BE and x86_64 LP64); only `io_mode_en` / `sds_cfg` snapshot labels and firmware filenames need auditing |
| `package/baresip-mod-rtkfxs/` (`baresip-mod-rtkfxs`, `rtkfxs.so`) | `baresip` audio/control module (`8 kHz` S16LE mono, `10 ms` frames, `ptime=20 ms` / 2 frames), `START=98` `procd` init, `0600` config/accounts templates, `re-min` (`patch-mbedtls.py` / `strip-openssl.py`) keeping `libre` on `libmbedtls21` (zero OpenSSL) | Experimental (`baresip 4.9.0`, `~1.9 MiB` RSS; `S97gr6011-dxs-cal` runs before `S98`) | **Directly reusable** once `/dev/rtkfxs0` works — re-use `re-min` so `HG323DAC` keeps zero OpenSSL |

*Note on `dxs_proto.c`:* Patch `836` in `digisol-gr6011-openwrt` leaves `dxs_proto.c` with `<string.h>` for standalone host unit testing (`rtl9603d_dxs.c` currently `#include "dxs_proto.c"` directly). Add `#ifdef __KERNEL__` guards before ever linking `dxs_proto.o` separately in-kernel.

---

## 2. `RTL9603CVD` vs. `RTL9607C` Hardware & Interface Comparison

Verification status tags:
- **`[Confirmed]`** — directly verified from `HG323DAC` logs/DTS, `reglist-rtl9607c.csv` / `regfieldlist-rtl9607c.csv`, or `digisol-gr6011-openwrt` stock disassembly/live logs.
- **`[Needs live RTL9607C check]`** — cannot be safely assumed from `RTL9603CVD` or switch-only CSVs; verify read-only on `HG323DAC` before writing any register or toggling any GPIO.

| Subsystem | `RTL9603CVD` (`DG-GR6011`, Proven Reference) | `RTL9607C` (`HG323DAC` HW V4.1) | Status & Porting Risk |
|---|---|---|---|
| **SoC / CPU / Interrupt Controller** | Chip ID `0x96032000`, 2 VPEs, **no CM/GIC**; uses custom `irq-rtl9603d-gisr.c` (`0x18003000` VPE0 / `0x18003040` VPE1, parent CP0 `IP2`) | `RTL9607C rev C` (`0x96071801` in `TASK.md`; `0x96070001` subtype `0x11` in Phase 0/README), 4× MIPS interAptiv VPEs, **MIPS CM + GIC** (`0x1fbc0000`, size `0x20000`) | `[Confirmed]` — **Do not** import `irq-rtl9603d-gisr.c`; bind `pcm0` to `<&gic>` |
| **PCM / VoIP IRQ Line** | `GISR 17` (stock `rtkgic 9`, pinned to `CPU0`; leaves `CPU1` for `eth0` `GISR 26`) | Stock `3.18.24` `/proc/interrupts` shows **`61: aipc_irq`** (VoIP/DSP). Theoretical `+16` GIC offset suggests `GIC_SHARED 45` (`61 - 16`) | `[Needs live RTL9607C check]` — `pcie1` predicted `GIC_SHARED 50` from stock `66`, yet live `RTL8192FR` reported **`GIC 57`**; verify real `pcm0` / `aipc_irq` mapping and pin away from `eth0` (`IRQ 24`, `CPU1`) |
| **PCM Controller Base** | `0x18008000..0x180080e0` (57 × 32-bit regs, 4 banks × 4 ch: `PCMCR`..`PCMBUFOWCHK`) | Absent from switch-only `reglist-rtl9607c.csv`; candidate same Otto/Luna SoC base `0x18008000..0x180080e0` | `[Needs live RTL9607C check]` — confirm clock gate first so reading `0x18008000` does not cause a bus hang |
| **Dedicated VoIP HW SPI Base** | `0x18009000..0x1800901c` (`SPICNR`, `SPISTR`, `SPICKDIV=0x07000000`, `SPITDR`/`SPIRDR`, `SPITCR=0x00201823`, `SPICDTCR0/1`, `SPITCALR=0x04040000`; separate from flash SPI `0x18001200`), HW `CS0`, polling (`nIrqNum=-1`) | Absent from switch-only `reglist-rtl9607c.csv`; candidate `0x18009000..0x1800901c` (separate from SPI-NAND `snand`) | `[Needs live RTL9607C check]` — confirm base address, `SPICKDIV` rate on `200 MHz` `LXB`, `CS` pin/index, `CPOL`/`CPHA`, and whether `IC12` actually uses HW SPI vs ZSI/ISI or GPIO SPI |
| **SoC IP Enable / Clock Gate** | `0x18000600` (`ip_en_rst`): stock enables `BIT(26)` (`0x04000000`) + `0x00001805`, ~`100 ms` settle; both `rtl9603d_pcm.c` & `rtl9603d_dxs.c` gate MMIO on it | Stock disassembly of `0x801beb8c` sets `BIT(26)` in `0x18000600` for chip ID `0x96070001`; `HG323DAC` Phase 5 also confirmed `PONPBO` uses `0x1800063c` (`BIT(5)\|BIT(25)`) | `[Needs live RTL9607C check]` — read `0x18000600` and `0x1800063c` under OpenWrt and stock `3.18.24` before writing; never assume `0x1805` bits match identically |
| **`SDS_CFG` (`SERDES_PON_CTRL`)** | `0x1b000200` (read-only in `rtl9603d_pcm.c`; stock `aipc_module_voip_clock(0)` wrote `0x04` = `Fiber 1G`, breaking EPON `0x0c`) | **`0x1b000270`** (`reglist-rtl9607c.csv`, [Phase 4](PHASE4_XPON_PORT.md), stock `0x801bea30`) | `[Confirmed]` — **CRITICAL:** update driver offset to `0x270` and keep strictly **read-only** so `CFG_SDS_MODE=0x0c` (EPON) is never overwritten |
| **`IO_GPIO_EN` (pinctrl)** | `0x1b00003c` (required `realtek,rtl9603d-pinctrl`) | **`0x1b000038`** (`reglist-rtl9607c.csv`, upstream `CONFIG_PINCTRL_RTL9607C=y`) | `[Confirmed]` — already handled by OpenWrt `pinctrl-single 1b000038.pinmux` |
| **`IO_MODE_EN` (`0x1b023014`) Bit Layout** | 17-field `rtk_reg_t`: `i2c_mst1` = **`BIT(12)`**; VoIP PCM RMW = `GENMASK(14,13) -> BIT(14)` (`0x4000`), leaving `[17:15]` untouched | 22-field `regfieldlist-rtl9607c.csv`: `[18]` `DYING_EN`, **`[17]` `SLIC_PCM_EN`**, **`[16]` `SLIC_ZSI_EN`**, **`[15]` `SLIC_ISI_EN`**, **`[14:13]` `I2C_EN`** (`GN25L95`!), `[12]` `I2C_SLV_EN`, `[7]` `MDX_S_EN`, `[6]` `SPI_EN` | `[Confirmed layout — mode needs live check]` — **CRITICAL DANGER:** running `rtl9603d_pcm.c`'s `GENMASK(14,13) -> BIT(14)` RMW verbatim on `RTL9607C` would **clobber `I2C_EN` (`GN25L95` BOSA)**! Stock `0x801beb1c` sets `BIT(16)` (`ZSI`) on `0x96070001`; confirm `HG323DAC` live `0x1b023014` (`ZSI_ISI_PIN_MODE=0x40018c7`) |
| **Audio Bus Mode** | Standard **PCM** only (`"ZSI/ISI mode are not supported"` in stock `4.4`) | Stock `HG323DAC` `3.18.24` logs **`ZSI_ISI_PIN_MODE=0x40018c7`**, `slic_id=3`, `slic_md=3`; stock `0x801beb1c` sets `IO_MODE_SLIC_ZSI` (`BIT(16)`) | `[Needs live RTL9607C check]` — confirm whether `IC12` is wired for **ZSI**, **ISI**, or standard **PCM** (note `rtl9603d_pcm.c` / `dxs_proto` only implement standard PCM today) |
| **SLIC Reset GPIO & Polarity** | `gpio0-5` (global `5`, active-low, `HIGH -> 200 ms -> LOW -> 200 ms -> HIGH` × 2); `gpio1-3` (`35`) is `green:power` (forbidden) | Conflicting clues: stock `0x801be940` (`0x96070001` branch) uses **`gpio0-5`**, generic SDK `disableSlic.sh` uses **`gpio0-28`** / `gpio1-6` (`38`), and [Phase 2](PHASE2_VERIFIED.md) lists `gpio0-28` untouched as SLIC reset candidate. `gpio0-2` (`tx-disable`) & `gpio0-4` (`tx-power`) are owned by `&pon` | `[Needs live RTL9607C check]` — verify PCB continuity from `IC12` `RST#`, active polarity, and pull-up state before requesting or driving any GPIO |
| **SLIC Silicon & Firmware** | `IC3` (`SLD3` / `RNTSA-09`, **`PEF32001`**, `IBB12`), `drv_dxs_linux v1.3.1.0`, `fw_dxs-2.1.3.bin` (`20,168 B`) + `IBB12_R600.BIN` (`514 B`), char minors `40/1`, `60/24`, `1/1` | **`IC12` MaxLinear `SLLU4`** (`SP5LK.0 2328 K`, `DUSLIC XS` family), stock `DUSLIC XS v1.3.1.0`, `slic_id=3`, `slic_md=3`, char minors `40/1 CL`, `60/24 DD`, `1/1 mgr-ioc` | `[Needs live RTL9607C check]` — confirm `SLLU4` `CAP0`/`CAP1` + `DEV_CAP` vs `PEF32001` (`HW=0x0c`), DC/DC topology (`IBB12` vs `CIBB12`), stock rootfs firmware filenames/sizes, and `FXSPORT_FLAG` |
| **Forbidden / Occupied GPIOs** | `gpio0-2` (`tx-disable`), `gpio1-3` (`green:power`), `gpio1-5` (`btn:reset`) | `gpio0-2` (`tx-disable`, active-high), `gpio0-4` (`tx-power`, active-low), `gpio0-10` (`green:status`), `gpio0-21` (`red:indicator`), `gpio1-2` (`wps`), `gpio1-5` (`reset`), `gpio1-7` (`pcie1` RST), `gpio1-8` (`pcie0` RST), `gpio1-9/10` (`uart0`), `gpio1-28` (`green:power`); `gpio1-30` untouched pending ID | `[Confirmed]` — update driver guardrails (`RTL9603D_GPIO_*`) to protect all `HG323DAC`-owned pins |
| **Kconfig / Build Gates** | `CONFIG_REALTEK_RTL9603D_{PCM,DXS,RTKFXS}` (`tristate`, `default n`), `rtkfxs-selftest`, `baresip`, `baresip-mod-{g711,stdio,rtkfxs}` | All four `hg323dac-*.config` files comment out `siproxd`, `baresip`, `baresip-mod-rtkfxs`, `CONFIG_REALTEK_RTL9603D_RTKFXS`; `scripts/apply-port.sh` explicitly **bans** `libopenssl firewall siproxd baresip baresip-mod-rtkfxs` | `[Confirmed]` — keep all FXS symbols `default n` and off in all default/release configs until Phase 8 is authorized |

---

## 3. Confirmed vs. Open Verification Checklist (Before Any Code Port)

### Confirmed Facts (Ready for Design)
- `HG323DAC` uses MIPS CM + GIC (`0x1fbc0000`), `IO_GPIO_EN=0x1b000038`, `SDS_CFG=0x1b000270`, and `IO_MODE_EN=0x1b023014` with `I2C_EN` at `[14:13]` and `SLIC_{ISI,ZSI,PCM}_EN` at `[15..17]`.
- `gpio0-2` (`tx-disable`) and `gpio0-4` (`tx-power`) are strictly owned by `&pon` and must never be requested by any FXS driver.
- `rtl9603d_rtkfxs.c` (`/dev/rtkfxs0`), `fxs_fsm.{h,c}`, `uapi/linux/rtkfxs.h`, and `baresip-mod-rtkfxs` form a clean, hardware-agnostic userspace/control ABI that fits comfortably inside `128 MiB` DDR2 (`~1.9 MiB` RSS for `baresip`) and preserves **zero OpenSSL** (via `libmbedtls21`).
- `HG323DAC` has **zero** FXS/VoIP packages enabled today and no USB connector (so USB FXS dongles are not an option on v4.1).

### Needs Live `RTL9607C` Verification (Gate Items)
1. **PCM & HW SPI base addresses and clock gating:** Read `0x18000600` and `0x1800063c` first under stock `3.18.24` and OpenWrt `6.18.68`; confirm `0x18008000..0x180080e0` and `0x18009000..0x1800901c` respond without bus hangs when clocked.
2. **Audio & control bus mode (`ZSI` vs `ISI` vs `PCM`):** Inspect live stock `3.18.24` `0x1b023014` (`IO_MODE_EN`) and `ZSI_ISI_PIN_MODE=0x40018c7`, and trace `IC12` (`SLLU4`) pins back to `RTL9607C`. If `IC12` uses **ZSI/ISI**, `rtl9603d_pcm.c` and `dxs_proto` (`PCM_IF`) must be extended or adapted for ZSI/ISI signaling rather than forced into standard PCM.
3. **Reset GPIO & polarity:** Confirm via PCB continuity and stock boot logs whether `IC12` `RST#` connects to `gpio0-5`, `gpio0-28`, `gpio1-6` (`38`), or another free pin, and confirm active-low vs active-high polarity and idle pull-up state.
4. **IRQ mapping:** Confirm `pcm0` / `aipc_irq` (`61` in stock `3.18.24`) under Linux `6.18.68` GIC (do not assume `61 - 16 = 45` without verifying `/proc/interrupts`).
5. **`SLLU4` silicon ID & firmware inventory:** Read-only inspect `IC12` `CAP0`/`CAP1` and `DEV_CAP` to verify whether `SLLU4` matches `PEF32001` (`HW=0x0c`), confirm the DC/DC converter topology (`IBB12` vs `CIBB12` vs external), and check exact firmware/BBD filenames and SHA-256 hashes inside the owner's local stock `mtd5`/`mtd7` backup (never committed).
6. **Thermal & RAM co-existence:** Account for `IC12` active DC/DC heat alongside optical PON and optional Wi-Fi (`pcie1` `RTL8192FR` / `pcie0` `RTL8812FR`) inside the fanless enclosure.

---

## 4. Proposed Staged Port Plan (Deferred — Execute Only After Live PPPoE)

Do **not** blindly copy `rtl9603d_pcm.c` / `rtl9603d_dxs.c` with hardcoded `RTL9603CVD` offsets. Introduce an `of_device_id` match table carrying per-SoC data (`struct rtk_voip_soc_cfg`: `sds_cfg_off`, `slic_io_mode_mask`, `slic_io_mode_val`, `ip_en_mask`, `protected_gpios`) for `"realtek,rtl9607c-pcm"` and `"realtek,rtl9607c-dxs"`, while keeping the shared `/dev/rtkfxs0` ABI and `baresip-mod-rtkfxs`.

| Stage | Scope | Pass Criteria & Guardrails |
|---|---|---|
| **Stage 0 — Stock Audit & PCB Trace** | Read-only stock `3.18.24` dump of `0x18000600`, `0x1800063c`, `0x1b023014`, `0x1b000270`, `0x18008000..0xe0`, `0x18009000..0x1c`, `FXSPORT_FLAG`, and PCB trace of `IC12` `RST#`, `ZSI`/`PCM`/`SPI` pins | All 5 open items above answered; zero writes to live hardware |
| **Stage 1 — Read-Only Probe Modules (`=m`)** | Parameterized `rtl9603d_pcm.ko` / `rtl9603d_dxs.ko` (`default n`, zero MMIO/regmap/GPIO writes at probe) with `<&gic>` IRQ node kept `status = "disabled"` by default | Clean debugfs register snapshot, zero bus hang, `i2c-0` (`GN25L95` `0x50`) and `pon0` (`CFG_SDS_MODE=0x0c`) untouched |
| **Stage 2 — Bus Enable & `SLLU4` `identify`** | Apply verified `RTL9607C` `IO_MODE_EN` RMW (`[17:15]`, **never touching `[14:13]` `I2C_EN`**), verify `SLLU4` `CAP0`/`CAP1` + SPI echo (polling, zero DC/DC voltage) | `SLLU4` silicon ID/rev logged; `i2cdetect` shows `GN25L95` clean with zero phantoms; `pon0` / PPPoE unaffected |
| **Stage 3 — Offline FW/BBD Staging & `STANDBY` Cal** | User-extracted `/lib/firmware/dxs/` blobs (`mode 0600`, SHA-256 checked, never in git) loaded via `request_firmware()`; test `fw_dl` skip vs load (matching `routerv1` `v39` lesson) | `cal_done=1`, `dcdc_ok=1`, `fault_latched=0`, `bus_wedged=0` inside `5000 ms` timeout |
| **Stage 4 — `1 kHz` Loopback & `/dev/rtkfxs0`** | Bind `rtkfxs.o` (`CONFIG_REALTEK_RTL9603D_RTKFXS=m`), verify `100 Hz` DMA cadence on non-`eth0` VPE, run `rtkfxs_selftest --loopback` (sweep `rx_byteswap`, `xof`/`rof`, timeslots) | `>= 995/1000` energy share at `1 kHz`, `0` overruns/underruns/DMA errors; keep `pcm_on` active to avoid `0xf1f1` wedge |
| **Stage 5 — Handset & `baresip` SIP (Opt-In Edition)** | Enable opt-in `baresip-mod-rtkfxs` (`libmbedtls21`, zero OpenSSL) in a dedicated experimental config; test hook/DTMF/`400 Hz` tones/`25 Hz` ring-trip (`<= 2500 ms` bench cap) + 2-way SIP soak | Clean voice path with zero regression in `eth0` throughput, `pon0` uptime, or enclosure thermals; keep default `wired-router` and `minimal-onu` editions FXS-free |

### Kernel Config Gates (To Stay `n` Until Stage 1+)
```kconfig
# CONFIG_REALTEK_RTL9603D_PCM is not set
# CONFIG_REALTEK_RTL9603D_DXS is not set
# CONFIG_REALTEK_RTL9603D_RTKFXS is not set
# CONFIG_PACKAGE_rtkfxs-selftest is not set
# CONFIG_PACKAGE_baresip is not set
# CONFIG_PACKAGE_baresip-mod-g711 is not set
# CONFIG_PACKAGE_baresip-mod-stdio is not set
# CONFIG_PACKAGE_baresip-mod-rtkfxs is not set
# CONFIG_PACKAGE_siproxd is not set
```
Note: `scripts/apply-port.sh` currently enforces a build-time ban on `siproxd`, `baresip`, and `baresip-mod-rtkfxs` — lift that ban strictly inside a dedicated opt-in FXS profile (never inside `wired-router` or `minimal-onu`) when Phase 8 is scheduled.
