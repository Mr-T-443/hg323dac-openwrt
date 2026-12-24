# Phase 0 Findings — Netlink / V-SOL HG323DAC (HW V4.1)

**Date:** 2026-12-24  
**Scope:** Strictly read-only discovery via UART root shell and isolated USB-to-Ethernet interface (`r8152` 1000M FD, socket-bound via `SO_BINDTODEVICE`). Zero writes, erases, `saveenv`, `setenv`, resets, or reboots were executed.

## 1. Upstream OpenWrt Reference Baseline

Local OpenWrt snapshot verified at `b4e9ce1383970bbc50b59e082eefb453ff5f34e3` (`realtek/rtl960x`, Linux 6.18) already enables:

- `CONFIG_MTD_SPI_NAND=y`, `CONFIG_MTD_NAND_ECC_REALTEK=y`, `CONFIG_SPI_REALTEK_SNAND=y`, `CONFIG_UBIFS_FS=y`
- `CONFIG_NET_DSA_RTL960X=y`, `CONFIG_NET_RTL960X_GMAC=y`, `CONFIG_PINCTRL_RTL9607C=y`
- Existing RTL9607C SPI-NAND reference DTS files: `rtl9607_alphion_asee-1447.dts` and `rtl9607_bt-pon_bt-g711ax.dts` (plus `rtl9607c-vb.dtsi` matching PCIe Gen2/Gen1 PHYs).

## 2. CPU, Memory & Interrupts

- **SoC:** `RTL9607C rev C`, chip ID `0x96070001`, subtype `0x11`
- **CPU:** 4× `MIPS interAptiv (multi) V2.0` VPEs (package 0, cores 0/1, VPEs 0/1), `1150 MHz`, ISA `mips1 mips32r2`, ASEs `mips16 mt eva`, 64 TLB entries
- **Physical RAM:** `128 MiB` (`mem_size=0x08000000`), PBO carve-outs in stock 3.18 boot log:
  - `LUNA_PBO_DL_DRAM_SIZE_BARRIER=0x00401000`, `LUNA_PBO_DL_DRAM_OFFSET=0x06bff000`
  - `LUNA_PBO_UL_DRAM_SIZE_BARRIER=0x00101000`, `LUNA_PBO_UL_DRAM_OFFSET=0x076ff000`
  - Usable windows reported by stock 3.18: `0x06bff000 @ 0x00000000` and `0x006ff000 @ 0x07000000`
- **Stock kernel command line:** `console=ttyS0,115200` + 14 `cmdlinepart` partitions, `root=31:7` (slot 1 active)
- **GIC / IRQ Map:**
  - `GIC_BASE_ADDR=0x1fbc0000`, `GIC_ADDRSPACE_SZ=0x00020000`
  - `16–19`: `EXT_TIMER` (CPU0–3)
  - `31`: `apl_sw` (switch)
  - `39`: `serial` (`ttyS0`, `0x18002000`, `base_baud=12327200`, 16550A)
  - `52`: `eth0` (`0xb8012000`, GMAC0)
  - `54`: `eth1` (`0xb8014000`, GMAC1)
  - `61`: `aipc_irq` (VoIP/DSP)
  - `65`: `wlan0` (PCIe0, RTL8812FE)
  - `66`: `gpio_wps_button_interrupt, wlan1` (PCIe1, RTL8192F)
- **Watchdog register:** `BSP_WDTCTRLR=0xb8003268` (`en_wdt=mw b8003268 e7c00000`), `BSP_WDTCNTRR=0xb8003260`, `BSP_WDTINTRR=0xb8003264`.

## 3. SPI-NAND Flash Geometry & ECC Discovery

- **Chip:** `FM25S01A` (`maf_id=0xa1`, `dev_id=0xe4`), `128 MiB` (`134,217,728 B`), SLC
- **Geometry (`/proc/nandinfo` & `/sys/class/mtd`):**
  - `erasesize` (`block_size`): `131,072 B` (`128 KiB`), `64` pages/block
  - `writesize` (`chunk_size`): `2,048 B`
  - `oob_size`: `64 B` (`oob_avail=20`)
  - `ecc_strength=6`, `bitflip_threshold=6` (matches OpenWrt `rtl9607_alphion_asee-1447.dts`: `bch`, step `512`, strength `6`, placement `oob`)
  - Health across `mtd0`–`mtd13`: **`0` bad blocks, `0` corrected bits**
