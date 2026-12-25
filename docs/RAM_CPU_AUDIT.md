# HG323DAC dualband-router RAM, CPU and flash audit

**Do NOT apply until VHT80 & FTTH PPPoE pass.** This is a host-side review of `60fe22f`. Keep the HT20 reference image, optical TX off by default, PON isolated from LAN and protected partitions untouched. No tuning has been applied.

The connected snapshot leaves **28.49 MiB above the proposed 30 MiB soak floor**. Halving both radios' RX buffers by count would release only 0.376 MiB of requested storage and halve burst capacity. Keep the rings intact. Measure IRQ distribution and forwarding under CAKE first.

## Evidence and limits

| Reading | Supplied operating baseline | [Recorded dual-band test](PHASE6_RTL8812FR_TESTING.md) at `c5b7170` (`51764950633`) |
|---|---:|---:|
| Physical DDR2 / Linux MemTotal | 128 MiB / 115632 kB (112.92 MiB) | Total unreported in this test |
| MemAvailable idle | 65372 kB (63.84 MiB) | 64692 kB (63.18 MiB) |
| MemAvailable with client | 59892 kB (58.49 MiB) | 60392 kB (58.98 MiB, dual-band + LuCI) |
| Idle to connected decrease | 5480 kB (5.35 MiB) | 4300 kB (4.20 MiB) |
| Die temperature / sysupgrade | 49–54 °C / 8.5 MiB | 54 °C / 8.5 MiB |

In `51764950633`, `/proc/interrupts` recorded `eth0` on `CPU1` while **both** `rtl8192fe` (`75,617`) and `rtl8812fe` (`64,344`) ran on `CPU0`. 5 GHz `VHT80` CH 36 (`OnePlus-Pad`, `192.168.5.203`) reached `866.7 MBit/s VHT-MCS 9 80MHz short GI VHT-NSS 2` (`bcn_ok=11995`, `bcn_err=67`, `rx_ok=35850 rx_err=0`, `tx_ok=12752`, `rx_drop_misc=520`, `last_rx_rssi=0`, `last_rx_bw=20`, `last_data_dw4=0x0400843f`, `last_data_dw5=0x03000050`), with `iperf3 -P 4 -t 10` UL `18.1 Mbps` sent / `3.57 Mbps` received (`0.00 Bytes` stalled seconds, `21.6 MB` sent / `6.25 MB` rcvd) and DL flat `4.61 Mbps` (`1.05 Mbps × 4`). 2.4 GHz `HT20` CH 6 (`realme-GT-5G`, `192.168.5.130`) passed `96.3 MB` (`45.1 MB` RX / `51.2 MB` TX) in 59 s (`117.0 MBit/s` RX MCS 14, `last_data_tx_rate=0x13`, `rx_ok=45548 rx_err=0 rx_rdu=8`, `bcn_ok=12002 bcn_err=0`, `tx_bd_err=0`, `tx_stall=0`, 1 `agg-tx.c:626` warning).

Linux reports these kB values in KiB. The two idle readings differ by 988 KiB. Keep the runs separate. Neither difference isolates a client's memory cost. The 15.08 MiB physical-to-Linux gap includes two 1 MiB PBO windows in the [board DTS](../openwrt-port/target/linux/realtek/dts/rtl9607_netlink_hg323dac-v41.dts). Preserve both. A boot memory map is needed to attribute the balance.

Release gates for the unchanged baseline follow the [Wi-Fi tests](PHASE6_RTL8812FR_TESTING.md) and [FTTH checklist](LIVE_FTTH_CHECKLIST.md).

1. Verify actual VHT80 width, repeatable joins, leases and two-way throughput against HT20 with both APs active. Require stable beacons and no stalls across cold starts, restart and a 30-minute closed-case soak. The earlier 15-second VHT80 sample gained 19 RX and 7 TX completions. That does not establish sustained goodput.
2. Require operator-confirmed EPON registration, PPPoE on VLAN 202, IPv4 routing, IPv6 delegation, dual-stack DNS, time sync, reconnect and bidirectional CAKE counters under load. Keep the two validations independent. Repeat the combined load before accepting a candidate.

