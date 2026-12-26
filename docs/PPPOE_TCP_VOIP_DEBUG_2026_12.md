# Live PPPoE, IPv4/IPv6 TCP, and VoIP QoS Investigation (2026-12-26)

This document records the live debugging session on the Netlink HG323DAC v4.1 (`RTL9607C`, Linux `6.18.68`, `main@4280120`, CI `51917047852`) compared against a working DG-GR6011 (`RTL9603CVD`, also running OpenWrt `6.18.68`), before performing a clean `firstboot` factory reset and PPPoE-only soak test.

All ISP IP addresses, credentials, MAC addresses, VoIP domains, and raw calibration bytes are omitted.

## 1. What Was Being Verified

After flashing `main@4280120` and stripping the live router down to a minimal PPPoE-only configuration (backing up `network`, `dhcp`, `firewall`, `sqm`, `https-dns-proxy`, and `95-hg323dac-voip` first), the link showed a puzzling split behavior:

- `pppoe-wan` stayed `up=true` (`uptime=439s`, `mtu=1480`, `pon0.202`).
- OAM stayed at `flags=0x0050` with `audit: valid=1 timer=5 timeout=0`.
- `ICMP` (`56 B`, `1400 B`, `1452 B`) and `ICMPv6` both passed with `0%` loss (`5.5–7.1 ms` v4, `38.3 ms` v6).
- `UDP` DNS (`nslookup`) resolved immediately.
- **IPv6 TCP + TLSv1.3 (`uclient-fetch -6`) succeeded completely (`rc=0`, HTTP 301 -> HTTPS TLSv1.3 X25519).**
- **IPv4 TCP behaved inconsistently:**
  - `uclient-fetch -4` returned `Failed to send request: Operation not permitted` (`rc=4`) immediately on several direct-IP HTTP/HTTPS targets (`1.1.1.1`, `8.8.8.8`, `93.184.216.34`).
  - `uclient-fetch -4 http://104.16.132.229/cdn-cgi/trace` **did connect over IPv4 TCP** and received `HTTP error 403` (`rc=8`).
  - `nc 1.1.1.1 80` timed out with a `SYN_SENT [UNREPLIED]` conntrack entry.
  - Meanwhile, older established IPv4 TCP sessions in `/proc/net/nf_conntrack` (including one carrying a stale pre-reconnect WAN source address) were marked `[ASSURED]`.

## 2. Key Observations & Root-Cause Findings

### 2.1 Live `hg323dac_voip_qos` Rule Duplication Bug (Confirmed)

- `table inet hg323dac_voip_qos` had ballooned to **`148 KB`** of duplicated `mangle` rules on the live router.
- **Root cause:** `tools/gen_voip_qos.sh` emits `table inet hg323dac_voip_qos { ... }` without deleting or flushing an existing table first. Because OpenWrt `fw4` loads it via `position='ruleset-append'`, every `fw4 reload` appended another full copy of all `postrouting_mangle` and `prerouting_mangle` rules.
- **Fix:** Emit `table inet hg323dac_voip_qos` followed by `delete table inet hg323dac_voip_qos` immediately before `table inet hg323dac_voip_qos {` so reloads are idempotent. (Note: `nft` rejects `delete table` if the table does not yet exist; declaring the empty table first avoids that error.)

### 2.2 `pbo_g3` vs `us_rx_err` Accounting (Solved)

- `pbo_cnt: us_rx_good` tracks `pbo_g0` (OAM SID 8).
- `pbo_g3` tracks disjoint SIDs `9..127` (including `SID+64` mirrors).
- During live tests, `pbo_g3.rx - pbo_g3.good` matched `pbo_cnt.us_rx_err` exactly (`1, 3, 5, 12, 35, 37, 38`), confirming those errors occur on data SIDs (`9..127`) during reconnects/`0x0008` blips rather than on OAM SID 8.

### 2.3 Optical RX Power Deficit (Narrowed to Hardware / Calibration Bias)

- On real silicon, `gn25l95` logged `RX coefficient check: match` (`T2[0xe2..0xe7]`).
- Integer-µW rounding accounts for at most `<=0.58 dB`.
- Remaining gap (`2.6–2.9 µW`, about `-25.4..-25.9 dBm` on HG323DAC vs `5.6 µW`, `-22.52 dBm` on DG-GR6011) is real optical/connector/receiver loss (SC connector seating or `APD_DAC` / `LUT6` differences), not a driver math bug.

