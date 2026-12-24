# Phase 6 Wi-Fi Research — Feasibility & Opt-In PCIe DTS

**Date:** 2026-12-25  
**Target Baseline:** OpenWrt `b4e9ce138397`, Linux `6.18.68`, `mac80211` `backports-7.2-r23`, `mips_24kc_musl` (big-endian, `CONFIG_DMA_NONCOHERENT=y`, `CONFIG_WEAK_ORDERING=y`), `128 MiB` DDR2, `109 MiB` UBI.  
**Default Policy:** Both PCIe Wi-Fi radios stay **disabled** in [`rtl9607_netlink_hg323dac-v41.dts`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts). Use the standalone opt-in overlay [`rtl9607_netlink_hg323dac-v41-wifi-test.dts`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41-wifi-test.dts) strictly for RAM-boot experiments.

## 1. Verified PCIe Hardware (`HG323DAC` v4.1)

Data cross-checked from [Phase 0](PHASE0_FINDINGS.md), [Phase 2](PHASE2_VERIFIED.md), `rtl960x.dtsi`, `rtl9607c-vb.dtsi`, and `pcie-realtek.c` (`realtek,rtl9607c-pcie`).

| Controller | MMIO Base | PHY Compatible (`rtl9607c-vb.dtsi`) | Reset GPIO | Root Port -> Endpoint | Radio Role | BAR 2 (MEM) / BAR 0 (IO) | Stock `3.18` IRQ | OpenWrt `GIC_SHARED` |
|---|---|---|---|---|---|---|---|---|
| `pcie0` | `0x18b20000` | `realtek,rtl9607c-revB-gen2x1-pcie-phy` | `gpio1 8` (GPIO 40, active-low, free) | `0000:00:00.0` (`10ec:8196`) -> `0000:00:01.0` (`10ec:f812`) | `RTL8812FR` (HAL `8812FE`, 5 GHz, 802.11ac) | `0x1a000000-0x1a00ffff` / `0x1000-0x10ff` | `65` (`wlan0`) | `49` (`49 + 16 = 65`) |
| `pcie1` | `0x18b00000` | `realtek,rtl9607c-revB-gen1x1-pcie-phy` | `gpio1 7` (GPIO 39, active-low, free) | `0001:00:00.0` (`10ec:8196`) -> `0001:00:01.0` (`10ec:818c`) | `RTL8192FR` (`IC11`, HAL `8192FE`, 2.4 GHz, 802.11n, `2.5 GT/s`) | `0x19000000-0x1900ffff` / `0x11000-0x110ff` | `66` (`gpio_wps_button_interrupt, wlan1`) | `50` (`50 + 16 = 66`) |

Notes:
- **Verified PCB silkscreen markings (board photos):** `IC11` = `REALTEK 8192FR` (`N6DP1H1 GN27`), 5 GHz radio = `RTL8812FR` (`MB1TWP1 GN21`), FXS SLIC `IC12` = MaxLinear `SLLU4` (`SP5LK.0 2328 K`, `DUSLIC XS` family). Stock `3.18.24` uses built-in `rtl8192cd 4.0.6 (2020-06-30), SVN 11952` (`hal_Associate_8812FE` / `hal_Associate_8192FE`).
- `pcie0` link speed (`2.5` vs `5.0 GT/s`) was not logged in [Phase 2](PHASE2_VERIFIED.md); verify on live RAM boot.
- Both `gpio1 7` and `gpio1 8` are unused by LEDs or buttons on `HG323DAC` v4.1, so each radio can be reset and tested independently.
- Both `pcie0` (`0x18e00000`, `0x10000` IO) and `pcie1` (`0x18c00000`, `0x10000` IO) assigned BAR 0 and BAR 2 cleanly during Phase 2 enumeration.

## 2. Driver Support Matrix (`10ec:f812` & `10ec:818c`)