- **CRITICAL Preloader ECC Caveat (Blocks 0–5):**
  - Boot log reports `[SPINAND] Blocks number under 6 are protected`.
  - Stock U-Boot `upb`/`yu` commands flash bootloader using `nand write.raw ... pagecnt` with `pagecnt = filesize / 0x840` (`2112 = 2048 + 64`).
  - Attempting to read `/dev/mtd0ro` (`boot`) or `/dev/mtd11ro` (`4K@0ro`) via standard Linux MTD ECC triggers `[SPINAND] ECC ERROR(ret=ECDEAD07) page_addr = 0000! Do retry!`.
  - **Rule:** Keep blocks `0..5` strictly read-only/untouched; never assume standard Linux MTD reads/writes match the preloader ECC format.

## 4. MTD Partition Map & Read-Only Backup Verification

All backups live **strictly outside git** in a mode-`0700` host directory (`0600` files). Verified with `md5sum` comparing live ONT `/dev/mtdNro` against received host stream over bound TCP (`~2.5–3.0 MB/s`):

| MTD | Offset | Size | Name | Format / Contents | Backup Status |
|---|---|---|---|---|---|
| `mtd0` | `0x0000000` | `768 KiB` (`0x0c0000`) | `boot` | U-Boot / preloader (raw `0x840` ECC, blocks `<6` protected) | Not dumped via Linux MTD (`ECDEAD07`) |
| `mtd1` | `0x00c0000` | `128 KiB` (`0x020000`) | `env` | U-Boot redundant env (`count=0x8c`, `u-boot,env-redundant-count`) | **VERIFIED** (MD5 match) |
| `mtd2` | `0x00e0000` | `128 KiB` (`0x020000`) | `env2` | U-Boot redundant env (`count=0x8b`) | **VERIFIED** (MD5 match) |
| `mtd3` | `0x0100000` | `10,752 KiB` (`0xa80000`) | `config` | YAFFS2 `/var/config` (`rtkbosa_k.bin` 1024 B, `omci_custom_opt.conf` 406 B, XML configs) | **VERIFIED** (raw + `/var/config` tar) |
| `mtd4` | `0x0b80000` | `5 MiB` (`0x500000`) | `k0` | Slot 0 legacy uImage (`2,966,071 B`, LZMA, load/ep `0x80000000`, CRCs OK) | **VERIFIED** (MD5 match) |
| `mtd5` | `0x1080000` | `20 MiB` (`0x1400000`) | `r0` | Slot 0 SquashFS 4.0 LE XZ (`bs=128 KiB`, `7,552,648 B` used) | **VERIFIED** (MD5 match) |
| `mtd6` | `0x2480000` | `5 MiB` (`0x500000`) | `k1` | Slot 1 legacy uImage (`2,967,500 B`, LZMA, load/ep `0x80000000`, CRCs OK) — **active** | **VERIFIED** (MD5 match) |
| `mtd7` | `0x2980000` | `20 MiB` (`0x1400000`) | `r1` | Slot 1 SquashFS 4.0 LE XZ (`bs=128 KiB`, `7,608,620 B` used) — **active** | **VERIFIED** (MD5 match) |
| `mtd8` | `0x3d80000` | `8 MiB` (`0x800000`) | `framework1` | SquashFS 4.0 LE XZ (`257,196 B` used) | **VERIFIED** (MD5 match) |
| `mtd9` | `0x4580000` | `8 MiB` (`0x800000`) | `framework2` | SquashFS 4.0 LE XZ (`263,956 B` used, mounted ro at `/custconf`) | **VERIFIED** (MD5 match) |
| `mtd10` | `0x4d80000` | `48 MiB` (`0x3000000`) | `app` | Unmounted application region | Not dumped (unused in live mounts) |
| `mtd11` | `0x0000000` | `4 KiB` (`0x1000`) | `Partition_011` | Read-only alias at flash offset 0 | Not dumped (`ECDEAD07`) |
| `mtd12`/`13` | slot 1 | `5 MiB` / `20 MiB` | `linux` / `rootfs` | Updater aliases for active `k1` / `r1` | Covered by `mtd6`/`mtd7` |

