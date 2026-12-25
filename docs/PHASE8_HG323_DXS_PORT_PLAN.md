# Phase 8 Port Plan — `DG-GR6011` FXS Stack (`DUSLIC XS`) to `HG323DAC` (`RTL9607C`)

> **Priority & Status:** **DEFERRED — LAST PRIORITY.** Do **not** enable FXS Kconfig symbols, lift the package ban in [`scripts/apply-port.sh`](../scripts/apply-port.sh), or energize `IC12` DC/DC hardware until Phases 6–7 and the live 2nd-floor BSNL FTTH bring-up (`reg_ack`, `oamd` `OPERATIONAL`, dual-stack VLAN `202` PPPoE) are stable.
>
> **Safety & Legal Notice:** Zero proprietary firmware blobs, calibration payloads, coefficient bytes, device MACs, or credentials may be committed to git. If Phase 8 is authorized later, extract `IC12` firmware/BBD blobs locally from your own stock backup into `/lib/firmware/dxs/` (`mode 0600`) and load strictly via `request_firmware()`. Ringing energizes the RJ11 tip/ring pair to `~50–70 Vrms` AC (`25 Hz`, `REN <= 1`).

**Related:** [Phase 8 FXS Plan](PHASE8_FXS_PLAN.md) · [Hardware Notes](HARDWARE_NOTES.md) · [Phase 0 Findings](PHASE0_FINDINGS.md) · [Phase 2 Verification](PHASE2_VERIFIED.md) · [Phase 4 XPON Port](PHASE4_XPON_PORT.md) · [Task Tracker](../TASK.md) · [README](../README.md) · [HG323DAC v4.1 DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts)

This document records a read-only diff between the live-verified `DIGISOL DG-GR6011` (`RTL9603CVD`, Linux `6.18.68`, Phase 3 `v28`–`v42` / `r20` / Phase 6 `headless-rb-fxs`) FXS stack and the `Netlink HG323DAC HW V4.1` (`RTL9607C`) hardware/register map.

---

## 1. Exact File Reuse Matrix (`digisol-gr6011-openwrt` -> `hg323dac-openwrt`)

### 1.1 Already Present in `hg323dac-openwrt` (Host-Side Safety Pre-Work)

| File | Role | Status |
|---|---|---|
| [`tools/fxs_safety_check.h`](../tools/fxs_safety_check.h) / [`.c`](../tools/fxs_safety_check.c) | Freestanding pure-C11 (`__KERNEL__`-aware) 5-state FSM, electrical caps (`<= 10000 ms` hard / `<= 3000 ms` test ring, `5000 ms` cal), bus-wedge (`0xf1f1`/`0xffff`) & `<= 4 B` SPI payload guard | Host/sanitizer/freestanding verified; reuse in driver & tests |
| [`tools/test_fxs_safety_check.c`](../tools/test_fxs_safety_check.c) / [`tools/Makefile.fxs-test`](../tools/Makefile.fxs-test) | Exhaustive `5x12` matrix, `u32` wraparound torture, `200k` fuzz suite | Host verified |
| [`tools/dxs_tlv_check.h`](../tools/dxs_tlv_check.h) / [`.c`](../tools/dxs_tlv_check.c) | Freestanding pure-C11 (`__KERNEL__`-aware) BE TLV validator (`!bbdDXS!`, `0x55553333` end marker, overflow/truncation/trailing-garbage checks) & stateless SPI readback wedge classifier | Host/sanitizer/freestanding verified; reuse before BBD upload |
| [`tools/test_dxs_tlv_check.c`](../tools/test_dxs_tlv_check.c) / [`tools/Makefile.dxs-test`](../tools/Makefile.dxs-test) | Synthetic stream truncation/overflow/wedge tests & `250k` fuzz suite | Host verified |

### 1.2 Direct Reuse vs. Minimal Edit vs. Parameterize vs. Skip (`digisol-gr6011-openwrt`)

Total audited `DG-GR6011` kernel/UAPI FXS sources: `8,520` lines across 9 files (plus 3 wiring patches and userspace packages).

