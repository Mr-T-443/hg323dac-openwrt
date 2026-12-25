# Optimization & Audit Backlog — Netlink / V-SOL `HG323DAC` (HW V4.1)

Prioritized, measurable, evidence-backed backlog from the audit at `19c0ca5`, with Wi-Fi progress through `7508a3b` (`realtek/rtl960x`, OpenWrt snapshot `b4e9ce1`, Linux `6.18.68`, `mips_24kc_musl` BE). **No code, config, workflow, or live-hardware changes are made by this document.**

> **Guardrails:** Keep optical TX strictly OFF by default (`laser=0`, `gpio0-2` high, `gpio0-4` high), never erase/write `mtd0`–`mtd3`, keep `pcie0` disabled in the default DTS until M6 passes, preserve zero OpenSSL / zero Python / zero `fw3` / zero USB / zero VoIP invariants on release editions, and keep unit-specific calibration/firmware blobs outside git.

**Related:** [Task Tracker](../TASK.md) · [CI Build Speed](CI_BUILD_SPEED.md) · [Hardware Notes](HARDWARE_NOTES.md) · [Phase 1 Boot](PHASE1_BOOT_VERIFIED.md) · [Phase 3 Persistent NAND](PHASE3_VERIFIED.md) · [Phase 5 Verification](PHASE5_VERIFIED.md) · [Phase 6 2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md) · [Phase 6 5 GHz Bring-Up](PHASE6_RTL8812FR_BRINGUP.md) · [Phase 6 5 GHz Plan](PHASE6_RTL8812FR_PLAN.md) · [Phase 6 Wi-Fi Research](PHASE6_WIFI_RESEARCH.md) · [2.4 GHz Setup](WIFI24_SETUP.md) · [5 GHz Setup](WIFI5_SETUP.md) · [Installation](INSTALLATION.md) · [`tools/bench_wifi.sh`](../tools/bench_wifi.sh)

---

## Priority Matrix

| ID | Area | Summary | Priority | Status | Primary Gate / Metric |
|---|---|---|---|---|---|
| `WIFI-01` | 2.4 GHz cold start | Skip power-gated reads during reset and TX drain | **P1** | Merged `890c38a` | Three cold boots, first start succeeds each time |
| `WIFI-05` | 5 GHz channel width and concurrency | Four-segment TXBD, primary channel and TX fallback | **P1** | Merged `1c1ad13`, `0efb173`. AP+STA open | Retest HT40+ and VHT80 against HT20 |
| `RAM-01` | System RAM | `~63 MiB` `MemAvailable` budget under full dual-band + router stack | **P1** | Pending M6 soak | 15–30 min dual-band + SQM/DoH/`chrony`/LuCI soak |
| `CPU-01` | SMP / IRQ | 4-VPE IRQ affinity (`eth0` vs `rtl8192fe` vs `rtl8812fe`) | **P1** | `eth0` pinned; Wi-Fi unpinned | `/proc/interrupts` spread across distinct cores |
| `WIFI-02` | 5 GHz RX metadata & `debugfs` | `PHYSTS` signal, rate, width + `stats` | **P2** | Merged `6422c56`, `cc55343` (`60fe22f`) | Verify RSSI, RX rates & `stats` live |
| `WIFI-03` | TX status on both radios | Join ACK workaround and TX rate reporting | **P2** | Merged `1c1ad13`, `0efb173`. Hardware ACKs open | Compare reachable and unreachable peers |
| `WIFI-04` | TX throughput on both radios | HT rate seed and AMPDU retry on 2.4 GHz | **P2** | Merged `2babc06`. 5 GHz aggregation open | Measure both directions and verify Block Ack |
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

## 1. Cold start on 2.4 GHz (`WIFI-01`)

**Merged in `890c38a`.** The first radio start sometimes hit `power_off TX drain timeout (0x05f8=0xeaeaeaea)`. A power-gated read of `SYS_FUNC_EN` can look like an active MAC. In [rtl8192fe firmware handling](../openwrt-port/package/kernel/rtl8192fe/src/fw.c), `rtl92fe_reset_dirty_hw()` now skips the dirty reset on `0xeaea`. The TX drain helper stops waiting on `0xeaeaeaea` and allows shutdown to finish. All-ones reads and an offline PCIe channel still signal an I/O error.