## What the image requests

The [profile](../openwrt-port/config/hg323dac-dualband-router.config) selects 40 packages explicitly. Dependencies and target defaults expand that list. The recorded test confirms the two Wi-Fi modules, wpad, regulatory database, ONU app, iw and iperf3. There is no complete current manifest, compressed build pair, per-process memory trace or matched CPU profile in this checkout. Exact deltas below are arithmetic on source constants or supplied readings. Performance targets are proposed acceptance criteria, never measured savings.

| Group | Explicit selections | Where to account for them |
|---|---|---|
| Board, storage and tools (7) | `ethtool`, `uboot-envtools`, `kmod-gpio-button-hotplug`, `mtd`, `ubi-utils`, `iperf3`, `i2c-tools` | CLI files cost flash even when idle. Retain NAND health monitoring and recovery tools. |
| Local utilities (3) | `oamd`, `pon-track`, `hg323dac-tidy` | [OAM startup](../openwrt-port/package/oamd/files/oamd.init) depends on device, mode and provisioning. Count [pon-track](../openwrt-port/package/utils/pon-track/src/pon_track.c) when invoked and [tidy](../openwrt-port/package/utils/hg323dac-tidy/src/hg323dac_tidy.c) every 15 minutes. |
| Routing (8) | `firewall4`, `luci-app-firewall`, `dnsmasq`, `odhcp6c`, `odhcpd-ipv6only`, `ppp`, `ppp-mod-pppoe`, `libmnl` | Include active PPP, conntrack slab and queued packets during WAN load. |
| Management (8) | `luci-mod-admin-full`, `luci-theme-bootstrap`, `luci-proto-ppp`, `luci-proto-ipv6`, `rpcd-mod-rrdns`, `uhttpd`, `uhttpd-mod-ubus`, `luci-app-onu` | Include rpcd from the dependency set. Compare idle, dashboard refresh and post-session memory. |
| QoS, DNS and time (6) | `sqm-scripts`, `kmod-sched-cake`, `luci-app-sqm`, `https-dns-proxy`, `luci-app-https-dns-proxy`, `chrony` | Count DNS workers and chronyd separately. CAKE consumes kernel CPU and queue memory when attached. |
| Radio stack (8) | `kmod-cfg80211`, `kmod-mac80211`, `kmod-rtl8192fe`, `kmod-rtl8812fe`, `wireless-regdb`, `rtl8192fu-firmware`, `wpad-basic-mbedtls`, `iw` | Include wpad processes, module text, DMA storage and transient packet queues. |

[Port staging](../scripts/apply-port.sh) selects the 5 GHz overlay for this profile despite the older staging comment. The [2.4 GHz](../openwrt-port/package/kernel/rtl8192fe/Makefile) and [5 GHz](../openwrt-port/package/kernel/rtl8812fe/Makefile) packages install loadable modules. The profile excludes both Mosquitto variants, its app and WebSockets options. Conditional setup code in [first-boot defaults](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac) does not install a broker. Budget **0 MiB, 0 CPU%, 0 flash bytes saved** by removing an already absent broker. Verify the resolved manifest before attributing any package delta.

## Ranked experiments after both gates

Rank balances probable benefit, reversibility and failure cost. CPU targets are percentage points (pp) of a single logical CPU at matched goodput. A target is the minimum gain worth pursuing. Measure the actual delta even when negative. Each file link points to the proposed edit location. Shared defaults require a profile guard and a separate check on upgrades retaining existing settings.

