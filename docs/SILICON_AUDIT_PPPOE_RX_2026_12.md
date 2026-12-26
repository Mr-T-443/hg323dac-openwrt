# RTL9607C EPON upstream loss and GN25L95 receive power

December 2026 · HG323DAC V4.1 · Linux 6.18 · CTC v3.0

## Executive summary

**Capture LLID 0 GATE and REPORT deltas across the first missed reply, before any reset.** The strongest common point is the scheduled upstream burst for LLID 0. The evidence establishes loss of useful upstream communication. It does not establish whether light stopped, grants changed, or the OLT discarded received frames. The group counters resolve the apparent arithmetic contradiction but cannot distinguish those outcomes.

| Rank | Candidate for the upstream loss | Evidence and decisive check |
|---|---|---|
| 1 | LLID 0 grant or REPORT state diverges at the first session traffic burst | Data and independently tagged OAM share scheduler 0. Re-registration recovers both. Compare `0x32ecc[31:0]` GATE, `0x32eac[31:0]` REPORT and `0x36044[22,15]` timeout and valid through failure. If GATE continues, check grant **length** and REPORT receipt at the OLT. See `rtl9603d_pon.c:827–856,2629–2636` and `rtl9603d-pon-regs.h:166–172,208–217`. |
| 2 | Bursts leave the local scheduling path but fail upstream decoding or acceptance | Advancing matched PBO counts with downstream still working fit burst timing, upstream FEC mismatch or an OLT per-LLID action. Compare `0x36000[1]` with `0xf020e8[3]` and correlate `0x36144[4,2,0]` and OLT burst errors or discards. See `rtl9603d_pon.c:1253–1301,2625–2627` and `oui/ctc.c:920–936`. No evidence yet of a FEC change or policing event. |
| 3 | Local queue blockage under load or loss of a SID mapping | Watch the first divergence of good and TX, descriptor occupancy `0xf020fc[28:16,12:0]`, `0xf025e4[7:0]` queue map and `0xf02664[0]` enable. A data-only mapping loss struggles to explain simultaneous OAM failure. See `rtl9603d_pon.c:660–680,697–718,2693–2712`. |
| 4 | Per-frame tag, classification, storm meter, software queue or MTU problem | Discovery and session control already pass. Neither tested word 2 protects the link. Promote only on a reproducible frame class, length boundary or loss **before** PBO. Check `0x16048[5]`, `0x16004[0]` and `0x13008[0]` with `rtl9603d_pon.c:3303–3319,3491–3504`. |

**For RX, measure tenths of a microwatt first.** A display of −24.0 dBm can be the entire 4 µW hwmon bin. Even its top end falls short of both comparisons. The direct calibration check is six bytes of internal RX coefficients at T2 `0xe2..0xe7`, compared locally for equality only. The warning at `0xa9..0xac` concerns transmitter DACs.

### Evidence boundaries

