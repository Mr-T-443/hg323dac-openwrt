# Optimization & Audit Backlog — Netlink / V-SOL `HG323DAC` (HW V4.1)

Prioritized, measurable, evidence-backed backlog captured from read-only inspection at `main @ 19c0ca5` (`realtek/rtl960x`, OpenWrt snapshot `b4e9ce138397`, Linux `6.18.68`, `mips_24kc_musl` BE). **No code, config, workflow, or live-hardware changes are made by this document.**

> **Guardrails:** Keep optical TX strictly OFF by default (`laser=0`, `gpio0-2` high, `gpio0-4` high), never erase/write `mtd0`–`mtd3`, keep `pcie0` disabled in the default DTS until M6 passes, preserve zero OpenSSL / zero Python / zero `fw3` / zero USB / zero VoIP invariants on release editions, and keep unit-specific calibration/firmware blobs outside git.

**Related:** [Task Tracker](../TASK.md) · [CI Build Speed](CI_BUILD_SPEED.md) · [Hardware Notes](HARDWARE_NOTES.md) · [Phase 1 Boot](PHASE1_BOOT_VERIFIED.md) · [Phase 3 Persistent NAND](PHASE3_VERIFIED.md) · [Phase 5 Verification](PHASE5_VERIFIED.md) · [Phase 6 2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md) · [Phase 6 5 GHz Bring-Up](PHASE6_RTL8812FR_BRINGUP.md) · [Phase 6 5 GHz Plan](PHASE6_RTL8812FR_PLAN.md) · [Phase 6 Wi-Fi Research](PHASE6_WIFI_RESEARCH.md) · [2.4 GHz Setup](WIFI24_SETUP.md) · [5 GHz Setup](WIFI5_SETUP.md) · [Installation](INSTALLATION.md)

---

## Priority Matrix

| ID | Area | Summary | Priority | Status | Primary Gate / Metric |
|---|---|---|---|---|---|
| `WIFI-01` | 2.4 GHz (`rtl8192fe`) | Cold-start `power_off TX drain timeout (0x05f8=0xeaeaeaea)` | **P1** | Root-cause pinpointed | First `up` after cold boot succeeds, `drain_tmo=0` |
| `WIFI-05` | 5 GHz (`rtl8812fe`) | `wiphy->n_addresses = 2` for concurrent AP+STA (+ multi-VIF/STA gaps) | **P1** | Audited | `iw phy` shows 2 addrs; AP+STA concurrent up |
| `RAM-01` | System RAM | `~63 MiB` `MemAvailable` budget under full dual-band + router stack | **P1** | Pending M6 soak | 15–30 min dual-band + SQM/DoH/`chrony`/LuCI soak |
| `CPU-01` | SMP / IRQ | 4-VPE IRQ affinity (`eth0` vs `rtl8192fe` vs `rtl8812fe`) | **P1** | `eth0` pinned; Wi-Fi unpinned | `/proc/interrupts` spread across distinct cores |
| `WIFI-02` | 5 GHz (`rtl8812fe`) | Real `PHYSTS` / RSSI / RX rate reporting (replace `-60` / `rate_idx=0`) | **P2** | Audited | Accurate `signal` dBm and MCS/BW in `iw station dump` |
| `WIFI-03` | 5 GHz (`rtl8812fe`) | Real TX status ACK reporting (remove unconditional `IEEE80211_TX_STAT_ACK`) | **P2** | Audited | Dead-peer TX no longer reports fake ACKs |
| `WIFI-04` | 5 GHz (`rtl8812fe`) | `AMPDU` TX/RX aggregation (flag + `.ampdu_action` + `TXDESC` fields) | **P2** | Audited | `iperf3` 5 GHz throughput + BA session active |
| `RAM-02` | 5 GHz (`rtl8812fe`) | Ring sizing (`6x64` TX, `128x3072 B` RX) & zero-copy RX vs throughput | **P2** | Audited | Resident DMA MiB vs `iperf3` Mbps / `RDU` drops |
| `CPU-02` | 2.4/5 GHz datapath | Migrate `rtl8812fe` `rx_work` to NAPI + `bcn_lock` stall + `INT_MIG` tuning | **P2** | Audited | IRQ/s, softirq %, loaded ping jitter |
| `CPU-03` | WAN / QoS | Flow offload (`sw`/`hw`) interaction with SQM/CAKE `90/90` | **P2** | Correctly disabled | Raw vs CAKE vs offload Mbps + latency |
| `CI-01` | GitHub Actions | Evaluate dropping `build_dir/host*` from `hg323-tc-v1` | **P3** | Keep pending A/B | Total restore + build seconds, cache bytes |
| `CI-02` | Build / Rootfs | Audit `i2c-tools` (C-only) vs BusyBox `i2cdetect` / dep tree | **P3** | Audited | Build time, rootfs delta, `GN25L95` CLI parity |
| `CI-03` | GitHub Actions | Per-run `ccache` hit ratio & `package/compile` optimization | **P3** | Baseline captured | Per-run delta hit rate (`ccache -z`) |
| `RAM-03` | System RAM | Optional `zram` evaluation vs MIPS CPU / slab overhead | **P3** | Defer (off by default) | Enable only if M6 load drops `MemAvailable < 20 MiB` |
| `RAM-04` | System RAM | Log buffer (`logd` / `dmesg`), `/tmp`, `hg323dac-tidy`, socket buffers | **P3** | Audited | Bounded RAM under churn, zero OOM |
| `RAM-05` | System RAM | Service RSS tuning (`chrony`, `https-dns-proxy`, LuCI, `mosquitto`) | **P3** | Audited | Per-PID PSS from `/proc/<pid>/smaps_rollup` |
| `CPU-04` | GbE / Routing | `eth0` single-stream TCP ceiling (`~286–303 Mbps`) & `packet_steering` | **P3** | Baseline captured | Forwarding Mbps (`LAN -> pppoe-wan`), VPE balance |
| `FLS-01` | Flash / Images | `rootfs` & `kernel` size tracking across editions + trim levers | **P3** | Partial baselines | CI `.manifest` + `kernel <= 5 MiB` headroom |
| `FLS-02` | Flash / Wear | `UBIFS` (not `jffs2`) wear hygiene on `FM25S01A` SLC SPI-NAND | **P3** | Audited (healthy) | `ubi0` `max_ec`, `bad_peb_count`, zero log writes |

