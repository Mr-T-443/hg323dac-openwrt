# Netlink / V-SOL HG323DAC (HW V4.1) — OpenWrt Port

Experimental OpenWrt (`realtek/rtl960x`, Linux 6.18, `mips_24kc_musl` BE) port workspace for the **Netlink / V-SOL HG323DAC HW V4.1** (`HG-R48080L4G`, `RTL9607C rev C`, 128 MiB RAM, 128 MiB SPI SLC NAND).

> **Status:** **Phase 0 complete** (read-only live discovery, flash geometry, dual-slot U-Boot env analysis, and verified read-only MTD backups stored strictly outside git). Next step: **Phase 1 — RAM-only `initramfs` boot**.

## Hardware Snapshot

| Subsystem | Value (Verified on Live HW V4.1) |
|---|---|
| SoC / CPU | Realtek **RTL9607C rev C** (`0x96070001`, subtype `0x11`), 4× MIPS interAptiv VPEs @ 1150 MHz |
| RAM | 128 MiB physical (`mem_size=0x08000000`); stock 3.18 sees `57,512 kB` usable due to Luna kernel BSS + PBO carve-outs |
| Flash | 128 MiB SPI SLC NAND (**FM25S01A**, ID `0xa1:0xe4`, 2048+64 B page, 128 KiB erase block, 6-bit/512B BCH ECC in OOB) |
| Dual-Slot Boot | U-Boot (`Phoebus#`) A/B slots (`k0`/`r0` = slot 0, `k1`/`r1` = slot 1 active/committed) |
| Ethernet / Switch | 2× external GbE jacks (`port0 -> eth0.2`, `port1 -> eth0.3`), `pon0` WAN port 5 (`0xb8012000`, IRQ 52), CPU port 9/10 |
| Optical / BOSA | **Semtech GN25L95** (`I2C_PORT=0`, `INTR_PIN=62`, `TXDIS_PIN=2`, `TXPWR_PIN=4`) — EPON-focused; GPON untested |
| FXS / SLIC | **DUSLIC XS** (`slic_id=3`, `slic_md=3`, `ZSI_ISI_PIN_MODE=0x40018c7`) |
| Wi-Fi (PCIe) | `wlan0` RTL8812FE (`10ec:f812`, 5 GHz, PCIe0 RST GPIO 40) · `wlan1` RTL8192F (`10ec:818c`, 2.4 GHz, PCIe1 RST GPIO 39) — unverified on mainline `mac80211` |
| Serial Console | `ttyS0` at `0x18002000` (IRQ 39), `115200 8N1` |

## Safety & Privacy Rules

- **Never commit** vendor firmware archives, raw MTD dumps, calibration files (`rtkbosa_k.bin`), credentials, Wi-Fi PSKs, MAC addresses, serial numbers, or `lastgood.xml`. All private backups live outside this repository (`0700`/`0600`).
- **Protect blocks 0–5 (`boot`):** Realtek Luna SPI-NAND stores the preloader/bootloader in raw `2048+64` (`0x840`) format with a different ECC layout than blocks `>= 6`. Never erase or write `mtd0`, `mtd1`, `mtd2`, or `mtd3` (`config`).
- **Keep laser TX opt-in:** Optical TX remains disabled (`laser=0`) unless connected to a live fiber line or attenuator.
- **Keep stock rollback intact:** Boot OpenWrt `initramfs` in RAM first (`tftpboot` to `0x81c80000` / avoid clobbering `0x80000000`) with zero `saveenv`/`setenv`/`nand write`.

## Layout

- `docs/PHASE0_FINDINGS.md` — Verified Phase 0 hardware, flash, ECC, U-Boot env, port-mapping, and backup summary.
- `docs/UBOOT_FINDINGS.md` — Captured `Phoebus#` U-Boot 2020.01 / Bismarck Preloader 3.7 specs, OOB/ECC layout, and boot command reference.
- `openwrt-port/config/` — Future OpenWrt `.config` and kernel fragments.
- `openwrt-port/target/linux/realtek/` — Target DTS, patches, files, and base-files (reusing shared `rtl960x` assets where appropriate).
- `scripts/` — Build and verification helpers.
- `tools/` — Host-side lab/analysis helpers (sanitized, no secrets).

## Porting Roadmap

1. **Phase 0 (Done)** — Read-only discovery, flash/ECC/U-Boot env inspection, and verified off-repo backups.
2. **Phase 1 (Next)** — Safe RAM-only `initramfs` boot (`rtl9607_netlink_hg323dac-v41.dts`, read-only NAND).
3. **Phase 2** — Wired GMAC/DSA switch (`Port_1`/`Port_2`), LEDs, buttons, PCIe/USB check.
4. **Phase 3** — Verify `FM25S01A` ECC/OOB layout and design dual-slot persistent `sysupgrade` keeping stock rollback intact.
5. **Phase 4** — XPON bring-up (`GN25L95` + `rtkbosa_k.bin` + `oamd` / `pon-track`, EPON first).
6. **Phase 5** — Optional FXS (`DUSLIC XS` / `rtkfxs`) and `siproxd` parity.
7. **Phase 6** — Optional Wi-Fi research (`RTL8812FE` / `RTL8192F`).
8. **Phase 7** — Packaging, CI builds, `INSTALLATION.md`, and privacy audit.