| Source Path (`digisol-gr6011-openwrt`) | Lines | Reuse Class | Exact Changes Required for `RTL9607C` (`HG323DAC`) |
|---|---:|---|---|
| `files-6.18/include/uapi/linux/rtkfxs.h` | 198 | **Copy verbatim** | Zero edits. Fixed-size ABI (`_Static_assert` checks), `8 kHz` / `10 ms` / `80` samples / `160 B` frames, `5000 ms` cal, `10000 ms` ring cap, `16..50 Hz`, India/BSNL `400 Hz` & `25 Hz` cadence defines. |
| `files-6.18/drivers/misc/fxs_fsm.h` | 93 | **Copy verbatim** | Zero edits. Already `__KERNEL__`-guarded. |
| `files-6.18/drivers/misc/fxs_fsm.c` | 385 | **Copy verbatim** | Zero edits. Already `__KERNEL__`-guarded (`<linux/stddef.h>` vs `<stddef.h>`); pure integer Q14 tone generator + table-driven FSM. |
| `files-6.18/drivers/misc/dxs_proto.h` | 398 | **Copy / minimal** | Already `__KERNEL__`-guarded. Verify `DXS_FW_PATCH_PATH` / `DXS_FW_BBD_PATH` match `SLLU4` stock filenames once extracted; extend `PCM_IF` only if `IC12` is wired for `ZSI`/`ISI` instead of standard PCM. |
| `files-6.18/drivers/misc/dxs_proto.c` | 1,031 | **Copy / minimal** | Already `__KERNEL__`-guarded (`<linux/string.h>` vs `<string.h>` in current reference source — supersedes the older note in [Phase 8 FXS Plan](PHASE8_FXS_PLAN.md)). Still `#include`d directly by `rtl9603d_dxs.c`; add explicit object build only if linking separately. |
| `package/utils/rtkfxs-selftest/` | — | **Copy verbatim** | Zero edits (`--status`, `--loopback`, `--rx-probe`, `--tone`, `--watch`, `--ring-test` hard-capped `<= 3000 ms`). |
| `package/utils/re-min/{patch-mbedtls.py,strip-openssl.py}` | — | **Copy verbatim** | Keeps `libre` on `libmbedtls21` (zero OpenSSL, honoring `scripts/apply-port.sh`). |
| `package/baresip-mod-rtkfxs/` (`Makefile`, `src/`, `files/`) | — | **Minimal edit** | Rename `gr6011-voip-setup` helper labels/paths for `HG323DAC` if desired; keep `S97` cal before `S98` `baresip`, `0600` account/config templates, `~1.9 MiB` RSS. |
| `files-6.18/drivers/misc/rtl9603d_rtkfxs.h` | 76 | **Minimal edit** | Hardware-agnostic ops contract & 6-level lock order (`ioctl_mutex -> dxs->lock -> pcm->lock -> fsm_lock -> dma_lock -> wait_queue_head_t.lock`). Only consider symbol rename if desired; otherwise keep as-is. |
| `files-6.18/drivers/misc/rtl9603d_rtkfxs.c` | 1,193 | **Minimal edit** | Check `RTKFXS_FW_PATCH_PATH` / `RTKFXS_FW_BBD_PATH` (`lines 45–46`) against `SLLU4` stock blobs; keep `0600` single-open `/dev/rtkfxs0`, `5000 ms` cal timeout, `10000 ms` ring burst hard cap, `25 ms` poll interval. |
| `patches-6.18/834-misc-add-rtl9603d-pcm.patch` | — | **Minimal edit** | No number collision (`hg323dac-openwrt` `patches-6.18/` currently holds only `832-net-pon-add-gn25l95.patch`). Update Kconfig help text (`GIC` vs `GISR`, `RTL9607C` note); keep `default n`. |
| `patches-6.18/835-misc-add-rtl9603d-dxs.patch` | — | **Minimal edit** | No number collision. Update Kconfig help text (`SLLU4` / `RTL9607C`); keep `default n`. |
| `patches-6.18/836-misc-add-rtl9603d-rtkfxs.patch` | — | **Minimal edit** | No number collision. Wires composite `rtkfxs.o := rtl9603d_rtkfxs.o fxs_fsm.o`; keep `default n` (`depends on REALTEK_RTL9603D_PCM && REALTEK_RTL9603D_DXS`). |
| `files-6.18/drivers/misc/rtl9603d_pcm.c` | 1,819 | **Parameterize (`of_device_id`)** | Hardcodes `RTL9603D_SW_SDS_CFG=0x200`, `IO_MODE_EN` mask `GENMASK(14,13) -> BIT(14)`, `IP_EN_RST=0x18000600` (`BIT(26)|0x1805`), forbidden GPIOs (`gpio0-2`, `gpio1-3`, `gpio1-5`), `CPU0` IRQ affinity, and `realtek,rtl9603d-pcm`. Must add `realtek,rtl9607c-pcm` `soc_cfg` (see Section 2). |
| `files-6.18/drivers/misc/rtl9603d_dxs.c` | 3,327 | **Parameterize (`of_device_id`)** | Hardcodes `IO_MODE_EN` read-only bit checks, `IP_EN_RST=0x18000600`, forbidden GPIOs (`gpio0-2`, `gpio1-3`, `gpio1-5`), `SPICKDIV`/`SPITCR`/`SPITCALR` init values, `PEF32001` assumptions, and `realtek,rtl9603d-dxs`. Must add `realtek,rtl9607c-dxs` `soc_cfg` + verify `SLLU4` ID/BBD & `ZSI`/`ISI` control path. |
| `patches-6.18/830-irqchip-add-rtl9603d-gisr.patch` | — | **Do NOT import** | `RTL9607C` uses MIPS CM + `GIC`, not custom `GISR`. |
| `patches-6.18/831-i2c-rtl9300-add-rtl9603d-compatible.patch` | — | **Do NOT import** | `HG323DAC` already drives `i2c_mst1` (`GN25L95`). |
| `patches-6.18/833-mips-rtl9603d-enable-l2-cache.patch` | — | **Do NOT import** | `RTL9607C` already brings up 256 KiB L2. |
| `package/utils/gr6011-tidy/` | — | **Do NOT import** | `hg323dac-openwrt` already ships `package/utils/hg323dac-tidy/`. |