---

## 1. Deep Dive — `rtl8192fe` Cold-Start `0x05f8=0xeaeaeaea` Diagnosis (`WIFI-01`)

### Symptom Recorded in [`TASK.md`](../TASK.md) (line 61)
On the first `up` right after cold boot of the baked `=y` `rtl8192fe` image, `dmesg` logged:
`power_off TX drain timeout (0x05f8=0xeaeaeaea)` once, then the second `up` initialized cleanly in `<1 s`.

### Exact Code Path & Root-Cause Evidence
1. **Call order at cold start (`main.c:228-234`):** [`rtl92fe_start()`](../openwrt-port/package/kernel/rtl8192fe/src/main.c) calls `rtl92fe_reset_dirty_hw(priv)` (`line 228`) **before** `rtl92fe_init_pon(priv, clk_mhz)` (`line 232`). If `rtl92fe_reset_dirty_hw()` returns non-zero, `rtl92fe_start()` aborts immediately via `goto out_unlock` (`line 230`).
2. **Entry guard misses Realtek's power-gated sentinel `0xeaea` (`fw.c:141-151`):** In [`fw.c`](../openwrt-port/package/kernel/rtl8192fe/src/fw.c), `rtl92fe_reset_dirty_hw()` reads `func_en = rtl_r16(priv, REG_SYS_FUNC_EN)` (`0x0002`), rejects only `func_en == 0xffffu` (`line 142`), and evaluates:
   - `BIT_FEN_MREGEN` = `BIT(15)` (`0x8000`, [`reg.h:17`](../openwrt-port/package/kernel/rtl8192fe/src/reg.h))
   - `BIT_FEN_DCORE` = `BIT(11)` (`0x0800`, `reg.h:15`)
   - `BIT_FEN_CPUEN` = `BIT(10)` (`0x0400`, `reg.h:14`)
   - If the unpowered chip returns `0xeaea` (`1110_1010_1110_1010b`), **both `BIT_FEN_MREGEN` and `BIT_FEN_DCORE` read as `1`** (`0xeaea & 0x8800 == 0x8800`), so `mac_io_on` evaluates `true` and the driver erroneously treats a power-gated cold chip as "MAC IO already active".
3. **`REG_CR` cleared right before `rtl92fe_power_off()` (`fw.c:156-162`):** Even if `SYS_FUNC_EN` held a live dirty value rather than `0xeaea`, `fw.c:158` writes `rtl_w8(priv, REG_CR, 0x00)` and toggles `REG_SYS_FUNC_EN + 1` `BIT(0)` (`fw.c:159-160`) before calling `rtl92fe_power_off(priv)` (`fw.c:162`).
4. **Power-off sentinel gap (`fw.c:67`, `fw.c:93-106`):**
   - `fw.c:67` checks only `func_en == 0xffffu || pcie_ctrl == 0xffffffffu` (misses `0xeaeau` / `0xeaeaeaeau`).
   - `fw.c:93-100` polls `pend = rtl_r32(priv, 0x05f8)` up to `200 × 50 us = 10 ms`. Line `97` bails on `pend == 0xffffffffu || pci_channel_offline(priv->pdev)` but **does not recognize `0xeaeaeaeau`** — the same Realtek power-gated/clock-gated bus read sentinel observed on `RTL8812FR` DDMA (`0x1200..0x12ff`) before waking `RSV_CTRL`/`CPU_DMEM_CON` ([`rtl8812fe_hw.c:266`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_hw.c), [5 GHz Bring-Up](PHASE6_RTL8812FR_BRINGUP.md)).
   - Line `103` emits `power_off TX drain timeout (0x05f8=0x%08x)` and line `105` sets `rc = -ETIMEDOUT`.
5. **Why the second `up` succeeds in `<1 s`:** Despite setting `rc = -ETIMEDOUT`, `rtl92fe_power_off()` **still runs lines `108-129`** (clears `SYS_FUNC_EN` bits, executes `card_disable_flow`, writes `REG_RSV_CTRL = 0x0e`) and then returns `-ETIMEDOUT`. On the second `up`, `SYS_FUNC_EN` no longer matches `mac_io_on` or `BIT_FEN_CPUEN`, so `rtl92fe_reset_dirty_hw()` returns `0` immediately (`fw.c:150-151`) and `rtl92fe_start()` proceeds straight to `rtl92fe_init_pon()` (`main.c:232`).

### Minimal Fix Proposal (Not Applied Yet)
1. **Confirm live `SYS_FUNC_EN` first (1 boot check):** On the next cold boot before the first `up`, capture the `fw.c:153` log line `MAC IO already active (SYS_FUNC_EN=0x%04x), resetting HW` (plus `REG_CR`/`REG_RSV_CTRL` if convenient) to confirm whether `func_en` itself reads `0xeaea` or a live non-sentinel value.
2. **Targeted patch in [`fw.c`](../openwrt-port/package/kernel/rtl8192fe/src/fw.c) (~6–10 lines):**
   - Add sentinel constants `0xeaeau` / `0xeaeaeaeau` strictly for cold-boot / power-gate checks (do **not** conflate with `0xffffu` / `0xffffffffu` PCIe link-down `-EIO`).
   - In `rtl92fe_reset_dirty_hw()` (`fw.c:147-151`): if `func_en == 0xeaeau`, log once at `pci_info` (power-gated cold chip) and `return 0` so `rtl92fe_init_pon()` wakes the domain cleanly.
   - In `rtl92fe_power_off()` (`fw.c:94-106`): if `pend == 0xeaeaeaeau` (power-gated/isolated MAC domain), treat TX drain as N/A (break without incrementing `tx_drain_timeout_cnt`, warning, or returning `-ETIMEDOUT`), while still completing the safe disable sequence (`lines 108-129`) and preserving `-EIO` on `0xffffffffu` / `pci_channel_offline()`.
   - Leave the post-wake `0x05f8` poll sites in [`dma.c:1382-1399`](../openwrt-port/package/kernel/rtl8192fe/src/dma.c) and [`phy.c:326-360,429`](../openwrt-port/package/kernel/rtl8192fe/src/phy.c) untouched unless post-init `0xeaeaeaea` is ever observed.
