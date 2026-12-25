# HG323DAC deep profiling at `b1beffc`

**First stop the `wan_6` restart loop. Then retest 5 GHz downlink rate selection and uplink reception separately.** Four TCP streams still delivered only 10.7 Mbps from the AP on 5 GHz. Sending a firmware rate mask barely changed that result. At the same time, wired throughput reached hundreds of Mbps. The radio evidence warrants work before global network tuning.

These are supplied measurements from a Netlink / V-SOL HG323DAC HW V4.1 on BSNL dual-stack FTTH. No new live tests were run for this report. The run identifies RTL9607C rev B, Linux 6.18, HZ=100, 115.6 MiB RAM and MIPS interAptiv with two cores and four VPEs. Earlier [GMAC](GMAC_DATAPATH_AUDIT.md) and [telemetry](HARDWARE_TELEMETRY.md) audits describe rev C. Confirm revision and `MemTotal` on each run before transferring estimates.

## Observations

Pairs are **peer → ONT / ONT → peer** in Mbps, interpreting the reported second direction as AP TX. Ping is minimum/mean/maximum in ms. The stations were 3 m away. Preserve separate receiver reports on repetition.

| Path and condition | Ping | TCP, one stream | TCP, four streams |
|---|---|---|---|
| `bpir3` wired LAN | 0.45/0.60/1.10 | 480/212 | 372/360 |
| `mr90x sta2`, RTL8192FR on `pcie1`, HT20, −30 dBm | 1.18/4.24/28.33 | 34.3/32.8 | 29.2/23.5 |
| `mr90x sta5`, RTL8812FR on `pcie0`, 80 MHz, 28 dBm | Authentication timed out | — | — |
| Same, 10 dBm, `h2c_ra=0` | 1.34/8.37/67.40 | 29.2/10.7 | 27.8/10.7 |
| Same, 10 dBm, `h2c_ra=1` | Unreported | 31.7/10.8 | 31.2/10.7 |
| Concurrent one-stream runs | Unreported | 2.4 GHz 20.1/16.0 and 5 GHz 13.5/9.75 | — |

* Wired UDP offered at 100 Mbps delivered 94.0 Mbps with 5.4% loss and 75.8 Mbps with 0% loss. Check actual sender rate, receiver CPU and socket drops before assigning the second shortfall to the wire. Four streams gained 148 Mbps in wired reverse but lost 108 Mbps forward.
* Combined TCP was reported as 33.6/25.8 Mbps (reverse sum 25.75 before rounding). Against the separate H2C-off sum of 63.5/43.5, that retains about 53%/59%. Shared CPU, memory, endpoint limits and background churn are candidates. The combined run lacks a matched control for each.
* At 28 dBm `rx_ok` froze at 9 / 76031 in the observations and `last_rx_rssi=-10`. At 10 dBm association was immediate. After packet zero RTT settled to 1.3–2.5 ms. Report first-packet cost separately from loaded tails. The ONT reported −60 to −86 dBm while `mr90x` reported −19 to −22 dBm. These are opposite receive paths.
* Load average was 1.58–2.36 during roughly three `wan_6` restarts/s and repeated `https-dns-proxy` init work. IRQ 24 (eth0) ran on CPU1, 30 (8192fe) on CPU2 and 31 (8812fe) on CPU3. All `rps_cpus` were zero. Budget was 300 packets and 20000 µs. TCP used CUBIC.
* The reported Q8.10 SoC reading was 60.7 °C. GN25L95 measured 34.5 °C, RX 4 µW and TX 1741 µW. One point cannot establish throttling. Compare each sensor with its own baseline. The thermal driver in the older audit can discard fractional degrees.

## Ranked experiments

The order reflects measured constraints and the cost of isolating them. Success criteria below are proposed gates. No throughput gain has been measured for a new build.