### 1.3 Existing Build Gates (Keep Closed Until Phase 8)

- `scripts/apply-port.sh` explicitly bans `libopenssl firewall siproxd baresip baresip-mod-rtkfxs`.
- All `openwrt-port/config/hg323dac-*.config` profiles leave `CONFIG_PACKAGE_siproxd`, `CONFIG_PACKAGE_baresip`, `CONFIG_PACKAGE_baresip-mod-rtkfxs`, and `CONFIG_REALTEK_RTL9603D_RTKFXS` unset.
- When authorized, create a dedicated opt-in FXS profile rather than adding FXS to `minimal-onu` or `wired-router`.

---

## 2. `RTL9603CVD` vs. `RTL9607C` Register, Base, IRQ, Pinmux & Clock Deltas

Tags: **`[Confirmed]`** = verified in `hg323dac-openwrt` DTS/docs or `reglist-rtl9607c.csv` / `regfieldlist-rtl9607c.csv`; **`[Needs live check]`** = absent from switch-only CSVs or conflicting in stock clues; verify read-only before any write.

| Subsystem | `RTL9603CVD` (`DG-GR6011` Reference) | `RTL9607C` (`HG323DAC` HW V4.1) | Delta / Porting Action & Tag |
|---|---|---|---|
| **SoC / CPU / Memory** | `0x96032000`, 2 VPEs, `64 MiB` DDR2 SiP, `16 MiB` SPI-NOR | `RTL9607C rev C`, 4x interAptiv VPEs (`1150 MHz`), `256 KiB` L2, `128 MiB` DDR2, `128 MiB` SPI SLC NAND | `[Confirmed]` — Plenty of RAM headroom vs. GR6011 (`17.2 MiB` free with LuCI + FXS). |
| **Interrupt Controller** | Custom `GISR` (`0x18003000` / `0x18003040`, parent CP0 `IP2`) | MIPS CM + **`GIC`** (`0x1fbc0000`, span `0x20000`, `NR_IRQS: 256`) | `[Confirmed]` — Bind `pcm0` to `<&gic>`; **never** import `irq-rtl9603d-gisr`. |
| **PCM / VoIP IRQ** | `GISR 17` (`request_irq`, pinned to `CPU0`; `eth0` on `GISR 26` / `CPU1`) | Stock `3.18.24` reports **`61: aipc_irq`** (`GIC_SHARED 45` theoretical = `61 - 16`) | `[Needs live check]` — `pcie1` predicted `GIC_SHARED 50` from stock `66` yet probed live **`GIC 57`**. Verify real `pcm0` IRQ in `/proc/interrupts`; pin away from `eth0` (stock `52`), `eth1` (stock `54`), and `pcie1` (`GIC 57`). |
| **PCM Controller Base** | `0x18008000..0x180080e0` (4 banks x 4 ch, `PCMCR`..`PCMBUFOWCHK`, span `0x100`) | Absent from switch-only `reglist-rtl9607c.csv`; candidate same Otto/Luna base `0x18008000..0x180080e0` | `[Needs live check]` — Confirm clock gate before reading `0x18008000` to avoid a bus hang. |
| **VoIP HW SPI Base** | `0x18009000..0x1800901c` (separate from flash SPI), `SPICKDIV=0x07000000`, `SPITCR=0x00201823`, `SPITCALR=0x04040000`, HW `CS0` (`BIT(31)`), polling | Absent from switch-only `reglist-rtl9607c.csv`; candidate `0x18009000..0x1800901c` (separate from `&snand`) | `[Needs live check]` — Confirm base, `SPICKDIV` rate on `200 MHz` LXB, `CPOL`/`CPHA`, HW `CS` line, and whether `IC12` uses HW SPI vs. ZSI/ISI/GPIO SPI. |
| **`IP_EN_RST` / Clocks** | `0x18000600` (`BIT(26) | 0x00001805`, `100 ms` settle; boot snapshot `0xf000ffff`) | Absent from switch-only CSV. Stock `0x96070001` branch sets `BIT(26)` in `0x18000600`; Phase 5 confirmed `PONPBO` uses **`0x1800063c`** (`BIT(5) | BIT(25)`) | `[Needs live check]` — Read both `0x18000600` and `0x1800063c` under stock `3.18.24` and OpenWrt `6.18.68` before writing; do not blindly assume `0x00001805` matches. |
| **`SDS_CFG`** | Switch syscon offset **`0x00200`** (`0x1b000200`), read-only | Switch syscon offset **`0x00270`** (`0x1b000270`, CSV row `246`), read-only | `[Confirmed]` — Update offset to `0x270`; keep strictly read-only to preserve `CFG_SDS_MODE=0x0c` (EPON). |
| **`IO_GPIO_EN`** | Switch offset `0x0003c` (`0x1b00003c`) | Switch offset **`0x00038`** (`0x1b000038`, CSV row `20`) | `[Confirmed]` — Already driven by `pinctrl-single` (`1b000038.pinmux`). |
| **`IOPAD_CFG`** | Not touched in `rtl9603d_pcm.c` | Switch offset **`0x00030`** (`0x1b000030`, CSV row `16`): `DRI_SLIC_CK` (`[14]`), `DRI_SLIC_DT` (`[13]`), `SR_SLIC_CK` (`[5]`), `SR_SLIC_DT` (`[4]`) | `[Confirmed layout]` — Read-only snapshot before any signal-integrity tuning on `SLIC` clock/data pads. |
| **`IO_MODE_EN` (`0x1b023014`)** | `I2C_MST1` = **`BIT(12)`**; SLIC RMW = **`GENMASK(14,13) -> BIT(14)`** (`0x10d0 -> 0x50d0`) | CSV row `18` (22 fields): `[18]` `DYING_EN`, **`[17]` `SLIC_PCM_EN`**, **`[16]` `SLIC_ZSI_EN`**, **`[15]` `SLIC_ISI_EN`**, **`[14:13]` `I2C_EN`** (`GN25L95`!), `[12]` `I2C_SLV_EN`, `[7]` `MDX_S_EN`, `[6]` `SPI_EN` | `[Confirmed layout — mode needs live check]` — **CRITICAL:** Running `rtl9603d_pcm.c`'s `GENMASK(14,13)` RMW verbatim on `RTL9607C` **clobbers `I2C_EN` (`GN25L95` BOSA)**! Parameterize `slic_io_mode_mask` within `[17:15]` only. |
| **Audio Bus Mode** | Standard **PCM** (`rx_byteswap=1`, `PCM_IF=c701`, `PCM_CH=80`, `tx=0, rx=0`, `dxs_loop=0`) | Stock `3.18.24` logs `ZSI_ISI_PIN_MODE=0x40018c7`, `slic_id=3`, `slic_md=3`; stock `0x801beb1c` sets `BIT(16)` (`ZSI`) | `[Needs live check]` — Confirm `ZSI` vs. `ISI` vs. standard `PCM`; `rtl9603d_pcm.c` / `dxs_proto` implement standard PCM only today. |
| **Stock VoIP Init Fingerprint** | `/dev/voip/*` char major **`253`** (`mgr=1`, `pcmtx0=64`, `pcmrx0=65`, `log_ioctl=40`); `rcm_voip` conditionally ran `aipc_util -E 0x0` when `PON_MODE=0` | Stock rootfs audit: `etc/init.d/rc3` calls `/etc/scripts/rc_dev_voip` (char major **`243`**, same minors `1,16,40,64,65,66,73,74,76,77`); `etc/init.d/rc34` launches `/etc/rc_voip_module_boot_dsp&`; `etc/scripts/rcm_voip` runs `voip_def_init` + `voip_gwdt /etc/app.gwdt &` (no `aipc_util -E 0x0`) | `[Confirmed from stock rootfs]` — Informative only; OpenWrt uses `/dev/rtkfxs0`. Do not assume `aipc_util` exists or run any `SDS_CFG` override. |
| **Thermal / Enclosure** | PON + 1 FXS, no PCIe Wi-Fi | PON + `pcie1` (`RTL8192FR`) + optional `pcie0` (`RTL8812FR`) + `IC12` DC/DC in fanless enclosure | `[Needs live check]` — Monitor thermal delta during dual-band Wi-Fi + FXS `STANDBY`/`ACTIVE`. |

