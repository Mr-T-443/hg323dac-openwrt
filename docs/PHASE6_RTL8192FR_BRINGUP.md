# Phase 6 — `RTL8192FR` (`2.4 GHz`, `10ec:818c`) Bring-Up & Driver Audit

**Status:** **Live-verified AP bring-up on `HG323DAC` v4.1 (`CI 51678399506`, 2.4 GHz `RTL8192FR`):** `CH 6` `HT20` `WPA2-CCMP` `AP-ENABLED` with optical laser kept OFF (`laser=0`). `HT40+` coexistence (`HT_SCAN`) client test, 2nd-floor PPPoE test, and FXS/VoIP (`IC12` MaxLinear `SLLU4`) remain deferred.  
**Related:** [Phase 2 PCIe Verification](PHASE2_VERIFIED.md) · [Phase 6 Wi-Fi Feasibility](PHASE6_WIFI_RESEARCH.md) · [`tools/gen_8192fe_cal.py`](../tools/gen_8192fe_cal.py) · [`rtl8192fe` driver README](../openwrt-port/package/kernel/rtl8192fe/src/README.md) · [`hg323dac-wifi24-test.config`](../openwrt-port/config/hg323dac-wifi24-test.config)

> **Privacy & safety:** Generate and stage `r15-8192fe-cal.bin` strictly offline (`chmod 0600`). Never commit HS XML exports, calibration binaries, MAC addresses, or PSKs to git. Optical laser defaults stay untouched (`TX_DISABLE` asserted HIGH, `epon_auto_init=0`).

## 0. Live Hardware Verification (`HG323DAC` v4.1, CI `51678399506`)

Verified live on `HG323DAC` HW V4.1 (`RTL9607C`, `mips_24kc_musl` BE, Linux `6.18.68`, `pcie1` enabled, `pcie0` disabled):

| Check | Live Result |
|---|---|
| PCIe link & ID | `pcie1` `2.5 GT/s`, `10ec:818c` (`RTL8192FR`) |
| Firmware | `FW v7.3` (`31136 B`, `boot=20 ms`) |
| Calibration & RF init | `RFE=3`, `ther=35`, `xcap=32`, `LCK=1`, `IQK=1` |
| Interrupt line | `GIC 57` |
| Scan | Passive scan OK |
| `hostapd` AP (`WPA2-CCMP`) | `CH 6` `HT20` `AP-ENABLED` (`bcn_ok=38` in `4 s`, `tx_dma_reclaimed=2`, `rx_ok=30`, `tag_err=0`, `irq=70`) |
| Thermals & memory | Die temp `46.0 °C`; `MemAvailable` `63.1 MiB` |
| Optical TX safety | `laser=0`, `gpio-2` (`TX_DISABLE`) & `gpio-4` (`TXPWR`) high |
| Remaining / pending | `HT40+` coex `HT_SCAN` pending client test; PPPoE 2nd-floor test and FXS/VoIP (`IC12` MaxLinear `SLLU4`) remain deferred / last priority |

**Packaging & hardware notes:**
- `hg323dac-wifi24-test.config` now builds `kmod-cfg80211=y`, `kmod-mac80211=y`, `kmod-rtl8192fe=y`, and `wireless-regdb=y` into the image (no manual `apk` snapshot fetches needed after boot) and disables `CONFIG_KERNEL_DEBUG_INFO*` (also disabled in `hg323dac-gui-router.config`) for faster CI builds. Zero OpenSSL, zero Python, zero `fw3`, zero USB drivers, zero VoIP/FXS.
- **`HG323DAC` v4.1 has NO physical USB connector populated** (silkscreen/footprint only), so USB drivers are intentionally omitted from all configs.
- Note on reload commands below: because `kmod-rtl8192fe` is now built-in (`=y`) in `hg323dac-wifi24-test.config`, `modprobe -r` / `modprobe` only applies to module (`=m`) builds; the default `clk_mhz=25` verified cleanly on live silicon.

## 1. Driver Audit Summary (`openwrt-port/package/kernel/rtl8192fe/`)

Read-only audit of the GPL-2.0-only `rtl8192fe` driver (credited to `tinyredphoenix/DLink-R15-OpenWRT`, commit `a504b2f7ca1e`) against `HG323DAC` HW V4.1 (`RTL9607C`, `mips_24kc_musl` big-endian, Linux `6.18.68`, `pcie1` enabled, `pcie0` disabled):