### 2.4 DG-GR6011 vs HG323DAC Live Comparison

| Field | Working DG-GR6011 (`RTL9603CVD`) | HG323DAC (`RTL9607C`, `4280120`) |
| --- | --- | --- |
| `tag_rtl8_4ap` word 2 | `0x00a2` (`PSEL=0`) | Default `0x00b2` (`PSEL=1`); live test override `0x00a2` |
| `network.wan.mtu` | `1480` | `1480` (live test override) |
| `cpu: ctag_ins` / `ctag_aware` | `0x1` / `0x1` | `0x7` / `0x7` |
| `pbo: ds_ctl` | `0x8d` (`BIT(3)=1`) | `0x85` (`BIT(3)=0`) |
| `epon_status: intr` (`0x36020`) | `0x0142010f` (`BIT(9)=0`) | `0x0142010f` (improved from `0x0142030f` on `3a54424`) |
| `rx power` / `hwmon` | `5.6 µW` (`-22.52 dBm`) | `2.6–2.9 µW` (`-25.4..-25.9 dBm`) |
| `mac_eq` | 3 distinct MACs (`p==w`) | 3 distinct MACs (`p==w`) |

### 2.5 Why `uclient-fetch -4` vs `wget` Needs Clean Re-Test

- With `flow_offloading=0`, `rp_filter=0`, `accept_to_wan` dropping `0` invalid packets, and `eth0`/`pon0` `tx-checksumming: off`, there was no obvious `fw4` drop rule explaining `EPERM` on `1.1.1.1`/`8.8.8.8`/`93.184.216.34` while `104.16.132.229` reached `HTTP 403` and IPv6 HTTPS succeeded.
- `OutNoRoutes=1331` and `RetransSegs=259` were present in `/proc/net/snmp`, along with stale pre-reconnect conntrack entries (`OTHER` source IP) and leftover `dnsmasq` forwarding toward stopped `https-dns-proxy` ports (`127.0.0.1#5053`/`5054`).
- `table inet hg323dac_voip_qos` was also still loaded on the live router during the PPPoE-only check (`firewall.voip_qos.enabled='1'`).
- Installing GNU `wget` (to rule out `uclient-fetch` quirks) and testing after a clean `firstboot` factory reset with **only** PPPoE configured isolates the router stack from leftover overlay state.

## 3. Clean Validation Plan

1. **Full off-device backup:** Save `sysupgrade -b`, `/tmp/cfg_bak/*`, `/etc/hg323dac/rtkbosa_k.bin`, `/lib/firmware/rtlwifi/*`, `/etc/voip-qos.nft`, and `uci export` with SHA-256 verification before wiping `/overlay`.
2. **Factory reset (`firstboot -y && reboot`):** Clear `/overlay` completely, then restore **only** calibration/firmware files (`rtkbosa_k.bin`, `hg323-8812fe-cal.bin`, `r15-8192fe-cal.bin`, `rtl8812Ffw.bin`), dropbear SSH keys, and minimal `network`/`hg323dac` PPPoE config.
3. **Install `wget` (`apk add wget-ssl` or `wget`):** Test real `wget -4` and `wget -6`, `ping`, and sustained download alongside `oam_dump` (`flags=0x0050`, `pbo_cnt`, `pbo_g3`).
4. **Reboot & re-verify PPPoE:** Confirm PPPoE comes up cleanly after a cold reboot without manual intervention and passes `wget -4`, `wget -6`, and `ping`.
5. **Restore & verify VoIP:** Re-add isolated VoIP VLAN, `lan->voip` zone, split-DNS, and idempotent `/etc/voip-qos.nft` (verifying repeated `fw4 reload` does not duplicate rules), plus `SQM`/`https-dns-proxy` if clean.
6. **Persist verified fixes in firmware:** Commit idempotent `tools/gen_voip_qos.sh` (with regression tests) and any verified `pon_tx_tag2` / `wan.mtu` / `99-hg323dac` defaults to `hg323dac-openwrt`.
