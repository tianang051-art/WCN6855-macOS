# WCN6855-macOS

Native Wi-Fi 6 (`802.11ax`), WPA3, Bluetooth, AirDrop (`awdl0`), and Handoff for the **Qualcomm FastConnect 6900 / WCN6855 (`QCNFA765`)** on macOS Tahoe 26 — no OCLP required.

Ported from [Marc051297/WCN7850-macOS](https://github.com/Marc051297/WCN7850-macOS) (WCN7850 / `ath12k`) to the **WCN6855 (`ath11k`)** hardware generation.

## Components

Two drivers live in this repository, each in its own directory with its own licence:

| Directory | Output | Role |
|---|---|---|
| [`wifi/`](wifi/) | `AirportWCN6855.kext` | Native macOS Wi-Fi driver via Apple's `IO80211Family` + `IOSkywalkFamily`, with native `awdl0` interface for AirDrop |
| [`bluetooth/`](bluetooth/) | `BluetoothWCN6855.kext` (+ patched `BlueToolFixup.kext` & `IntelBTPatcher.kext`) | USB firmware loader for WCN6855 Bluetooth + Continuity LE advertising companion kexts |

> **Note:** `BlueToolFixup.kext` and `IntelBTPatcher.kext` must be the Continuity-patched builds from this repository's [Releases](https://github.com/tianang051-art/WCN6855-macOS/releases), not stock Acidanthera / OpenIntelWireless releases.

## Download

Every push to `main` refreshes the rolling prerelease; a `v*` tag cuts a real
release. Both carry the same four kexts — `AirportWCN6855.kext`,
`BluetoothWCN6855.kext`, `BlueToolFixup.kext`, `IntelBTPatcher.kext` — plus an
`INSTALL.txt` with the `Kernel → Add` entries and the boot arguments they expect.
Take all four from the same build: the two Lilu plug-ins are patched in this tree
and mismatched copies are the usual cause of "AirDrop works one way".


## Feature Status

Tested on real hardware (**ASUS TUF A14 `FA401UU`**, AMD Ryzen 7 8845H, macOS Tahoe **26.7.5 / Build `25G450`**; earlier measurements were taken on 26.7.3 / `25G342` and re-verified on 26.7.4 / `25G429`):

| Feature | Status | Notes |
|---|---|---|
| Native Wi-Fi (`IO80211Family` + `IOSkywalkFamily`) | Works | No OCLP needed; System Settings / Control Center Wi-Fi UI works natively |
| Fast WCL Scan & Auto-Connect | Works | 2.4 GHz ~500 ms, 5 GHz ~3 s, join ~0.25–0.3 s with saved passwords |
| Private Wi-Fi Address (MAC randomization) | Works | Fixed via `IEEE80211_EVT_DRIVER_RESET_BEGIN/READY/STOPPED` |
| Wi-Fi 5 (`802.11ac`, VHT80 2x2 MIMO) | Works | Default |
| Wi-Fi 6 (`802.11ax`, HE80 2x2 MIMO, 1024-QAM) | Works | Enable with `itlwm_he=1` |
| WPA2-Personal & WPA3-Personal (SAE + MFP) | Works | Enable WPA3 with `-itlwmwpa3` |
| Long Uptime & Wi-Fi Off/On Stability | Works | All DP SRNG rings, `link_desc_banks`, scatter lists, and `rx_tid_mem` `<4 GB` DMA buffers persisted across `qwz_stop`/`qwz_init` |
| Bluetooth 5.3 (Audio / AirPods / LE) | Works | Pair LE devices with `-btlfxlemask` |
| AirDrop (`awdl0`, bidirectional iPhone ↔ Mac) | Works | Verified multi-MB transfers with 0 errors on `25G342`; `awdl0` verified active on `25G429` and `25G450` |
| Handoff (Continuity) | Works | Verified working with `-btlfxboardid -btlfxlemask -qcaadv` |
| 6 GHz (Wi-Fi 6E) / 160 MHz | Untested | Not yet verified on WCN6855 |
| Apple Watch Unlock / iPhone Mirroring | Not supported | Requires Apple ranging / security hardware |

## Tested Hardware

- **Machine**: ASUS TUF A14 (`FA401UU`, AMD Ryzen 7 8845H)
- **Wi-Fi (PCIe)**: `17CB:1103`, subsystem `11AD:A84D` (Lite-On OEM, WCN6855 hw2.1 / FastConnect 6900)
- **Bluetooth (USB)**: `04CA:3A26` (WCN6855 2.1, `rom 0x00130201`)
- **OS**: macOS Tahoe 26.7.5 (`25G450`); earlier measurements on 26.7.3 (`25G342`) and 26.7.4 (`25G429`), OpenCore, `Lilu.kext`

Other WCN6855 (`17CB:1103`) cards using the same `hw2.1` firmware should work, though only the board above has been verified so far.

## Installation

1. Copy the four kexts into `EFI/OC/Kexts/`:
   - `BlueToolFixup.kext` (Continuity-patched)
   - `IntelBTPatcher.kext` (Continuity-patched)
   - `BluetoothWCN6855.kext`
   - `AirportWCN6855.kext`
2. Add them to `Kernel → Add` in `config.plist` **after `Lilu.kext`**, in the order listed above, and give `AirportWCN6855.kext` `MinKernel` `25.0.0`. Do **not** load stock `itlwm`, `AirportItlwm`, `BTLEAdvFixup`, or stock `BlueToolFixup`/`IntelBTPatcher` alongside them.
3. Add the boot arguments below to `NVRAM → Add → 7C436110-AB2A-4BBB-A880-FE41995C9F82 → boot-args`:

```text
itlwm_cc=US itlwm_he=1 -itlwmwpa3 -btlfxboardid -btlfxlemask -qcaadv -qwzawdlnative -itlawdlnativeup -itlawdlcoexdata -itlawdlmitx -itlawdlelicit qwzawdlsamechan=2 -itlawdlhideinfra
```

Replace `US` with your two-letter country code (e.g. `CN`, `DE`, `JP`). Note that AirDrop uses channel 149, which macOS restricts in some regions.

4. *(Optional)* Add `DeviceProperties` for your Wi-Fi PCIe path (e.g. `PciRoot(0x0)/Pci(0x2,0x2)/Pci(0x0,0x0)`). `model` and `device_type` are cosmetic; `AirportWCN6855.kext` now disables PCIe ASPM automatically via `IOPCIFamily` on start and wake, so `pci-aspm-default` is no longer required:
   - `model` (`String`): `Qualcomm FastConnect 6900 (WCN6855)`
   - `device_type` (`String`): `Network controller`
5. Make sure your Bluetooth USB port is mapped within macOS's 15-port USB limit.
6. Reboot.

> **Important before macOS updates:** Boot once **without** `-qcaadv` before installing any macOS update. `-qcaadv` patches `bluetoothd` pages in memory, which can interfere with the macOS updater's integrity checks.

### Boot Arguments Reference

| Argument | Purpose |
|---|---|
| `itlwm_cc=XX` | Regulatory country code passed to firmware |
| `itlwm_he=1` | Enable Wi-Fi 6 (`802.11ax` HE80) |
| `-itlwmwpa3` | Enable WPA3-Personal (SAE) + Management Frame Protection |
| `-btlfxboardid` | Allow `bluetoothd` to initialize third-party Bluetooth controllers |
| `-btlfxlemask` | Widen LE event mask so Bluetooth LE peripherals pair properly |
| `-qcaadv` | Enable Continuity / AirDrop / Handoff BLE advertising (`25G332` / `25G342` / `25G429` / `25G450`) |
| `-qwzawdlnative` | Create the native `awdl0` interface inside `AirportWCN6855.kext` |
| `-itlawdlnativeup` | Allow `awdl0` to service macOS AWDL requests |
| `-itlawdlcoexdata` | Enable AirDrop data transfer while staying connected to Wi-Fi |
| `-itlawdlmitx` | Transmit AWDL master indication frames prepared by macOS |
| `-itlawdlelicit` | Populate peer fields in AWDL sync frames so nearby devices respond |
| `qwzawdlsamechan=2` | Start the AirDrop radio on the Wi-Fi channel (44/149) instead of beside it on 149; part of the verified configuration, see [boot-arguments.md](docs/boot-arguments.md) |
| `-itlawdlhideinfra` | Test flag (#24): strip the infrastructure fields from AWDL Data Path State TLVs; part of the verified configuration, see [boot-arguments.md](docs/boot-arguments.md) |
| `qwzcelldata=N` | Optional (`0..2`, default `0`): route unicast AirDrop TX frames through the firmware data path (`1` = 802.11a, `2` = 802.11n 2x2) instead of the management path; also controllable live via `debug.qwz.celldata` |

Without the five AirDrop flags (`-qwzawdlnative` … `-itlawdlelicit`), `AirportWCN6855.kext` operates as a plain native Wi-Fi 6 + WPA3 driver.

## Key WCN6855 (`ath11k`) Porting Highlights

Compared to the upstream WCN7850 (`ath12k`) driver, the `wcn6855` branch includes:

- **Core `ath11k` / WCN6855 bring-up**: single-MSI IRQ handling, `mon_status_ring` setup, `IEEE80211_AID()` masking for `WMI_PEER_ASSOC_CMDID`, and full `m_makespace` prepend/middle/append support in `qwz_compat.cpp`.
- **Wi-Fi 6, WPA3 & Fast WCL**: `#ifdef AIRPORT_WCL` fast scan + `join_hint`, VHT80 & HE80 2x2 MIMO rate reporting (`qwz_dp_rx_h_rate`), `qwz_wpa3_sync()`, and `DRIVER_RESET_BEGIN/READY/STOPPED` events for macOS Private Wi-Fi Address.
- **Native Tahoe `awdl0` on WCN6855**:
  - **1-credit WMI sharing**: WCN6855 firmware grants only 1 WMI credit (vs. 2+ on WCN7850); `qwz_mon_tx_room()` was updated so AWDL shares the single credit instead of starving with `TX = 0`.
  - **REO exception ring capture**: peer-less AWDL data frames (mDNS/IPv6) arriving without a peer queue are tapped before drop.
  - **HTC buffer ownership fix**: prevents command-buffer leaks under sustained AWDL traffic.
- **Full `<4 GB` DP DMA persistence**: keeps all DP SRNG rings (`tcl_comp`, `tcl_data`, `reo_dst`, `wbm_*`, `rxdma_*`, `mon_*`), `link_desc_banks` (2 MB), idle scatter lists, and `rx_tid_mem` allocated across `qwz_stop()` / `qwz_init()` (zeroed on reuse, freed on `qwz_detach()`) so Wi-Fi re-initialization after long uptime, toggle, or sleep/wake never fails with `ENOMEM` (`12`) due to low-memory fragmentation.

## Building from Source

### Wi-Fi (`AirportWCN6855.kext`)

Requires macOS with Xcode Command Line Tools, `git`, `curl`, and `python3`:

```bash
cd wifi
scripts/fetch-firmware.sh
PRODUCT=AirportWCN6855 ./build.sh     # or omit PRODUCT to also build QwzMac.kext
```

Output: `wifi/build/AirportWCN6855.kext`.

### Bluetooth (`BluetoothWCN6855.kext` + Companion Kexts)

`BluetoothWCN6855.kext` builds with the command line tools alone:

```bash
cd bluetooth
scripts/fetch-firmware.sh
./build.sh                            # -> build/BluetoothWCN6855.kext
```

`BlueToolFixup.kext` and `IntelBTPatcher.kext` are upstream Xcode projects with
this tree's patches applied, so they need full Xcode (`xcodebuild`):

```bash
cd bluetooth
scripts/build-bluetoolfixup.sh        # -> build/BlueToolFixup.kext
scripts/build-intelbtpatcher.sh       # -> build/IntelBTPatcher.kext
```

`bash bluetooth/scripts/build-continuity.sh` runs the firmware fetch, all three
builds and the packaging in one go.

### Automation

`.github/workflows/build.yml` builds the four shipped kexts (plus `QwzMac.kext`,
which is compiled but not shipped) on an Intel runner with the macOS 26 SDK, then
publishes them: a `v*` tag creates a release, `main` refreshes a rolling
prerelease, pull requests build only.

### Host Unit Tests

```bash
for t in wifi/tests/test_*.py; do python3 "$t"; done
python3 wifi/tools/test_awdl.py
bash bluetooth/scripts/test-continuity.sh
```

## Known Limits

- **Build-pinned AirDrop & Continuity**: `awdl0` and `-qcaadv` verify the macOS build before activating. Verified builds: `25G332`, `25G342`, `25G429`, `25G450`. Later 26.7.x security updates on the same Tahoe kernel train are allowed for `awdl0` only when the runtime `IO80211AWDLProtocol` vtable anchor check passes; on unsupported builds they stay off while plain Wi-Fi and Bluetooth continue to work.
- **Tested on one machine**: Only verified on an ASUS TUF A14 (`FA401UU`, `17CB:1103` / `11AD:A84D` + `04CA:3A26`) with AMFI relaxed.
- **Single Bluetooth controller**: `-qcaadv` patches `bluetoothd` process-wide; use WCN6855 as the only Bluetooth controller.

## Licences & Credits

Each directory retains its own licence files; see [LICENSES.md](LICENSES.md) for the full overview.

- **[Marc051297](https://github.com/Marc051297/WCN7850-macOS)**: upstream WCN7850 macOS Tahoe driver, native `awdl0` AirDrop, Wi-Fi 6, WPA3, and Continuity Bluetooth patches.
- **[razvanccr](https://github.com/razvanccr)**: original `AirportWCN7850` / `BluetoothWCN7850` and monitor-mode AirDrop work.
- **OpenBSD `qwz(4)`** (Stefan Sperling & OpenBSD developers) and **Linux `ath11k` / `ath12k`**: Qualcomm Wi-Fi driver core.
- **[itlwm](https://github.com/OpenIntelWireless/itlwm)** (zxystd) and **AirportItlwm** (laobamac): 802.11 stack and Apple `IO80211` / `IOSkywalk` layer.
- **[ForbiddenItlwm](https://github.com/retropineaple/ForbiddenItlwm)** (retropineaple): native Tahoe `awdl0` interface and `BTLEAdvFixup` signatures.
- **[Acidanthera](https://github.com/acidanthera)**: `Lilu`, `BrcmPatchRAM` (`BlueToolFixup`), `MacKernelSDK`; **[OpenIntelWireless](https://github.com/OpenIntelWireless)**: `IntelBluetoothFirmware` (`IntelBTPatcher`).
- **Qualcomm**: WCN6855 / WCN7850 firmware, redistributable in binary form under `LICENSE.QualcommAtheros_ath10k`.
- **AI Co-Authors**: Ported, debugged, and verified with **Gemini (Google / Antigravity)** and **Codex (OpenAI)**.