The incident was on `3a54424`. Unqualified local lines and proposals refer to `613e8db`. Driver basenames refer to [the PON directory](../openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon), daemon files to [oamd/src](../openwrt-port/package/oamd/src), and `patch-openwrt-board.py` to [section 4](../scripts/patch-openwrt-board.py#L81). Register addresses are offsets from the switch window, so the PBO pointer adds `0xf02000` to its local offsets. No board or OLT measurement was made for this audit.

* On the same line the stock DG-GR6011 works. On the HG, voice alone stays stable at 56, 500 and 1400 bytes. The 1472-byte loss is a separate boundary to measure. Firewall reload, DNS proxy restart and idle VLAN 202 with a handful of IPv6 frames also stay stable.
* The failure survives cold boot, voice down, SQM off, WAN IPv6 configuration changes and both tag values. Discovery through PADS, LCP and echo, CHAP, IPCP Nak with an address offer and IPv6CP Ack all pass. About 2–3 seconds later the second IPCP request, IPv6CP completion and WAN-up activity overlap. Continued peer requests and OAM prove downstream delivery. Neither the first IP payload nor the exact last accepted upstream frame was captured. Treat the control exchange and subsequent data burst as separate triggers.
* The peer flags change from `0x0050` (its local and remote stable bits) to `0x0008` (its local evaluating bit alone). These are peer discovery flags, not LLID validity or a laser monitor. Each accepted PDU refreshes the receive timer, even while evaluating. Thus repeated evaluating PDUs can prevent the five-second lost-link path and leave normal registration retries gated on passive wait. See `oam.h:47–50`, `disc.c:114–150`, `disc.h:39` and `link.c:236–249,496–520` (incident build `link.c:411–437`). Local discovery going down clears a software flag. Data hold is separate, and OAM up clears the port-5 mux bit `0x170f0[5]` (`3a54424 rtl9603d_pon.c:1969–1988`, current `1315–1326,2257–2286`).
* A daemon restart drops the entry, drains queues, requests registration and restarts discovery. With no valid LLID the code also pulses RX reset and refreshes the seed (`3a54424 main.c:632–634` and `rtl9603d_pon.c:1893–1901`, current `main.c:942–947`, `drv.c:118–141` and `rtl9603d_pon.c:924–945,1209–1242,2213–2254`). This changes local and peer state together. In queue mode the extra drain even passes flow number 8 as a queue index, though OAM maps to q7, already among q0–7. That discrepancy affects recovery and cannot start a steady-state failure.
* The old `sdk` operation cycles GMII and packet buffers and reapplies MAC settings without re-registering or replaying the scheduler (`3a54424 rtl9603d_pon.c:3083–3137`). The subsequent q0–7 drain timeouts are confounded by the intervention. The old drain loop warned and continued (`749–760`). Current code propagates errors and can defer flow opening (`876–894,1592–1605`). Current cold init also changes US DMA setup from the old `0x90101070` to `0x90081070` and applies SDK settings (`3a54424:2687`, current `3092–3106,3193–3244` and header `394–395`, TX FIFO threshold `0xf05434[20:19]` changes from 2 to 1, field row 4651). Retest the base before attributing any improvement. The new detector resets its stall streak when GATE stops or group-0 TX moves and otherwise requires errors or a registration loop (`1416–1439,1527–1548`). It cannot diagnose this signature from equal totals.

## Why group 3 rose faster

`us_rx_good` is exactly `pbo_g012.good[0]` read again at a different instant. Likewise `us_tx_sid` is group 0 TX. Neither is a total. In the incident build see `rtl9603d_pon.c:2704–2712,2861–2867,2876–2898`. Current lines are `3168–3176,3435–3472` and header `305–313`. [Register rows 1062–1070](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/reglist-rtl9607c.csv#L1062-L1070) give five 32-bit counter slots per family and four 128-bit masks. [Field rows 4325–4333](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L4325-L4333) give the widths. Counter stride is four bytes. Mask stride is sixteen.

| Group | Good / TX offset | Mask base | Programmed selection |
|---|---|---|---|
| 0 | `0xf02038 / 0xf02064` | `0xf020a4` | low word bit 8, intended LLID 0 OAM |
| 1 | `0xf0203c / 0xf02068` | `0xf020b4` | low byte, data 0–7 |
| 2 | `0xf02040 / 0xf0206c` | `0xf020c4` | low word bit 0, overlaps group 1 |
| 3 | `0xf02044 / 0xf02070` | `0xf020d4` | `fffffe00 ffffffff ffffffff ffffffff` selects 9–127 |
| 4 | `0xf02048 / 0xf02074` | none defined | candidate aggregate, verify against controlled increments before using as total |

The +46 and +34 are independent populations. Subtracting them yields **no missing or duplicated packet count**. The driver only writes word 0 of groups 0–2. Their upper 96 bits must read zero to assume the intended sets. Under that condition, unchanged masks, aligned samples and no resets, the union of 0, 1 and 3 grew by `80 + Δgood[1]`. Never add group 2 again. The reported 63/63 and 54/54 are cumulative equality inside each group. Check actual deltas during the mute, including whether both sides went flat.

On both builds EPON mirrors validity and queue assignments to `sid + 64` (`3a54424:556–564,593–602`, current `660–680,697–718`). SID 64 can count in group 3 while feeding the same q0 as SID 0. SIDs 64–71 map to q0–7, 8/72 and 9/73 map to q7. Only 8/72 are explicitly opened for OAM here. Mapping 9/73 does not prove validity or that hardware REPORTs traverse that SID (`827–869,1789–1795`). Group 3 also includes unrelated SIDs. A single mask cannot tell which accounted for the 46, whether VLAN caused bit 6, or how many were PPPoE. [The earlier VLAN investigation](PBO_8100_DEBUG.md), lines 13–22 and 143, predates these changes. Its tagged frames raised errors immediately, unlike the successful tagged session setup here. Its warning about the unverified port MAC stride also means a zero `txerr5` alone is weak evidence.

The independent `RX_ERR_CNT_US` and `RX_DROP_CNT_US` are at `0xf0204c` and `0xf020e4`. In `pbo_nic`, OK and error at `0xf04010/14` each pack TX high and RX low in 16-bit halves. Miss at `0xf04018` uses the high half (field rows 4548–4553). Subtract halves separately modulo 65536. All are local observations. No counter here acknowledges a burst at the OLT.

## CPU tags, VLAN and PPPoE

Section 4 was evaluated in memory against the [pinned OpenWrt tagger](https://github.com/openwrt/openwrt/blob/b4e9ce1383970bbc50b59e082eefb453ff5f34e3/target/linux/realtek/files-6.18/net/dsa/tag_rtl8_4ap.c#L69-L181) from `.github/workflows/build-initramfs.yml:32`. Generated lines 99–128 set TX, 159–190 parse RX and 221 dispatches. The template is `patch-openwrt-board.py:86–95,113–141,161–184`. The parameter applies only to a mask exactly equal to bit 5 with PON enabled. OAM instead inserts its own tag after the two Ethernet addresses and calls the conduit directly (`rtl9603d_pon.c:1139–1186,3922` and header `418–435`). The header and executable code override the stale comment at lines 1148–1152.

The four inline words below are network-order, numbered from zero, bit 0 least significant. [cputag-rtl9607c.csv](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/cputag-rtl9607c.csv) describes **DMA descriptors**, using MSB-first offsets from the start of the descriptor. For example TX offset 75 maps to descriptor word 2 bit 20. Its inline counterpart is W2 bit 4. The [netdev tag description](https://lists.openwall.net/netdev/2026/12/13/436) corroborates the directional layouts. See also [GMAC datapath audit](GMAC_DATAPATH_AUDIT.md), lines 71–83, for disabled NIC parsing and the inline CPU EtherType.

| Direction and inline bits | Local value or interpretation | CSV field and offset / width | Public Realtek smuxdev behavior |
|---|---|---|---|
| Both W0, W1[15:8] | `8899`, protocol `04`, checked on RX | `cputag` 32/1 in each direction indicates tag handling, no inline header constant | No inline tag builder |
| TX W1[7:0], W2[15:13] | mask low `20`, high 0 for port 5 | `tx_portmask` 37/11 | Lower device selected, no per-frame assignment here |
| TX W2[12] | 0 | part of `rsvd1` 64/4 in descriptor, no high mask there | Unset by smux |
| TX W2[11], [10:8] | force priority, priority = 0/0 normally, 1/7 in trial and OAM | `aspri` 68/1, `cputag_pri` 69/3 | VLAN priority actions are separate |
| TX W2[7], [6], [5], [4] | KEEP, spare, disable learning, PSEL = 1/0/1/1 normally, 1/0/0/1 in trial and OAM | `keep` 72/1, reserved 73/1, `dislrn` 74/1, `cputag_psel` 75/1 | No matching descriptor assignment |
| TX W2[3:2], [1], [0] | 0, DIRTX 1 normally or 0 in trial and OAM, 0 | `gmac_id` 76/2, `l34_keep` 78/1, reserved 79/1 | No proof of DIRTX semantics or stock value |
| TX W3[15:13], [12:11], [10:7] | EXTSPA 0, PPPoE action 0 (intact), index 0 | `extspa` 80/3, `tx_pppoe_action` 83/2, `tx_pppoe_idx` 85/4 | Parses session data, no hardware add/remove request shown |
| TX W3[6:0] | 0 for data in both trials, 8 for default LLID 0 OAM | `tx_dst_stream_id` 89/7 | No SID selection shown |
| RX W1[7:0] | reason, 202 flood or 204 LUT handled specially | `reason` 35/8 | No inline decoder |
| RX W2[15:13], [12:6] | priority unused here, seven-bit PON stream passed on port 5 | `internal_priority` 64/3, `pon_sid_or_extspa` 67/7 | No assignment to the DSA metadata |
| RX W2[5], [4], [3:0] | route and original-format unused, source nibble selects DSA user | `l3routing` 74/1, `origformat` 75/1, `src_port_num` 76/4 | Uses skb and real-device context |
| RX W3[15], [14:0] | FBI/hash not decoded, low seven bits used as destination mask, bit 0 for CPU in LUT path | `fbi` 80/1, `fb_hash_or_dst_portmsk` 81/15 | No inline decoder |
| Descriptor only | VLAN TCI and actions have no dedicated inline word. RX PPPoE indication is separate from reason | TX S/C actions 33/2 and 35/2, C fields 48–63, S fields 112–127. RX `pppoetag` 9/1, S present 34/1, C valid 47/1 and C TCI 48/16 | Restores, saves and edits VLAN headers in software |

Thus the data prefix is `8899 0420 00b2 0000` or `8899 0420 0f90 0000` before the C-tag. Default OAM is `8899 0420 0f90 0008` before `8809`. The comparison changed priority, learning and bit 1 together. KEEP, PSEL and the data destination stayed fixed. An inline stream is distinct from a PPPoE session ID and from a measured internal PBO SID. The EPON RX callback consumes slow-protocol OAM and selected MAC control frames, folds out-of-range OAM indices to zero and leaves ordinary data to DSA (`rtl9603d_pon.c:1048–1110`).

[Realtek smuxdev.c](https://github.com/jameywine/realtek-user-sources/blob/58c6daaeb296ae8d0e3e1f5531936a36247a7267/smuxdev/module/src/smuxdev.c#L606-L709) restores saved tags, evaluates TX rules, selects the real device and queues accepted skbs. Lines 547–590 and 4937 save RX VLAN state, 3799–3809, 4050 and 4516–4521 cover tag actions. Lines 3243–3252 and 3314–3324 locate inner IPv4 or IPv6 in code-zero PPPoE sessions. The port mask reference at 1273 belongs to a VLAN filter. No stock per-packet CPU word can be inferred from this module, its headers or control utility. A lower NIC descriptor trace would be needed to claim a stock value.

### Application-note checks

All five RTL9607C scans came from [realtek-doc at e17db159](https://github.com/jameywine/realtek-doc/tree/e17db159796ec389651516d68351d166988978da/datasheets). Page numbers count PDF pages. The scans required OCR. Field widths below follow the CSVs, especially where the scan is unclear.

| Note and pages | Consequence for this board |
|---|---|
| CPU NIC 6–9, 13–14 | PON mask `0x20`, NIC VLAN edits and switch treatment are separate. PSEL selects a destination on the PON path. Session action zero preserves `0x8864`. RX port 5 selects the stream interpretation. |
| PONMAC 5, 7–8 | EPON scheduler ID corresponds to LLID. Flow-to-queue mapping and queue membership are separate. Check `PON_SID2QID` at `0xf02108` (four 7-bit fields per word in this driver), `PON_SIDVALID` at `0xf02188` and scheduler membership (register rows 1114–1115, 1135–1137, field rows 4437–4438, 4492–4494). |
| VLAN 9, 14 | System filtering `0x13008[0]` and source port membership checking `0x13004[port]` differ from port 5 egress `0x2a014[1:0]`. Mode 0 follows the VLAN decision, 1 keeps ingress format, 2 emits priority tags (rows 805–808, fields 3565–3574). |
| Classification 6, 10 | CF port selection `0x16048[port]` establishes direction. `0x16004[0]` controls unmatched upstream forwarding. A matched action can assign a SID/LLID. Enable and permit alone reveal no rule hit (rows 997–999, fields 4134–4138). |
| Storm Filtering 5–7 | Per-port enables and shared meters depend on the selected class. Inspect UM/UC/MC/BC slots `0x1707c/80/84/88[ingress port]` only if traffic disappears before PBO (rows 849–852, fields 3732–3735). No evidence of an enabled meter here. |

CTC VLAN and classification setters retain requests in software (`oui/ctc.c:1168–1176,1189–1252`). Their acknowledgments do not prove switch programming. FEC has a real hardware callback, including reset on discovery context reset (`oui/ctc.c:273,920–936`). Compare the time of any such event with the **first** lost upstream response.

## GN25L95 receive-power discrepancy

The [Semtech GN25L95 advanced datasheet, rev 1.0, p. 90](https://datasheet4u.com/pdf-down/G/N/2/GN25L95-Semtech.pdf#page=90) identifies lower A2 `0x68..0x69` as an unsigned big-endian converted measurement. For internal calibration, let `N` be that word. Power is `N / 10` µW and `10 log10(N / 10000)` dBm for positive N. Zero has no finite dBm value. Keep the measured word separate from the raw photodiode ADC and from the contents of the calibration image.

| Reading | Equivalent µW | Nearest N | Expected rounded hwmon µW |
|---|---:|---:|---:|
| Meter −22.01 dBm | 6.295 | 63 | 6 |
| Stock DG −22.67 dBm | 5.408 | 54 | 5 |
| HG display −24.0 dBm | 3.981 | 40 nominal | 4 |

`gn25l95.c:64–85,261–274,332–355` computes `0x60 + 2×4`, swaps the SMBus word once and rounds to integer µW. [pon-track](../openwrt-port/package/utils/pon-track/src/pon_track.c#L23) lines 23–64, 290 and 320–329 convert 4 µW to −24.0 dBm. `drv.c:299–316` multiplies that rounded value by ten for OAM, losing the same precision. A displayed 4 covers N = 35–44, or −24.56 to −23.57 dBm. Even 44 leaves about 0.90 dB to the stock ONT and 1.56 dB to the meter. If the original observation already used fractional µW, skip this rounding explanation. At N = 40 the linear factors needed to reach the references are roughly 1.35 and 1.57. A single point cannot separate gain from offset.

### Three implementations

Realtek references below are [semtech.c](https://github.com/jameywine/realtek-user-sources/blob/58c6daaeb296ae8d0e3e1f5531936a36247a7267/rtkbosa/semtech.c#L700-L880), [semtech.h](https://github.com/jameywine/realtek-user-sources/blob/58c6daaeb296ae8d0e3e1f5531936a36247a7267/rtkbosa/semtech.h#L20-L38) and [rtkbosa.c](https://github.com/jameywine/realtek-user-sources/blob/58c6daaeb296ae8d0e3e1f5531936a36247a7267/rtkbosa/rtkbosa.c#L163). The comparison driver is [Airoha gn25l95.c](https://github.com/Sirherobrine23/airoha_kernel/blob/64765877490df8f69870ea6de2cb740ff8972a86/drivers/net/bob/semtech/gn25l95.c#L480-L600). These public sources describe different products. None establishes what the DG firmware displays internally.

| Item | HG `gn25l95.c` | Realtek `semtech.c` | Airoha GN25L95 path |
|---|---|---|---|
| RX measurement | One word, debugfs `a2` prints tenths from a second coherent read (1001–1038). Internal calibration assumed without testing A0 byte 92 (279–288). | GN25 info checks defaults at T2 A8, A5 and BC (630–661). This is no absolute RX test. No GN25 host correction found. | Checks readiness, reads ten bytes from A2 60, extracts BE16 at +8, multiplies by 100 nW (1719–1758). Same scale. |
| Layout and order | 1024 bytes, T2 at image `0x200`. T0 then T2 through F7 excluding C4/C7 in body, then full LUTs 4/5/6 (1366–1374,1464–1527). | Same layout (365–371). MCU loader writes LUTs 4/5/6 **first**, T2 80–FF, then rewrites D2–E7 inclusive (766–803). | Different 2048-byte layout, T2 at `0x180`. Lower A2 then full T2, startup, LUTs 4/5 and upper half of 6 (103–110,483–600). |
| Internal slope and offset | D2–E7 included once. Readback list skips all of it (1594–1618). | Explicit second pass over 22 bytes. The interactive polynomial fitter at 1296–1365 is for GN28L95 only (`rtkbosa.c:215–216`). | No separate GN25 coefficient pass. The temperature slope reconstruction around 989 is GN25L98. |
| External calibration and status | Lower 00–4F plus 6F, 72, 78, 79. Skips 6E. Ends with startup, LOS polarity and access restore (1530–1591). | Lower 00–4F includes the external RX block 38–4B. Same four controls, alarm setup, then pulses 6E bit 6 and sets startup (810–880). | Bulk lower write 00–7A covers 6E. Reads 6E bit 0 before reporting. Do not import either vendor's TX control writes. |
| APD and readiness | T6 includes C0–FF. T2 C0 and D1 sampled, no readiness gate in hwmon. | C0 bit 0 checks EEPROM communication (585–617), D1 high nibble helps identification (515–525). | T2 BD bit 0 selects APD LUT operation. BE can then change with temperature. Verifies static fields and T6 endpoints (88–101,808–840). |

**Register interpretation.** The Semtech page references below are from indexed datasheet text. Direct retrieval of the mirror returned HTTP 404. Use the revision and page numbers if the links fail.

* [Pages 105–107](https://datasheet4u.com/pdf-down/G/N/2/GN25L95-Semtech.pdf#page=106) place internal RX quadratic and linear terms at T2 E2/E4 (unsigned BE16) and the signed offset at E6 (BE16). They occupy image offsets `0x262..0x267`. The [unconverted ADC at F0/F1](https://datasheet4u.com/pdf-down/G/N/2/GN25L95-Semtech.pdf#page=107) is a different observable. Do not apply the polynomial again to lower A2 68/69. D1 is reserved in that revision despite the vendor identification heuristic.
* [Page 98](https://datasheet4u.com/pdf-down/G/N/2/GN25L95-Semtech.pdf#page=98) places bias and modulation DACs at A9/AA and AB/AC, each bits 15:6. Automatic control can replace the image values. Zero readback before transmission neither validates TX nor demonstrates missing RX coefficients. Keep the warning separate from the persistence and access checks (`1621–1650`). [Page 74](https://datasheet4u.com/pdf-down/G/N/2/GN25L95-Semtech.pdf#page=74) places T2 91 in the factory area 80–9F. Inclusion in bulk transfers gives no basis for tuning it.
* [Page 102](https://datasheet4u.com/pdf-down/G/N/2/GN25L95-Semtech.pdf#page=102) defines T2 C0 bit 1 as DDMI ready and bit 0 as EEPROM present. The supplied sample implies ready and no detected EEPROM. It says nothing about coefficient equality. Lower A2 6E has inverse-ready bit 0, RX LOS bit 1, TX fault bit 2 and soft disable bit 6 (Airoha 46–52). Keep status reads separate from writes.

### Ranked explanations for the residual

1. **Unit-specific calibration or optical reference difference.** The meter and second ONU already disagree by 0.66 dB. Confirm wavelength, same connector plane, stable temperature and exact HG image provenance. A different receiver on another ONT cannot calibrate this one.
2. **Incomplete coefficient load or startup ordering.** This is the strongest software-specific lead. The public MCU sequence contradicts the local order comment at `1350–1354`. The live unlock, persistence guard and successful return establish access to selected fields. They never compare RX coefficients. Airoha's single pass weakens any claim that a second write is universally required.
3. **APD temperature tracking or a stale sample.** A ready indication at boot weakens a persistent startup-delay explanation. A change with temperature at fixed input implicates APD tracking or the measurement chain. Stable downstream connectivity does not certify absolute optical accuracy.
4. **Display precision contributes but cannot span the gap.** The two independent byte-order implementations agree. A swap at these levels would be a gross scale error. No fixed dB compensation, alternative calibration image or change to TX controls is justified.

## Next connection, in order

### 1. Establish the timeline without changing the datapath

Use the base build, normal provisioned registration and default tags. Keep voice down and SQM off for the PPP comparison. From local console sample for five seconds idle, then run one WAN bring-up from another console. Continue for ten seconds past the transition. Record only elapsed times, PPP phase names, packet lengths and counts. Keep full logs, raw dumps, addresses, authentication packets and images out of the record.

```sh
D=/sys/kernel/debug/rtl9603d-pon
sample() {
    awk '{print "uptime", $1}' /proc/uptime
    awk '/^llid 0 valid / {print "valid", $4, "flows", $10}
         /^(signal_detect |rx_sync |oam_up |fec_cfg |drift_dbg |cnt_032e80 |cnt_032ea8 |oam_rx=|pbo_pool |pbo_sidvalid0 )/ {print}
         /^rgstr1 / {print "intr", $6}' "$D/epon_status"
    awk '/^(pbo_cnt:|pbo_g012:|pbo_g3:|pbo_sv:|pbo_nic:|cf_dbg:|sw_vlan:|audit:)/ {print}
         /^RX #/ && $7 ~ /^flags=/ {last=$2 " " $3 " " $7}
         END {print "last_rx", last}' "$D/oam_dump"
}
for i in $(seq 1 80); do sample; sleep 0.25; done
```

Check that fractional sleep works and the RX sequence advances. The ring is printed oldest first (`3254–3274,3322–3332,3353–3359`). These reads are sequential, not a latched snapshot. Use actual uptime, multiple adjacent intervals and modulo-32-bit deltas, discard intervals spanning resets, and repeat once without polling to detect perturbation. Use hardware `gate0`, not `gate_rx` which counts only trapped copies. `epon_status` already exposed both hardware counters on the incident build (`2190–2258`). A GATE count is neither granted bytes nor proof of usable slots. An empty EOB count at `0xf0208c` is supporting evidence only.

| First change observed | Next decision |
|---|---|
| Valid clears, deregistration rises, LOS or safety trip occurs | Stop the trial. Separate registration loss or optics protection from a valid-but-muted LLID. Preserve existing safety interlocks. |
| Valid stays set, GATE stalls while downstream continues | Check OLT per-LLID grant history and last accepted REPORT. A missing REPORT can itself precede grant withdrawal. |
| GATE advances, REPORT stalls relative to the working baseline | Inspect report timeout, forced-report opportunities and grant size. Check drift and timestamp error history alongside them. No fixed one-to-one GATE/REPORT ratio is assumed. |
| Both advance, good outruns TX and US pool grows | Inspect qmap, scheduler enable, SID validity and queue mapping. Separate empty grants from local backpressure. |
| Both advance, OAM and data good/TX advance together | Ask for synchronized OLT burst receive, FEC/CRC, accepted REPORT/OAM and policy-drop deltas. No decoded bursts favors timing/optics. Decoded REPORTs plus discarded service frames favors peer policy or framing. If OLT records accepted OAM, revisit discovery and peer echo state. |
| Software TX grows but good stops | Check conduit drops, OAM mux, VLAN/CF and PONNIC errors. If software TX also stops, trace daemon scheduling and queue submission first. |

For LLID 0 read only the status portion of word 2, at `0x3603c + 8` (`rtl9603d_pon.c:595–610`, field rows 6037–6040). Bit 22 is REPORT timeout, 21:16 timer, 15 valid. `0x36020[16:9]` identifies MPCP timeout indices. The driver treats interrupt bits 0/1/3 as active-low timeout/drift/LOS and services them asynchronously (header 146–156, driver 1352–1370, field rows 5992–6010). Polls can miss events. `0x36138[15:8]` is LLID 0 drift. `0x36144[4,2,0]` gives RX time drift, timestamp sync and RXDV/FEC mask error indications (fields 6099–6102, 6111–6118). Downstream FEC counts do not measure the upstream receiver.

If GATE continues but REPORT behavior changes, compare the report controls before, during and after registration. The init table sets `RPT_TMG` at `0x36004[23:16]` to 4 and scheduler latency at `0x36120[31:0]` to zero. Its write at `0x36188` clears DS trap bit 16, leaving `DIS_RPT` bit 18 untouched (`rtl9603d_pon.c:1752,1761,1766`). The PBO scheduler sets DBA IFG at `0xf021b4[0]` (`819–820`). Neither sequence establishes LLID 0 queue-set count in both blocks (`0xf021c4[2:0]`, `0x36114[2:0]`) or report mode and count adjustment (`0xf029e4[2:0,31:16]`). The CSVs describe field locations, without a requirement that the two counts match. Inspect changes before inferring a bad default. See register rows 1123–1127, 1151, 1402, 1433–1435, 1461 and field rows 4470–4474, 4533–4535, 5965, 6083–6085, 6151–6153.

### 2. Separate negotiation from IP traffic

For arm A, before dialing, temporarily block **only IP payload egress** on the PPP netdevice from both the router and forwarded clients. Keep PPP control, OAM and the lower VLAN intact. For a standard `pppoe-wan` netdevice, use a fresh temporary nftables table from local console. Verify the interface name first and skip if the table already exists.

```sh
nft -f - <<'NFT'
create table inet pon_probe
add chain inet pon_probe probe_output { type filter hook output priority -10; policy accept; }
add chain inet pon_probe probe_forward { type filter hook forward priority -10; policy accept; }
add rule inet pon_probe probe_output oifname "pppoe-wan" counter drop
add rule inet pon_probe probe_forward oifname "pppoe-wan" counter drop
NFT
```

Confirm the rules survived WAN hotplug and inspect counters with `nft list table inet pon_probe`. Verify no IP payload escaped using protocol counts only. If failure precedes IP traffic, prioritize negotiation, WAN-up callbacks and any simultaneous CTC transition. If stable for 15 seconds after IPCP, disconnect LAN clients and delete only the trial table with `nft delete table inet pon_probe` for arm B. Do this cleanup even on failure. Observe idle background traffic, then one small probe per second to the negotiated peer, then a short paced train. Record the first class and size that changes the result. Test normal MTU versus a reduced PPP MTU only if size correlates. Keep the large voice ping and RFC 4638 questions separate ([GMAC audit](GMAC_DATAPATH_AUDIT.md), lines 174–192).

On failure capture counters first, take WAN down once and watch for ten seconds without touching registration. If still evaluating, use one normal `/etc/init.d/oamd restart` with WAN down. Confirm valid, REPORT/GATE progress and stable OAM before proceeding. Stop on a drain timeout, repeated registration failure or optical fault. Avoid live `pbo_diag sdk`, forced grants, FEC overrides and laser changes.

### 3. Identify the group-3 population only if needed

Use the existing counter selector (`rtl9603d_pon.c:3575–3619`). Save the exact four words after `mask=` from `pbo_g3`. With no PPP retries, compare equal idle and eight-small-probe windows on working voice. Repeat with PPP only if it can stay stable. Use fresh baselines after each change. These writes change the measurement mask only.

| Four hex words for `cnt_mask3` | Selection |
|---|---|
| `0 0 1 0` | SID 64 alone |
| `0 0 ff 0` | 64–71 |
| `0 0 100 0` | 72 alone, compare with periodic OAM |
| `fffffe00 ffffffff fffffe00 ffffffff` | Original broad selection less 64–72, when starting from the documented default |

Write one row with `printf '%s\n' '0 0 1 0' > "$D/cnt_mask3"` for the first case. Verify mask readback, restore the saved four words on exit and verify again. A near-eight excess over idle only under the first mask supports SID 64. If the broad remainder moves, split that set before changing forwarding. Do not assume both VLANs use the same internal SID.

### 4. Check receive power independently

1. Keep the same input plane, same patch lead and downstream wavelength setting. Bracket the HG measurement with meter readings. Record temperature and 30 one-second samples after warm-up. Where available compare stock firmware on the **same** optical module. A separate ONT remains a secondary check.
2. Pair `power2_input` from the GN25L95 hwmon directory with `awk '/^rx power / {print $3}' /sys/kernel/debug/i2c/i2c-0/0-0050/a2`. Locate the sibling of `init_from_bin` if the bus differs. Never save the entire `a2` output. Use the fractional reading, flag zero as no reading and compare medians. If it tracks the meter but the UI disagrees, fix the consumer first. A stable fractional 3.5–4.4 µW confirms a residual beyond rounding.
3. Run the read-only comparison below during normal cold initialization. If accessible coefficients disagree reproducibly, investigate loading. If equal, stop testing rewrites and compare a second known input level on an isolated receive bench with TX disabled. A constant dB difference suggests gain or path loss. A changing difference suggests offset, nonlinearity or temperature dependence. Do not adjust APD, LOS thresholds or the calibration image from one point.

## Proposed diffs for separate test builds

These are line-pinned to `613e8db`. Each replaces one anchor line with itself plus the indicated insertion. Check each extracted block with `git apply --check --unidiff-zero` against that exact tree. They are proposals only. No source was patched or built.

### A. Add read-only LLID and counter context

Within the existing locked PBO block of `oam_dump`, expose effective masks, the fifth slot and mirrored queue words. No register writes or clearing of interrupt status. The preexisting `qmap[0..7]` label actually prints only indices 0 and 4 (lines 3412–3414). Use the first word for scheduler 0. The new lines are included by the sample filter.

```diff
--- a/openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c
+++ b/openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/rtl9603d_pon.c
@@ -3399 +3399,35 @@ rtl9603d_oam_dump_show
-		u32 ds_pool = readl(p->pbo + RTL9603D_PBO_DS_POOL_USED);
+		u32 ds_pool = readl(p->pbo + RTL9603D_PBO_DS_POOL_USED);
+		u32 w2, group, opt, qset;
+
+		/* EPON_ASIC_OPTI1, EPON_RPT_QSET_NUM1 and PBO report controls */
+		if (!regmap_read(p->switch_regmap, 0x036188, &opt) &&
+		    !regmap_read(p->switch_regmap, 0x036114, &qset))
+			seq_printf(s, "audit: dis_rpt=%u qset_mac=%u qset_pbo=%u report_mode=%08x\n",
+				   !!(opt & BIT(18)), qset & 7U,
+				   readl(p->pbo + 0x01c4) & 7U,
+				   readl(p->pbo + 0x09e4));
+
+		if (!regmap_read(p->switch_regmap,
+				 RTL9603D_EPON_LLID_ENTRY(0) + 8, &w2))
+			seq_printf(s, "audit: valid=%u timer=%u timeout=%u\n",
+				   !!(w2 & RTL9603D_EPON_LLID_W2_VALID),
+				   (u32)((w2 & RTL9603D_EPON_LLID_W2_RPT_TIMER) >> 16),
+				   !!(w2 & RTL9603D_EPON_LLID_W2_RPT_TIMEOUT));
+		else
+			seq_puts(s, "audit: llid_read_failed\n");
+		for (group = 0; group < 3; group++) {
+			void __iomem *m = p->pbo + RTL9603D_PBO_US_CNT_MASK(group);
+
+			seq_printf(s, "audit: mask%u=%08x %08x %08x %08x\n",
+				   group, readl(m), readl(m + 4),
+				   readl(m + 8), readl(m + 12));
+		}
+		seq_printf(s, "audit: g4_good=%u g4_bad=%u g4_tx=%u g4_rx=%u\n",
+			   readl(p->pbo + RTL9603D_PBO_US_RX_GOOD_CNT + 16),
+			   readl(p->pbo + RTL9603D_PBO_US_RX_BAD_CNT + 16),
+			   readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT + 16),
+			   readl(p->pbo + RTL9603D_PBO_US_RX_SID_CNT + 16));
+		seq_printf(s, "audit: sid2qid64_75=%08x %08x %08x\n",
+			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 64),
+			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 68),
+			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 72));
```

### B. Compare only the six internal RX coefficient bytes

Run once after successful guarded initialization with T2 still selected. Keep the existing init result. An unreadable or uniformly masked window is inconclusive. Report only status, never archive unfiltered kernel logs since existing messages can contain image values. The normal boot script checks voltage and temperature, not RX agreement (`hg323dac-bosa:154–171`).

```diff
--- a/openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c
+++ b/openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c
@@ -1672 +1672,21 @@ gn25l95_apply_init_bin
-		err = gn25l95_check_t2_rb(gn, buf, rb);
+		err = gn25l95_check_t2_rb(gn, buf, rb);
+	if (!err) {
+		u8 page, value;
+		unsigned int reg;
+		bool same = true, all_zero = true, all_ones = true;
+		int rc = gn25l95_read(gn, GN25L95_A2 + GN25L95_A2_PAGE, &page);
+
+		if (!rc && page != 2)
+			rc = -EIO;
+		for (reg = 0xe2; !rc && reg <= 0xe7; reg++) {
+			rc = gn25l95_read(gn, GN25L95_A2 + reg, &value);
+			if (rc)
+				break;
+			same &= value == buf[GN25L95_BIN_TBL2 + reg - 0x80];
+			all_zero &= value == 0;
+			all_ones &= value == 0xff;
+		}
+		dev_info(&gn->client->dev, "RX coefficient check: %s\n",
+			 rc || all_zero || all_ones ? "inconclusive" :
+			 same ? "match" : "mismatch");
+	}
```

### C. Conditional RX-only second pass

Only if B finds reproducible mismatches, compare B alone against B plus C on an isolated bench at cold boot with hardware TX disabled and the same board image. C repeats just E2–E7 after LUT loading, leaving all other slope, transmitter and control settings alone. The helper at `1451–1462` indexes from register `0x80` and takes an exclusive end. Its source must point to the start of the T2 image. Recheck the volatile-only guard before the repeat. Preserve every existing failure path. Revert after the comparison. Retain no change unless equality and fractional power both improve reproducibly.

```diff
--- a/openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c
+++ b/openwrt-port/target/linux/realtek/files-6.18/drivers/net/pon/gn25l95.c
@@ -1662 +1662,14 @@ gn25l95_apply_init_bin
-		err = gn25l95_load_tables(gn, buf);
+		err = gn25l95_load_tables(gn, buf);
+	if (!err) {
+		u8 c7;
+
+		err = gn25l95_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 2);
+		if (!err)
+			err = gn25l95_read(gn, GN25L95_A2 + GN25L95_TBL2_PERSIST, &c7);
+		if (!err && (c7 == 0xff ||
+		    (c7 & GN25L95_TBL2_PERSIST_OFF) != GN25L95_TBL2_PERSIST_OFF))
+			err = -EPERM;
+		if (!err)
+			err = gn25l95_write_range(gn, 2, 0xe2, 0xe8,
+						  buf + GN25L95_BIN_TBL2);
+	}
```