### 2.1 Minimal `of_device_id` Parameterization Struct

Replace hardcoded `RTL9603CVD` defines in `rtl9603d_pcm.c` and `rtl9603d_dxs.c` with per-compatible `struct rtk_voip_soc_cfg`:

- `sds_cfg_off`: `0x200` (`rtl9603d`) vs. `0x270` (`rtl9607c`), always read-only.
- `slic_io_mode_mask` / `slic_io_mode_val`: `GENMASK(14,13)` / `BIT(14)` (`rtl9603d`) vs. verified subset of `GENMASK(17,15)` (`rtl9607c`).
- `i2c_prot_mask` / `io_mode_prot_mask`: protect `BIT(12)` (`rtl9603d`) vs. `GENMASK(14,13)` (`I2C_EN`) + all non-SLIC fields (`rtl9607c`), keeping `_Static_assert((slic_io_mode_mask & io_mode_prot_mask) == 0)`.
- `ip_en_mask`: verified clock-gate mask for `0x18000600` (and `0x1800063c` if needed).
- `protected_gpios[]`: full board-specific table blocking every owned pin in Section 3.1.

---

## 3. `IC12` (`SLLU4` / `DUSLIC XS`) Reset / `INT#` GPIO & Electrical Safety Checklist

### 3.1 `HG323DAC` (`RTL9607C`) GPIO Ownership & Reset Candidates