Checked against the local OpenWrt `b4e9ce138397` tree (`package/kernel/mac80211/realtek.mk`, `package/firmware/linux-firmware/realtek.mk`), local Realtek reference clones, and the archived OpenWrt forum thread `#240741` (entries through `2026-11-30`). Live `api.github.com` queries were inaccessible during this research pass, so out-of-tree commits newer than `2026-11-30` were not re-checked online.

| Tree / Source | `10ec:f812` (`RTL8812FE`) | `10ec:818c` (`RTL8192F`) | Status & Notes |
|---|---|---|---|
| Mainline Linux `6.18` / OpenWrt `mac80211` `7.2-r23` (`rtw88`) | **No** | **No** | Covers `8723d/x`, `8821a/c`, `8822b/c`, `8812a` (USB), `8814a` (PCIe/USB). In forum `#240741` (#130, `2026-11-29`), `rtw88` maintainer Ping-Ke Shih indicated Realtek cannot assist with router-grade `RTL8812F` (`8812FR`) support. |
| Mainline Linux `6.18` / OpenWrt `rtw89` | **No** | **No** | Wi-Fi 6/7 chips only (`8851b`, `8852a/b/c`, `8922a`). Community `rtw89` forks target `RTL8832BR`/`RTL8192XBR`, not `8812FE`/`8192F`. |
| Mainline `rtlwifi` | **No** | **No** | Legacy `rtl8192{ce,se,de,du,cu}`, `rtl8723b{e,s}`, `rtl8821ae` only. |
| Mainline `rtl8xxxu` | **No** | **No** | USB-only (`DEPENDS+= @USB_SUPPORT`), cannot bind PCIe endpoints. |
| `lwfinger/rtw88` | **No** (unverified past local cutoff) | **No** | Generally mirrors mainline `rtw88` chip coverage for older kernels; does not normally ship router-SoC `8812FE`/`8192F` HALs. |
| `linux-firmware` (`realtek.mk`) | **No FW pkg** | **No FW pkg** | No `rtl8812fe` or `rtl8192f` blobs packaged in OpenWrt `b4e9ce138397`. |
| Realtek `rtl8192cd` / `rtl8192fe` GPL SDK (`backports-5.2.8-1` / Linux `3.18`–`5.10`) | Vendor SDK only | Vendor SDK only | Referenced in `realtek-user-sources` (`CONFIG_WLAN_HAL_8812FE`, `WLAN_8192FE`, `rtl8192fe`) and `GPL-for-GP3000/config/setwifilink` (`rtl8192cd`, `rtl8192cd-92FR`). **Kernel driver source is not present** in either local clone (`GPL-for-GP3000/linux-5.10.x/drivers/net/wireless/` is absent). Stock `HG323DAC` runs Linux `3.18.24` ([Phase 5.5](PHASE5_5_TX_DEBUG.md)). |
| `ProMix0/g6-feed` (`forum #240741` #45, #129) | **No** | **No** | Experimental OpenWrt port of Realtek `g6_wifi_driver` for Wi-Fi 6 chips (`RTL8832BR`/`RTL8192XBR`); 5 GHz scan only, 2.4 GHz channel bug. |
| `AliLostInTheDark/openwrt` / `alphaonex86/openwrt` (`#240741` #129) | **No** | **No** | Community `rtw89` ports reported for Wi-Fi 6 (`HG325AX30`-class) chips, not `8812FE`/`8192F`. |
| `cssbruno/uf-wifi-openwrt` (local ref) | **No** | **No** | Target uses MediaTek `MT7603` (`14c3:7603`) on rev A PHY; only its operational guard patterns (eFuse validation, regdb checks, opt-in AP bring-up) carry over. |

**Bottom-line feasibility:** Neither `10ec:f812` nor `10ec:818c` has a working mainline or OpenWrt `6.18` driver today. Other community `RTL9607C` devices also report `10ec:818c` (e.g., `forum #240741` #33, #98), so interest exists, but enabling wireless on Linux `6.18` requires either substantial clean-room driver work or a heavy, fragile forward-port of a legitimately obtained GPL `rtl8192cd`/`rtl8192fe` tree.

## 3. `irq=255`, `interrupt-map`, and `pcie-realtek.c` Analysis

1. **Where `pcie0`/`pcie1` are defined:** `rtl9607c-vb.dtsi` only overrides `compatible` on `&pcie0_phy` and `&pcie1_phy`. The host nodes, `ranges`, `reset-gpios`, and `interrupt-map` all live in `rtl960x.dtsi`.
2. **Exact `+16` GIC offset match:** Comparing `rtl960x.dtsi` to stock `3.18` IRQs in [Phase 0](PHASE0_FINDINGS.md):
   - `uart0`: `GIC_SHARED 23` -> stock `39` (`+16`)
   - `gmac0`: `GIC_SHARED 36` -> stock `52` (`+16`)
   - `gmac1`: `GIC_SHARED 38` -> stock `54` (`+16`)
   - `pcie0`: `GIC_SHARED 49` -> stock `65` (`wlan0`, `+16`)
   - `pcie1`: `GIC_SHARED 50` -> stock `66` (`wlan1`, `+16`)
3. **Why Phase 2 printed `irq=255`:** `PCI_INTERRUPT_LINE` (`0x3c`) reads `0xff` (`255`) on endpoints until Linux calls `pci_assign_irq()` / `of_irq_parse_and_map_pci()` during `pci_enable_device()` / driver probe. `CONFIG_PCI_MSI` is **not enabled** in `target/linux/realtek/rtl960x/config-6.18` and `rtl960x.dtsi` defines no `msi-controller`, so legacy INTx via `interrupt-map` is currently the only interrupt path.
4. **Root Port / bus-number quirk:** `pcie-realtek.c` maps `PCI_SLOT(devfn) == 0` to `hostcfg` and `PCI_SLOT(devfn) == 1` to `devcfg`, returning `NULL` for `bus->number != pcie->bus_number` (preventing the secondary-bus recursion seen in earlier community drivers). With `interrupt-map-mask = <0 0 0 7>`, `INTA..INTD` (`1..4`) map directly onto `GIC_SHARED 49`/`50`. Verify `of_irq_parse_pci` does not return `-EINVAL` (`-22`, seen on Root Port `00:00.0` in `forum #240741` #22) once a driver actually probes `00:01.0`, and verify no spurious IRQ coupling with `gpio1`/`wps` (stock shared IRQ `66`, whereas OpenWrt assigns `gpio1` to `GIC_SHARED 22`).

## 4. MIPS Big-Endian & Cache Coherence Checklist

`rtl960x/config-6.18` enables `CONFIG_CPU_BIG_ENDIAN=y`, `CONFIG_DMA_NONCOHERENT=y`, `CONFIG_DMA_NEED_SYNC=y`, `CONFIG_MIPS_L1_CACHE_SHIFT=5` (32-byte cache lines), and `CONFIG_WEAK_ORDERING=y`.

- **Descriptor & H2C/C2H endianness:** Realtek Wi-Fi DMA descriptors, firmware headers, and command frames are little-endian. Any driver must wrap descriptor fields in `cpu_to_le32()`/`le32_to_cpu()` and audit C bitfields (which reverse bit order on big-endian GCC).
- **MMIO vs. I/O port byte swapping:** Prefer `BAR 2` MMIO via `readl()`/`writel()` (`ioread32()`/`iowrite32()`), not `__raw_readl()`/`__raw_writel()`. Check `BAR 0` I/O accesses for accidental double-swapping (`SWAP_IO_SPACE` pitfalls were noted on RTL9607C USB2 in `forum #240741` #104/#123).
- **Non-coherent DMA (`CONFIG_DMA_NONCOHERENT=y`):** Every TX/RX buffer and ring needs `dma_alloc_coherent()`, `dma_map_single()`, and `dma_sync_single_for_{cpu,device}()` respecting 32-byte cache lines. Legacy `rtl8192cd` MIPS `kseg1` / `virt_to_bus()` shortcuts are unsafe on Linux `6.18`.
- **Weak ordering (`CONFIG_WEAK_ORDERING=y`):** Place `dma_wmb()` / `wmb()` before toggling descriptor `OWN` bits or ringing TX DMA doorbells.
- **Unaligned traps:** `MIPS interAptiv` traps on unaligned 16/32-bit loads/stores (slow kernel emulation). Use `get_unaligned_le*()` / `put_unaligned_le*()` on packed 802.11 and RX status structs.
- **Memory map / `HIGHMEM`:** `HG323DAC` has `128 MiB` DDR2 (`0x00000000-0x07ffffff`), keeping PBO `no-map` carve-outs (`0x6f00000`, `0x7f00000`) excluded from Linux DMA allocation, while `CONFIG_HIGHMEM=y` stays unused at `128 MiB`.
- **Userspace ABI:** Stock `rtl8192cd` relies on proprietary private ioctls (`0x89f2` `GET_MIB`, etc., in `realtek-user-sources`) and `rtk_fc` fast-forward hooks; OpenWrt requires standard `cfg80211`/`nl80211`.

## 5. Linux `6.18` / OpenWrt `backports-7.2` API Deltas

Any out-of-tree forward-port of Realtek's `3.18`/`4.4`/`5.2`/`5.10` Wi-Fi code hits major kernel API changes:
- **Timers:** `init_timer()`/`setup_timer()` -> `timer_setup()`, `del_timer*()` -> `timer_delete*()` (aliases removed in `6.15+`), `from_timer()` -> `timer_container_of()` (`6.16+`).
- **NAPI & netdev:** `netif_napi_add()` dropped the `weight` argument (`6.1+`; use `netif_napi_add_weight()` if custom); `dev_addr` constification (`eth_hw_addr_set()`); `proc_ops` replacing `file_operations` for `/proc` (`5.6+`); `strlcpy()` -> `strscpy()`.
- **`mac80211` / `cfg80211`:** `ieee80211_ops` link/MLO updates (`bss_conf` / `link_conf`, `stop(hw, suspend)`, `wake_tx_queue`), `cfg80211_chan_def` updates, and `MODULE_IMPORT_NS("...")` string-literal syntax (`6.13+`).
- **Compiler strictness:** OpenWrt `b4e9ce138397` toolchains enforce strict GCC `14`/`15` defaults (`-Werror=implicit-function-declaration`, `-Wmissing-prototypes`, `-Wformat=2`).
- **Userspace `hostapd`:** OpenWrt's `hostapd` (`2026-12-03`) pulls `ucode` + `ucode-mod-{fs,nl80211,rtnl,ubus,uloop}` + `libudebug` + `libnl-tiny`. Selecting `wpad-basic-mbedtls` reuses `libmbedtls` and preserves the **zero-OpenSSL** rule.

## 6. Thermal, Flash, and RAM Budget

Baseline from [Phase 5](PHASE5_VERIFIED.md) (`95abe8e`): `kernel` `3.52 MB` (inside `5 MiB` slot), `rootfs` `4.72 MB`, `/overlay` `83.9 MiB` free of `88.5 MiB`, `MemAvailable` `~68.8–70.3 MiB` (`117,876 kB` `MemTotal`), idle die temp `47.0 °C` (PCIe off) vs **`57.0 °C` (`+10.0 °C`)** with both PCIe PHYs on and no drivers (`critical` trip `105 °C` in `rtl960x.dtsi`).

Overhead entries below are approximate estimates for `mips_24kc_musl` (SquashFS XZ-compressed flash vs. resident RAM; ranges reflect config options such as disabling `PACKAGE_MAC80211_DEBUGFS` and `PACKAGE_MAC80211_MESH`, both default `y`):

| Component | Est. Flash Delta | Est. Runtime RAM Delta | Notes |
|---|---|---|---|
| `kmod-cfg80211` + `kmod-mac80211` + crypto/tools (`iw`, `wireless-regdb`, `wifi-scripts`) | `~0.6–1.0 MiB` | `~2–4 MiB` | Trim by disabling `MAC80211_DEBUGFS` & `MESH`. |
| `hostapd-common` + `wpad-basic-mbedtls` + `libnl-tiny` / `ucode-mod-nl80211` / `libudebug` | `~0.5–0.9 MiB` | `~2–5 MiB` | Incremental over LuCI's existing `ucode`/`ubus`/`libmbedtls`; zero OpenSSL. |
| Hypothetical `rtw88`-style driver + FW blobs (both radios) | `~0.3–0.6 MiB` | `~4–10 MiB` | Clean `mac80211` footprint; no `8812FE`/`8192F` implementation exists. |
| Monolithic `rtl8192cd`/`rtl8192fe` port (both radios) | `~0.8–2.0 MiB` | `~10–24 MiB` | Large static MIB tables and private SKB/DMA rings. |
| **Combined Dual-Radio Total (Est.)** | **`~1.5–4.0 MiB`** | **`~12–35 MiB`** | Fits comfortably in `83.9 MiB` free UBI; keep drivers as `.ko` modules so `kernel` stays below `5 MiB`. RAM drops to `~34–57 MiB` free alongside SQM/CAKE, DoH, `chrony`, LuCI, and `mosquitto`. |

**Thermal impact:** Idle `+10.0 °C` (`47 °C -> 57 °C`) occurred *without* RF TX active; active dual-band TX inside a fanless plastic enclosure could likely reach `~65–80+ °C` depending on ambient temperature and ASPM/power-save support.

## 7. Staged Bring-Up Options

| Option | Recommendation | Pros / Cons |
|---|---|---|
| **Wired-only default (`pcie0`/`pcie1` disabled)** | **Recommended for daily use** | Keeps die `~10 °C` cooler (`47 °C`), preserves `~69 MiB` free RAM, zero out-of-tree driver maintenance; pair with an external AP. |
| **Stage 0: Opt-in PCIe/IRQ test overlay** | Next step if pursuing Wi-Fi | RAM-boot `rtl9607_netlink_hg323dac-v41-wifi-test.dts`; record `pcie0` link speed, post-enable IRQ (`lspci -vv`, `/proc/interrupts`), and single-radio (`pcie1`-only vs `pcie0`-only) steady-state die temps over 15 min. |
| **Stage 1: Read-only calibration audit** | Before any RF driver work | Locate stock Wi-Fi MAC/TX-power/eFuse layout offline (strictly outside git) and capture stock `3.18.24` PCIe/IRQ/ASPM register values. |
| **Stage 2A: Single-radio `2.4 GHz` (`10ec:818c`) vs `5 GHz` (`10ec:f812`) driver** | High-effort R&D | Start with one radio (`10ec:818c` has broader community sightings across `RTL9607C` ONTs, or `10ec:f812` for 5 GHz throughput), validate LE descriptor swaps and non-coherent DMA via RX/eFuse reads before enabling TX. |
| **Stage 2B: GPL `rtl8192cd`/`rtl8192fe` forward-port** | Not recommended for mainline | Requires obtaining matching GPL-2.0 source first; high `6.18` API churn, BE bugs, and heavy RAM draw (`~10–24 MiB` per stack). |

## 8. Licensing & Attribution

This document is original technical analysis for `hg323dac-openwrt` (`GPL-2.0-only`, DTS `GPL-2.0-or-later OR MIT`; see [`NOTICE`](../NOTICE)). Referenced external/upstream projects retain their own licenses: OpenWrt `b4e9ce138397` / `mac80211` (`GPL-2.0-only`), `hostapd` (`BSD-3-Clause`), `cssbruno/uf-wifi-openwrt` (SPDX per file, `GPL-2.0-or-later OR MIT` DTS / `GPL-2.0-only` monitor), and `realtek-user-sources` (`GPL-2.0` / `LGPL` / `BSD`). No proprietary driver, firmware, or eFuse bytes are included in this repository.