| Area | Finding | Risk / Action on `HG323DAC` |
|---|---|---|
| `clk_mhz` (`main.c:16`, `fw.c:173`) | Defaults to `25` MHz (`REF_SEL = 1 << 25` in `REG_AFE_CTRL5` `0x0094`). Setting `clk_mhz=40` clears `REF_SEL` to `0`. Applied only inside `rtl92fe_start()`. | **Medium:** HS XML does not record XTAL frequency. Start with default `25`; if `LCK`/`IQK` fails or channel frequency is off, reload module with `clk_mhz=40`. |
| `RFE 3` assumptions (`fw.c:445`, `phy.c`, `tables.h`, `iqk.c`) | Hard-requires `rfe_type=3`, `regd_etsi=1`, `tx2path=1`, `7 <= ther <= 50`, `1 <= xcap <= 62`. RF/AGC/thermal tables and `ETSI`/`IN` `TXPWR_LMT_92FE_type3` clamps are D-Link R15 RFE 3 tables. | **Medium:** `HG323DAC` HS XML (`HW_WLAN1_*`) sets `PA_TYPE=0`, `TRSWITCH=0`, `TRSWPAPE_C9/CC=0`, `TSSI1/2=0` (consistent with internal PA and `fw.c:464` expecting zero `KFREE`/`PA`/`TSSI` metadata). Still verify PCB RF-switch/RSSI behavior during live scan. |
| `of_get_mac_address()` fallback (`main.c:980-1051`) | Checks `of_machine_is_compatible("dlink,r15-a1")`; on `HG323DAC` skips `rtl92fe_r15_factory_mac()` (and its `r15-wifi2g` path lookup), calls `of_get_mac_address()`, warns `"no valid DT MAC, using a local address"`, and calls `eth_random_addr()`. Second VIF flips `0x02` and bit `0` of octet 5. | **Low:** Works cleanly without DT edits; pin a locally administered MAC via UCI `option macaddr` once verified. |
| Firmware & cal loading (`fw.c:259-477`, `main.c:217-238`) | Loads `rtlwifi/rtl8192fufw.bin` (packaged via `0003-linux-firmware-add-rtl8192fu-firmware.patch`, verified clean with `patch --dry-run`) and `rtlwifi/r15-8192fe-cal.bin` (`124 B`, `R15C` v1, CRC32-LE). `AutoProbe` binds PCI and registers `phy0`, **deferring** FW/cal load until `start()` (`ip link set ... up` / `wifi up`). | **Low:** Missing `r15-8192fe-cal.bin` fails `start()` with `-ENOENT` rather than transmitting uncalibrated. `keep.d/hg323dac` preserves it across `sysupgrade`. |
| `bench_mgmt_ack_on_reclaim` (`dma.c:21-49`) | Defaults to `false` (off). When `1`, synthesizes ACK status on DMA reclaim for successful unicast Open System auth and (re)assoc responses only. | **Low:** Leave at `0` initially; try `1` only if clients stall during AP join handshake, and verify `tx_bench_assumed_ack` in `debugfs`. |
| `debugfs` (`debugfs.c:184-198`) | Exposes read-only `stats` and `cal` (`0444`) under `/sys/kernel/debug/ieee80211/<phy>/rtl8192fe/`, guarded by `conf_mutex`, `hw_started`, `rtl92fe_io_active()`, and `0xffff` checks. | **None:** `CONFIG_DEBUG_FS` is already active on `HG323DAC`. |
| `hostapd` / `wpad-basic-mbedtls` | Registers 2.4 GHz CH `1..13`, `HT20`/`HT40`, `MFP_CAPABLE`, `WIPHY_FLAG_4ADDR_{AP,STATION}`, `AP`+`STA` (`max_interfaces=2`, single channel), software crypto (`mac80211`). | **Low:** Compatible with `wpad-basic-mbedtls` (zero OpenSSL). Note `AP`+`STA` shares one RRSR/slot/EDCA bank; `tx_dma_reclaimed` is not an air-ACK counter. |
| BE / DMA / 6.18 API | Uses `cpu_to_le32`/`le32_to_cpu` (36 sites in `dma.c`), `wmb()`/`dma_wmb()` (10), `dma_sync_single*` (5), 3-arg `netif_napi_add()`, `stop(hw, suspend)`, and `ieee80211_emulate_*_chanctx`. `BAR 2` check (`>= 0x5000`) fits inside Phase 2's `64 KiB` window. | **Low–Medium:** Good static hygiene; live MIPS32 BE RX/TX and IRQ stability still require bench proof. |
| `Makefile` `NOSTDINC_FLAGS` (`rtl8192fe/Makefile:28-37`) | Hardcodes `-DCONFIG_MAC80211_MESH` and uses `backports-7.2` staging headers (upstream built on `6.18.64`, target is `6.18.68`). | **Low:** Watch CI compile log for `mac80211` header drift; remove `-DCONFIG_MAC80211_MESH` only if `PACKAGE_MAC80211_MESH` is ever disabled. |