Current `rtl9603d_pcm.c` and `rtl9603d_dxs.c` only forbid `gpio0-2`, `gpio1-3`, and `gpio1-5`. Update the guard table to enforce every owned `HG323DAC` pin from [`rtl9607_netlink_hg323dac-v41.dts`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts) and [Hardware Notes](HARDWARE_NOTES.md):

| GPIO | Global | Role on `HG323DAC` v4.1 | FXS Driver Policy |
|---|---:|---|---|
| `gpio0-2` | `2` | Optical `tx-disable` (active-high, `1` = laser OFF) | **FORBIDDEN** (owned by `&pon`) |
| `gpio0-4` | `4` | Optical `tx-power` (active-low, `1` = rail OFF) | **FORBIDDEN** (owned by `&pon`) |
| `gpio0-5` | `5` | Candidate `IC12` `RST#` (stock `0x801be940` `0x96070001` branch) | **Unverified** — confirm PCB continuity & polarity |
| `gpio0-10` | `10` | `green:status` (PON LED, active-low) | **FORBIDDEN** (`gpio-leds`) |
| `gpio0-21` | `21` | `red:indicator` (LOS LED, active-low) | **FORBIDDEN** (`gpio-leds`) |
| `gpio0-28` | `28` | Candidate `IC12` `RST#` (SDK `disableSlic.sh` / Phase 2 untouched note) | **Unverified** — confirm PCB continuity & polarity |
| `gpio1-2` | `34` | `wps` button (active-low) | **FORBIDDEN** (`gpio-keys`) |
| `gpio1-5` | `37` | `reset` button (active-low) | **FORBIDDEN** (`gpio-keys`) |
| `gpio1-6` | `38` | Alternate candidate `IC12` `RST#` (generic SDK) | **Unverified** — confirm PCB continuity & polarity |
| `gpio1-7` | `39` | `pcie1` reset (`RTL8192FR` 2.4 GHz, active-low) | **FORBIDDEN** (owned by `&pcie1`) |
| `gpio1-8` | `40` | `pcie0` reset (`RTL8812FR` 5 GHz, active-low) | **FORBIDDEN** (owned by `&pcie0`) |
| `gpio1-9`, `gpio1-10` | `41`, `42` | `uart0` console (`ttyS0`) | **FORBIDDEN** (console) |
| `gpio1-28` | `60` | `green:power` LED (active-low) | **FORBIDDEN** (`gpio-leds`) |
| `gpio1-30` | `62` | Optical `INTR_PIN` / untouched Phase 0/2 pin | **FORBIDDEN** until identified |