3. **Verification metric:** `3/3` consecutive cold power cycles bring `wlan0`/`phy0` up on the **first** attempt with zero `power_off TX drain timeout`, `drain_tmo: 0` in `debugfs`, clean warm `down` -> `up` cycles, and unchanged `-EIO` handling if BAR drops (`0xffffffffu`).

---

## 2. CI Build Speed & Packaging (`CI-01`..`CI-03`)

### `CI-01` — Dropping `build_dir/host` (`3.8G`) + `build_dir/hostpkg` (`698M`) from `hg323-tc-v1`
- **Evidence ([`CI_BUILD_SPEED.md`](CI_BUILD_SPEED.md), run `51698687333`):** `hg323-tc-v1` restored `1,388,960,608 B` (`1.39 GB` / `~1.29 GiB`) in **`36s`**. Post-build disk usage: `staging_dir/host` `1.2G`, `staging_dir/hostpkg` `83M`, `staging_dir/toolchain-*` `312M`, `build_dir/host` `3.8G`, `build_dir/hostpkg` `698M`. Total repo cache after pruning: `6,281,355,132 B` (`~5.85 GiB` of `10 GB` quota).
- **Assessment:** **Keep both trees for now.** Even eliminating the entire `hg323-tc-v1` restore saves at most `36s`, while dropping `build_dir/host*` discards per-package stamps (`.prepared*`, `.configured*`, `.built`), risking host-tool rebuilds that can exceed the restore savings.
- **Measurable test (before changing workflows):** Run an isolated A/B cache key (e.g., `hg323-tc-test-v2-`) on the same commit and config comparing: (a) restore seconds, (b) compressed archive size vs `1.39 GB`, (c) whether `make` triggers any `tools/` or `hostpkg` rebuilds, and (d) total wall-clock across both `build-initramfs.yml` and `weekly-release.yml`. Adopt only if total wall-clock drops cleanly and zero host rebuilds occur.

### `CI-02` — `i2c-tools` (C-Only) vs BusyBox `i2cdetect` / Dep Audit
- **Evidence:** All configs set `CONFIG_PACKAGE_i2c-tools=y` (and [`weekly-release.yml:217`](../.github/workflows/weekly-release.yml) requires it for `minimal-onu`). [`scripts/apply-port.sh:82,92-93`](../scripts/apply-port.sh) installs `i2c-tools` from `feeds/packages` and runs [`strip-python.py`](../openwrt-port/package/utils/i2c-tools-min/strip-python.py) to delete `python-setuptools/host` and `python3-smbus` so CI avoids pulling Python 3, BlueZ, GLib2, D-Bus, and OpenSSL (verified in [`i2c-tools-min/README.md`](../openwrt-port/package/utils/i2c-tools-min/README.md)). Phase 1 manifest shows `i2c-tools 4.4-r2` + `libi2c 4.4-r2`.
- **Action / Trade-off:** Audit whether BusyBox applets (`CONFIG_BUSYBOX_CONFIG_I2CDETECT`, `I2CGET`, `I2CSET`, `I2CDUMP`, `I2CTRANSFER`) provide complete parity for `i2c-0` `GN25L95` (`0x50`/`0x51`) diagnostics (`-y`, `-f`, word/block reads) without `libi2c` + `feeds/packages/utils/i2c-tools`.
  - **Upside of switching to BusyBox:** removes `strip-python.py` maintenance risk on feed updates, eliminates `libi2c` + `i2c-tools` packages, and trims rootfs slightly (measure exact delta in KB via `.apk`/`.ipk` size).
  - **Risk / constraint:** `weekly-release.yml` invariant must be updated simultaneously, and BusyBox must support every SMBus mode operators use. Keep C-only `i2c-tools` until BusyBox `i2c*` parity is checked on live `GN25L95` (`0x50`/`0x51`, read-only).

### `CI-03` — `ccache` Hit Ratio & `package/compile` Bottleneck
- **Evidence ([`CI_BUILD_SPEED.md`](CI_BUILD_SPEED.md)):**
  - Run `51698687333` (`hg323dac-wifi5-test.config`): `135,736 / 158,250` cacheable calls (**`85.77%`** cumulative hits; `97.73%` direct / `2.27%` preprocessed), `22,514` misses (`14.23%`), `35,713 / 193,963` uncacheable (`18.41%`), `0.5 / 5.0 GB` used (`10.36%`), `414.6 MB` archive (`3s` restore, `4s` save).
  - Earlier run `51678399506` (`hg323dac-wifi24-test.config`): `95,748 / 116,662` (**`82.07%`** cumulative hits), `25,599` uncacheable (`17.99%`).
  - `make -j4` took `758s` (`12m38s`) in `51698687333`, of which **`package/compile` dominated at `669s`** (`target/compile` was `~48s`, installs `37s`).
- **Action / Metrics:**
  1. Run `ccache -z` immediately after cache restore (before `make`) in a test branch so reported hit ratios reflect **single-run** efficiency rather than cumulative multi-run totals (`CI_BUILD_SPEED.md:32`).
  2. Sample what drives the `~18.4%` uncacheable calls (likely link/asm/config-check steps, though host/wrapper flags should be checked).
  3. Keep `CCACHE_MAXSIZE=5G` (only `~10%` used) and `build_dir/target-*` uncached (exceeds `10 GB` repo cap). For `1–3 min` incremental iteration, prefer a persistent x86_64 self-hosted runner (`CI_BUILD_SPEED.md` Section 6) while keeping `ubuntu-latest` for clean weekly releases.