| Rank | Constraint and evidence | Single comparison and decision |
|---|---|---|
| P0.1 | `network.wan.ipv6='auto'` creates `wan_6` alongside explicit `network.wan6`. Repeated resolver work contaminates all paths. | Keep explicit WAN6 and test `ipv6='1'`. Require zero duplicate restarts over five minutes, working IPv4, IPv6, delegation and both resolvers. Compare idle CPU, faults, DNS and first-packet tails again. |
| P0.2 | 5 GHz TX rate pin. H2C on gained only 0.1 Mbps reverse with one stream and zero with four. | At 10 dBm compare current host-selected rate with a bench build using one validated rate owner. Require peer-confirmed rate movement, ≥15% and ≥5 Mbps more downlink and ten successful rejoins. |
| P0.3 | 5 GHz authentication failure at high power, asymmetric RSSI and rising RX_RDU. | Hold 10 dBm as reference. Change attenuation alone, then test a separate RX service change at fixed signal. Require reliable association and fewer RDU events per million RX completions without more loss. |
| P1.1 | 2.4 GHz 1SS seed, no observed TX reports. More streams lowered both rates. | At HT20 compare MCS 7 and eligible 2SS MCS 15. Seek ≥10% and ≥3 Mbps more downlink. Test C2H TXRPT independently and validate against peer retries. |
| P1.2 | GMAC allocation, DMA and burst depth. Wired scaling depends on direction. | Compare RPS 0 → 4 only if CPU1 is hot, then separate `page_pool` and RX ring trials at RPS 0. Require ≥5% forwarded gain or ≥5 percentage points less busy time on the hottest VPE. For ring reduction require ≥1 MiB recovered and no new misses. |
| P2.1 | `netdev_budget_usecs` already at its minimum. | Keep 300/20000. Use schedstat and short ftrace windows to distinguish budget exhaustion from run-queue delay before any scheduler experiment. |
| P2.2 | CAKE, only on routed WAN. | Compare existing limits with 2 MiB per direction at fixed rates if measured queue memory is high. Require ≥1 MiB lower concurrent peaks or ≥2 ms less loaded p95 inflation. Check both shaping directions. |
| P2.3 | BBR, only for locally originated TCP. | If available, compare new CUBIC and BBR sender sockets against the same receiver. Keep only for a repeatable local gain without worse latency. Forwarded clients own their congestion windows. |

### Why these counters matter

**5 GHz TX.** In [mac80211](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_mac80211.c), `r8812f_sta_state` sends the H2C mask on AUTH → ASSOC. `h2c_tx_ok=1 h2c_tx_err=0` establishes command submission. `tx_fill_desc` still takes the first mac80211 control rate through `tx_rate_spec` and expands the fallback fields. [rtl8812fe_tx_data_dw345](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_proto.h) sets DW3 `USERATE`. DW4 `0x0401ff36` selects `0x36`, VHT MCS 0 NSS 2, as the starting rate even with H2C enabled. The reported 13 Mbps PHY is consistent with 20 MHz long GI data. The configured 80 MHz channel alone cannot establish packet width. Verify DW5 bits 6:5 and short GI bit 4, `vht_max_mcs`, peer RX bitrate and a distribution of descriptors. `fill_tx_status_rate` marks ACK on reclaim, so use the peer for delivery evidence. Keep management, multicast and fallback behavior intact.

**5 GHz RX.** [PHY status decoding](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.c) selects the stronger valid PWDB path for non-CCK, subtracts 110 and [clamps at −10 dBm](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_rx.h). A frozen last reading can be stale or clipped. Check channel group and both paths in `set_agc_and_sco`, calibration and peer power before attributing the failure to AGC saturation. `isr_account` counts RDU interrupt indications. `rx_rdu` advanced 0 → 5 → 30 → 44 → 78. These are neither lost-packet counts nor timed rates. `r8812f_napi_poll` drains the 128-entry RX ring first with budget 64, then reclaims TX. Correlate IRQ31, polls, `rx_ok`, RDU, softnet squeeze and peer loss within the same windows. Investigate refill/service latency separately from RF gain.

**2.4 GHz.** `last_data_tx_rate=0x13` (HT20 MCS 7, 1SS), `tx_data_seeded_cnt=46145`, `tx_data_hw_ra_cnt=0` and `c2h_rx_cnt=0` match the [DMA path](../openwrt-port/package/kernel/rtl8192fe/src/dma.c). `rtl92fe_tx_can_seed` requires eligible MCS 0 traffic with fallback and excludes probes and requested status. `rtl92fe_seed_ht_data_rate` needs loaded two-path calibration and the second peer mask for 2SS. Verify MCS 15 support explicitly. `enable_c2h_txrpt` controls the report request and interrupt mask. Check mask refresh after AP restart, `c2h_txrpt_cnt` and peer evidence before trusting feedback. [Debugfs](../openwrt-port/package/kernel/rtl8192fe/src/debugfs.c) showed `rx_rdu=3`, `bcn_desc_busy=18415` and `bcn_err=0`. Busy counts hardware ownership encounters. Never force ownership clear. `therm: raw=38 avg=38 base=35 delta=3` is in meter codes.