| Rank | Experiment | Impact or decision threshold | Risk and rejection condition | Exact file to change |
|---|---|---|---|---|
| 1 | Split radio IRQs while retaining the eth0 policy | Target ≥5 pp lower peak VPE busy time or ≥5 Mbps more forwarding. No additional daemon | Medium. Reject ineffective masks, higher jitter or a hotter sibling | [10-hg323dac-irq](../openwrt-port/target/linux/realtek/base-files/etc/hotplug.d/net/10-hg323dac-irq) and [hg323dac-tune](../openwrt-port/target/linux/realtek/base-files/etc/init.d/hg323dac-tune) |
| 2 | Profile SQM at 90000 kbit/s each way. Compare a simpler CAKE policy only if CPU-bound | Target ≥5 pp at equal shaped rates. Record queue memory in KiB | Medium. Reject increased loaded latency, poor flow fairness or bypass | [99-hg323dac](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac) |
| 3 | Move 5 GHz RX and TX reclaim to budgeted NAPI if workers stall | Target ≥10 Mbps on LAN or ≥5 pp aggregate CPU reduction at fixed traffic | High. Reject lost wakeups, starvation or stop/start races | [rtl8812fe_mac80211.c](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c) |
| 4 | Reduce parallel LuCI requests if uhttpd and rpcd peak together | Target ≥1 MiB less peak proportional memory. Keep both services | Medium. Reject dashboard timeouts or management lockout | [99-hg323dac](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac) for uhttpd request limits |
| 5 | Trial DoH client limit 64 → 32 while keeping both resolvers | 32 fewer allowed clients per effective limit. Target ≥0.5 MiB less under DNS bursts, no guaranteed idle gain | Medium. Reject timeouts or degraded failover over either family | [99-hg323dac](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac) |
| 6 | Omit iperf3 only in a future size-constrained release with external endpoints | 0 idle process MiB if inactive. Require ≥64 KiB compressed reduction to justify losing local diagnostics | Low for forwarding, medium for field tests. Retain in validation builds | [hg323dac-dualband-router.config](../openwrt-port/config/hg323dac-dualband-router.config) |
| 7 | Reduce Chrony client accounting cap 65536 → 32768 | Exactly 32 KiB lower cap, possibly 0 resident bytes saved | Low benefit. Reject lost client tracking or sync regression | [99-hg323dac](../openwrt-port/target/linux/realtek/base-files/etc/uci-defaults/99-hg323dac) |
| 8 | Halve RX depth on one radio at a time, only under confirmed pressure | 197120 B less requested per radio | High. Reject descriptor exhaustion, drops or lower VHT80 goodput | [rtl8812fe_rx.h](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.h) or [rtl8192fe.h](../openwrt-port/package/kernel/rtl8192fe/src/rtl8192fe.h) |
| 9 | Halve TX depth, last ring experiment | Just 15360 B (5 GHz) or 13824 B (2.4 GHz) fewer descriptors | High. Reject earlier queue stops, drops or beacon regressions | [rtl8812fe_mac80211.c](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c) or [rtl8192fe.h](../openwrt-port/package/kernel/rtl8192fe/src/rtl8192fe.h) |
| 10 | Release-only DEBUG_FS removal after replacing all consumers | 0 bankable savings today. Measure kernel bytes, module bytes and boot MiB separately | Critical. Blocked by optical initialization and health reporting | [Profile](../openwrt-port/config/hg323dac-dualband-router.config) and [target configuration generator](../scripts/patch-openwrt-board.py) if forced by target |

## CPU placement and packet processing

[Boot evidence](PHASE1_BOOT_VERIFIED.md) shows two groups of two VPEs, CPU0–CPU3. Check online CPUs and sibling masks for the running build. Use Linux IRQ 24 for eth0, 30 for rtl8192fe (supplied) and [31 for rtl8812fe](PHASE6_RTL8812FR_BRINGUP.md) as lookup hints only. Match active handlers in `/proc/interrupts`. Both radio drivers request shared lines. Skip a line if moving it affects unrelated devices. Recheck effective affinity and counter deltas after AP restart.

