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

## 4. Post-Reset Findings & Handoff Status (Paused 2026-12-26)

Clean `firstboot -y` factory reset, calibration restore (`rtkbosa_k.bin` + Wi-Fi cal, `root:root`), and minimal PPPoE-only testing produced the following verified findings before pausing HG323DAC development to return to DG-GR6011:

- **Cold-boot SerDes/PBO init bug (confirmed, open):**
  - After `firstboot -y`, restoring `hg323dac` (`mode='epon'`, `laser='1'`), and rebooting, `hg323dac-bosa` initialized `gn25l95` cleanly (`RX coefficient check: match`), and `hg323dac-tune` applied `EPON LLID0 MAC` and isolated `pon0` MAC — **but skipped writing `mode`** because `hg323dac-tune` checks `[ "$(cat "$dbg/mode")" != "$pon_mode" ]` while `rtl9603d-pon` already defaults to `epon` at probe.
  - Result: `sysctl_block_en=0x01800010 (pktbuf=0)`, `serdes_pon_ctrl=0x1f`, `signal_detect=0`, `rx_sync=0`, `pbo: gated off (skipped safely)`.
  - Manual `echo 1 > /sys/kernel/debug/rtl9603d-pon/epon_init && echo 1 > /sys/kernel/debug/rtl9603d-pon/pbo_init` + `oamd` restart immediately brought `serdes_pon_ctrl=0x0c`, `signal_detect=1`, `rx_sync=1`, `pktbuf=1`, `oam_up=1`, `flags=0x0050`, and `pppoe-wan` up in ~16 s.
- **Built-in `/rom/etc/config/` services on fresh reset:**
  - Both `https-dns-proxy` (pointing `dnsmasq` at `127.0.0.1#5053`/`5054`) and `SQM CAKE 90Mbit` (`ifb4pppoe-wan`) auto-started even after `firstboot -y`, and initial UTC clock lagged by ~7.5 h before `chronyd` synced.
  - `apk` hit `404` on the custom `targets/realtek/rtl960x` feed URL.
- **OAM `0x0050 -> 0x0008` flapping & `us_rx_err` (narrowed, open):**
  - Reproduced even on a spotless factory reset, PPPoE-only, with `https-dns-proxy` stopped, `SQM` stopped, UTC clock synced, no `voip-qos.nft`, and across both `pon_tx_tag2=0x00b2` (`178`) and `0x00a2` (`162`).
  - Whenever `flags=0x0050` held, `ping -4 -s 56..1400` passed `0%` loss (`5.2–6.3 ms`) and `https://1.1.1.1/cdn-cgi/trace` returned `211 B` (`rc=0`); `uclient-fetch` returned `Failed to send request: Operation not permitted` (`rc=4`) during OAM/PPPoE drops.
  - A 30 s idle test (`pon_tx_tag2=162`, zero ping/HTTP) recovered at `t=9s` (`reg=10`, `drift_dbg=0x00000e00`) and held `flags=0x0050` through `t=30s` with `us_rx_err=34` flat.
  - Commit `109d883` fixed `oamd` `disc.c` keepalive timing to measure from successful Information TX (preventing ~`2 s` silent gaps from `sent_in_period`). **Live test with the patched `oamd` still saw `0x0008` after a `1,016 ms` TX interval**, ruling out a 2 s TX gap as the sole trigger (`us_rx_err` reached `49`, `pbo_g3` `good=3276 rx=3325`).
- **Fixed and committed before pause:**
  - `4e217ce`: idempotent `tools/gen_voip_qos.sh` + `tools/test_voip_qos.sh` (stops `hg323dac_voip_qos` ballooning to `148 KB`) and this log.
  - `109d883`: `oamd` keepalive timing from successful Information TX + regression coverage in `tools/test_oamd_fuzz.c`.
- **Next steps when resuming HG323DAC later:**
  1. Fix cold-boot `epon_init` + `pbo_init` trigger in `hg323dac-tune` (and verify `oamd`/laser ordering).
  2. Investigate remaining `0x0050 -> 0x0008` + `us_rx_err` on `pbo_g3` (`49` errors on `3325` frames) against `GN25L95` optical margin (`3 µW`, `T2[0xa9..0xac]`/`T2[0xb7]` staying `00`) and `RTL9607C` `PBO_US`/`EPON` MAC behavior.
  3. Rebuild firmware via CI (for `109d883` + cold-boot fix), disable/defer `https-dns-proxy` until clock sync if desired, re-verify PPPoE + real `curl`/`wget` before/after reboot, then restore VoIP VLAN `1831` + idempotent `/etc/voip-qos.nft`.