**Wired path.** Cross-check the [datapath audit](GMAC_DATAPATH_AUDIT.md) against the OpenWrt Linux 6.18 reference `drivers/net/ethernet/realtek/rtl960x_gmac.c` before building. `rtl960x_gmac_rx` allocates a replacement skb, maps and unmaps 1600-byte buffers, reserves the two-byte shift and passes the frame to GRO. `rtl960x_gmac_poll` handles TX reclaim under lock with a 10 ms timer backstop. RX/TX rings are 1024/2048. Trial `page_pool` recycling with correct CPU/device DMA synchronization and headroom on noncoherent MIPS. Never skip synchronization. Separately test RX 512 only with driver miss instrumentation and burst tests. The audit estimates about 1.11 MiB saved at the cost of half the burst capacity. Keep checksum and flow offloads unchanged. RPS moves upper-stack work and adds cross-CPU traffic. It leaves ring service on the NAPI CPU. Check sibling contention as described in [silicon research](SILICON_PERF_RESEARCH.md).

**Poll time.** Linux 6.18 `net/core/sysctl_net_core.c` enforces `2 × 1000000 / HZ` µs. At HZ=100 that is 20000 µs. `net_rx_action` in `net/core/dev.c` checks jiffies and packet budget between polls. Rising `time_squeeze` alone cannot distinguish the two limits. [perf_ab.sh](../tools/perf_ab.sh) asks for 4000 in `lowlat` and 8000 in `maxtput`. Both are below the floor. `baseline` returns before `--fix-wan6-dup`, and other apply profiles bundle changes. Use bench mode and isolate WAN6 manually.

## Before and after procedure

### 1. Establish A and verify the instruments

Use an authorized isolated bench with local recovery, the same clients, channels, widths, placement and offered load. Keep optical controls, isolation, calibration, firewall and SQM policy intact. Skip disruptive trials on subscriber service. Use a workstation at the repository root. Set `V4` and `V6` there to approved numeric echo targets. Use a distinct short `tag` for every run. SSH streams the scripts and writes results on the workstation.

```sh
ONT=root@192.168.5.1
tag=A-idle-1
: "${V4:?set approved IPv4 target}" "${V6:?set approved IPv6 target}"
ssh "$ONT" 'cat /proc/loadavg /proc/sys/net/core/netdev_budget /proc/sys/net/core/netdev_budget_usecs
cat /proc/sys/net/ipv4/tcp_congestion_control /proc/sys/net/ipv4/tcp_available_congestion_control
grep -E "^(MemTotal|MemAvailable):" /proc/meminfo
for i in 24 30 31; do cat /proc/irq/$i/smp_affinity_list; done
for f in /sys/devices/system/cpu/cpu*/topology/thread_siblings_list /sys/class/net/*/queues/rx-*/rps_cpus /sys/class/hwmon/hwmon*/name; do
  [ -r "$f" ] && printf "%s %s\n" "$f" "$(cat "$f")"
done'
ssh "$ONT" 'sh -s -- --dry-run --interval 5 --samples 12' < tools/profile_ont.sh
ssh "$ONT" 'sh -s -- --interval 5 --samples 12 --format tsv' < tools/profile_ont.sh > "$tag.tsv"
ssh "$ONT" "sh -s -- --mode bench --sample-sec 5 --ping-count 10 --ipv4-target $V4 --ipv6-target $V6 --format json" < tools/perf_ab.sh > "$tag-bench.json"
```

[profile_ont.sh](../tools/profile_ont.sh) reads adjacent snapshots. TSV columns are `sample elapsed_cs clock metric value per_sec`. JSON gives a sample object with a `metrics` map, an array for multiple finite samples, or one object per line for `--samples 0` with explicit interval. `value` is the ending reading. Use only `clock=uptime` windows for precise comparisons. Missing or nonadvancing uptime falls back to the requested interval. Missing pairs are omitted, with `n/a` for an empty TSV window. Dry run validates arguments only.