- **`INT#` line:** On `DG-GR6011`, `DUSLIC XS` runs in **pure polling mode** (`nIrqNum = -1`; no SLIC IRQ line exists, only `pcm0`). Confirm whether `IC12` `INT#` is NC/unrouted on `HG323DAC` or wired to a GPIO before adding any IRQ binding.
- **Reset sequence (only after `RST#` pin & polarity are confirmed):** `DG-GR6011` pulses `HIGH -> 200 ms -> LOW -> 200 ms -> HIGH` via `reset-gpios` (commented out in DTS until verified). Keep `reset-gpios` commented out during Stage 1 read-only probing.

### 3.2 Mandatory Electrical & FSM Safety Checklist

- [ ] **Default `POWER_DOWN`:** Both `pcm` and `dxs` perform zero MMIO, regmap, GPIO, DMA, IRQ, or firmware writes at `probe()`. Initial FSM/linefeed state is strictly `POWER_DOWN` (`LF_DISABLED`, zero DC/DC voltage).
- [ ] **`5 s` (`5000 ms`) calibration timeout:** Enforced in `fxs_fsm.c` (`RTKFXS_CAL_TIMEOUT_MS`), `dxs_proto.h` (`DXS_CAL_TIMEOUT_MS`), and `tools/fxs_safety_check.h` (`FXS_SAFE_CAL_TIMEOUT_MS`). Timeout or DC/DC fault latches `FAULT_LATCHED` + `LF_POWER_DOWN` with `-EPERM` interlocks; only explicit `COLD_RESET` clears it.
- [ ] **`<= 3 s` (`<= 3000 ms`) ring burst bench cap:** `rtkfxs-selftest --ring-test` enforces `<= 3000 ms` (`FXS_SAFE_TEST_RING_CAP_MS=3000`; `DG-GR6011` `v42` bench ran `2500 ms` at `25 Hz` single burst).
- [ ] **`10 s` (`10000 ms`) kernel hard ring cap:** `RTKFXS_MAX_RING_BURST_MS` / `DXS_MAX_RING_BURST_MS` / `FXS_SAFE_MAX_RING_BURST_MS` hard ceiling; reject ringing while off-hook and auto ring-trip immediately to `ACTIVE` on `OFF_HOOK`.
- [ ] **`<= 4 B` SPI mailbox write cap:** Every `DXS_REG_MBX_DATA` (`0x14`) transfer stays `<= 4` payload bytes (`FXS_SAFE_SPI_MAX_DATA_BYTES`).
- [ ] **Offline bench isolation:** Keep optical laser OFF (`gpio0-2` HIGH, `gpio0-4` HIGH, `oamd` stopped) and RJ11 empty during initial bring-up; keep hands clear of exposed tip/ring and DC/DC components whenever `STANDBY` or `RINGING` is active.
- [ ] **`pcm_off` wedge guard (`v37` lesson):** Never issue `pcm_off` during DXS SPI/mailbox testing (causes `0xf1f1` wedge). Run SPI readbacks through `tools/dxs_tlv_check` bus-wedge classification (`0xf1f1`, `0xffff`, `0x0000`, repeated fault runs).
- [ ] **Zero-OpenSSL invariant:** Keep `libopenssl` out; use `re-min` (`libmbedtls21`).

---

## 4. Minimal Step-by-Step Bring-Up Order (When Authorized)

Execute strictly in sequence; stop and roll back to `POWER_DOWN` on any unexpected readback, `I2C` phantom, or `0xf1f1`/`0xffff` wedge.