---

## 3. Memory Budget & Tuning (`RAM-01`..`RAM-05`)

Physical DDR2 is `128 MiB` (`~117.9 MiB` `MemTotal` after kernel and two `1 MiB` `no-map` PBO windows at `0x6f00000` / `0x7f00000`, [`rtl9607_netlink_hg323dac-v41.dts:60-68`](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts)).

### Measured `MemAvailable` Baselines
| State / Image | `MemAvailable` | Die Temp | Source |
|---|---:|---:|---|
| Phase 1 `initramfs` (wired, minimal) | `67.6 MiB` (`67,588 kB`) | `47.0 °C` | [Phase 1](PHASE1_BOOT_VERIFIED.md) |
| Phase 3 persistent NAND (base router, `83` pkgs) | `62.1 MiB` (`62,120 kB`) | `49.0 °C` | [Phase 3](PHASE3_VERIFIED.md) |
| Phase 5 wired GUI router (`133` pkgs, SQM+DoH+`chrony`+LuCI) | `~68.8–70.3 MiB` | `47.0 °C` | [Phase 5](PHASE5_VERIFIED.md) |
| Phase 5.5 live TX proof (`7.9 MiB` image) | `69.5 MiB` | — | [Phase 5.5](PHASE5_5_TX_DEBUG.md) |
| 2.4 GHz `rtl8192fe` AP `HT20` (`CH 6`) | `63.1 MiB` | `46.0 °C` | [2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md) |
| 2.4 GHz baked `=y` cold boot / `HT40+` (`noscan=1`) | `64.9` / `63.7 MiB` | `45.0 °C` | [`TASK.md`](../TASK.md) |
| 5 GHz M2b `probe_fw=1` / M3 RX-only / M5 pre-start | `62.3` / `64.2` / `68 MiB` | `45.0 °C` | [5 GHz Bring-Up](PHASE6_RTL8812FR_BRINGUP.md) |
| Dual-band active AP + SQM + clients | *Pending M6 soak* | *Pending M6 soak* | Est. `~34–57 MiB` ([Wi-Fi Research](PHASE6_WIFI_RESEARCH.md)) |

### `RAM-01` — Dual-Band `~63 MiB` Budget Closure
- **Finding:** Single-radio 2.4 GHz (`~63.1–64.9 MiB`) and 5 GHz RX-only (`64.2 MiB`) leave ample idle headroom, but **concurrent dual-radio AP + active `hostapd` + client traffic + SQM/CAKE + `chrony` + dual `https-dns-proxy` + LuCI sessions** has not yet been soaked.
- **Target / Metric:** Capture `MemAvailable`, `Slab`/`SUnreclaim`, `AnonPages`, `Shmem`, and `free -m` at `t=0`, `t=15 min`, and `t=30 min` during M6 dual-band soak (target `>= 30 MiB` sustained `MemAvailable`, zero OOM/reclaim thrash).

### `RAM-02` — `rtl8812fe` DMA Ring Sizing & Zero-Copy RX vs Throughput
- **Code audit ([`rtl8812fe_mac80211.c:174-176,875-893,1666-1707`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c), [`rtl8812fe_rx.h:7`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.h), [`rtl8812fe_hw.h:58`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_hw.h)):**
  - `6` TX queues × `64` slots: payload TXBD `64 × 32 B = 2048 B` (`6 × 4 KiB = 24 KiB` page-rounded coherent) + TXDESC `64 × 48 B = 3072 B` (`6 × 4 KiB = 24 KiB` page-rounded).
  - `128` RX slots × `3072 B` SKBs (`dev_alloc_skb(3072)` -> `4 KiB` slab bucket + `skb_shared_info` ≈ `~512 KiB+` resident) + RXBD `128 × 8 B = 1 KiB` (`4 KiB` page-rounded).
  - `bcn_bd` (`4 KiB`) + `bcn_buf` (`RTL8812FE_TXPAGE_MAX_FRAME` = `48 + 8192 = 8240 B`, `12 KiB` page-rounded).
  - Total static ring overhead is `~0.6 MiB` per radio (`rtl8192fe` uses the same `6 × 64` TX / `128 × 3072 B` RX layout in [`rtl8192fe.h:25-28`](../openwrt-port/package/kernel/rtl8192fe/src/rtl8192fe.h)), **which is modest compared to dynamic page/SKB queues**.
  - **Bigger win than shrinking rings:** `deliver_rx_frame()` (`rtl8812fe_mac80211.c:878-891`) currently calls `dev_alloc_skb(comp->length)` + `skb_put_data()` copy for **every** RX frame (doubling peak RX allocation and CPU copy cost). Replace with zero-copy SKB replacement mirroring [`rtl8192fe/src/dma.c:1141-1167`](../openwrt-port/package/kernel/rtl8192fe/src/dma.c). Only test reducing RX ring (`128 -> 64`) or unused TX queues (`BK`/`VI`/`HI0` `64 -> 16/32`) if `RDU` drops stay `0` and `iperf3` throughput does not regress.

### `RAM-03` — Optional `zram` Swap Evaluation
- **Current state:** No `zram-swap` package in any config fragment; no swap on SPI-NAND (correctly protecting flash).
- **Assessment:** **Keep disabled by default.** With `~63+ MiB` idle `MemAvailable`, `zram` adds kernel footprint and compression CPU cycles on MIPS interAptiv without relieving slab/DMA memory (which is non-swappable).
- **Revisit trigger:** Benchmark `zram` (`lzo-rle` or `lz4`, `16–24 MiB` cap) only if M6 dual-band + optional `mosquitto` (`4 MiB` max) + LuCI pushes `MemAvailable < 20 MiB` via anonymous pages (`AnonPages`).