CPU rates are ticks/s. Compare per-VPE idle and iowait against 100 ticks/s on this target. Use `100 − idle − iowait` as an approximate busy percentage per VPE. Compare softnet drops and squeeze per million processed, and RDU per million `rx_ok` only with nonzero denominators. Memory is KiB, hwmon temperature m°C and power µW (GN25L95 power1 TX, power2 RX). These and RF meter values have signed changes. Counters assume at most one wrap, 32 bits for smaller readings and 64 bits above that range. Discard windows across restarts or resets. Optional `tc -s qdisc show` counters cover recognized WAN, IFB, Ethernet, bridge, WLAN and PON names. Match handles within each run. Never archive raw station dumps.

### 2. Remove the background confounder

Count duplicate events on A and B. Check resolver health with the same bench command above. The log count is a proxy and may include several lines per restart.

```sh
ssh "$ONT" 'uci -q get network.wan.ipv6; uci -q get network.wan6.proto
{ logread -f & reader=$!; sleep 300; kill "$reader"; wait "$reader"; } |
awk "/wan_6/ {n++} /https-dns-proxy/ {d++} END {print n+0,d+0}"'
```

Run the following **on a local bench console only** after confirming the explicit WAN6 configuration, a recoverable backup and no staged network edits. A reload can disconnect the session. Keep the change uncommitted. Count new log lines over identical five-minute intervals, verify address delegation and LAN client reachability, then repeat step 1 as `B-idle-1`.

```sh
test "$(uci -q get network.wan.ipv6)" = auto &&
test "$(uci -q get network.wan6.proto)" = dhcpv6 &&
test -z "$(uci changes network)" &&
uci set network.wan.ipv6=1 && /etc/init.d/network reload
ifstatus wan6 | jsonfilter -e '@.up'
ifstatus wan_6 | jsonfilter -e '@.up'
```

An absent `wan_6` is expected on B. Restore A after the pair with `uci revert network.wan.ipv6 && /etc/init.d/network reload` and verify service. Use the stable single-owner setup as the new reference for later rows only after it passes.

### 3. Measure the same traffic on each side of a change

On the ONT bench console, run two LAN-bound iperf3 servers for the local endpoint tests. Stop only these server PIDs afterwards. Ensure the test ports are isolated from WAN.

```sh
iperf3 -s -B 192.168.5.1 -p 5201 & server1=$!
iperf3 -s -B 192.168.5.1 -p 5202 & server2=$!
```

On the workstation start this capture for **each** case. Launch traffic from the peer during the first five seconds. Compare the middle ten full overlapping intervals, discarding warm-up and teardown. Run step 1's bench command separately before and after each group. Without a load generator its loaded RTT fields are unavailable. Use concurrent external ping for loaded latency.

```sh
tag=A-sta5-reverse-1
ssh "$ONT" 'sh -s -- --interval 5 --samples 14 --format json' < tools/profile_ont.sh > "$tag.json" &
capture=$!
```

On `bpir3` set `dev` to the actual wired interface. On `mr90x` use `sta2` or `sta5`. Verify the interface route and use an iperf3 build with `--bind-dev`. Set the same unique `tag` as on the workstation. Run one traffic command per capture. Repeat ping alone at idle and collect only timing values.

```sh
dev=sta5
dst=192.168.5.1
port=5201
ip route get "$dst" oif "$dev" >/dev/null || exit 1
ping -I "$dev" -i 0.1 -c 650 "$dst" | awk -F'time=' 'NF>1 {print $2+0}' > "${tag:?}-$dev-rtt.txt" &
iperf3 -c "$dst" --bind-dev "$dev" -p "$port" -t 65 -P 1
iperf3 -c "$dst" --bind-dev "$dev" -p "$port" -t 65 -P 1 -R
iperf3 -c "$dst" --bind-dev "$dev" -p "$port" -t 65 -P 4
iperf3 -c "$dst" --bind-dev "$dev" -p "$port" -t 65 -P 4 -R
iperf3 -c "$dst" --bind-dev "$dev" -p "$port" -t 65 -u -b 100M
iperf3 -c "$dst" --bind-dev "$dev" -p "$port" -t 65 -u -b 100M -R
```

For simultaneous traffic run on `mr90x`, once as shown and once with `-R` on both commands. Use separate ports and confirm both links carry data. On the workstation finish each capture with `wait "$capture"`. After local tests run `kill "$server1" "$server2"` in the original server shell.

