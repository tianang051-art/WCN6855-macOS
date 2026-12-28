# BluetoothWCN6855

Bluetooth for the **Qualcomm WCN6855** (FastConnect 6900 / QCNFA765) on macOS. The chip's Bluetooth half is a USB device (`04CA:3A26` in the tested machine) that boots with only a ROM; this kext pushes Qualcomm's RAM patch and NVM into it at boot, the way Linux's `btusb` does, and macOS's own Bluetooth stack takes it from there. The Wi-Fi half is in [`../wifi/`](../wifi/); status, install steps and boot arguments for both are in the [top-level README](../README.md).

**Tested on:** ASUS TUF A14 FA401UU (WCN6855 2.1, Bluetooth `04CA:3A26`, ROM `0x00130201`), macOS Tahoe 26.7.5 (25G450), OpenCore. Pairing, A2DP audio and LE devices work; the controller shows up in System Information with its own address.

## What gets built

Three kexts, all needed together:

- `BluetoothWCN6855.kext`: the firmware loader in `kext/`.
- `BlueToolFixup.kext`: [BrcmPatchRAM](https://github.com/acidanthera/BrcmPatchRAM)'s, with `patches/bluetoolfixup-continuity.patch` and the files it takes from `compat/`. It carries the board-id fix for macOS 26, the LE event mask that lets LE devices pair (`-btlfxlemask`), and the opt-in advertising path (`-qcaadv`).
- `IntelBTPatcher.kext`: [IntelBluetoothFirmware](https://github.com/OpenIntelWireless/IntelBluetoothFirmware)'s, with `patches/intelbtpatcher-continuity.patch`: the HCI handling for this controller.

The two companions are fetched at the commits pinned in `dependencies.lock.json`. The stock builds do not work for this controller.

The advertising path is experimental and restricted to Tahoe builds 25G332, 25G342, 25G429 and 25G450: see [docs/continuity-experimental.md](docs/continuity-experimental.md) and the two `experimental-*.md` notes for what it changes, how it was validated and its limits.

[Experimental.10](docs/experimental-10-advertising.md), shipped in release 1.0.0 beta 3, adds an address retry before advertising starts and an opt-in discovery comparison. It replaces only IntelBTPatcher and keeps BlueToolFixup experimental.9's sleep guards. Hardware verification is partial; the new switches and rollback are documented in that note.

The [2026-11-29 Bluetooth handoff](docs/CLAUDE-HANDOFF-sleep-airdrop.md) records the partial hardware results and the prepared sleep/AirDrop test protocol. Hotspot, sleep and controlled timing checks remain pending on that boot.

Native Apple Watch application approval passed one hardware test with the installed Bluetooth builds. Lock-screen unlock remains under investigation; see the [Watch handoff](docs/CLAUDE-HANDOFF-apple-watch.md) and [native diagnostic tools](docs/apple-watch-diagnostics.md). Approval success does not establish screen unlock or recovery after sleep.

## Install

**Before anything else: USB port mapping.** macOS only uses the first 15 ports of each USB controller, so without a port map the Bluetooth controller may not appear in `ioreg` at all. Make a map with [USBToolBox](https://github.com/USBToolBox/tool) (or USBMap) that includes the Bluetooth port; check with `ioreg -p IOUSB` that the Bluetooth device is listed before installing anything from here.

1. `Kernel → Add`: `Lilu.kext`, then `BlueToolFixup.kext` and `IntelBTPatcher.kext` (the builds from this repository; both are Lilu plug-ins), then `BluetoothWCN6855.kext`.
2. `NVRAM → Add → 7C436110-AB2A-4BBB-A880-FE41995C9F82`: add `-btlfxboardid -btlfxlemask` to `boot-args`, and `-qcaadv` for AirDrop discovery, Handoff and Instant Hotspot (see [boot arguments](../docs/boot-arguments.md)); `bluetoothExternalDongleFailed` = `00`; `bluetoothInternalControllerInfo` = 14 zero bytes. Put the same two keys under `NVRAM → Delete`.
3. Reboot.

Why the companions: Tahoe's `bluetoothd` boots the controller through a UART on a MacPro7,1 board-id, and only accepts Apple/Broadcom vendor ids. BlueToolFixup fixes both, but its board-id patch searched for a string macOS 26 removed, so the build here carries a fix for it (`patches/bluetoolfixup-continuity.patch`). IntelBTPatcher, despite the name, is a generic shim: without it `bluetoothd` restarts every 10 s on LE scan setup.

## What does not work, or is not tested

- Headset microphones are telephone quality (8 kHz CVSD). macOS enables wideband speech only through Apple and Broadcom vendor commands; a third-party controller stays narrowband. Playback is unaffected.
- Sleep/wake and a boot after a full power cut are not verified yet.
- Only `04CA:3A26` with ROM `0x00130201` (WCN6855 2.1, in the tested FA401UU) is verified. Other WCN6855 Bluetooth USB ids are untested.

Diagnostics: the kext publishes `Log`, `Stage` and `LastResult` in the I/O Registry (`ioreg -r -c BluetoothWCN6855 -w0`); `-qcabtoff` disables it, `qcabt_stage=<n>` parks it before a stage. `tools/qcabt` does the same download from userspace. The bring-up log with every wrong turn is in [docs/04-bringup.md](docs/04-bringup.md).

## Building

Command Line Tools, git, curl, python3 (Xcode for the two companion kexts, whose upstream builds are Xcode projects):

```bash
bash scripts/build-continuity.sh
```

This runs the host tests, fetches the firmware and the pinned dependencies, and builds all three kexts. The steps can also be run one at a time: `scripts/fetch-firmware.sh && ./build.sh` for the loader, `scripts/build-bluetoolfixup.sh` and `scripts/build-intelbtpatcher.sh` for the companions.

Results in `build/`. The firmware is fetched from linux-firmware (pinned release, checksums in `firmware/SHA256SUMS`) and embedded; it is Qualcomm's, redistributable in binary form, not committed.

## Credits

Linux `drivers/bluetooth/btusb.c` and linux-firmware; [IntelBluetoothFirmware](https://github.com/OpenIntelWireless/IntelBluetoothFirmware) and [BrcmPatchRAM](https://github.com/acidanthera/BrcmPatchRAM) for the pattern and the companion kexts; [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK). MIT, see `LICENSE`; the firmware has its own licence.