- Baseline at boot and hotplug pins eth0 to CPU1 (mask 2), disables RX steering on queue 0 and leaves Wi-Fi unmanaged. Global packet steering is off. The hotplug script currently exits for any other interface. Handle late radio registration there and test the boot path separately.
- If only CPU0 and CPU1 are online, keep eth0 on CPU1 and test both radios on CPU0 (mask 1), then move the lighter radio to CPU1. With four VPEs, test 5 GHz on a separate physical core from eth0, for example CPU2 (4), with 2.4 GHz on CPU0 (1) or CPU3 (8) in separate trials. Confirm topology first.
- irqbalance is not selected. Avoid competing writers and added resident cost. The earlier local TCP spread was only 299–303 Mbps RX and 286–291 Mbps TX across affinity choices. Use forwarded traffic for decisions.
- Profile raw PPPoE and then `layer_cake.qos` with overhead 44 and host isolation. Keep software and hardware flow offload off in both trials. Check `tc -s qdisc show` on WAN and ingress redirect for backlog, marks, drops and memory. A 90 Mbps shaper setting is no promise of 90 Mbps application payload.

The [5 GHz ISR and worker](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c) mask and acknowledge interrupts, schedule beacon work separately, then use `rx_work` to drain up to 128 entries, reclaim six TX queues and rearm interrupts. RX copies each accepted frame to a new skb and calls `ieee80211_rx_irqsafe`. Compare worker delay and copy cost with NET_RX softirq time. A lower worker count alone can hide a shift into softirq.

Use [2.4 GHz DMA](../openwrt-port/package/kernel/rtl8192fe/src/dma.c) as the NAPI reference. Keep sleeping operations and beacon work outside polling. Bound RX by the supplied budget, handle zero-budget TX completion, reschedule on exhaustion and rearm only after successful completion while started. Preserve DMA synchronization and test shutdown during load. Keep the RX copy initially so the experiment isolates scheduling.

## DMA accounting and VHT80

[2.4 GHz descriptor definitions](../openwrt-port/package/kernel/rtl8192fe/src/reg.h) and [5 GHz wire structures](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_proto.h) give the following exact byte requests for the data rings.

| Component | 2.4 GHz | 5 GHz |
|---|---:|---:|
| RX mapped capacity, 128 × 3072 B | 393216 | 393216 |
| RX descriptors, 128 × 8 B | 1024 | 1024 |
| TX buffer descriptors, 6 × 64 × 32 B | 12288 | 12288 |
| TX descriptors, 384 × 40 or 48 B | 15360 | 18432 |
| Total bytes | 421888 | 424960 |

Together these account for 846848 B (0.808 MiB) before skb headers, alignment, allocator rounding, driver arrays, beacon storage, packets in flight and upper-layer queues. Coherent allocations can still occupy whole pages after shrinking. Halving RX removes 64 × (3072 + 8) B per radio. Halving TX removes 192 descriptor pairs per radio. Keep powers of two for index masks. On 5 GHz, reserving one empty slot leaves only 31 usable entries per queue at depth 32 versus 63 today.

The 5 GHz four-slot TXBD stride stays 32 B even when only descriptor and payload slots are populated. The device page count is `ceil((48 + frame_bytes) / 128)`. A 1500 B frame consumes 13 device pages. The [firmware chunk](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_hw.h) plus [reserved-page descriptor](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_txpage.h) requests a separate 8240 B buffer (65 device pages). These units differ from Linux allocation pages. VHT80 changes possible arrival and drain rates without resizing rings. A burst can exhaust descriptors before reclaim catches up.

Compare queue occupancy, full-ring drops, DMA mapping failures and RX descriptor unavailable (RDU) events by width. The [current stats](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_debugfs.c) expose rx_ok, rx_err, tx_ok, bcn_ok and bcn_err when available. They lack dedicated cumulative RDU and ring-full totals. Add those counters at the ISR and drop paths in the 5 GHz driver before testing smaller rings. Never infer zero events from a single register snapshot or treat reclaim as a peer ACK.

## Release constraints