## 5. U-Boot Dual-Slot Mechanics (`Phoebus#`)

- `bootcmd=if itest.s ${sw_tryactive} == 2; then run boot_by_commit;else run boot_by_tryactive;fi`
- `b0=setenv bootargs ${bootargs_base} ${mtdparts0};nand read ${freeAddr} ${fl_kernel1} ${fl_kernel1_sz};bootm ${freeAddr}`
- `b1=setenv bootargs ${bootargs_base} ${mtdparts1};nand read ${freeAddr} ${fl_kernel2} ${fl_kernel2_sz};bootm ${freeAddr}`
- Current slot state: `sw_active=1`, `sw_commit=1`, `sw_tryactive=2`, `sw_valid0=1`, `sw_version0=V3.2.02-231123`, `sw_version1=V3.2.02-240423`
- RAM addresses: `tftp_base=0x81c80000`, `freeAddr=0x83000000`, kernel uImage load/entry `0x80000000`
- PHY/SerDes helper cmds in env: `sgmii_init=mw bb000084 00000044`, `fx1000_init=mw bb000084 00000048`
- **Legacy uImage compatibility:** Stock U-Boot executes `bootm ${freeAddr}` on standard legacy MIPS LZMA uImages (`magic=0x27051956`, `os=5`, `arch=5`, `type=2`, `comp=3`, load/ep `0x80000000`).

## 6. Ethernet, Switch & Port Mapping

From `/proc/rtl8686gmac/dev_port_mapping` and `/proc/rtl8686gmac1/dev_port_mapping`:

- `WAN PORT 5`, `CPU PORT 9` (GMAC0 / `eth0`), `CPU PORT 10` (GMAC1 / `eth1`)
- `uni_capability`: `2;2;2;2` (all 4 internal PHYs GE-capable; 2 external RJ45 jacks populated on this board)
- Switch port mapping:
  - `port0 -> eth0.2` (`txPortMask 0x1`) — physical `Port_1` (down during capture)
  - `port1 -> eth0.3` (`txPortMask 0x2`) — physical `Port_2` (up `1000M FD` during capture)
  - `port5 -> nas0` / `pon0` (`txPortMask 0x20`) — optical port
  - `port8 -> eth0.7` (`txPortMask 0x100`)

## 7. Optical / BOSA, GPIOs & VoIP Notes

- **BOSA:** Semtech `GN25L95` detected in boot log; `/etc/scripts/insert_europa.sh` passes `I2C_PORT=0 INTR_PIN=62 TXDIS_PIN=2 TXPWR_PIN=4` (and `ctc_oam_gpio_tx_disable_init gpio_disTx_pin[2]`).
- **Candidate LED GPIOs (unverified — confirm physically in Phase 2):** Boot log clears GPIO `10` and `21` (`debug gpio set pin 21/10 state disable`), matching sibling `rtl9607_bt-pon_bt-g711ax.dts` where `gpio0 10` is `pon` LED and `gpio0 21` is `los` LED (active-low).
- **PCIe Resets:** `PCIE0` (RTL8812FE 5 GHz) reset = GPIO `40`; `PCIE1` (RTL8192F 2.4 GHz) reset = GPIO `39`.
- **VoIP / SLIC:** `DUSLIC XS` v1.3.1.0 (`slic_id=3`, `slic_md=3`, `ZSI_ISI_PIN_MODE=0x40018c7`, char minors `40/1 CL`, `60/24 DD`, `1/1 mgr-ioc`).
- **Host networking note:** When the USB-to-Ethernet adapter shares `192.168.1.0/24` with a primary LAN interface, keep host tools bound to the USB NIC (`SO_BINDTODEVICE`) or set `never-default` / isolated addressing on the test link.