### `RAM-04` — Log Buffer (`logd`/`dmesg`), `/tmp`, `hg323dac-tidy` & Socket Buffers
- **Current state:**
  - [`99-hg323dac.conf`](../openwrt-port/target/linux/realtek/base-files/etc/sysctl.d/99-hg323dac.conf): `vm.min_free_kbytes=4096`, `vm.vfs_cache_pressure=120`, `dirty_writeback_centisecs=1500`, `dirty_expire_centisecs=3000`, `rmem_default`/`wmem_default=131072`, `rmem_max`/`wmem_max=1048576` (`1 MiB` per-socket ceiling).
  - [`hg323dac-tidy`](../openwrt-port/package/utils/hg323dac-tidy/src/hg323dac_tidy.c) (`lines 308-314`): cron `*/15`, `low_avail_kb=8192`, `crit_avail_kb=5120`, `min_cached_kb=4096`, `min_sreclaim_kb=2048`, `cooldown_sec=300`, `tmp_warn_pct=80`, `tmp_ttl_sec=21600` (RAM-only state).
  - `log_size` is **not explicitly pinned** in [`99-hg323dac`](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac) (inherits OpenWrt default; check live `uci show system` and `dmesg` buffer size).
- **Action / Metric:** Explicitly verify `log_size` (`64` KiB suffices for a router unless debugging) and `tmpfs` `/tmp` usage cap; consider trimming `rmem_max`/`wmem_max` only if many concurrent TCP sockets inflate `TCP` mem under load (current `1 MiB` cap is reasonable for FTTH + SQM).

### `RAM-05` — Userspace Daemon Footprint Audit
- **Current state ([`99-hg323dac`](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac)):**
  - `chronyd` (`lines 197-210`): `13` explicit servers + `pool maxsources 2` (`clientloglimit 65536`, IPv4-only, non-NTS).
  - `https-dns-proxy` (`lines 97-110`): `2` resolver instances (`:5053`, `:5054`), `tcp_client_limit='64'`.
  - `mosquitto` (`lines 250,288`): disabled by default in release editions; `memory_limit 4194304` (`4 MiB`), `max_connections 48`/`16` when enabled.
  - Unused daemons already disabled (`lines 320-325`): `i2c_poe`, `hwmon_fancontrol`, `rtl9607c_sw_commit`, `ustpd`, `packet_steering`, and `onud` (when `rtl9603d-pon` debugfs is present and backend != `sfp`).
- **Action / Metric:** Collect `/proc/<pid>/smaps_rollup` (`Pss`/`Rss`) during M6 for `uhttpd`, `rpcd`, `dnsmasq`, `odhcpd`, `https-dns-proxy` (×2), `chronyd`, `wpad`/`hostapd`, `oamd`, and `ubihealthd`. If RAM tightens, evaluate trimming duplicate Chrony servers (`13 -> 6–8` keeping `minsources 3` + geographic diversity), lowering `tcp_client_limit` (`64 -> 16–32`), and auditing `luci` RPC caches.

---

## 4. CPU, SMP Affinity & Datapath (`CPU-01`..`CPU-04`)

`RTL9607C` exposes **4 MIPS interAptiv VPEs** (`VPE topology {2,2} total 4`, `0..3`, `761.03` BogoMIPS each, `256 KiB` shared L2 cache enabled natively — [Phase 1](PHASE1_BOOT_VERIFIED.md), [Hardware Notes](HARDWARE_NOTES.md)). Because two VPEs share each physical core, pinning heavy IRQs onto **distinct physical cores** avoids intra-core pipeline contention (verify live `/sys/devices/system/cpu/cpu*/topology/core_id` first).

### `CPU-01` — SMP IRQ Affinity (`eth0` vs `rtl8192fe` vs `rtl8812fe`)
- **Current repo state:**
  - `eth0` GMAC: **pinned to `CPU1`** (`smp_affinity=2`, `rps_cpus=0`) via both [`10-hg323dac-irq`](../openwrt-port/target/linux/realtek/base-files/etc/hotplug.d/net/10-hg323dac-irq) and [`hg323dac-tune`](../openwrt-port/target/linux/realtek/base-files/etc/init.d/hg323dac-tune) (`START=99`), matching `packet_steering='0'` (`99-hg323dac:29`).
    - *Doc/comment mismatch noted:* `10-hg323dac-irq:2` comment says `GIC 43`, whereas live Phase 1/5 docs record Linux **`IRQ 24`** ([Phase 5](PHASE5_VERIFIED.md)) and [Wi-Fi Research](PHASE6_WIFI_RESEARCH.md) lists `gmac0` as `GIC_SHARED 36`. Scripts safely look up `/proc/interrupts` by name (`eth0$`), so runtime pinning still works.
  - `rtl8192fe` (`pcie1`, `10ec:818c`): live **`GIC 57`** ([2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md)) — **currently unpinned** (likely lands on `CPU0`).
  - `rtl8812fe` (`pcie0`, `10ec:f812`): repo DTS declares `GIC_SHARED 49` and live M3 logged Linux **`IRQ 31`** ([5 GHz Bring-Up](PHASE6_RTL8812FR_BRINGUP.md)); check live `/proc/interrupts` after M5/M6 boot (an external audit note mentioned `GIC 56`, which is **unconfirmed in repo docs** — verify on target and always match by driver name, not hardcoded IRQ number). **Currently unpinned.**
- **Proposed experiment:** Extend IRQ affinity hotplug (only after verifying `core_id` pairing and live `/proc/interrupts` names) to test:
  - `eth0` -> `CPU1` (Core 0, VPE 1)
  - `rtl8192fe` -> `CPU2` (Core 1, VPE 0)
  - `rtl8812fe` -> `CPU3` (Core 1, VPE 1) — *or* test placing `rtl8812fe` on its own core vs `eth0` if `5 GHz` throughput exceeds `2.4 GHz`
  - `CPU0` -> timers, `oamd`, `chronyd`, `https-dns-proxy`, LuCI, future VoIP/PCM.
- **Metric:** Measure `/proc/softirqs` (`NET_RX`/`NET_TX`), `mpstat`/CPU `si%`, `iperf3` concurrent wired + 2.4G + 5G throughput, and loaded ping latency (default unpinned vs pinned).