**Pending on CI image `51759454801`.** Check three consecutive cold power cycles. Require first-attempt `phy0` startup each time, no TX drain timeout in `dmesg` and `drain_tmo=0` in debugfs. Repeat joins after a warm radio restart and a soft reboot.

---

## 2. CI Build Speed & Packaging (`CI-01`..`CI-03`)

### `CI-01` — Dropping `build_dir/host` (`3.8G`) + `build_dir/hostpkg` (`698M`) from `hg323-tc-v1`
- **Evidence ([`CI_BUILD_SPEED.md`](CI_BUILD_SPEED.md), run `51698687333` & `c5b7170`):** `hg323-tc-v1` restored `1,388,960,608 B` (`1.39 GB` / `~1.29 GiB`) in **`36s`**. Exact `du -sh` telemetry (`c5b7170`): `build_dir/host=3.8G`, `build_dir/hostpkg=698M`, `staging_dir/host=1.2G`, `staging_dir/hostpkg=83M`, `staging_dir/toolchain=312M`, `dl=1.5G`, `.ccache=513M`. Total repo cache after pruning: `6,281,355,132 B` (`~5.85 GiB` of `10 GB` quota).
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
| Dual-band `c5b7170` (`51764950633`) + LuCI loaded | `60,392 kB` load / `64,692 kB` idle | `54.0 °C` | [Testing](PHASE6_RTL8812FR_TESTING.md#dual-band-live-proof) |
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
  - `rtl8192fe` (`pcie1`, `10ec:818c`): live **`GIC 57`** ([2.4 GHz Bring-Up](PHASE6_RTL8192FR_BRINGUP.md)) — **currently unpinned**; on `c5b7170` (`51764950633`), **`75,617` IRQs on `CPU0`**.
  - `rtl8812fe` (`pcie0`, `10ec:f812`): repo DTS declares `GIC_SHARED 49` and live M3 logged Linux **`IRQ 31`** ([5 GHz Bring-Up](PHASE6_RTL8812FR_BRINGUP.md)); on `c5b7170` (`51764950633`), **`64,344` IRQs on `CPU0`** (both radios share `CPU0` while `eth0` stays on `CPU1`). **Currently unpinned.**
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

## 5. Wi-Fi progress and live tests (`WIFI-01`–`WIFI-05`)

**Verified on hardware (`c5b7170`, CI `51764950633`)** — Both bands ran simultaneously with LuCI loaded (`MemAvailable: 60392 kB` load / `64692 kB` idle, `54 °C`, `laser=0`). 5 GHz `VHT80` CH 36 (`OnePlus-Pad`, `192.168.5.203`) reached **`866.7 MBit/s VHT-MCS 9 80MHz short GI VHT-NSS 2`** (`bcn_ok=11995`, `bcn_err=67`, `rx_ok=35850 rx_err=0`, `tx_ok=12752`, `rx_drop_misc=520`, `last_rx_rssi=0`, `last_rx_bw=20`, `last_data_dw4=0x0400843f`, `last_data_dw5=0x03000050`), with `iperf3 -P 4 -t 10` UL `18.1 Mbps` sent / `3.57 Mbps` received (`0.00 Bytes` stalled seconds, `21.6 MB` sent / `6.25 MB` rcvd) and DL flat `4.61 Mbps` (`1.05 Mbps × 4` = `6 Mbps` OFDM fallback + no NAPI/A-MPDU + 64-slot ring without `stop_queue`). 2.4 GHz `HT20` CH 6 (`realme-GT-5G`, `192.168.5.130`) passed `96.3 MB` (`45.1 MB` RX / `51.2 MB` TX) in 59 s (`117.0 MBit/s` RX MCS 14, `last_data_tx_rate=0x13` MCS 7, `rx_ok=45548 rx_err=0 rx_rdu=8`, `bcn_ok=12002 bcn_err=0`, `tx_bd_err=0`, `tx_stall=0`, 1 `agg-tx.c:626` warning). Earlier on `7508a3b` (`51759454801`), 5 GHz `HT20` reached **`144.4 MBit/s MCS 15 short GI`**.

**Pending on hardware** — Fix 5 GHz H2C/RA (eliminate `6 Mbps` OFDM fallback ceiling), add NAPI + A-MPDU + `stop_queue`, spread Wi-Fi IRQs off `CPU0`, and run 15–30 min soak tests via [`tools/bench_wifi.sh`](../tools/bench_wifi.sh).

### `WIFI-02` — 5 GHz RX metadata

- **Merged** — `6422c56` added [`rtl8812fe_rx_meta()`](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.c), and `cc55343` (`60fe22f`) wired `PHYSTS` RX metadata into `rtl8812fe_mac80211.c` alongside read-only `/sys/kernel/debug/ieee80211/phy1/rtl8812fe/stats`.
- **Pending live check** — Confirm signal changes with distance and MCS/width match received traffic on the next CI image.

### `WIFI-03` — TX status and join ACKs

- **Merged** — `1c1ad13` enabled `bench_mgmt_ack_on_reclaim` by default on `rtl8192fe` for successful Open System authentication and association responses only. On `rtl8812fe`, `0efb173` updates the reported TX rate but still sets the ACK flag on DMA reclaim.
- **Open** — Both drivers need per-frame hardware reports for ACK, retries and final rate. Repeat joins on both bands. After implementing feedback, verify that an unreachable peer generates failures. DMA completion alone cannot establish over-the-air delivery.

### `WIFI-04` — HT rates and AMPDU

- **Merged** — `2babc06` sets `data_ht_seed_mcs=7` on `rtl8192fe` and enables hardware AMPDU retry; `8699aee` (`60fe22f`) added `retry_limit` / `ampdu_retry` `debugfs` knobs and host TX rate test [`tools/test_rtl8192fe_rates.c`](../tools/test_rtl8192fe_rates.c). Compare downlink throughput and retries at near and far positions. The seed is an initial rate.
- **Open** — `rtl8812fe` still needs per-station MAC IDs, `AMPDU_AGGREGATION`, `.ampdu_action` and TX descriptor aggregation fields. Verify Block Ack negotiation in a capture and compare throughput and stalls against the unaggregated baseline.

### `WIFI-05` — 5 GHz channel width and AP+STA

- **Merged** — `1c1ad13` enabled 4-segment TXBD (`BIT(12)`) and used `cur_pri_ch` for RX frequency. In `0efb173`, `pri_idx_from_chandef()` derives the primary 20/40 MHz indices for `txsc`. MAC bandwidth and `REG_DATA_SC` now agree with TX descriptor DW5 (`DATA_BW` and `DATA_SC`), with hardware TX fallback enabled for data.
- **Pending live fix & retest** — On `51759454801` (`7508a3b`), 5 GHz `HT20` reached **`144.4 MBit/s MCS 15 short GI`** (+11× TX bitrate jump), while `HT40+`/`VHT80` logged RX `+50` OK with TX invisible (root cause: `DW5` in `bcn_download_pkt` and management `tx_fill_desc`). After fixing those two paths, re-run `./tools/bench_wifi.sh ab-widths 10` on channel 36 (`HT20`, `HT40+`, `VHT80`) and return to `HT20` on regression.
- **Open** — Concurrent AP+STA on one radio still needs two distinct addresses (`wiphy->addresses`, `wiphy->n_addresses = 2`), per-peer MAC IDs in TX descriptors and per-port TSF handling. Check EDCA programming and address filtering. Verify both interfaces pass traffic together on one channel without cfg80211 warnings. The two-radio AP test exercises a different configuration.

### Dual-band `iperf3` test

Keep `laser=0` (verify with `./tools/bench_wifi.sh pon-safety`). You can automate sequential, simultaneous, width A/B, and CSV soak checks via [`tools/bench_wifi.sh`](../tools/bench_wifi.sh) (`iperf-seq`, `iperf-simul`, `ab-widths`, `soak`; add `--dry-run` to inspect SSH commands first), or run manually against a wired LAN host:

```sh
iperf3 -s -p 5201
iperf3 -s -p 5202
```

Start with HT20 on both bands. Run the 2.4 GHz pair first, then the 5 GHz pair. For simultaneous load, run the first command of each pair together on separate clients, then both reverse commands together.

```sh
# 2.4 GHz client
iperf3 -c "$WIRED_HOST" -p 5201 -t 30
iperf3 -c "$WIRED_HOST" -p 5201 -t 30 -R

# 5 GHz client
iperf3 -c "$WIRED_HOST" -p 5202 -t 30
iperf3 -c "$WIRED_HOST" -p 5202 -t 30 -R
```

Record per-band upload and download Mbps, combined Mbps under simultaneous load, retransmissions and actual width from `iw dev`. Repeat the 5 GHz comparison at each test width. For the HT20 soak use `-t 900` on both clients, recording `MemAvailable`, temperature, disconnects and beacon errors before and after.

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
