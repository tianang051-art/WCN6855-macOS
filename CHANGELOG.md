# Changelog

Releases are on the [Releases page](https://github.com/tianang051-art/WCN6855-macOS/releases). Each one lists the exact kext builds it contains.

## Unreleased

## v0.0.12 (2027-01-02)

### Wi-Fi Security, Scan, AWDL & Power Management

- **WPA3 SAE enforcement & EAPOL-Key length validation (from upstream `WCN7850-macOS` 1.0.0 beta 4).** Added `ieee80211_eapol_key_lengths()` to drop malformed EAPOL-Key frames before unsigned length underflow could cause out-of-bounds reads; added `ieee80211_node_sae_assoc()` to reject non-SAE auth replies, early EAPOL-Key frames before SAE acceptance, and zero-`ic_psk` fallback during WPA3 joins. Added `wifi/tests/test_sae_enforcement.py` to CI.
- **Faster scanning with 11D stall bypass and tuned dwell/rest parameters.** `qwz_mac_11d_scan_start()` now skips the 11D offload scan stall when a country code is already active (`sc->new_alpha2`), and `qwz_wmi_start_scan_init()` tunes `dwell_time_active=30`, `dwell_time_passive=105`, `min_rest_time=25`, `max_rest_time=100`, and `WMI_SCAN_DWELL_MODE_CONSERVATIVE`.
- **AWDL RX deduplication & `qwzcelldata` boot-arg.** Added a 64-slot / 250 ms unicast data deduplication ring (`addr2`, `tid`, `seq_ctrl`) in `qwz_mon_capture_rx_desc()` to prevent duplicate REO-exception/WBM frames from entering `awdl0`; added `qwzcelldata=0..2` boot-arg parsing in `if_qwz_pci.c`.
- **Automatic PCIe ASPM L1 disable.** `IOPCIEDeviceWrapper` now calls `pciNub->setASPMState(this, 0)` on `start()` and wake (`setPowerState(1)`), eliminating the need for manual `pci-aspm-default` in OpenCore `DeviceProperties`.
- **Fixed stale `IEEE80211_F_BGSCAN` scan wedge on `RUN -> SCAN` link-down.** `ieee80211_end_scan()` and `beginWCLScan()` now clear leftover `IEEE80211_F_BGSCAN` / `IEEE80211_F_DISABLE_BG_AUTO_CONNECT` flags whenever the station is no longer in `IEEE80211_S_RUN`, preventing every subsequent WCL scan from failing forever with `Busy (gate F_BGSCAN)` if a link drops mid-bgscan.
- **Persistent BHI DMA buffer reuse across firmware restarts and wake.** `qwz_mhi_fw_load_bhi()` now caches its 512 KB contiguous `<4GB` BHI DMA buffer in `psc->bhi_data` (matching `psc->amss_data`) and releases it only in `qwz_pci_detach()`, preventing `cannot allocate 524288 contiguous bytes below 4 GB` / `could not allocate BHI DMA data buffer` recovery loops after low-memory fragmentation.
- **Log cleanup.** Replaced leftover `AirportWCN7850` / `WCN7850` log strings and comments with `AirportWCN6855` / `WCN6855`.

### Bluetooth & Continuity (`bt1.1.1`)

- **macOS 26.7.5 (`25G450`) sleep guards & peer-address (RPA) page guard support.** Audited the `25G450` x86_64 `bluetoothd` slice, added `QcaPeerAddress25G450.{S,hpp}` and `QcaSleep25G450.{S,hpp}`, and updated `QcaPageGuard.inc` so experimental.9 sleep guards (HID wake prevention & BLE idle-hold suppression) and RPA peer-address patches activate on `25G450` instead of being restricted to `25G342`.
- **Background BLE scan duty-cycle relaxation for A2DP stability.** `QcaBluetooth::relaxScanDutyCycle()` in `IntelBTPatcher` relaxes continuous background BLE scans (`0x2041` / `0x200B` with interval ≥ 100 ms, such as macOS's 30 ms / 300 ms 10% Continuity scan) to ≤ 5% duty cycle (≥ 600 ms interval, capped at 1000 ms) while leaving short foreground pairing bursts untouched; prevents Classic A2DP audio queue overflows in dense BLE environments (opt out via `-qcascanrelaxoff`).
- **WCN6855-only Bluetooth firmware.** Trimmed `bluetooth/scripts/fetch-firmware.sh` and `bluetooth/firmware/SHA256SUMS` to bundle only WCN6855 2.0/2.1 firmware (17 images, ~498 KB kext), removing unused WCN785x (`00190200`) blobs.

## v0.0.11 (2026-12-28)

### macOS Tahoe 26.7.5 (`25G450`) Support

- **Wi-Fi native AWDL (`awdl0`) verified on macOS 26.7.5 (`25G450`).** Confirmed `25G450` ships the same signed kernel (`xnu-12377.161.15.702.20~3/RELEASE_X86_64`) and matching `IO80211`/`IOSkywalk`/`AWDL` vtables (`IO80211AWDLProtocol` 568/568, `IO80211InfraProtocol` 668/668); added `25G450` to `kVerifiedBuilds` in `wifi/include/AWDLBuildGuard.hpp`.
- **Bluetooth & Continuity (`bluetoothd`) adapted for macOS 26.7.5 (`25G450`).** Added `25G450` to `QcaBluetoothHci.hpp` and `check-continuity.py`. Verified against the pristine `25G450` x86_64 `bluetoothd` slice (`SHA-256 5a0e82658908b61c...`) that all 5 Continuity patch sites (`advertising2673`, `scanning2673`, `randomAddress2674`, `extendedConnection2674`, `extendedConnection2674b`) are byte-identical to `25G429` (`check-continuity.py --build 25G450` 5/5 unique single-page match, mask `0xe90`). Live-verified on hardware (`QcaContinuityBuildAllowed = Yes`, `QcaContinuityPatchMask = 3728`, `awdl0` active).

## v0.0.10 (2026-12-17)

### macOS Tahoe 26.7.4 (`25G429`) Support

- **Wi-Fi native AWDL (`awdl0`) verified on macOS 26.7.4 (`25G429`).** Audited all 9 `IO80211`/`IOSkywalk`/`AWDL` base classes against the live `25G429` KernelCollection (`kc-abi.py --check` & `--returns`, 100% match) and added `{"25G429", "xnu-12377.161.15.702.20~3/RELEASE_X86_64"}` to `kVerifiedBuilds` in `wifi/include/AWDLBuildGuard.hpp` (plus `Expected` maintenance-train fallback for future `26.7.x` updates with runtime vtable anchor verification).
- **Bluetooth & Continuity (`bluetoothd`) adapted for macOS 26.7.4 (`25G429`).** Added `25G429` and `xnu-12377.161.15.702.20~3/RELEASE_X86_64` to `QcaBluetoothHci.hpp`, and added the exact live-verified `26.7.4` `bluetoothd` Continuity patch patterns (`randomAddress2674`, `extendedConnection2674`, `extendedConnection2674b`) alongside the unchanged `advertising2673` and `scanning2673` sites (`check-continuity.py --build 25G429` 5/5 unique single-page match).

## v0.0.9 (2026-12-17)

### Wi-Fi Hardening & Performance

- **Zero LMAC SRNG shadow pointers on every ring setup (`qwz_hal_srng_setup`).** Clears `rdp`/`wrp` `hp_addr`/`tp_addr` entries for LMAC rings before early return, preventing stale pointer values from starving the RX refill ring across `qwz_stop()`/`qwz_init()` firmware restarts with persisted DMA buffers.
- **Strict `< 4 GB` / physical contiguity / alignment validation in `qwz_alloc_low()`.** Walks every physical segment via `getPhysicalSegment()` to verify full contiguity (`seg == base + off`), alignment, and `< 4 GB` bounds before exposing DMA memory to the chip.
- **Enable VHT SU Beamformee (`WMI_VDEV_PARAM_TXBF`) and HE MU/OFDMA (`WMI_VDEV_PARAM_SET_HEMU_MODE`).** Implements `qwz_mac_set_txbf_conf()` and `qwz_mac_set_he_mode()` (DL/UL OFDMA, SU/MU beamformee, and UL MU-MIMO when supported by both peers).
- **5 GHz VHT80 regulatory & 4-channel block validation (`qwz_vht_check_80mhz`).** Respects `REGULATORY_CHAN_NO_80MHZ` / `rule->max_bw` and clears `IEEE80211_CHAN_VHT80` on standalone channels (such as channel 165) or incomplete 80 MHz blocks while keeping VHT20/40.
- **Soft-assert routing for `KASSERT`.** Routes `KASSERT()` through `qwz_rassert_hit()` so `debug.qwz.softassert=1` logs rate-limited diagnostics instead of triggering a hard kernel panic on non-fatal assertions.

### Build & Verification Tooling

- **Assembler `.incbin` firmware embedding.** `wifi/scripts/fw_gen.py` and `wifi/build.sh` now link unmodified firmware blobs directly via `firmware/FwBinary.S` (`.incbin`) instead of generating multi-megabyte C byte arrays.
- **Live KernelCollection ABI, return-type, and KPI checks.** Added `wifi/tools/abi/kc-abi.py` (`--check` and `--returns`), `kpi-check.py`, `kclib.py`, and `wifi/tests/test_qwz_hardening.py`, wired into `.github/workflows/build.yml`.
- **Hardware verification (ASUS TUF A14 FA401UU, macOS Tahoe 26.7.3 / `25G342`):** `802.11ax` HE80 MCS 11 (**1201 Mbps**), WPA2/WPA3, `awdl0` active, `3.1 ms` gateway RTT, 0 errors.

## v0.0.8 (2026-12-16)

### Wi-Fi & AirDrop Control Plane

- **Dedicated high-priority control taskq (`qwzctrl`) for BA and key setup.** Moved `ba_task` and `setkey_task` off the shared `systq` onto `sc_ctrlwq`, eliminating contention with AWDL `mon_*` tasks so initial RX `ADDBA` completes on-channel in tens to hundreds of milliseconds without any fixed delay.
- **Fix RX BA teardown corrupting TID 0's REO reorder window.** `qwz_rx_agg_stop()` previously passed `peer->rx_tid` (TID 0) instead of `&peer->rx_tid[tid]` to `qwz_peer_rx_tid_reo_update()`, so tearing down any idle TID (e.g. TID 2 or TID 6) silently shrank TID 0's hardware reorder window to 1 while `net80211` still reported `0:AGREED w64`.
- **Native `net80211` hardware BA offload semantics (`IEEE80211_C_HW_BA`).** When `IEEE80211_C_HW_BA` is set on `ic_caps`, `net80211` no longer arms software Block Ack inactivity timers (`ba->ba_to`), allowing complete removal of `ieee80211_ba_keepalive()` and eliminating the last `getnsecuptime()` clock read from the RX hot path.
- **Association-generation isolation for BA tasks and `ADDBA Response` TX completion.** Added `qwz_ba_clear()` (called on disconnect, task teardown, and fresh `qwz_run`) to wipe stale `start_tidmask`/`stop_tidmask` bits and bump `ba_rx.gen`, and bound both `qwz_ba_task()` and outgoing `ADDBA Response` descriptors (`tx_data->ba_gen`) to the active generation. If the AP fails to ACK an `ADDBA Response`, `qwz_wmi_process_mgmt_tx_comp()` immediately sends a rate-limited `DELBA` to re-negotiate.
- **Always-on, clock-free zombie RX BA self-healing watchdog (`debug.qwz.barecover=1`).** Tracks RX MSDUs and non-empty RX reap batches with relaxed atomics. Under sustained high load (>= 300 pkt/s for 5 consecutive seconds) with TID 0 marked `AGREED` but averaging `< 2` MSDUs/batch, `qwz_watchdog()` sends a rate-limited `DELBA` (exponential backoff 30 s → 60 s → 120 s → 300 s, reset on healthy aggregation or reassociation).
- **REO hardware completion callback & unified radio admission arbiter (`qwz_radio_may`).** `qwz_peer_rx_tid_reo_update()` now logs and counts non-`SUCCESS` REO hardware statuses (`ba_rec` / `reo_fail` reported in `qwz: health: rxgap`), and `qwz_radio_may(sc, op)` centralizes time-critical station guards (active RX `ADDBA`, scans) for both AWDL auto-start and off-channel dwells.
- **Hardware verification (ASUS TUF A14 FA401UU, macOS Tahoe 26.7.3, AWDL `mon=149` active):** 3 consecutive Wi-Fi off/on cycles negotiated `ADDBA` in 26–365 ms with 0% loss; `networkQuality` measured **689–702 Mbps downlink** (739 Mbps peak) / **212–305 Mbps uplink**, **2.9–3.3 ms** LAN RTT, and zero BA/REO anomalies.

## v0.0.3 (2026-12-06)

### Wi-Fi

- **BA keepalive moved off the per-MSDU RX hot path and kept active on idle links.** `ieee80211_ba_keepalive()` now runs from `qwz_watchdog()` while associated (`IEEE80211_S_RUN`) instead of on every delivered MSDU in `qwz_dp_rx_deliver_msdu()`, eliminating hot-path clock reads while preventing hardware-offloaded REO/TX Block Ack sessions from expiring into DELBA when no unicast RX frames arrive.
- **Data-path timing stats are now opt-in (`debug.qwz.dpstat`).** Per-interrupt, RX, and TX timing plus the RX inter-arrival histogram are gated behind the new live `debug.qwz.dpstat` sysctl (`0` by default), avoiding hot-path `getnsecuptime()` calls and atomic updates during normal operation.
- **Atomic access for AWDL dwell scheduling.** Reads and writes of `mon_dwell_next_ns` in `qwz_mon.c` now use relaxed atomics.

### AirDrop

- **`qwzawdlsamechan` boot-arg parsing.** `if_qwz_pci.c` now reads `qwzawdlsamechan` (clamped to `0..2`) from `boot-args` at attach time to configure `qwz_nativesamechan`.

### Bluetooth

- **WCN6855 USB Bluetooth controller IDs added to `IntelBTPatcher`.** `QcaBluetoothHci::targetDevice()` now matches WCN6855 USB Bluetooth devices (`0x0489:0xe0c8/0xe0d0/0xe0e2`, `0x04ca:0x3a26`, `0x0cf3:0xe600`, `0x13d3:0x3566/0x3567`) in addition to WCN7850 (`0x0489:0xe10a`).

## v0.0.2 (2026-12-05)

Two defects fixed on hardware on 2026-12-04: Wi-Fi dropping to a crawl part-way through an association, and AirDrop being visible in one direction only. Both were verified after a reboot, on the same build.

### Wi-Fi

- **A link that suddenly runs at a few Mbit/s no longer stays there.** Symptom: mid-association the throughput collapses (2.8 Mbit/s measured, against 400+ afterwards), latency jumps, and nothing recovers it but toggling the interface. Cause: net80211 arms a Block Ack agreement's inactivity timer in only two places, the software reorder (`ieee80211_input_ba()`) and a BlockAck that reaches net80211 (`ieee80211_recv_ba()`). This driver reorders in the REO ring and leaves BlockAck to the firmware, so neither runs, the timer fires on a healthy link, `ieee80211_rx_ba_timeout()` sends a DELBA, and RX aggregation is dead for the rest of the association. The ADDBA is not retried, which is why only a reassociation brought the link back. `ieee80211_ba_keepalive()` now re-arms every AGREED TID from the RX delivery path, at most once every 20 ms.
- Measured on hardware after the fix: `rx_to` and `tx_to` stay at 0 across six samples (they climbed before), 34 MSDUs per interrupt under load against 0.87, 407 to 438 Mbit/s single stream, 4.3 ms average RTT to the router with no loss, and `tx_orphan`, `tx_fw_rel` and `refill_short` all 0. The access point asks for a 64-frame window and sends `ba_timeout_val` 0, so the agreements were never the problem.
- Evidence added to the health line, since the next regression will want it: interrupt, RX and TX cost accounting next to the packet counts; an RX inter-arrival histogram; per-TID BA state, window and timeout; and the REO push-reason drop counter, which had been compiled out. `debug.qwz.health=1` prints one snapshot on demand.

### AirDrop

- **An iPhone can find the Mac again.** The driver's AirDrop radio sits on the Wi-Fi channel (`qwzawdlsamechan=2`), and macOS then tells the peer, in the Data Path State TLV, which infrastructure network the Mac is joined to. The iPhone did not answer this Mac's Block Ack request in that configuration: 13% of its AirDrop data frames were acknowledged. The `-itlawdlhideinfra` boot argument strips the infrastructure BSSID, channel and address from that TLV and keeps the country and social channel map. Acknowledged frames went from 13% to 98% (115 of 117, then 201 of 205), and `ItlwmAWDLSyncInfraStripped` tracks `syncSent` one to one.
- Expect about 30 seconds after a reboot before the iPhone lists the Mac. That is macOS bringing `sharingd` up and advertising the service hash, plus the AirDrop peer timing locking on. It is not the driver, and it is not the old defect.

### Tools

- `wifi/scripts/qwz-dump-health.sh` reads the driver's log ring, which nothing else reaches: `qwz_log` does not go to unified logging, `dmesg` is empty on current macOS, and the only sink is the `QwzMacLog` I/O Registry property. Read it with `ioreg -a` and parse the plist; the text output truncates long properties.
- `wifi/scripts/capture-awdl.sh` takes a timed capture on `awdl0` and summarises it by frame type. The counters cannot separate "the Mac never sends a Master Indication" from "the iPhone ignores the one it sends" — both look like a healthy data path with an empty peer table — so the frames on the wire are the tie-breaker. tcpdump has no built-in duration limit on macOS, so the run is bounded by perl's `alarm` and `-U` flushes to disk.
- `wifi/scripts/install-efi-wcn6855.sh` and `wifi/scripts/set-bootargs-wcn6855.sh` install a kext into the ESP and edit `boot-args`, backing up to `~/EFI-backups/` and checking the plist before unmounting.

### Build

- **The `QwzMac` product compiles again, so CI is green for the first time.** `qwz_init()` and nine checks in `qwz_mon.c` used symbols that `ieee80211_var.h` declares only under `AIRPORT_WCL`: the `IEEE80211_EVT_DRIVER_*` event constants and the `ic_wcl_*` scan gate. The Airport product defines that macro, so local builds and hardware runs never noticed; CI builds `QwzMac`, which does not, and every push since 2026-12-02 failed. `QWZ_WCL_SCAN_REQ()` now expands to 0 on `QwzMac` and to the member under `AIRPORT_WCL`, so the Airport kext compiles to the same code (same size byte for byte, only debug line numbers differ).
- **One workflow builds everything, and it publishes.** The old one built `QwzMac` only — the product nobody installs — on a macOS 15 image, and carried two passes of an automatic `cxx_casts` patcher that rewrote sources to work around compiler errors, which is why a real regression could stay hidden behind a green check. The workflow now builds all four shipped kexts (plus `QwzMac`) on `macos-26-intel`, where the `__MAC_26_0` IO80211 headers the Airport product needs actually exist, and uploads one zip. A `v*` tag creates a release, `main` refreshes a rolling prerelease whose assets are replaced rather than accumulated, and the body is generated from the kext versions plus this changelog's `Unreleased` section. The 3.6 MB zip that used to sit in `wifi/release/` is gone: CI reproduces it, and a committed binary only gets stale.
- **A release no longer gets stuck as an invisible draft.** An upload that dies half way leaves a draft release behind, and `gh release view` treats a draft as missing: the tag lookup answers 404. The next run then concluded the release did not exist, tried to create it, and failed on the tag that was already taken — which is how `v0.0.2` came to exist in the API while the public page showed nothing. The job now finds the tag by listing releases — the list endpoint returns drafts, the by-tag endpoint answers 404 for them — replaces the assets, and publishes with an explicit `draft=false`; a fresh release is created as a draft and only published once its zip is attached.

## 1.0.0 beta 3 (2026-11-29)

Wi-Fi no longer dies after about three hours of uptime. WPA3-Personal, Wi-Fi 6 and 160 MHz channels work on the test machine, each behind its boot argument. Bluetooth experimental.10. Two kexts change.

| Kext | Version | Build |
|---|---|---|
| `AirportWCN7850.kext` | 0.0.2 | `w10-20261129` (new) |
| `BlueToolFixup.kext` | 2.7.3 | `experimental.9-sleep-guards` (unchanged) |
| `IntelBTPatcher.kext` | 2.5.0 | `1.1.0-experimental.10` (new) |
| `BluetoothWCN7850.kext` | 1.1.0 | (unchanged) |

Hardware results (2026-11-29, macOS 26.7.3 build 25G342, one WPA2/WPA3 Wi-Fi 6 router on channel 44 with a 160 MHz channel, which offers WPA3 without hash-to-element):

- The buffer leak is gone: in the first 9 minutes after the boot of build w10 the driver sent 34,482 commands to the firmware and the kernel's count of 2 KB network buffers in use stayed at about 4,860; it read 4,861 after 26 minutes. On the build before, the count rose by one for every command. Not yet watched past the old three-hour limit.
- WPA3-Personal works: macOS asks for the WPA3 join by itself, the SAE exchange is accepted (hunting-and-pecking), the four-way handshake completes, and protected management frames pass in both directions. Build w10 joined that way at boot.
- 802.11ax works with 2 streams (`itlwm_he=1`), on 80 MHz and, with `-qwzhe160`, on the router's 160 MHz channel: link rate 2161 Mbit/s on build w10. With build w3, three transfers of 30 to 100 seconds to another Wi-Fi client ran at about 270 to 295 Mbit/s without a stall, a figure bounded by that client's own 80 MHz link.
- AirDrop with default settings on build w10: a file sent to an iPhone arrived, at about 58 kB/s (about 20 MB in six minutes). The same file to a Mac on the same network went over the normal Wi-Fi network and arrived at once. Receiving from an iPhone was not measured on this build. See the AirDrop notes below for why sending to an iPhone is slow on this network.
- Bluetooth experimental.10 ran on the test machine all day. Reported working by the maintainer on its first boot: the iPhone finds the Mac for AirDrop, Handoff, an LE mouse, a keyboard, a game controller and Bluetooth audio. Not tested with it: Instant Hotspot, sleep and reconnecting after a wake, a fresh pairing, and the optional `-qcanodupfilter` comparison, which was never switched on.
- Approving with an Apple Watch works. Unlocking the screen with it does not (see below).
- Not run on hardware: WPA3 with hash-to-element, sleep and wake with this Wi-Fi build, the AirDrop repair after a scan. Not measured: Wi-Fi throughput against a wired host.

### Wi-Fi

- **Wi-Fi no longer dies after some hours of uptime.** Every command sent to the firmware kept its 2 KB network buffer for ever: the send completion frees the buffer recorded for its slot, and nothing recorded it. With the AirDrop radio running the driver sends about 14 commands a second, so the kernel's buffer pool was empty after about 3 hours 15 minutes; the firmware then crashed for want of receive buffers, and no restart could succeed until a reboot, because the restart needs buffers too. The fault is in every earlier build, 1.0.0 beta 1 and beta 2 included. Seen on hardware on 2026-11-29: 168,559 of the kernel's 172,038 buffers of that size in use, 7,169 requests denied, on a machine that had not slept. The buffer is now recorded once the send is on its way and freed by its completion; a test sends 24,522 messages through the production routines and checks that each is freed exactly once and that every failure leaves the buffer with the caller. Write-up: [`wifi/docs/CLAUDE-w10-buffer-leak.md`](wifi/docs/CLAUDE-w10-buffer-leak.md).
- WPA3-Personal (SAE) behind the `-itlwmwpa3` boot argument, with `debug.qwz.wpa3` as the switch while running. The exchange, its hash-to-element derivation and the P-256 arithmetic come from ForbiddenItlwm 0.7.0-alpha.4 (OpenBSD's SAE code on BearSSL); the Qualcomm side is this project's.
- An access point that offers WPA3 without hash-to-element is joined with the hunting-and-pecking derivation (this project's own code in `wifi/sae/`; `debug.qwz.saehnp 0` turns it off).
- Management frame protection (802.11w), which WPA3 requires: the group key is handled in software, protected management frames are prepared for the firmware to encrypt, and received ones are checked for replay. It is offered to WPA2 access points that support it as well, but only with the switch on.
- The session key of the four-way handshake is derived correctly for the SHA-256 key types (WPA3-Personal, PSK-SHA256): 384 bits, and the label without its terminating NUL. Before, the access point ignored message 2 and ended the join after eight seconds; a network offering PSK-SHA256 could not be joined for the same reason. The fix is ForbiddenItlwm's.
- A WPA2 passphrase of 33 to 63 characters handed over by macOS is accepted.
- 160 MHz channels for 802.11ax behind the `-qwzhe160` boot argument, with `debug.qwz.he160` as the switch while running. The firmware's own 160 MHz capability and stream count are used, as the current Linux driver does; the width of the access point's channel is read from its VHT, HT and HE operation elements. The association request offers 160 MHz only when the join runs on such a channel. Before, the driver never offered 160 MHz and stayed on the 80 MHz half of the access point's channel.
- Log ring: a line longer than the line buffer keeps its newline (it used to run into the next line), the buffer is 640 bytes, each AirDrop device's channel sequence is shown when it is first heard and when it changes, and the firmware's hardware-mode change events are decoded with their first word as the radio id.
- Tests: both derivations and the key derivation against the test vectors of IEEE Std 802.11-2020 Annex J.10 and an independent model, the refusals, and the rules for what macOS is shown.

### AirDrop

Nothing here changes AirDrop unless a switch is set. The work of the day was to find out why AirDrop to an iPhone became slow, or failed, once the router moved to channel 44, and to prepare the fix.

- What was found: the AirDrop radio of this driver sits on channel 149. With the router on channel 44, the other devices of the network spend 2 to 12 of the 16 entries of their AirDrop schedule on 44 and 1 to 3 on 149, so the radio meets them only briefly, and about a third of its data frames go unacknowledged.
- AirDrop radio on the Wi-Fi channel (off by default): with `qwzawdlsamechan=1` the AirDrop radio starts on the channel Wi-Fi is on when that is 44 or 149. It then needs no visits to another channel, which today take the radio away from Wi-Fi for about half of the time, whether or not AirDrop is in use. Hardware (2026-11-29, set by hand, router on channel 44 at 160 MHz): the interface starts cleanly beside the 160 MHz link, which is unaffected, and hears several times the traffic it gets on 149; but after any real Wi-Fi scan the firmware delivers only frames addressed to the interface itself and no broadcast AirDrop frame, until the interface is started again. Asking for promiscuous reception in the scan does not prevent it, and the firmware advertises neither the promiscuous-receive service nor the receive-filter service.
- Repair after a scan (off by default, not yet tested on hardware): `qwzawdlscanfix=N` puts the AirDrop interface back after each Wi-Fi scan when it is on the Wi-Fi channel, at one of four strengths; the strongest stops and starts it, which is the step that restored reception both times it was done by hand. `qwzawdlscanhold=1` instead answers ordinary scans from the known-network list. `wifi/tools/airdrop-repair-test.sh` finds the lightest strength that works. Notes: [`wifi/docs/CLAUDE-review-and-w9-scan-repair.md`](wifi/docs/CLAUDE-review-and-w9-scan-repair.md).
- AirDrop speed, first step (experimental, off by default): `debug.qwz.celldata` makes the device an AirDrop transfer goes to a proper firmware station of the AirDrop interface and sends its data through the firmware's data path. Today every AirDrop frame goes out singly through the management path at one fixed rate, which is why transfers run at well under 1 MB/s. First hardware runs (2026-11-29): the firmware accepts the station and acknowledges its frames within milliseconds, but more than half went unacknowledged while the radio shared its time between two channels, and no transfer has completed over it yet. A frame the data path reports unacknowledged is sent again like any other; the station is removed when it is no longer used (a station left behind was dropped by the firmware after twelve minutes, which then refused every frame of the AirDrop interface until a restart); and the data path now follows the device that is actually being sent data.
- Received AirDrop data frames are decoded with ForbiddenItlwm's correction of 2026-11-24 for the per-frame extension and presence fields; `-qwzawdldatastrict` restores the old decoding.
- Three further experiments, all off by default and none a fix on this firmware: a scan beside a same-channel AirDrop radio asks for promiscuous management reception (tested: it does not keep the radio hearing), passive listens on the Wi-Fi channel through the scan engine (never run on hardware), and a request to the firmware for promiscuous reception (the firmware does not offer that service). Notes: the `CODEX-*.md` files in [`wifi/docs/`](wifi/docs/).
- The driver publishes `QwzAWDLDataActive` and `QwzAWDLDataActiveChanged` in the I/O Registry: whether AirDrop data moved in the last three seconds, for the Bluetooth side's recorder.

### Apple Watch

- Approving with the Watch works with the Bluetooth kexts as they are: it needs Bluetooth only.
- Unlocking the screen does not work. The Bluetooth part completes (the Watch connects and the keys are exchanged within a second). macOS then looks for the Watch on the AirDrop radio for ten seconds and does not find it ("Ranging Timeout: Couldn't Find Peer"), and behind that step it asks the Wi-Fi card for a keyed distance measurement (ranging), which this driver does not implement and answers as unsupported. This build logs those requests, and the service that asks for an AirDrop peer, so that what macOS needs can be read. No measurement is faked.

### Bluetooth (experimental.10, only `IntelBTPatcher.kext` changes)

- The random address of an advertising set is sent to the controller again immediately before the set is first enabled. `-qcaadvretryoff` turns this off.
- An optional comparison for discovery, off unless `-qcanodupfilter` is given: the duplicate filter is switched off in extended scan requests. `-qcadupfilteroff` forces it off. Its effect on the Qualcomm controller, and on power use, is not measured.
- New diagnostic counters in the I/O Registry (`QcaContinuityEnable…`, `QcaContinuity…Scan…`). They count USB completions, not what the controller accepted or sent.
- The release binary no longer carries debug metadata.
- New read-only diagnostic tools: recorders for Continuity and Apple Watch sessions (`bluetooth/tools/`), with the test protocol for sleep and AirDrop timing in `bluetooth/docs/`.
- Neither change is claimed to make AirDrop find devices sooner or transfer faster; the hardware results above are a check that nothing regressed. Description and test procedure: [`bluetooth/docs/experimental-10-advertising.md`](bluetooth/docs/experimental-10-advertising.md).

## 1.0.0 beta 2 (2026-11-15)

Bluetooth experimental.9: the Mac can be put to sleep again. Only `BlueToolFixup.kext` changes.

| Kext | Version | Build |
|---|---|---|
| `AirportWCN7850.kext` | 0.0.2 | `f2v-20261115` (unchanged) |
| `BlueToolFixup.kext` | 2.7.3 | `experimental.9-sleep-guards` |
| `IntelBTPatcher.kext` | 2.5.0 | `1.1.0-experimental.6` (unchanged) |
| `BluetoothWCN7850.kext` | 1.1.0 | (unchanged) |

- A Bluetooth LE mouse or keyboard no longer cancels sleep: its activity is not reported as user activity while the Mac is going to sleep.
- Bluetooth no longer keeps the Mac awake when idle: nearby devices' advertisements of one kind no longer renew the stay-awake request. Their content is still processed.
- New off switches: `-qcabsleepoff` (both), `-qcabhidoff`, `-qcabidleoff`.

Tested on the test machine on 2026-11-15: a manual sleep with a Bluetooth LE mouse connected reached sleep and woke by the power button, and Bluetooth held no stay-awake request in ten samples over a minute of idle time (before: 24 of 24). Not confirmed yet: automatic sleep when idle, a long sleep, and the full device check after a wake. Details in the [Bluetooth sleep notes](bluetooth/docs/experimental-9-sleep.md).

## 1.0.0 beta 1 (2026-11-15)

The first release from this repository. Tested on macOS Tahoe 26.7.3 (25G342).

| Kext | Version | Build |
|---|---|---|
| `AirportWCN7850.kext` | 0.0.2 | `f2v-20261115` |
| `BlueToolFixup.kext` | 2.7.3 | `experimental.8-extended-legacy-peer` |
| `IntelBTPatcher.kext` | 2.5.0 | `1.1.0-experimental.6` |
| `BluetoothWCN7850.kext` | 1.1.0 | |

What works on the test machine with this set:

- Wi-Fi with WPA2 and WPA3 transition networks, 802.11ac; the driver recovers after sleep and wake.
- AirDrop in both directions through a native `awdl0` interface: about 670 kB/s receiving, about 255 kB/s sending.
- Personal Hotspot and Instant Hotspot on 2.4 and 5 GHz.
- Bluetooth pairing, audio, and LE mice, keyboards and game controllers.

Changes in the last Wi-Fi builds before this release:

- **f2v:** background scans no longer interrupt a running AirDrop transfer; the firmware protects management frames only when the join agreed to it, which stopped an iPhone's 5 GHz hotspot from dropping the connection right after the key handshake; no full scan after leaving a network; AirDrop send rate 24 Mbit/s.
- **f2u:** unacknowledged AirDrop data frames are sent again; the country code reaches the firmware, which opens the 5 GHz channels for active scanning.
- **f2t:** the beacon counters macOS's link watchdog reads are kept valid, which ended a disconnect 60 seconds after every join.
- **f2s:** a join scans the channel macOS names first (joins in about 0.25 s); a failed join leaves the network cleanly instead of blocking all scans; measured noise.

Known problem in this release: with a Bluetooth LE mouse connected, macOS cancels sleep about a second after it begins, and Bluetooth keeps the Mac from sleeping on its own when idle. Fixed in beta 2.

The other known limits are in the [README](README.md#known-limits).
