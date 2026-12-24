# U-Boot 2020.01 & Bismarck Preloader Findings — HG323DAC (HW V4.1)

**Date:** 2026-12-24  
**Scope:** Captured read-only from the live serial console (`Phoebus#`, `115200 8N1`). No `saveenv`, `setenv`, `mw`, erase, write, flash, or OTP-write commands were issued.

## 1. Preloader (`Bismarck Preloader 3.7`)

- **Banner:** `Bismarck Preloader 3.7`, `LPLR:11261 PLR:ab04910e BD:22101410`
- **Toolchain:** `msdk-4.8.5-mips-EB-3.18-u0.9.33-m32ut-170828_lunapro-171213`
- **Clocks:** `CPU0 1150MHz`, `CPU1 600MHz` (`RLX5281`), `DRAM 525MHz`, `LX 200MHz`, `SRAM 500MHz`, `SPIF 100MHz`
- **DRAM Calibration (`v5.5`):**
  - Type/Size: DDR2, `525 MHz`, `DRAM size=0x8000000` (`128 MiB`)
  - Timing regs: `DCR=0x21221003`, `DTR[0:2]=0x77544726, 0x606051c, 0x4617000`, `tRFC[3]=0x131(nS)`, `tREF=1950(nS)`
  - Stack moved `0x9f002edc -> 0x806fffe0`; inflates U-Boot magic `0x27051956` (`0x80700040 -> 0x83c00000`)

## 2. U-Boot 2020.01 (`Phoebus#`)

- **Version:** `U-Boot 2020.01 (Oct 14 2022 - 10:09:20 +0800)` (`msdk-4.8.5p1 Build 2536`, GCC `4.8.5`, GNU ld `2.24.0`)
- **Board:** `RTL9607Cv2`, `MIPS interAptiv:1150MHz`, `RLX5281:600MHz`, `LX:200MHz`, `DDR2:525MHz`, `SCLK:100MHz`
- **Caches:** `ICACHE: 64KB (32-byte/4-way/512-set)`, `DCACHE: 32KB (32-byte/4-way/256-set)`
- **Memory map (`bdinfo`):**
  - `memstart=0x80000000`, `memsize=0x08000000` (`128 MiB` usable in U-Boot)
  - `relocaddr=0x87fa0000` (`reloc off=0x043a0000`), `boot_params=0x8779d408`
  - `tftp_base=0x81c80000`, `freeAddr=0x83000000`
- **Console / Watchdog / OTP:**
  - `serial` (`eserial0`), `115200 8N1`
  - Watchdog regs `0xb8003260/64/68` are `0x00000000` while stopped at `Phoebus#`
  - `otp read chip_mode` -> `0x11 0x0 0x0` (matches SoC subtype `0x11`; **do not** run `otp write`)
- **Auto-env-save note:** On cold boot, U-Boot runs `Init Software Patch!` / `Configurate otto_flash_layout` and automatically erases/rewrites redundant `env2` (`0xe0000`). Expected behavior; do not treat routine `env`/`env2` count flips as corruption.
- **Bootloader self-read:** On boot, U-Boot reads `0x0` size `0xc0000` (`786,432 B`) into `0x81c80000` with CRC32 `1c264a87` (raw first words `3c1d9f00 27bd2ed8` = MIPS `lui sp, 0x9f00; addiu sp, sp, 0x2ed8`). Previous `filesize=0x84000` corresponds to `256 × 0x840` raw pages (4 blocks).
- **Network:** `ethact=LUNA GMAC` (note U-Boot warning `eth device name has a space!`), default `ipaddr=192.168.1.3`, `serverip=192.168.1.7`, `netmask=255.255.255.0`. (Note: `bdinfo` shows a generic Realtek default MAC, omitted here.)
- **SerDes/SGMII strap reg:** `0xbb000084` reads `0x50020000` (`sgmii_init` sets `0x44`, `fx1000_init` sets `0x48`).

## 3. SPI-NAND, BBT & Exact OOB / ECC Layout

- **Device:** `SPI NAND: 0xA1E4, Mode(111/111)`, `128 MiB`, page `2048 B`, OOB `64 B`, erase `128 KiB`, subpage `2048 B`
- **Bad blocks:** `nand bad` reported **0 bad blocks** across the entire chip.
- **BBT / unpartitioned tail:** `options=0x00010000`, `bbt options=0x00020000`; `mtd list` ends `app` at `0x07d80000`, leaving the top `2.5 MiB` (`0x07d80000–0x08000000`, 20 blocks) unallocated for flash-based BBT/reserved space.
- **`mtd list` OOB available:** `22 bytes` (stock Linux 3.18 reported `20` usable bytes, likely reserving 2 bytes for FS/BBT metadata).
- **Observed 64-byte OOB layout (`nand dump.oob`):**
  - `env` (`0x00c0000`) and `k1` (`0x2480000`):
    - Bytes `0x00..0x17` (24 B): all `0xff` (bad-block marker + 22 B free OOB)
    - Bytes `0x18..0x3f` (40 B): 4× 10-byte BCH-6 ECC syndromes (512 B steps)
  - `boot` (`0x0000000`): `nand dump.oob 0x0` returned all `0xff` (blocks 0–5 use raw `0x840` preloader format — keep strictly untouched).

## 4. Available Boot & Flash Commands (Relevant to Phases 1 & 3)

- **RAM boot (Phase 1 safe path):** `tftpboot [loadAddress] [[hostIPaddr:]bootfilename]` + `bootm [addr]` (also `bootelf`, `go`, `loadb/x/y`, `iminfo`).
- **Image format confirmed:** `help bootm` lists legacy `bootm` sequence (`start/loados/ramdisk/cmdline/bdt/prep/go`). `iminfo 0x83000000` on stock `k1` (`0x2480000`, `3 MiB`) confirmed:
  - `Legacy image found`
  - `MIPS Linux Kernel Image (lzma compressed)`
  - `Data Size: 2967500 Bytes = 2.8 MiB`
  - `Load Address: 80000000`, `Entry Point: 80000000`
  - `Verifying Checksum ... OK`
- **Flash commands (do NOT use in Phase 1):** `nand` (`read/write[.raw]/write.trimffs/erase/dump[.oob]/bad`), `mtd` (`list/read/write/dump/erase/bad`), `upimgtar <addr> <size>`, `upvmimg <addr>`.
