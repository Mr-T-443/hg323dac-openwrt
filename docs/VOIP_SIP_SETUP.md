# SIP / VoIP & QoS Readiness Guide — Netlink / V-SOL HG323DAC (HW V4.1)

> **Scope & Safety:** This guide prepares `HG323DAC` router editions (`dualband-router`, `wifi24-router`, and `wired-router`) for **external SIP/VoIP clients** (softphones and hardware IP phones) using `firewall4`/`nftables` and `SQM/CAKE` `diffserv4` **without** enabling onboard FXS hardware (`IC12` `SLLU4` / `DUSLIC XS`).
>
> All examples use **generic placeholders only** (`<sip-domain>`, `<voip-vlan-id>`, `<sip-user>`, `<sip-password>`). Never commit real ISP VoIP IPs, SIP domains, auth IDs, passwords, LOIDs, Wi-Fi PSKs, or MAC addresses to git.

Related docs: [`INSTALLATION.md`](INSTALLATION.md#1-release-editions) · [`LIVE_FTTH_CHECKLIST.md`](LIVE_FTTH_CHECKLIST.md#4-check-services-and-load) · [`WIFI24_SETUP.md`](WIFI24_SETUP.md#1-what-hg323dac-wifi24-routerconfig-includes) · [`WIFI5_SETUP.md`](WIFI5_SETUP.md#1-profile--dts-staging-hg323dac-dualband-routerconfig) · [`OPTIMIZATION_BACKLOG.md`](OPTIMIZATION_BACKLOG.md#cpu-03--flow-offload-interaction-with-sqmcake) · [`PHASE8_FXS_PLAN.md`](PHASE8_FXS_PLAN.md#4-proposed-staged-port-plan-deferred--execute-only-after-live-pppoe) · [`PHASE8_HG323_DXS_PORT_PLAN.md`](PHASE8_HG323_DXS_PORT_PLAN.md#4-minimal-step-by-step-bring-up-order-when-authorized)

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
| `libopenssl` / `openssl-util` / `python3` | Banned | Banned | Banned | Banned | Enforced by `scripts/apply-port.sh` and `.github/workflows/weekly-release.yml` |
| `siproxd` / `baresip` / `baresip-mod-rtkfxs` / `rtkfxs` | Banned | Banned | Banned | Banned | Kept out of all default/release editions until Phase 8 |

> **DSCP coexistence note:** Existing defaults mark `chrony` NTP packets with `EF` (`46`) and `https-dns-proxy` DoH flows with `AF41` (`34`). Both are low-rate control flows that coexist smoothly with VoIP under `diffserv4`; if you want `EF` reserved strictly for RTP media, lower `dscp` in `/etc/chrony/chrony.conf` (e.g., to `cs3` / `24` or `cs0`) manually after testing.

### 1.2 Optional Lightweight Packages (User Opt-In Later)

Keep default images lean (zero `libopenssl`, zero `python3`, zero FXS/VoIP daemons). Add these only if a specific deployment needs them:

| Package | Purpose | Size / Dependency Fit |
|---|---|---|
| `conntrack` | Userspace CLI to inspect/flush tracked SIP/RTP UDP flows | Small C tool, no OpenSSL/Python |
| `kmod-sched-act-ctinfo` + `kmod-nft-ct` | Restore `ct mark`-stored DSCP on `ifb4<wan>` **before** CAKE ingress sees packets | Small kernel modules; optional if ISP strips inbound DSCP |
| `tcpdump-mini` | Temporary SIP/RTP capture during troubleshooting | Small C utility; remove after debugging if flash/RAM constrained |
| `kmod-nf-nathelper-extra` | Pulls in `nf_conntrack_sip` / SIP ALG | **Generally avoid** (see [Section 4](#4-nat-firewall-and-sip-alg-best-practices)); only install if an ISP/PBX strictly requires it |
| `baresip` + `baresip-mod-rtkfxs` | Phase 8 onboard FXS SIP UA (`libmbedtls21`, `~1.9 MiB` RSS) | **Opt-in Phase 8 profile only** — never add to default router editions |

*(Note: `kmod-ifb` and `tc` support are pulled automatically with `sqm-scripts`. Use `iw` and `tc` rather than full Python/OpenSSL toolkits.)*

---

## 2. SIP Client Setup (LAN & Dual-Band Wi-Fi)

### 2.1 Wired LAN vs. Wi-Fi Preference

- **Best jitter/reliability:** Connect desk IP phones over wired Ethernet (`eth0.2` / `eth0.3` in `br-lan`, default gateway `192.168.5.1`).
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

Many FTTH providers deliver Internet on **PPPoE over VLAN `202`** (`pon0.202` -> `pppoe-wan`) and carrier Voice on a **separate tagged VLAN** (`pon0.<voip-vlan-id>`, typically DHCP/IPoE or static private addressing with no Internet routing).

```text
Fiber OLT ── pon0 (isolated L2, never in br-lan)
              ├── pon0.202            ── pppoe-wan (Internet, zone 'wan', SQM/CAKE diffserv4)
              └── pon0.<voip-vlan-id> ── voip      (optional ISP voice VLAN, zone 'voip')
```

### 3.1 When VoIP Uses Internet (`pppoe-wan`)

- SIP clients on `br-lan` (`192.168.5.0/24`) register to an external VoIP provider or cloud PBX over `pppoe-wan`.
- Apply `SQM/CAKE` `diffserv4` + `hg323dac_voip_qos` DSCP marking on `pppoe-wan` (see [Section 5](#5-sqmcake-diffserv4-and-nftables-dscp-marking)).

### 3.2 When ISP Delivers a Dedicated VoIP VLAN (`pon0.<voip-vlan-id>`)

1. **Keep `pon0` isolated:** Never add `pon0`, `pon0.202`, or `pon0.<voip-vlan-id>` to `br-lan`.
2. **Add a separate L3 interface and firewall zone (placeholders only):**

   ```sh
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

3. **Explicit static route (if carrier SIP/SBC is reachable only via `<voip-vlan-id>`):** Add a narrow `network` route for `<sip-subnet>/<prefix>` via `<voip-gateway>` on interface `voip` instead of `defaultroute='1'`.
4. **Do NOT bridge `pon0.<voip-vlan-id>` to LAN** unless you intentionally isolate a dedicated hardware IP phone/ATA port on a separate VLAN — otherwise carrier DHCP leases or broadcast traffic can leak across your LAN.
5. **QoS note for separate VoIP VLAN:** If the ISP gives VoIP its own dedicated OLT queue/GEM/VLAN bandwidth outside PPPoE, `pppoe-wan` SQM does not throttle it; you can still run `gen_voip_qos.sh --wan-if pon0.<voip-vlan-id> --format nft` so egress packets carry `EF`/`AF41` (`CS3`) DSCP (and optionally IEEE 802.1p egress PCP mapping on `pon0.<voip-vlan-id>` if your ISP requires VLAN CoS priority).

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

*(Optional: add `/etc/voip-qos.nft` to `/etc/sysupgrade.conf` if you want it preserved across `sysupgrade`.)*

---

## 6. Future Phase 8 FXS Coexistence (`IC12` `SLLU4` + `baresip`)

When Phase 8 FXS bring-up is eventually authorized (see [`PHASE8_FXS_PLAN.md`](PHASE8_FXS_PLAN.md#4-proposed-staged-port-plan-deferred--execute-only-after-live-pppoe) and [`PHASE8_HG323_DXS_PORT_PLAN.md`](PHASE8_HG323_DXS_PORT_PLAN.md#4-minimal-step-by-step-bring-up-order-when-authorized)), an onboard `baresip` + `baresip-mod-rtkfxs` process (`libmbedtls21`, `~1.9 MiB` RSS) slots cleanly into the exact same model without reworking QoS, VLANs, or firewall zones:

- **Packet path:** Locally originated `baresip` SIP/RTP traverses `output` -> **`postrouting_mangle`** -> `pppoe-wan` (or `pon0.<voip-vlan-id>`), so the existing `hg323dac_voip_qos` `postrouting_mangle` rules mark onboard FXS egress automatically (just match `baresip`'s configured RTP range and SIP port).
- **Return traffic:** Replies arrive on `pppoe-wan` (or `pon0.<voip-vlan-id>`) -> `prerouting_mangle` -> `input` (accepted by `conntrack` established/related without opening any unsolicited WAN port `5060`).
- **VLAN & firewall reuse:** Point `baresip`'s account proxy at the ISP VoIP subnet via `pon0.<voip-vlan-id>` (or external proxy via `pppoe-wan`); keep `voip` zone `input=REJECT` / `forward=REJECT` and `output=ACCEPT`.
- **Single-source QoS:** Both external LAN/Wi-Fi SIP phones and future onboard FXS calls share CAKE `diffserv4`'s Voice/Video tins without extra bridges, `siproxd`, or legacy `fw3` rules.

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

To remove all VoIP QoS / VLAN additions cleanly and return to `99-hg323dac` defaults:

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
uci commit network

# 4. Reload services
/etc/init.d/firewall restart
/etc/init.d/sqm restart
/etc/init.d/network reload
```