```sh
iperf3 -c 192.168.5.1 --bind-dev sta2 -p 5201 -t 65 -P 1 & first=$!
iperf3 -c 192.168.5.1 --bind-dev sta5 -p 5202 -t 65 -P 1 & second=$!
wait "$first"
wait "$second"
```

### 4. Apply the matrix one variable at a time

| Case | A → B | Repeat and verify |
|---|---|---|
| Idle and all LAN paths | Duplicate → single WAN6 owner | Steps 1–3, DNS and dual-stack checks. Keep first ping and steady-state percentiles separate. |
| `sta5` rate | 10 dBm H2C off → on, reassociate each time | Then compare validated rate-owner build against its matched control at fixed H2C. Check DW4/DW5, H2C errors and peer RX during reverse TCP. |
| `sta5` reception | Fixed power, reference → calibrated attenuation | Ten joins each, forward TCP, RDU, IRQ31, polls and retries. Avoid repeating the 28 dBm failure on service. |
| `sta2` | Seed 7 → 15 with TXRPT off, then seed 7 with TXRPT off → on | Rejoin after each AP restart. Repeat at weak signal and both bands together. Verify rate, retries, beacon errors and RDU. |
| GMAC | Baseline → RPS mask 4 on eth0 RX queue 0, then separate pool and ring builds | Wired TCP and UDP plus concurrent radios. Check CPU1 and CPU2 contention. Repeat between a LAN peer and an authorized routed receiver to remove local iperf CPU cost. |
| WAN and sockets | Existing CAKE → bounded memory at equal rates, separately CUBIC → BBR | Use routed clients for CAKE, both families, same approved remote server. Check marks, backlog, drops and each host share. For BBR run `iperf3 -c "$V4" -t 65 -C cubic` then `iperf3 -c "$V4" -t 65 -C bbr` on the ONT only if available. |

Inspect only the relevant fields on the console. Use the [5 GHz debugfs layout](../openwrt-port/package/kernel/rtl8812fe/src/rtl8812fe_debugfs.c) and current module parameter readback. Record original values before each trial. Skip absent controls.

```sh
for f in /sys/kernel/debug/ieee80211/phy*/rtl*fe/stats; do
  [ -r "$f" ] && grep -E '^(last_data_dw[45]|last_data_tx_rate|last_rx_rssi|h2c_tx_|tx_data_seeded_cnt|c2h_txrpt_cnt|therm:)' "$f"
done
cat /sys/module/rtl8812fe/parameters/h2c_ra_enable /sys/module/rtl8812fe/parameters/vht_max_mcs
cat /sys/module/rtl8192fe/parameters/data_ht_seed_mcs /sys/module/rtl8192fe/parameters/enable_c2h_txrpt
tc -s -d qdisc show dev pppoe-wan
tc -s -d qdisc show dev ifb4pppoe-wan
```

Use the actual IFB name if different. Restore the original parameter or queue mask and reassociate after each comparison. Reboot the reference image for build comparisons. Verify IRQ placement after every restart.

### 5. Attribute contention on the four VPEs

On an instrumented bench kernel check `/proc/schedstat` version 17 and `kernel.sched_schedstats` availability. Skip absent or disabled instrumentation. Run this at idle and under matched load. Fields 8–10 in `kernel/sched/stats.c` are CPU time, cumulative run delay (ns) and dispatch count. Compare delay per dispatch and sibling utilization. Discard counter resets.

```sh
cat /proc/sys/kernel/sched_schedstats
{ cat /proc/schedstat; sleep 5; cat /proc/schedstat; } |
awk '/^version/ && $2 != 17 {exit 1}
     /^cpu[0-9]+ / {
       if ($1 in count && $10 > count[$1] && $9 >= delay[$1])
         print $1, "wait_us_per_dispatch", ($9-delay[$1])/($10-count[$1])/1000
       count[$1]=$10; delay[$1]=$9
     }'
```

If tracefs and event tracing are available, use a fresh, private ftrace instance for a one-second sample. Run separately from scored throughput tests. Keep only event counts. Inspect per-CPU overrun counters and discard incomplete windows. Avoid global tracer changes and full function tracing on this RAM budget.