## 2. Offline Calibration Generation (Host)

`tools/gen_8192fe_cal.py` is stdlib-only and accepts both `<Config Name="ROOT">` (Realtek Luna / `HG323DAC`) and `<Config_Information_File_HS>` (D-Link R15) XML roots. It parses `HW_WLAN1_11N_{THER,XCAP,PA_TYPE,TSSI1}` as decimal (or `0x`-prefixed hex) scalars and the seven 14-channel `HW_WLAN1_TX_POWER_*` CSVs as bare-hex bytes, validates ranges (`THER` `[7..50]`, `XCAP` `[1..62]`, base power tables `<= 0x3f`, diff nibble pairs `<= 0xff`, `RFE` `[0..65535]`), appends CRC32-LE, and atomically writes the 124-byte `R15C` v1 blob with mode `0600`:

```sh
python3 tools/gen_8192fe_cal.py <path-to-private-hs.xml> -o <out-dir>/r15-8192fe-cal.bin
```

Run the synthetic test suite on the host:

```sh
python3 -m py_compile tools/gen_8192fe_cal.py tools/test_gen_8192fe_cal.py
python3 -m unittest -v tools/test_gen_8192fe_cal.py
```

## 3. First-Boot Verification Checklist (RAM-Boot First, Laser OFF)

Keep `pcie0` disabled, verify the CI artifact checksums, and prefer a RAM-boot test before flashing persistent `sysupgrade`. Replace `<router-ip>` and `<cal-dir>` with your local values.

### Step 1 — Confirm PCIe1 Enumeration & Stock IRQ Assignment
```sh
lspci -nn -vv -s 0000:00:01.0 || lspci -nn -vv
dmesg | grep -iE 'pcie|rtl8192fe|818c|firmware'
cat /proc/interrupts | grep -iE 'pcie|rtl8192fe|gpio|wps'
```
- Confirm `10ec:818c` enumerates on `pcie1` (`18b00000.pcie`, `2.5 GT/s`, `BAR 2` `64 KiB` MEM) and `pcie0` stays absent.
- Record pre-`up` IRQ and verify `rtl8192fe` registered `phy0` (`iw list | head -n 40`) with the expected random local MAC log line.

### Step 2 — Stage Calibration Blob (`0600`)
```sh
# From host:
scp -O <cal-dir>/r15-8192fe-cal.bin root@<router-ip>:/lib/firmware/rtlwifi/r15-8192fe-cal.bin

# On router:
chmod 0600 /lib/firmware/rtlwifi/r15-8192fe-cal.bin
ls -la /lib/firmware/rtlwifi/rtl8192fufw.bin /lib/firmware/rtlwifi/r15-8192fe-cal.bin
```
- Expected: `rtl8192fufw.bin` present from `rtl8192fu-firmware` package; `r15-8192fe-cal.bin` is exactly `124` bytes, mode `-rw-------`.

### Step 3 — Load / Bring Up Interface & Inspect `dmesg` + `debugfs`
Because `AutoProbe` binds `rtl8192fe.ko` at boot without starting hardware, reload explicitly if testing module parameters (such as `clk_mhz`), or simply bring `wlan0` / `phy0` up:

```sh
modprobe -r rtl8192fe 2>/dev/null || true
modprobe rtl8192fe clk_mhz=25
iw dev
ip link set wlan0 up   # replace with actual interface name from `iw dev`
dmesg | tail -n 50
cat /sys/kernel/debug/ieee80211/phy0/rtl8192fe/cal
cat /sys/kernel/debug/ieee80211/phy0/rtl8192fe/stats
```
- Pass criteria:
  - `dmesg` shows `loaded rtlwifi/r15-8192fe-cal.bin (RFE=3 ... tx2path=1)`, `FW rtlwifi/rtl8192fufw.bin ... loaded`, `PHY init done ch=...`, and `hardware started (irq=<non-255> ch=...)`.
  - `cal` reports `cal_loaded: 1 lck_ok: 1 iqk_ok: 1` with matching `xcap_afe` and non-`0xffff` `rf18` / `txagc_*`.
  - `stats` reports `hw_started: 1 hw_failed: 0 running: 1` and incrementing `irq` counts; `/proc/interrupts` shows `rtl8192fe` bound to the `pcie1` GIC line (live `HG323DAC` v4.1 reported `GIC 57`; earlier static DTS estimate was `GIC_SHARED 50` / stock IRQ `66`) with no collision on `gpio1`/`wps`.

### Step 4 — `clk_mhz=25` vs `clk_mhz=40` Check
If Step 3 hits `LCK calibration timeout`, `IQK` failure, zero scan results, or wrong channel centering:

```sh
ip link set wlan0 down
modprobe -r rtl8192fe
modprobe rtl8192fe clk_mhz=40
ip link set wlan0 up
dmesg | tail -n 50
cat /sys/kernel/debug/ieee80211/phy0/rtl8192fe/cal
```
- Record which value (`25` or `40`) yields `lck_ok: 1 iqk_ok: 1` and detects neighboring 2.4 GHz APs on their true channels.

### Step 5 — Passive/Active Scan Test (No AP Beaconing Yet)
```sh
iw reg set IN
iw dev wlan0 scan | grep -E '^(BSS|	freq:|	signal:|	SSID:)' | head -n 60
cat /sys/kernel/debug/ieee80211/phy0/rtl8192fe/stats
```
- Confirm real RSSI values (`signal:` in dBm), `rx_ok > 0`, `rx_err == 0`, `tag_err == 0`, and `drain_tmo == 0`.
- Also verify `wps` button presses do not stall or spam `rtl8192fe` interrupts.

### Step 6 — Isolated 2.4 GHz AP Test (`wpad-basic-mbedtls`)
Configure a temporary local WPA2-CCMP (or SAE) AP on channel `1`, `6`, or `11` (`HT20` first, then `HT40`) using UCI `/etc/config/wireless` with a strong local passphrase (never commit credentials), and keep `wifi up` monitored:

```sh
iw dev
cat /sys/kernel/debug/ieee80211/phy0/rtl8192fe/stats
iw dev <ap-ifname> station dump
logread | grep -iE 'hostapd|wpad|rtl8192fe' | tail -n 40
```
- Check `bcn_ok` increments, `bcn_err == 0`, `tx_bd_err == 0`, `tx_stall == 0`.
- If a test client fails Open System auth/assoc with `bench_mgmt_ack_on_reclaim=0`, perform a controlled A/B reload with `bench_mgmt_ack_on_reclaim=1` and check `tx_bench_assumed_ack` in `stats`. Document the result before deciding on any default.
- Test steady `iperf3` LAN-to-WLAN throughput (and verify `pon-track` / `MemAvailable` remain healthy).

### Step 7 — Thermal & Memory Check
```sh
cat /sys/class/thermal/thermal_zone0/temp
pon-track -c 2>/dev/null || true
free -m
```
- Record SoC die temperature at idle (15 min) and after 5–10 min of active Wi-Fi traffic, comparing against the `47.0 °C` wired-only baseline and `57.0 °C` dual-PCIe-no-driver reading (`105 °C` critical trip).

## 4. Rollback & Recovery

- **Runtime stop (keeps wired LAN up):** `wifi down`, `ip link set <ifname> down`, `rmmod rtl8192fe`.
- **Clean revert to wired-only:** Flash the previous verified Phase 5 `hg323dac-gui-router.config` `sysupgrade` image (which disables `pcie1`, omits `kmod-rtl8192fe`/`wpad-basic-mbedtls`, and leaves `/lib/firmware/rtlwifi/r15-8192fe-cal.bin` harmlessly unused or removable).
- **Boot hang or panic during RAM-boot test:** Power cycle — persistent SPI-NAND remains untouched.