1. **Pre-flight (read-only stock dump & PCB trace):** Capture `0x18000600`, `0x1800063c`, `0x1b000030` (`IOPAD_CFG`), `0x1b000270` (`SDS_CFG`), `0x1b023014` (`IO_MODE_EN`), candidate `0x18008000..0xe0` / `0x18009000..0x1c` only once clocked, `FXSPORT_FLAG`, and PCB trace for `IC12` `RST#`, `INT#`, and `ZSI`/`ISI`/`PCM`/`SPI` lines. Zero writes to live hardware.
2. **PCM loopback:** Deploy parameterized `rtl9603d_pcm.ko` (`status = "disabled"` first, then read-only probe, then guarded `IO_MODE_EN` RMW within `[17:15]` verifying `I2C_EN` `[14:13]` and `SDS_CFG=0x0c` unchanged). Run `pcm_on` and test `1khz_nb_lin` (`100/100 Hz`), `alaw`, `ulaw`, and `wb` (`200/100 Hz`), confirming `0` underruns and `isr_after_stop=0`. Confirm `i2c-0` (`GN25L95` `0x50`) stays clean. **Keep `pcm_on` active for Steps 3–6.**
3. **SPI echo:** Deploy parameterized `rtl9603d_dxs.ko` (`POWER_DOWN` at probe). Verify `echo_test` (`wr=0x0006 -> skip1_rd=0x0006 pass=1`) and `r24=0x0012` (note `v34` software recovery `w20 0000` + `w06 0084` clears sticky `r24=0x0001 -> 0x0012` without power-cycling). Read `CAP0`/`CAP1` & `DEV_CAP` to identify `SLLU4` vs. `PEF32001`.
4. **FW DL:** Stage owner-extracted firmware/BBD files in `/lib/firmware/dxs/` (`mode 0600`, locally SHA-256 verified, never in git). Test `fw_dl` with `boot_mode == 2` auto-skip check first (`v39` lesson: on `DG-GR6011`, streaming PRAM hung `0x8600e60c` while ROM `mode=2` worked cleanly). Only test forced PRAM upload if `SLLU4` ROM requires it, confirming `POST_FW_ALIVE=OK` afterward.
5. **6-TLV BBD safe:** Pre-validate the local BBD container offline using `tools/dxs_tlv_check` (confirm `!bbdDXS!`, `0x55553333` end marker, bounds/overflow checks; note `v38` lesson where `0x1008` payload overlapped the end-marker byte sequence). Run `bbd_cal safe`, confirming all 6 TLVs upload in stock order (`1001, 1020, 1003, 1005, 1008, 1009`) with RMW readbacks on `1005`/`1008`/`1009`, `bus_wedged=0`, and line still `POWER_DOWN`.
6. **Standby (+ audio loopback):** With RJ11 empty and hands clear, run `bbd_cal standby`. Pass requires `cal_done=1`, `dcdc_ok=1`, `dcdc_fault=0`, `fault_latched=0`, `bus_wedged=0` within `5000 ms`, and SDD transition `0x06 -> 0x00 -> 0x02` (`v39`/`v40`: `190–198 ms`). Then switch `ACTIVE` + `dxs_loop=0` (`v40`–`v42`/Phase 6 lesson: `dxs_loop=1` yielded idle floor on ROM `mode=2`) and verify `1khz_nb_lin` (`>= 995/1000` energy share, tuning `rx_byteswap` if needed).
7. **`/dev/rtkfxs0`:** Load `rtkfxs.o` (`0600`, single-open, `pcm=1 dxs=1`). Run `rtkfxs_selftest --status`, `--loopback` (`>= 995/1000`), and `--rx-probe`, confirming `rx_overruns=0 tx_underruns=0 dma_errors=0`. Connect a test analog handset for `hook_events`, `400 Hz` `--tone dial`, and a single `25 Hz` `--ring-test` burst (`<= 2500–3000 ms`), verifying auto-stop back to `STANDBY`.
8. **`baresip`:** In a dedicated opt-in experimental image (never default `minimal-onu`/`wired-router`), enable `baresip` + `baresip-mod-rtkfxs` with `re-min` (`libmbedtls21`, zero OpenSSL), `S97` cal before `S98` `baresip`. Run a 2-way LAN-to-SIP call alongside live `pon0`, `eth0`, and Wi-Fi traffic, monitoring `pcm0` vs. `eth0`/`pcie` IRQ affinity, `0/0/0` DMA errors, `MemAvailable`, and enclosure temperature.

---

## 5. Explicit Unknowns to Verify Before Energizing `IC12` DC/DC

Every item below **must** be answered read-only on live `HG323DAC` hardware or from the owner's local stock dump before running Step 6 (`bbd_cal standby`):