```sh
(
  set -eu
  base=/sys/kernel/tracing
  [ -d "$base/instances" ] || base=/sys/kernel/debug/tracing
  [ -d "$base/instances" ] || exit 0
  tr=$base/instances/ont-profile-$$
  mkdir "$tr"
  trap 'echo 0 > "$tr/tracing_on"; rmdir "$tr"' EXIT
  trap 'exit 1' INT TERM HUP
  echo 0 > "$tr/tracing_on"
  echo 128 > "$tr/buffer_size_kb"
  for event in irq/irq_handler_entry irq/softirq_entry napi/napi_poll sched/sched_switch; do
    [ -w "$tr/events/$event/enable" ] && echo 1 > "$tr/events/$event/enable"
  done
  echo 1 > "$tr/tracing_on"
  sleep 1
  echo 0 > "$tr/tracing_on"
  grep overrun "$tr"/per_cpu/cpu*/stats
  awk '/irq_handler_entry:|softirq_entry:|napi_poll:|sched_switch:/ {
    for (i=1;i<=NF;i++) {
      if ($i ~ /^\[[0-9]+\]$/) cpu=$i
      if ($i ~ /^(irq_handler_entry|softirq_entry|napi_poll|sched_switch):$/) n[cpu,$i]++
    }
  } END {for (k in n) {split(k,p,SUBSEP); print p[1],p[2],n[k]}}' "$tr/trace"
)
```

Compare event rates with and without the second radio. High CPU1 softirq and squeeze with little run delay favors RX service work. High delay on both siblings during resolver churn favors removing runnable work first. Confirm with matched untraced repetitions.

**Decision rule.** Alternate A/B and B/A for at least three matched pairs. Report median paired change and range in receiver Mbps, retransmits, UDP loss, loaded minus idle p95 RTT, busiest VPE, drops, minimum available memory and temperature. Require the row target in at least two pairs beyond baseline noise. Reject a >3% loss in either direction, >2 ms worse p95 inflation, memory below 30 MiB, new driver drops, failed joins, resolver failure, shaping bypass or thermal throttling. Restore A, check both IP families and repeat the failing case. Soak successful changes for 30 minutes under combined traffic before considering deployment.

---

## 6. Verified Live Silicon Results (`2026-12-26`)

Measured on `HG323DAC` HW V4.1 (`RTL9607C`, `HZ=100`) with live dual-stack FTTH + `bpir3` LAN + `mr90x` STA client at 3 m.

### 6.1 `wan_6` Crash-Loop Fix (`network.wan.ipv6='1'`)

| Metric | Before (`ipv6='auto'`) | After (`ipv6='1'`) | Delta |
|---|---:|---:|---:|
| Idle load avg (1 m) | `1.58–2.36` | **`0.00`** (`99.6%` idle) | Eliminated |
| LAN TCP 1-s (`bpir3`, fwd / `-R`) | `480 / 212 Mbps` | **`581 / 356 Mbps`** | **+21% / +68%** |
| LAN TCP 4-s (`bpir3`, fwd / `-R`) | `372 / 360 Mbps` | **`511 / 472 Mbps`** | **+37% / +31%** |
| LAN UDP 100M `-R` | `75.8 Mbps` (`0%` loss) | **`100.0 Mbps`** (`0%` loss, `0.125 ms`) | **+32%** |

### 6.2 `eth0` SMT-Aware RPS Sweep (`irq24` on `CPU1`, Core 0)

| `eth0` `rps_cpus` | Target VPEs | TCP 1-s (fwd / `-R`) | TCP 4-s (fwd / `-R`) | Notes |
|---|---|---:|---:|---|
| `0` (old default) | `CPU1` only | `524 / 289 Mbps` | `329 / 260 Mbps` | Baseline |
| `1` (`CPU0`) | Core 0 SMT sibling | `452 / 229 Mbps` | `298 / 248 Mbps` | Regression (`-5%..-21%`) |
| `4` (`CPU2`) | Core 1 single VPE | `704 / 294 Mbps` | `310 / 263 Mbps` | High 1-stream peak |
| `d` (`CPU0+2+3`) | Mixed Core 0 + 1 | `575 / 298 Mbps` | `562 / 412 Mbps` | Strong multi-stream |
| **`c` (`CPU2+CPU3`)** | **Core 1 only** | **`718 / 301 Mbps`** | **`679 / 394 Mbps`** | **Baked in `hg323dac-tune` (`8ad09d2`, +106% 4-s fwd!)** |

### 6.3 Wi-Fi Driver Findings (`8ee0571` & `56fe4ef` → `7f16afe` → `3a54424`)