- Keep DEBUG_FS enabled for development and the current release path. The profile disables debug information separately. Check the resolved kernel `.config` for `CONFIG_DEBUG_FS` after any OpenWrt `CONFIG_KERNEL_DEBUG_FS` change. The [5 GHz Kbuild](../openwrt-port/package/kernel/rtl8812fe/src/Kbuild) gates telemetry on it. More importantly, [GN25L95](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c) exposes the RAM calibration endpoint used by [BOSA startup](../openwrt-port/target/linux/realtek/base-files/etc/init.d/hg323dac-bosa) through debugfs. The [PON driver](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c) also supplies status and mode controls to boot tuning, pon-track, [maintenance](../openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-maint) and [PON checks](../openwrt-port/target/linux/realtek/base-files/usr/sbin/hg323dac-pon-check). Require equivalent restricted interfaces, safe failure, cold boot and recovery tests before considering removal.
- Preserve the [sysctl defaults](../openwrt-port/target/linux/realtek/base-files/etc/sysctl.d/99-hg323dac.conf). The 4096 KiB free watermark and 1 MiB socket maxima are policy settings. They do not represent reclaimable allocations. Tidy's low and critical thresholds are 8192 and 5120 KiB. Investigate sustained decline long before these thresholds. Keep both DoH endpoints, LAN time service and Chrony's three-source minimum. The existing defaults already disable sysntpd when Chrony is present.
- **FXS (IC12, MaxLinear SLLU4) remains explicitly deferred as last of last priority** under the [project plan](../TASK.md) (SIP/VoIP over LAN/Wi-Fi QoS is documented in [`VOIP_SIP_SETUP.md`](VOIP_SIP_SETUP.md)). No telephony memory allowance or service addition belongs in this release.

## Measuring a candidate

1. Use the same source, feed revisions, toolchain, build timestamp and staged inputs. Change one variable. Compare resolved configurations and sorted manifests. Record byte counts of the compressed kernel, SquashFS and final sysupgrade separately with `wc -c`. Report baseline minus candidate for each. Padding can hide reductions. Do not sum archive and constituent savings. The [image recipe](../scripts/apply-port.sh) specifies 5 MiB kernel and 109 MiB image limits. Verify kernel headroom independently of the 8.5 MiB archive.
2. Alternate baseline and candidate for three matched pairs with identical clients, channels, ambient conditions and offered load. Sample after boot, idle, association, then every 5 seconds during a 30-minute run and five minutes after traffic stops. Include both directions of single and parallel streams between external endpoints, loaded ping, DNS bursts and repeated dashboard refresh. Keep the router out of the traffic generator role.
3. Track MemAvailable minimum and median, Slab, SUnreclaim, Shmem, AnonPages, page scans, conntrack count and temperature. Sum Pss per service across processes in `/proc/<pid>/smaps_rollup` or `smaps`. If unavailable label VmRSS as an upper estimate per process and avoid summing shared mappings. Report candidate minus baseline available MiB separately from baseline minus candidate PSS. Do not add them.
4. Use successive per-CPU `/proc/stat` samples. Busy percent is 100 × change in user, nice, system, IRQ, softirq and steal ticks combined divided by change in total ticks through steal. Compare sum and busiest VPE. Report IRQ/s from `/proc/interrupts`, NET_RX and NET_TX events from `/proc/softirqs`, and drops and time squeeze from `/proc/net/softnet_stat`. Event counts alone cannot establish CPU time.
5. Record median paired differences and ranges in MiB, Mbps, CPU pp, loaded p95 latency and compressed bytes. Retain only reproducible gains above run-to-run variation with sustained available RAM ≥30 MiB per the [backlog](OPTIMIZATION_BACKLOG.md). Reject any new stalls, reclaim thrash, thermal regression, beacon errors, WAN instability or functional loss. Restore prior settings or the verified reference image and repeat the baseline. For line failures follow the FTTH rollback checklist. Share aggregate counters only.