| # | Unknown | Current Evidence / Conflict | Verification Method | Stop Condition |
|---:|---|---|---|---|
| 1 | **`PCM` & `VoIP SPI` MMIO bases & clock gates** | Absent from switch-only `reglist-rtl9607c.csv`; stock `0x96070001` sets `BIT(26)` in `0x18000600`, while `PONPBO` uses `0x1800063c` | Read `0x18000600` & `0x1800063c` on stock `3.18.24` and OpenWrt `6.18.68` before touching `0x18008000`/`0x18009000` | Bus hang or unexpected `0xffffffff` / `0x00000000` readback |
| 2 | **Audio & control bus mode (`ZSI` vs. `ISI` vs. `PCM`)** | Stock logs `ZSI_ISI_PIN_MODE=0x40018c7`, `BIT(16)` (`ZSI`), whereas `rtl9603d_pcm.c`/`dxs_proto` only implement standard `PCM` | Dump live stock `0x1b023014` (`IO_MODE_EN`), `0x1b000030` (`IOPAD_CFG`), and PCB-trace `IC12` clock/data/CS pins | `IC12` uses `ZSI`/`ISI` (must extend `pcm`/`dxs_proto` first, not force `PCM`) |
| 3 | **`SPICKDIV` clock, `CPOL`/`CPHA`, & HW `CS`** | Values (`0x07000000`, `0x00201823`, `0x04040000`, `CS0`) proven only on `RTL9603CVD` | Scope/logic-analyzer check on `IC12` SPI pins under `200 MHz` LXB (if HW SPI is wired) | Wrong `CS`, out-of-spec SCLK, or failed `echo_test` |
| 4 | **`IC12` `RST#` GPIO, polarity, & `INT#` routing** | Conflicting clues: `gpio0-5` (stock `0x801be940`) vs. `gpio0-28` (Phase 2 untouched) vs. `gpio1-6` (SDK); `INT#` unconfirmed | PCB continuity beep test + stock boot GPIO dump | Any ambiguity or overlap with `gpio0-2`/`0-4`/`0-10`/`0-21`/`1-2`/`1-5`/`1-7`/`1-8`/`1-9`/`1-10`/`1-28`/`1-30` |
| 5 | **`pcm0` / `aipc_irq` GIC number** | Stock `3.18.24` reports `61`; `61 - 16 = 45` is unverified (recall `pcie1` predicted `50`, probed `57`) | Verify live `/proc/interrupts` during Stage 1/2 bind | Collision with `eth0`, `eth1`, `pcie0`, or `pcie1` IRQ |
| 6 | **`SLLU4` silicon ID vs. `PEF32001`** | `DG-GR6011` uses `PEF32001` (`cap0=0x00000001`, `cap1=0x80810000`, `hw_rev=0x0001`); `HG323DAC` uses `SLLU4` (`slic_id=3`, `slic_md=3`) | Read-only `CAP0`/`CAP1` + `DEV_CAP` probe at `POWER_DOWN` | Mismatched silicon ID, `0xf1f1`/`0xffff`, or unknown register map |
| 7 | **DC/DC topology & BBD compatibility** | `DG-GR6011` uses `IBB12` (`IBB12_R600.BIN`); `HG323DAC` topology (`IBB12` vs. `CIBB12` vs. external) unconfirmed | Visual PCB trace around `IC12` inductor/FETs + read stock rootfs BBD metadata | **Hard stop** — never load a foreign BBD onto an unverified DC/DC topology |
| 8 | **Stock rootfs VoIP firmware, `/etc/rc_voip_module_boot_dsp`, & `FXSPORT_FLAG`** | Audit of extracted stock subset (`bin/`, `etc/`, `lib/modules/`) found `rc_dev_voip` (major `243`), `rcm_voip`, and the call to `/etc/rc_voip_module_boot_dsp&`, but **not** the firmware blobs or boot script | Owner inspects full local stock `mtd5`/`mtd7` rootfs backup (never commit blobs) | Missing BBD or mismatched TLV/firmware framing |
| 9 | **Thermal & power budget** | `IC12` active DC/DC adds heat beside PON + `pcie1` (`46 °C`) + optional `pcie0` in fanless case | Measure idle/ring/SIP soak temperatures with enclosure closed | Excessive thermal rise or `dcdc_fault` / optical `thermal_alarm` (`>= 85 °C`) |