### `CPU-02` — `NAPI`, Workqueue & Interrupt Moderation Tuning
- **Evidence in [`rtl8812fe_mac80211.c`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c):**
  - `r8812f_isr()` (`lines 937-971`) schedules `p->rx_work` on the **system workqueue** (`schedule_work(&p->rx_work)`, `line 969`) instead of NAPI. `r8812f_rx_work_fn()` (`lines 924-935`) drains up to `128` RX frames (`line 898`), reclaims all 6 TX rings, and calls `ieee80211_rx_irqsafe()` (`line 891`) + `ieee80211_tx_status_irqsafe()` (`line 857`).
  - `r8812f_bcn_work_fn()` holds `spin_lock_irqsave(&p->bcn_lock)` across `bcn_download_pkt()`, which polls `R_BCNQ_DB` up to **`200 × 10 us = 2 ms` with IRQs disabled** (`lines 1155-1159`, `1202-1206`).
  - Both drivers hardcode `REG_INT_MIG = 0x00160000` (`rtl8192fe/src/dma.c:336`, `rtl8812fe_mac80211.c:721`).
  - In [`rtl8192fe/src/dma.c:1282-1288`](../openwrt-port/package/kernel/rtl8192fe/src/dma.c), `rtl92fe_rx_process()` spins up to `100 × 1 us` inside NAPI poll when waiting for an RXTAG publish.
- **Action / Metric:**
  1. Convert `rtl8812fe` `rx_work` -> `NAPI` (`budget=64`, `ieee80211_rx_napi()`, paired with zero-copy RX swap from `RAM-02`) to cut thread wakeup latency and align with `rtl8192fe`.
  2. Move `bcn_download_pkt()` doorbell polling out of hard IRQ-off `bcn_lock` (use `conf_lock` + atomic state check or shorter spin window).
  3. Benchmark `REG_INT_MIG` coalescing under `iperf3` (5 GHz VHT80) watching `irq/s`, throughput, and ping p99.

### `CPU-03` — Flow Offload Interaction with SQM/CAKE
- **Current state ([`99-hg323dac:126-161`](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac)):** `sqm.wan` enables `cake` (`layer_cake.qos`, `nat dual-dsthost` / `dual-srchost`, `90000/90000` kbps, `overhead=44`, `tcMPU=64` on `pppoe-wan`) with **`flow_offloading='0'` and `flow_offloading_hw='0'`**.
- **Trade-off:** OpenWrt `fw4` software flow offload bypasses netfilter/qdisc egress paths for offloaded flows, defeating CAKE shaping and per-host fairness (and `flow_offloading_hw` is unvalidated on `rtl960x` DSA/`pon0`). Do **not** combine flow offload with SQM/CAKE.
- **Action / Metric (during [Live FTTH Test](LIVE_FTTH_CHECKLIST.md)):** Measure 3 clean points on wired LAN -> `pppoe-wan`: (a) SQM off / offload off (raw CPU forwarding baseline), (b) SQM CAKE `90/90` / offload off (recommended bufferbloat profile — check VPE `si%` and loaded ping), (c) SQM off / `flow_offloading=1` (max throughput ceiling if ISP plan exceeds single-VPE CAKE capacity).

### `CPU-04` — `eth0` Single-Stream TCP Ceiling & `packet_steering`
- **Evidence ([Phase 1](PHASE1_BOOT_VERIFIED.md)):** Local `eth0` single-stream `iperf3` termination plateaued at `299–303 Mbps` RX / `286–291 Mbps` TX regardless of pinning `IRQ 24` to `CPU0`, `CPU1`, or `CPU2` (`411k/412k` pkts, `0` drops/errors). Single-stream TCP termination is CPU-bound on one VPE, not limited by the GbE switch.
- **Action / Metric:** Re-measure **forwarded** multi-stream throughput (`lan2 <-> pppoe-wan`) with `packet_steering='0'` vs `'1'`/`'2'` (steering across VPEs) and inspect `ethtool -k eth0` offloads during live FTTH testing. Keep `packet_steering='0'` + `rps_cpus=0` unless live profiling shows `CPU1` pinned at `100% si` with idle VPEs and no regression in CAKE jitter.

---

## 5. Wi-Fi Driver Feature & Correctness Gaps (`WIFI-01`..`WIFI-05`)

> `WIFI-01` is detailed in Section 1 above. Below are `WIFI-02`..`WIFI-05` for [`rtl8812fe_mac80211.c`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c) (and [`rtl8812fe_rx.c`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.c)).

### `WIFI-02` — `rtl8812fe` Real `PHYSTS` / RSSI / RX Rate Reporting
- **Current gap:**
  - `B_RCR_ACCEPT_BASE` (`rtl8812fe_mac80211.c:160`) omits `BIT(28)` (`BIT_APP_PHYSTS`), so hardware does not append PHY status blocks.
  - [`rtl8812fe_rx.c:8-26`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.c) parses only `length`, `drv_info`, `shift`, `crc_error`, and `icv_error` — ignoring `physt` (`dw[0] BIT(26)`), `rx_rate` (`dw[3] & 0x7f`), `c2h` (`dw[2] BIT(28)`), and PHYSTS payload bytes.
  - `deliver_rx_frame()` (`rtl8812fe_mac80211.c:889-890`) hardcodes `rxs->rate_idx = 0; rxs->signal = -60;`.