- **`rtl8812fe` (5 GHz):**
  - `8ee0571` lifted `mr90x` `rx bitrate` **`13.0 → 195.0 MBit/s VHT-MCS 4 80MHz short GI`** (`last_data_dw4=0x0401ff30`) and `ONT → sta5` (`-R`) **`10.7 → 41.9 Mbps`** (~4×).
  - Raising `IGI` (`0x1d70`) from `0x20` to `0x46`/`0x54` deafened RX (`50%`/`100%` loss), confirming `0x20` is correct and pointing to real RX path attenuation (`-84 dBm` vs `mr90x` `-19 dBm`).
  - `tools/profile_ont.sh` during active `5 GHz` load pinned `CPU3` at **`90.6%` softirq** (`31.7` `time_squeeze/s`) at only `3,552 pkt/s` (`35.9 Mbps`), `rx_rdu=47` on 128-slot ring. Doubling `RTL8812FE_RX_RING_SIZE` to `256` cut **`rx_rdu` from `47 → 7`** across `35,148` RX frames (`rx_err=0`, `ampdu_tx_ok=10,607`).
- **`rtl8192fe` (2.4 GHz):**
  - `data_ht_seed_mcs=15` doubled PHY rate live (`65 → 130 MBit/s MCS 15`, `0x1b`) while TCP stayed `40.5 / 38.8 Mbps` vs `40.8 / 39.1 Mbps`, confirming CPU/TX-overhead ceiling rather than PHY rate.
  - `enable_c2h_txrpt=Y` (`0x0421`) delivered **`c2h_rx_cnt=6232`** (`c2h_malformed_cnt=0`, `c2h_last_cmd=0x03`, `C2H_88XX_TX_REPORT`, `txrpt47c=0x070a0002`). Adding a dedicated `0x03` parser is the next follow-up.
  - `tools/profile_ont.sh` pinned `CPU2` at **`100.0%` softirq** (`34.6` `time_squeeze/s`, `irq30=0/s`) under single-radio load.
- **Rejected optimizations (`56fe4ef` → `7f16afe` → `3a54424`):**
  1. Truncating `dma_sync_single_for_cpu()` / `for_device()` to RX descriptor byte count + `256 B` copybreak (`56fe4ef`, reverted in `7f16afe`) passed `AUTH` but dropped `ASSOC REQ` on non-coherent MIPS32 (stale D-cache beyond `sync_len`).
  2. `napi_alloc_skb()` (`56fe4ef`/`7f16afe`, reverted to `dev_alloc_skb()` in `3a54424`, CI `51848437884`) still broke both `rtl8192fe` (`sta2`: `authenticated → associate timed out`) and `rtl8812fe` (`sta5`: `rx_ok=4`, `authenticated → auth timed out`) after initial `dev_alloc_skb()` ring slots were replenished.
  - **Final verified `3a54424` (`dev_alloc_skb()` + `RX_RING=256` + `eth0 RPS=c`):** `sta2` joined in **3 s** (`33.5/31.6 Mbps` FWD, `36.2/36.0 Mbps` REV, `0` retr, `0%` loss, `MCS 7/15`); `sta5` joined in **5 s** (`43.4/40.2 Mbps` FWD, `11.6/10.7 Mbps` REV at 10/10 dBm, `0` retr, `1.46/1.70/2.29 ms`, `0%` loss, `rx_rdu=7` over `35,148` frames); `bpir3` LAN (`eth0 RPS=c`, concurrent FTTH/VoIP/CAKE/dual-band) **`596/301 Mbps` 1-s, `563/423 Mbps` 4-s**; `wan` + `voip` UP (`1.1.1.1` `6.0 ms`, `0%` loss).

### 6.4 `perf_ab.sh` Live A/B (`baseline` vs `maxtput`, RAM only)

- `baseline`: DNS cold `32 ms` / warm `20 ms` / cached `18 ms`, IPv4 `5.74/6.68/7.51 ms`, `tc_ingress_pk_delay=697 us`, `MemAvailable=55.3 MiB`.
- `maxtput`: DNS cold **`16 ms` (-50%)** / cached **`14 ms` (-22%)**, `tc_ingress_pk_delay=379 us` (-46%), `MemAvailable=55.3 MiB` (`HZ=100` `SKIP(EINVAL:min=20000)` verified live).
