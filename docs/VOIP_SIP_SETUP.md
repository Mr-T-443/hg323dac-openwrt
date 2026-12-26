# SIP / VoIP & QoS Readiness Guide — Netlink / V-SOL HG323DAC (HW V4.1)

This guide covers external SIP clients on the three router editions. Keep all provisioning values private. Replace every placeholder locally with an authorized value before applying any example.

Related docs: [`INSTALLATION.md`](INSTALLATION.md#1-release-editions) · [`LIVE_FTTH_CHECKLIST.md`](LIVE_FTTH_CHECKLIST.md#4-check-services-and-load) · [`WIFI24_SETUP.md`](WIFI24_SETUP.md#1-what-hg323dac-wifi24-routerconfig-includes) · [`WIFI5_SETUP.md`](WIFI5_SETUP.md#1-profile-dts-staging-hg323dac-dualband-routerconfig) · [`OPTIMIZATION_BACKLOG.md`](OPTIMIZATION_BACKLOG.md#cpu-03-flow-offload-interaction-with-sqmcake)

---

## 1. Current Image Audit (Read-Only)

Audited against `openwrt-port/config/hg323dac-*.config`, `openwrt-port/target/linux/realtek/base-files/`, `scripts/apply-port.sh`, and `.github/workflows/weekly-release.yml`.

### 1.1 Already Baked Into Default Images

| Component | `wired-router` | `wifi24-router` | `dualband-router` | `minimal-onu` | Notes |
|---|---|---|---|---|---|
| `firewall4` (`fw4` / `nftables`) + `libmnl` | Yes | Yes | Yes | Yes | Fail-closed defaults in `99-hg323dac` (`input=REJECT`, `output=ACCEPT`, `forward=REJECT`, `syn_flood=1`) |
| `luci-app-firewall` | Yes | Yes | Yes | No | Legacy `firewall` (`fw3`) is explicitly disabled/banned |
| `sqm-scripts` + `kmod-sched-cake` + `luci-app-sqm` | Yes | Yes | Yes | No | Preconfigured on `pppoe-wan` (`90000/90000` kbit/s, `layer_cake.qos`, `squash_dscp=0`, `overhead=44`, `tcMPU=64`, flow offloading `0`) |
| Kernel `nf_conntrack` | Implicit (`fw4`) | Implicit (`fw4`) | Implicit (`fw4`) | Implicit (`fw4`) | Monitored by `hg323dac-tidy` via `/proc/sys/net/netfilter/nf_conntrack_{count,max}` |
| `wpad-basic-mbedtls` + `wireless-regdb` + `iw` | No | Yes | Yes | No | Zero OpenSSL (`libmbedtls` only); `hostapd` enables WMM when AP mode is configured |
| `kmod-rtl8192fe` (2.4 GHz `phy0`) | No | Yes | Yes | No | `hw->queues = 4`; `rtl92fe_conf_tx()` programs EDCA regs `0x0500..0x050f` |
| `kmod-rtl8812fe` (5 GHz `phy1`) | No | No | Yes (staging) | No | `hw->queues = 4`; **`r8812f_conf_tx()` is currently a no-op stub returning `0`** (hardware EDCA tuning pending) |
| `chrony` (non-NTS, IPv4 LAN NTP) | Yes | Yes | Yes | No | Sets `dscp 46` (`EF`) in `/etc/chrony/chrony.conf` |
| `https-dns-proxy` (dual-stack DoH) | Yes | Yes | Yes | No | Sets `dscp_codepoint='34'` (`AF41`) on `dns1`/`dns2` |
| `libopenssl` / `openssl-util` / `python3` | Banned | Banned | Banned | Banned | Check the generated configuration with `tools/check_release_configs.sh --resolved` |

> **DSCP coexistence note:** Existing defaults mark `chrony` NTP packets with `EF` (`46`) and `https-dns-proxy` DoH flows with `AF41` (`34`). Both are low-rate control flows that coexist smoothly with VoIP under `diffserv4`; if you want `EF` reserved strictly for RTP media, lower `dscp` in `/etc/chrony/chrony.conf` (e.g., to `cs3` / `24` or `cs0`) manually after testing.

### 1.2 Optional Lightweight Packages (User Opt-In Later)

Keep default images lean (zero `libopenssl`, zero `python3`, zero local SIP daemons). Add these only if a specific deployment needs them:

| Package | Purpose | Size / Dependency Fit |
|---|---|---|
| `conntrack` | Userspace CLI to inspect/flush tracked SIP/RTP UDP flows | Small C tool, no OpenSSL/Python |
| `kmod-sched-act-ctinfo` + `kmod-nft-ct` | Restore `ct mark`-stored DSCP on `ifb4<wan>` **before** CAKE ingress sees packets | Small kernel modules; optional if ISP strips inbound DSCP |
| `tcpdump-mini` | Temporary SIP/RTP capture during troubleshooting | Small C utility; remove after debugging if flash/RAM constrained |
| `kmod-nf-nathelper-extra` | Pulls in `nf_conntrack_sip` / SIP ALG | **Generally avoid** (see [Section 4](#4-nat-firewall-and-sip-alg-best-practices)); only install if an ISP/PBX strictly requires it |

*(Note: `kmod-ifb` and `tc` support are pulled automatically with `sqm-scripts`. Use `iw` and `tc` rather than full Python/OpenSSL toolkits.)*

---

## 2. SIP Client Setup (LAN & Dual-Band Wi-Fi)

### 2.1 Wired LAN vs. Wi-Fi Preference

- **Best jitter/reliability:** Connect desk IP phones over wired Ethernet (`lan1` / `lan2` in `br-lan`, default gateway `<lan-gateway>`).
- **Wireless preference:** When using dual-band softphones on `dualband-router`, prefer **5 GHz (`phy1`, `RTL8812FR`)** over **2.4 GHz (`phy0`, `RTL8192FR`)** for lower interference and tighter airtime latency once your 5 GHz AP profile is enabled ([`WIFI5_SETUP.md`](WIFI5_SETUP.md#5-sample-dual-band-etcconfigwireless)).
- **WMM / `AC_VO` mapping:**
  - Keep `wmm='1'` on both AP sections in `/etc/config/wireless` (OpenWrt `hostapd` enables WMM by default for HT/VHT APs).
  - Linux `mac80211` maps DSCP `EF` (`46`) / `CS6` (`48`) to WMM **`AC_VO`** (highest voice access category, `UP 6`/`7`) and `AF41` (`34`) / `CS3` (`24`) to **`AC_VI`** or **`AC_BE`** depending on the BSS QoS map.
  - **Driver status caveat:** On `phy0` (`RTL8192FR`), `rtl92fe_conf_tx()` actively writes EDCA parameters to hardware registers `0x0500..0x050f`. On `phy1` (`RTL8812FR`), `r8812f_conf_tx()` is currently a no-op stub returning `0`, so hardware EDCA TXOP/AIFS tuning on 5 GHz awaits future driver updates; `5 GHz` still generally delivers lower contention than `2.4 GHz` in busy RF environments.

### 2.2 Generic Client Configuration (Placeholder Values)

| Parameter | Zoiper (Desktop / Mobile) | Linphone (Desktop / Mobile) | Hardware IP Phone |
|---|---|---|---|
| SIP Proxy / Domain | `<sip-domain>` (or `<sip-proxy-ip>`) | `sip:<sip-domain>` | `<sip-domain>` |
| Auth Username / User | `<sip-user>` / `<auth-id>` | `<sip-user>` / `<auth-id>` | `<sip-user>` / `<auth-id>` |
| Password | `<sip-password>` | `<sip-password>` | `<sip-password>` |
| Transport | **TLS** (`5061`) preferred, else UDP (`5060`) / TCP | **TLS** (`5061`) preferred, else UDP (`5060`) / TCP | TLS (`5061`) or UDP (`5060`) |
| NAT Keepalive | Enable (`20 s` UDP / `30 s` TCP-TLS) | Enable (`20 s` UDP / `30 s` TCP-TLS) | Enable (`20–30 s`, RFC 3581 `rport`) |
| Audio Codecs | `PCMA` (`G.711 A-law`), `PCMU`, `Opus` | `Opus`, `PCMA` (`G.711 A-law`), `PCMU` | `PCMA`, `PCMU`, `G.722` |
| RTP Port Range | `10000-20000` (match `gen_voip_qos.sh`) | `10000-20000` (or client fixed range) | `16384-32767` (typical; match flag) |
| QoS / DSCP Marking | RTP `EF` (`46`), SIP `AF41` (`34`) or `CS3` (`24`) | RTP `EF` (`46`), SIP `AF41` (`34`) or `CS3` (`24`) | RTP `EF` (`46`), SIP `AF41` (`34`) or `CS3` (`24`) |
| Session / Registration Expiry | `300–600 s` | `300–600 s` | `300–600 s` |

> **Wi-Fi battery saving tip:** On Android/iOS softphones, disable aggressive battery optimization or enable push notifications when available; otherwise backgrounded SIP sockets drop registrations or miss `INVITE` packets during idle sleep.

---

## 3. Topology: Separate ISP VoIP VLAN vs. Internet PPPoE (`VLAN 202`)

This example uses **PPPoE over VLAN `202`** (`pon0.202` -> `pppoe-wan`) and carrier voice on a **separate tagged VLAN** (`pon0.<voip-vlan-id>`, typically DHCP/IPoE or static private addressing with no Internet routing).

```text
Fiber OLT ── pon0 (isolated L2, never in br-lan)
              ├── pon0.202            ── pppoe-wan (Internet, zone 'wan', SQM/CAKE diffserv4)
              └── pon0.<voip-vlan-id> ── voip      (optional ISP voice VLAN, zone 'voip')
```

### 3.1 When VoIP Uses Internet (`pppoe-wan`)

- SIP clients on `br-lan` (`<lan-subnet>/<prefix>`) register to an external VoIP provider or cloud PBX over `pppoe-wan`.
- Apply `SQM/CAKE` `diffserv4` + `hg323dac_voip_qos` DSCP marking on `pppoe-wan` (see [Section 5](#5-sqmcake-diffserv4-and-nftables-dscp-marking)).

### 3.2 When ISP Delivers a Dedicated VoIP VLAN (`pon0.<voip-vlan-id>`)

**Require three distinct unicast MAC addresses.** Use the assigned sequence if the provider specifies one. The suffixes below illustrate the roles. Never derive a new identity without authorization.

| Role | Saved setting | Placeholder |
|---|---|---|
| EPON registration | `hg323dac.pon.epon_mac` | `02:xx:xx:xx:xx:ea` |
| WAN VLAN | `hg323dac.pon.wan_mac` and WAN VLAN device `macaddr` | `02:xx:xx:xx:xx:eb` |
| VoIP VLAN | VoIP VLAN device `macaddr` | `02:xx:xx:xx:xx:ec` |

The boot script can assign the WAN MAC to `pon0`. A voice VLAN without an override can silently inherit it, even when the VLAN IDs differ. Set `macaddr` on each 802.1Q device. Keep the existing EPON and WAN settings consistent with this table. Edit existing device sections in place if present. The example uses new named sections and assumes `network.wan.device` already points to `pon0.202`.

1. **Keep `pon0` isolated:** Never add `pon0`, `pon0.202`, or `pon0.<voip-vlan-id>` to `br-lan`.
2. **Add a separate L3 interface and firewall zone (placeholders only):**

   ```sh
   uci set network.wan_vlan=device
   uci set network.wan_vlan.name='pon0.202'
   uci set network.wan_vlan.type='8021q'
   uci set network.wan_vlan.ifname='pon0'
   uci set network.wan_vlan.vid='202'
   uci set network.wan_vlan.macaddr='02:xx:xx:xx:xx:eb'

   uci set network.voip_vlan=device
   uci set network.voip_vlan.name='pon0.<voip-vlan-id>'
   uci set network.voip_vlan.type='8021q'
   uci set network.voip_vlan.ifname='pon0'
   uci set network.voip_vlan.vid='<voip-vlan-id>'
   uci set network.voip_vlan.macaddr='02:xx:xx:xx:xx:ec'

   uci set network.voip=interface
   uci set network.voip.device='pon0.<voip-vlan-id>'
   uci set network.voip.proto='dhcp'        # or 'static' if ISP specifies static addressing
   uci set network.voip.defaultroute='0'    # keep Internet default route on pppoe-wan
   uci set network.voip.peerdns='0'         # do not override https-dns-proxy / DoH
   uci commit network

   # Dedicated zone: allow LAN -> voip only, masquerade=1 if ISP expects single ONU IP,
   # and fail-closed input/forward from voip side.
   uci set firewall.voip=zone
   uci set firewall.voip.name='voip'
   uci set firewall.voip.network='voip'
   uci set firewall.voip.input='REJECT'
   uci set firewall.voip.output='ACCEPT'
   uci set firewall.voip.forward='REJECT'
   uci set firewall.voip.masq='1'
   uci set firewall.voip.mtu_fix='1'

   uci set firewall.lan_voip=forwarding
   uci set firewall.lan_voip.src='lan'
   uci set firewall.lan_voip.dest='voip'
   uci commit firewall
   ```

   From a local console, validate `fw4 check`, reload the firewall and network during a maintenance window, then verify both VLANs privately. Repeat after a cold boot and after sysupgrade. Compare each `link/ether` with its saved device setting and compare both with `epon_mac`. Stop on a missing value, mismatch or duplicate.

   ```sh
   uci -q get hg323dac.pon.epon_mac
   uci -q get network.wan_vlan.macaddr
   uci -q get network.voip_vlan.macaddr
   ip link show dev pon0.202
   ip link show dev 'pon0.<voip-vlan-id>'
   ```

3. **Explicit static route (if carrier SIP/SBC is reachable only via `<voip-vlan-id>`):** Add a narrow `network` route for `<sip-subnet>/<prefix>` via `<voip-gateway>` on interface `voip` instead of `defaultroute='1'`.
   For private SIP DNS, route the carrier resolver through `voip` too. Scope dnsmasq `server` forwarding to `/<sip-domain>/<voip-resolver>`. If legitimate private answers are blocked, add only `/<sip-domain>/` to `rebind_domain`. Keep global rebind protection on. After DHCP renewal and a DoH restart, verify the registrar resolves over the voice path and public DNS still works.

4. **Do NOT bridge `pon0.<voip-vlan-id>` to LAN** unless you intentionally isolate a dedicated hardware IP phone/ATA port on a separate VLAN — otherwise carrier DHCP leases or broadcast traffic can leak across your LAN.
5. **QoS note for separate VoIP VLAN:** If the ISP gives VoIP its own dedicated OLT queue/GEM/VLAN bandwidth outside PPPoE, `pppoe-wan` SQM does not throttle it; you can still run `gen_voip_qos.sh --wan-if 'pon0.<voip-vlan-id>' --format nft` so egress packets carry `EF`/`AF41` (`CS3`) DSCP (and optionally IEEE 802.1p egress PCP mapping on `pon0.<voip-vlan-id>` if your ISP requires VLAN CoS priority).

---

## 4. NAT, Firewall, and SIP ALG Best Practices

1. **`nf_conntrack_sip` / SIP ALG caveats:**
   - Default `HG323DAC` release images do **not** install `kmod-nf-nathelper-extra` (`nf_conntrack_sip`). That is generally **preferred** for modern SIP stacks: kernel SIP ALG frequently corrupts `Contact`/`Via`/`SDP` headers, breaks SIP-over-TLS (`5061`) where payloads are encrypted anyway, and triggers one-way audio or dropped transfers when combined with SBC NAT traversal (`rport`, ICE, STUN/TURN, or SBC-side symmetric latch).
   - If you ever install `kmod-nf-nathelper-extra` manually and see garbled headers or dropped calls, remove it or disable the helper in `fw4` (`ct helper` disabled) and let the SIP client/SBC handle NAT traversal.
2. **UDP/TLS keepalive tuning:**
   - Set client keepalive to **`15–30 s`** (shorter than typical conntrack UDP timeouts and CGNAT/ISP NAT timers).
   - Inspect router conntrack timeouts (read-only):

     ```sh
     sysctl net.netfilter.nf_conntrack_udp_timeout net.netfilter.nf_conntrack_udp_timeout_stream
     ```

   - Raise `net.netfilter.nf_conntrack_udp_timeout_stream` only if a fixed phone cannot send keepalives more frequently than `120–180 s`; prefer fixing keepalives on the client first to avoid holding stale conntrack entries in 128 MiB DDR2.
3. **Symmetric RTP port range:**
   - Configure the SIP client to use symmetric RTP (`rport` enabled, send and receive on the same UDP socket) inside a **predictable port range** (e.g., `10000-20000` or `16384-32767`).
   - Pass that exact range to `--rtp-ports` in `tools/gen_voip_qos.sh` so DSCP marking matches media without misclassifying unrelated UDP flows (like gaming or QUIC on `443`).
4. **Never expose port `5060` (or RTP ranges) to WAN:**
   - Do **not** add WAN -> LAN DNAT/port-forwards or WAN `input` allow rules for `5060`, `5061`, or `10000-20000`. Unsolicited WAN SIP traffic attracts constant toll-fraud scanning.
   - Keep `99-hg323dac` fail-closed defaults (`input='REJECT'`, `forward='REJECT'`). Outbound-initiated `REGISTER` + keepalives open stateful `conntrack` pinholes strictly for the SIP proxy you contacted.
5. **Keep flow offloading disabled for QoS:**
   - `99-hg323dac` sets `firewall.@defaults[0].flow_offloading='0'` and `flow_offloading_hw='0'`. Leave both `0` so packets continue traversing `nftables` mangle hooks and `SQM/CAKE`.

---

## 5. `SQM/CAKE` `diffserv4` and `nftables` DSCP Marking

### 5.1 Why `diffserv4` + DSCP Marking

Default `99-hg323dac` uses `layer_cake.qos` with `nat dual-dsthost` / `nat dual-srchost` (which defaults to `diffserv3`). Adding **`diffserv4`** separates traffic into four CAKE priority tins:

| CAKE `diffserv4` Tin | Example DSCP Values | Intended Traffic |
|---|---|---|
| **Voice** (highest) | `EF` (`46`), `VA` (`44`), `CS6` (`48`), `CS7` (`56`) | RTP/SRTP voice media |
| **Video** | `AF41` (`34`), `AF31` (`26`), `CS3` (`24`), `CS4` (`32`), `CS5` (`40`) | SIP signaling (`AF41` / `CS3`), interactive video |
| **Best Effort** | `CS0` / `BE` (`0`) | General web, downloads, uncategorized traffic |
| **Bulk** (lowest) | `LE` (`1`), `CS1` (`8`) | Background transfers, backups |

> **Ingress caveat:** On OpenWrt `SQM/CAKE`, download shaping runs on `ifb4<wan>` **before** netfilter `prerouting` mangle executes. The generated `prerouting_mangle` chain still marks inbound VoIP packets toward LAN/Wi-Fi (so `mac80211` places downlink Wi-Fi voice frames into `AC_VO`). If your ISP strips inbound DSCP and you need `ifb4<wan>` ingress CAKE to sort VoIP into the Voice tin too, add `kmod-sched-act-ctinfo` + `kmod-nft-ct` and store/restore DSCP via conntrack mark (`ct mark`).

### 5.2 Generate Preview Config with `tools/gen_voip_qos.sh`

`tools/gen_voip_qos.sh` prints validated `nftables` and `uci` commands to stdout only — it **never** modifies files or applies settings automatically.

```sh
# Preview both nftables ruleset and UCI SQM diffserv4 commands (90/90 Mbps example):
./tools/gen_voip_qos.sh \
  --wan-if pppoe-wan \
  --rtp-ports 10000-20000 \
  --sip-port 5060 \
  --dscp-rtp ef \
  --dscp-sip af41 \
  --ingress-kbps 90000 \
  --egress-kbps 90000 \
  --format both
```

Use `--dscp-sip cs3` if your PBX/ISP expects `CS3` (`24`) instead of `AF41` (`34`), or `--sip-port 5061` for SIP-over-TLS. Shape `--ingress-kbps` / `--egress-kbps` to roughly `85–95%` of measured real WAN throughput (see [`LIVE_FTTH_CHECKLIST.md`](LIVE_FTTH_CHECKLIST.md#4-check-services-and-load)).

### 5.3 Apply Manually and Persist Across Reboots (`fw4`)

1. Save only the `nft` output to `/etc/voip-qos.nft` on the router (do **not** put a `table inet ...` block inside `/etc/nftables.d/*.nft`, because `fw4` includes `/etc/nftables.d/*.nft` inside `table inet fw4`).
2. Validate syntax before loading:

   ```sh
   nft -c -f /etc/voip-qos.nft
   ```

3. Register the standalone table with `fw4` using `position='ruleset-append'`:

   ```sh
   uci set firewall.voip_qos=include
   uci set firewall.voip_qos.type='nftables'
   uci set firewall.voip_qos.path='/etc/voip-qos.nft'
   uci set firewall.voip_qos.position='ruleset-append'
   uci set firewall.voip_qos.enabled='1'
   uci commit firewall
   ```

4. Run the reviewed `--format uci` commands (setting `sqm.wan.iqdisc_opts='nat dual-dsthost diffserv4'`, `sqm.wan.eqdisc_opts='nat dual-srchost diffserv4'`, and confirming `flow_offloading='0'` / `flow_offloading_hw='0'`).
5. Apply both services:

   ```sh
   /etc/init.d/sqm restart
   /etc/init.d/firewall restart
   ```

If you keep the fw4 include, list `/etc/voip-qos.nft` and any local voice routing hooks in `/etc/sysupgrade.conf`. Check `sysupgrade -l` privately before upgrading. After restoring, run `fw4 check` and verify the live table and CAKE counters again.

---

## 6. Distinguish a voice outage from an upstream stall

If only SIP fails, check the three MACs, DHCP lease, routes, split DNS and zone counters first. A separate voice VLAN bypasses the PPPoE shaper.

If WAN and voice fail together despite receive lock, compare repeated `oam_dump`, `epon_status` and `oamd -s` samples under traffic. The **PBO_US wedge** freezes `us_tx_sid` and `rpt0` while `us_rx_err` rises and `us_pool` SRAM usage climbs. With `oam_up=0`, `register_tries` keeps rising in a registration loop. Idle counters or a single retry alone do not justify resetting PBO.

Follow the [one-shot recovery check](LIVE_FTTH_CHECKLIST.md#upstream-stall-and-recovery) only in an authorized outage window with healthy optical telemetry. After `pbo_diag sdk`, require fresh TX and REPORT progress, stable errors and pool usage, `oam_up=1`, PPPoE and a successful SIP call with two-way audio. Abort on timeout or a safety trip.

---

## 7. Verification Commands

Run on the router (read-only checks):

```sh
# 1. Confirm CAKE diffserv4 tins and rising Voice/Video packet counters during a call
tc -s qdisc show dev pppoe-wan
tc -s qdisc show dev ifb4pppoe-wan

# 2. Confirm standalone nftables DSCP table and rule hit counters
nft list table inet hg323dac_voip_qos
nft list ruleset | grep -n -E 'hg323dac_voip_qos|dscp|offload'

# 3. Check local UDP listening sockets (use 'netstat -lunp' if 'ss' is absent)
ss -lunp || netstat -lunp

# 4. Check conntrack headroom (128 MiB DDR2)
cat /proc/sys/net/netfilter/nf_conntrack_count /proc/sys/net/netfilter/nf_conntrack_max

# 5. Latency & jitter check under full load (run while saturating download/upload)
ping -c 50 -i 0.05 <test-target-host>
```

What to expect during an active call under load:

- In `tc -s qdisc show dev pppoe-wan`, `diffserv4` displays four tins (`Bulk`, `Best Effort`, `Video`, `Voice`), with **`Voice`** (`pkts` / `bytes`) incrementing steadily during RTP audio and `av_delay` staying low (typically a few milliseconds).
- In `nft list table inet hg323dac_voip_qos`, `voip-rtp-*` and `voip-sip-*` rule `packets` counters increment on matching traffic.
- Ping `mdev` (jitter) stays flat relative to unloaded baseline with zero call choppiness.

---

## 8. Rollback

Remove only the voice settings you added. Restore any previous split DNS, routes and upgrade file list from your backup. Keep the explicit WAN MAC in place.

```sh
# 1. Remove nftables include and delete live table
uci -q delete firewall.voip_qos
uci commit firewall
rm -f /etc/voip-qos.nft
nft delete table inet hg323dac_voip_qos 2>/dev/null || true

# 2. Revert SQM options to default 99-hg323dac layer_cake settings (no diffserv4 override)
uci set sqm.wan.iqdisc_opts='nat dual-dsthost'
uci set sqm.wan.eqdisc_opts='nat dual-srchost'
uci commit sqm

# 3. Remove optional VoIP VLAN interface/zone (only if you created them in Section 3.2)
uci -q delete firewall.lan_voip
uci -q delete firewall.voip
uci commit firewall
uci -q delete network.voip
uci -q delete network.voip_vlan
uci commit network

# 4. Reload services
/etc/init.d/firewall restart
/etc/init.d/sqm restart
/etc/init.d/network reload
```