- **Minimal fix path:** Enable `BIT_APP_PHYSTS` in `R_RCR` (and filter `C2H` packets so FW events aren't delivered as 802.11 frames), extend `rtl8812fe_rx_completion` with `physt`, `rx_rate`, `c2h`, and `phy_info` pointer (mirroring [`rtl8192fe/src/dma.c:1033-1140`](../openwrt-port/package/kernel/rtl8192fe/src/dma.c)), and decode **8812F/Jaguar2-specific** PHYSTS RSSI/BW/MCS/LDPC/STBC from GPLv2 PHYDM reference (do not copy 8192F N-series page 0/1 blindly without verifying 8812F layout!).
- **Metric:** Passive scan and `iw dev <if> station dump` show distance-dependent RSSI (`dBm`), true `VHT-MCS`/`HT-MCS` + `40`/`80 MHz` RX rates, and zero bogus `C2H` frames.

### `WIFI-03` — `rtl8812fe` Real TX Status ACK Reporting
- **Current gap:** `reclaim_tx_ring()` (`rtl8812fe_mac80211.c:855-857`) unconditionally sets `info->flags |= IEEE80211_TX_STAT_ACK;` for **every** DMA-reclaimed frame. DMA ring advancement proves only FIFO submission, not an over-the-air peer ACK — this misleads `mac80211` Minstrel rate control, masks dead clients, and misreports retries.
- **Minimal fix path (2 steps):**
  1. Match [`rtl8192fe/src/dma.c:21-49,1007-1018`](../openwrt-port/package/kernel/rtl8192fe/src/dma.c): stop forging `IEEE80211_TX_STAT_ACK` by default (use `ieee80211_free_txskb()` or clear ACK flag), gating any join-handshake A/B workaround behind a default-off module param with a `debugfs` counter.
  2. Wire real per-frame TX report (`CCX`/`TX_RPT` via `C2H` on `rtl8812Ffw.bin` `v3.6` — verify FW support first) carrying true ACK/fail, retry count, and final rate into `ieee80211_tx_status_irqsafe()` / `ieee80211_tx_status_ext()`.
- **Metric:** Unreachable peer TX shows `tx failed` / no synthetic ACK; reachable peer shows realistic retry/rate adaptation in `station dump`.

### `WIFI-04` — `rtl8812fe` `AMPDU` Aggregation
- **Current gap:** `init_band_5g()` (`rtl8812fe_mac80211.c:1798-1807`) already advertises `ht_cap.ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K` and VHT `MAX_A_MPDU_LENGTH_EXPONENT_SHIFT = 3`, **yet**:
  - `r8812f_setup_wiphy()` (`lines 1829-1831`) never calls `ieee80211_hw_set(hw, AMPDU_AGGREGATION)`.
  - `r8812f_ops` (`lines 1644-1664`) omits `.ampdu_action`.
  - `r8812f_tx()` (`lines 1068-1074`) never sets `AGG_EN`, `AMPDU_DENSITY`, or `MAX_AGG_NUM` in `TXDESC` `dw[2]`/`dw[3]`, and omits `macid` in `dw[1]` (`line 1072`).
- **Prerequisite:** Replace hardcoded `rsta->macid = 1U` (`line 1578`) with a `macid` bitmap (matching `rtl8192fe/src/main.c:704-738`) so multi-STA Block-Ack sessions don't collide.
- **Minimal fix path:** Mirror `rtl92fe_ampdu_action()` (`main.c:767-828`) and `TXDESC` aggregate fields (`dma.c:748-753,813-824`), adjusting `dw[2]`/`dw[3]` offsets and `REG_AMPDU_MAX_TIME`/`REG_AMPDU_MAX_LENGTH`/`REG_MAX_AGGR_NUM` against `8812F` V1 HALMAC definitions.
- **Metric:** `ADDBA` succeeds in `iw station dump` / packet capture and single-stream 5 GHz TCP `iperf3` jumps substantially over non-aggregated baseline (while keeping TX stalls and `bcn_err` at `0`).

### `WIFI-05` — `rtl8812fe` `wiphy->n_addresses = 2` (Concurrent AP+STA) + Related Multi-VIF Gaps
- **Current gap:**
  - `r8812f_combs` (`rtl8812fe_mac80211.c:315-324`) declares `max_interfaces = 2` (`1 AP + 1 STA`), and `r8812f_add_interface()` (`lines 1421-1427`) maps `AP -> port 0` (`R_MACID`) and `STA -> port 1` (`R_MACID1`).
  - **Missing:** `r8812f_setup_wiphy()` (`lines 1812-1827`) only calls `SET_IEEE80211_PERM_ADDR(hw, p->mac_addr)` (single `mac_addr[ETH_ALEN]` at `line 244`) and never sets `hw->wiphy->n_addresses = R8812F_MAX_VIFS;` or `hw->wiphy->addresses`.
- **Related multi-VIF / parity gaps spotted in the same read-only audit of `rtl8812fe_mac80211.c`:**
  1. `r8812f_sta_add()` (`line 1578`) hardcodes `rsta->macid = 1U` (single-client collision if `>1` STA associates).
  2. `r8812f_tx()` (`line 1072`) writes `qsel << 8` to `dw[1]` without `macid` (`dw[1][6:0]`).
  3. `r8812f_get_tsf()` / `set_tsf()` / `reset_tsf()` (`lines 1606-1642`) ignore `vif` and touch port 0 `R_TSFTR` only (no `R_TSFTR1` for port 1).
  4. `r8812f_conf_tx()` (`lines 1594-1604`) is a no-op stub (no EDCA register programming).
  5. `r8812f_add_interface()` (`line 1405`) rejects `AP_VLAN` (`-EOPNOTSUPP`), and `debugfs` telemetry is absent ([5 GHz Setup](WIFI5_SETUP.md)).
- **Minimal fix path for `WIFI-05`:** Change `p->mac_addr[ETH_ALEN]` to `p->mac_addrs[R8812F_MAX_VIFS][ETH_ALEN] __aligned(2)`, derive `mac_addrs[1]` locally (`|= 0x02`, `^= 0x01`), and set `hw->wiphy->n_addresses = R8812F_MAX_VIFS; hw->wiphy->addresses = (struct mac_address *)p->mac_addrs;` mirroring [`rtl8192fe/src/main.c:1038-1048,1123-1124`](../openwrt-port/package/kernel/rtl8192fe/src/main.c). Follow up with the `macid` bitmap, per-VIF TSF, and `MBIDCAM` / `BIT_ENMBID` checks before claiming concurrent AP+STA support.
- **Metric:** `iw phy phy1 info` reports 2 available MAC addresses; bringing up AP (`port 0`) + STA (`port 1`) simultaneously on one channel works with distinct BSSID/MAC addresses and zero `cfg80211` warnings.

---

## 6. Flash Footprint & Wear Hygiene (`FLS-01`..`FLS-02`)

`HG323DAC` uses a `128 MiB` `FM25S01A` SLC SPI-NAND (`2048 B` page, `64 B` OOB, `128 KiB` erase block, `BCH-6/512B`). `mtd4` (`kernel`) is capped at **`5 MiB`** (`check-size` in [`scripts/apply-port.sh:41`](../scripts/apply-port.sh)) and `mtd5` (`ubi`, `109 MiB` / `872` PEBs, `20` reserved BBT blocks) holds SquashFS `ubi0_0` + UBIFS `ubi0_1` `/overlay` ([Hardware Notes](HARDWARE_NOTES.md), [Phase 3](PHASE3_VERIFIED.md)).

### `FLS-01` — `rootfs` & `kernel` Sizes Across Editions
| Config / Build | Pkgs | `kernel` | `root` (SquashFS) | `sysupgrade.bin` | Free `/overlay` | Source |
|---|---:|---:|---:|---:|---:|---|
| Phase 3 base router (`1eecd44`) | `83` | `3,478,027 B` (`3.32 MiB`) | `2,883,588 B` (`2.75 MiB`) | `6,369,553 B` (`6.07 MiB`) | `85.7M` / `90.4M` | [Phase 3](PHASE3_VERIFIED.md) |
| Phase 4 router (+ `oamd`/`pon-track`) | `85` | `3,500,643 B` (`3.34 MiB`) | `2,883,588 B` (`2.75 MiB`) | `6,390,033 B` (`6.09 MiB`) | — | [Phase 4](PHASE4_VERIFIED.md) |
| Phase 5 `gui-router` (`95abe8e`) | `133` | `3,521,395 B` (`3.36 MiB`) | `4,718,596 B` (`4.50 MiB`) | `8,253,713 B` (`7.9 MiB`) | `83.9M` / `88.5M` | [Phase 5](PHASE5_VERIFIED.md) |
| `wifi24-test` baked `=y` (`51683298213`) | — | *unrecorded* | *unrecorded* | `8.5 MiB` | `83.3 MiB` | [`TASK.md`](../TASK.md) |
| `wifi5-test` (`51688520661`, `51698687333`) | — | *unrecorded* | *unrecorded* | `8.5 MiB` (`rtl8812fe` `25K`) | — | [`TASK.md`](../TASK.md) |
| `minimal-onu`, `wired-router` (`51683353432`) | *TBD* | *unrecorded* | *unrecorded* | *unrecorded* | — | Record next release |
| `wifi24-router`, `dualband-router` | *TBD* | *unrecorded* | *unrecorded* | *unrecorded* | — | Record next release |

- **Trimming levers (low effort, measurable):**
  1. Log exact `kernel`, `root`, and `.manifest` package count inside `GITHUB_STEP_SUMMARY` for every edition (`weekly-release.yml` + `build-initramfs.yml`) to catch creep toward `kernel = 5 MiB`.
  2. Keep `kmod-rtl8812fe` as `=m` on tight kernels if needed ([5 GHz Plan](PHASE6_RTL8812FR_PLAN.md)); audit `-DCONFIG_MAC80211_MESH` in [`rtl8192fe/Makefile:37`](../openwrt-port/package/kernel/rtl8192fe/Makefile) and [`rtl8812fe/Makefile:36`](../openwrt-port/package/kernel/rtl8812fe/Makefile) (removable if `PACKAGE_MAC80211_MESH` stays off), plus `MAC80211_DEBUGFS` ([Wi-Fi Research](PHASE6_WIFI_RESEARCH.md)).
  3. If `CI-02` validates BusyBox `i2c*`, dropping `i2c-tools` + `libi2c` saves small rootfs space across all editions.

### `FLS-02` — `UBIFS` (Not `jffs2`) Wear Hygiene
- **Filesystem clarification:** `HG323DAC` runs read-only **SquashFS** (`ubi0_0`) + read-write **UBIFS** (`ubi0_1`) on top of **UBI** (`mtd5`), **not** `jffs2`. UBI handles wear leveling and bad-block relocation across `872` PEBs (`max_ec=1`, `0` bad PEBs at Phase 3 baseline, [Phase 3](PHASE3_VERIFIED.md)).
- **Current hygiene (already clean):**
  - `ubihealthd` enabled (`ubi-utils`, [Phase 5](PHASE5_VERIFIED.md)).
  - `chrony` `driftfile` sits on `/var/run/chrony/chrony.drift` (RAM, [`99-hg323dac:179`](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac)).
  - `mosquitto` sets `persistence false`, `autosave_interval 0`, `log_dest syslog` (RAM-only, `99-hg323dac:241-243`).
  - `hg323dac-tidy` keeps cooldown state in RAM (`hg323dac_tidy.c:4`).
  - `vm.dirty_writeback_centisecs=1500` / `dirty_expire_centisecs=3000` (`99-hg323dac.conf:4-5`).
  - `mtd0` (`boot`) and `mtd3` (`config`) are marked `read-only;` in DTS (`rtl9607_netlink_hg323dac-v41.dts:168,186`); `mtd1`/`mtd2` (`env`/`env2`) untouched by OpenWrt runtime.
- **Audit / monitoring checklist:**
  - Verify live `/etc/config/system` logs to RAM ring (`log_type 'circular'`, no `log_file` on `/overlay`).
  - Periodically inspect `ubinfo -a` (`max_ec`, `bad_peb_count`) and `/sys/class/mtd/mtd*/ecc_failures` / `corrected_bits` during monthly checks (alert if `bad_peb_count > 0` or `max_ec` climbs rapidly outside `sysupgrade`).
  - If users later enable `collectd`, persistent `mosquitto`, or `adblock`/banIP lists, route volatile state to `/tmp` (RAM) rather than `/overlay`.
