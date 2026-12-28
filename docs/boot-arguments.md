# Boot arguments and runtime switches

Boot arguments go in OpenCore's `boot-args`. Runtime switches are set with `sudo sysctl <name>=<value>` and return to their defaults at every boot.

## Bluetooth

| Argument | Read by | What it does |
|---|---|---|
| `-btlfxboardid` | BlueToolFixup | Applies the board-id fix `bluetoothd` needs to start the controller with SMBIOS MacPro7,1 on Tahoe. Required |
| `-btlfxlemask` | BlueToolFixup | Widens the LE event mask. Without it LE mice, keyboards and game controllers connect but never pair |
| `-qcaadv` | BlueToolFixup, IntelBTPatcher | Turns on LE advertising, extended scanning and connections, and the Qualcomm HCI handling. Needed for iPhones to find the Mac (AirDrop, Handoff) and for Instant Hotspot. Only active on macOS 25G332, 25G342, 25G429 and 25G450 |
| `-qcaadvoff` | BlueToolFixup, IntelBTPatcher | Forces the `-qcaadv` path off |
| `-qcarpaoff` | BlueToolFixup | Turns off the peer-address handling added in experimental.7 and .8 |
| `-qcabsleepoff` | BlueToolFixup experimental.9 | Disables both new sleep guards; retains experimental.8 behavior |
| `-qcabhidoff` | BlueToolFixup experimental.9 | Disables only the sleep-state guard on the LE HID wake notification |
| `-qcabidleoff` | BlueToolFixup experimental.9 | Disables only the manufacturer-type 21 passive assertion policy |
| `-qcaadvretryoff` | IntelBTPatcher experimental.10 | Turns off the new address retry: the random address of an advertising set is no longer sent again before the set is first enabled |
| `-qcanodupfilter` | IntelBTPatcher experimental.10 | Optional comparison, off unless given: switches the duplicate filter off in extended scan requests. Its effect on the Qualcomm controller and on power use is not measured |
| `-qcadupfilteroff` | IntelBTPatcher experimental.10 | Forces that comparison off, even when `-qcanodupfilter` is present |
| `-qcabtoff` | BluetoothWCN6855 | Disables the firmware loader |
| `qcabt_stage=<n>` | BluetoothWCN6855 | Stops the loader before stage n, for diagnosis |

Boot once without `-qcaadv` before every macOS update.

The background, validation and diagnostic keys are in [`bluetooth/docs/continuity-experimental.md`](bluetooth/docs/continuity-experimental.md) and the `experimental-*.md` files beside it. The three experimental.10 arguments need `-qcaadv`.

## Wi-Fi

| Argument | What it does |
|---|---|
| `itlwm_cc=<CC>` | Two-letter country code. Passed to the firmware, which then opens the channels that country allows |
| `itlwm_he=1` | Turns on Wi-Fi 6 (802.11ax). Works on the test machine; 160 MHz channels need `-qwzhe160` too |
| `-qwzhe160` | With `itlwm_he=1`: an 802.11ax join uses the access point's 160 MHz channel when the access point runs one. Without it joins are never wider than 80 MHz. Works on the test machine (2 streams at 160 MHz) |
| `-itlwmwpa3` | Turns on WPA3-Personal (SAE) and management frame protection. macOS is then shown WPA3 networks as WPA3 instead of WPA2. On the test machine a WPA3-only network joins; with the switch off it is not offered. Transition mode (mixed WPA2/WPA3) does not work |
| `qwzawdlsamechan=1` | The AirDrop radio starts on the channel Wi-Fi is on when that is 44 or 149, instead of on 149 beside it. `=2` is the same with the AirDrop interface started on a copy of the Wi-Fi channel setting instead of its own. Meant to be paired with `qwzawdlscanfix` once that is proven; the configuration v0.0.10 was verified with on the tested machine runs `=2` without scanfix. Without it nothing changes |
| `qwzawdlscanfix=N` | With the AirDrop radio on the Wi-Fi channel: after each Wi-Fi scan the AirDrop interface is put back on the channel it is using. 1 restarts it, 2 and 4 rewrite the channel, 3 asks the firmware to keep it there while scanning. 1 is the tested value. `debug.qwz.nativescanfix` is the same switch while running |
| `qwzawdlscanhold=1` | With the AirDrop radio on the Wi-Fi channel: ordinary scans are answered from the list of networks already known and never reach the firmware (joins and hotspot scans still scan for real). An alternative to `qwzawdlscanfix`; the network list then goes stale. Off unless given |
| `-novht` | Falls back to 802.11n |
| `-noht40` | 20 MHz channels only on 802.11n |
| `-qwzoff` | Disables the driver |
| `-qwznowakefix` | Restores the old wake path, without the firmware reload |
| `-qwznoradioreset` | Wi-Fi off and on stops the interface only, without a chip reset |
| `-qwznostallfix` | Turns off the restart after a data stall |
| `-qwzstallsbr` | Makes the second data-stall restart reset the PCIe link |

## AirDrop

| Argument | What it does |
|---|---|
| `-qwzawdlnative` | Master switch. Creates the `awdl0` interface inside the Wi-Fi kext. Only on macOS builds the driver has verified (25G241, 25G332, 25G342, 25G429, 25G450); later 26.7.x security updates on the same kernel train activate only when the runtime `IO80211AWDLProtocol` vtable anchor check passes |
| `-itlawdlnativeup` | Lets `awdl0` accept macOS's AWDL requests |
| `-itlawdlcoexdata` | Carries AirDrop data while the Mac stays on its Wi-Fi network |
| `-itlawdlmitx` | Transmits the AWDL master indication frames macOS prepares |
| `-itlawdlelicit` | Adds the peer fields to AWDL sync frames so that other devices answer |
| `-itlawdlhideinfra` | Test flag (#24): removes the infrastructure BSSID/channel and address fields from the Data Path State TLV in AWDL sync frames, so peers do not learn which Wi-Fi network and channel the Mac is on. In the tested machine's configuration; without it nothing changes |
| `-qwzawdlmanual` | Does not start the AirDrop radio automatically after a join |
| `-qwzawdlpeerpauseoff` | Sends without waiting for the receiver's listening windows |
| `-qwzawdldatastrict` | Decodes received AirDrop data frames as the builds before `w10` did, without the correction for the per-frame extension and presence fields |
| `-itlawdlanybuild` | Skips the macOS build check. For development only; the class layout may not match |

The tested machine uses the first five, and for Wi-Fi `itlwm_he=1`, `-qwzhe160` and `-itlwmwpa3`. The names starting with `-itlawdl` are kept from ForbiddenItlwm so the two trees stay comparable.

## Runtime switches worth knowing

| Switch | Default | What it does |
|---|---|---|
| `debug.qwz.publish` | | Write 1 to publish the log ring as `QwzMacLog` in the I/O Registry |
| `debug.qwz.nativescanrest` | 120 | While an AirDrop transfer runs, background scans are answered from the known-network list and a real scan runs at most once in this many seconds. 0 turns this off |
| `debug.qwz.monrate` | 24 | Send rate of the AirDrop radio in Mbit/s (6 to 54). 0 uses the firmware's own |
| `debug.qwz.nativeresend` | 6 | How often an unacknowledged AirDrop data frame is sent |
| `debug.qwz.pmfstrict` | 1 | Management frames are protected only when the join agreed to it. 0 protects them whenever the access point offers it |
| `debug.qwz.wpa3` | 0, or 1 with `-itlwmwpa3` | The WPA3 switch while running. 0 turns WPA3 and management frame protection off from the next join, without a reboot: turn Wi-Fi off and on afterwards |
| `debug.qwz.celldata` | 0 | Experimental probe for faster AirDrop: 1 or 2 sends AirDrop data for the device a transfer goes to through the firmware's data path instead of one management frame at a time (1: the device set up as an 802.11a station, 2: as 802.11n). On the test machine the firmware accepts such a station and acknowledges its frames; no transfer has completed over it yet. 0 is the behaviour of every earlier build |
| `debug.qwz.nativesamechan` | 0, or the value of `qwzawdlsamechan` | Where the AirDrop radio starts by itself: 0 on channel 149 beside Wi-Fi, 1 or 2 on the Wi-Fi channel when that is 44 or 149 (see `qwzawdlsamechan`). Read each time the AirDrop radio starts; `debug.qwz.mon=<channel>` still moves it by hand |
| `debug.qwz.rangedump` | 0 | Diagnostic: 1 also shows the first bytes of a ranging request from macOS in the log ring (never the request that carries a key). Ranging, which unlocking with an Apple Watch needs, is not implemented; every such request is answered as unsupported |
| `debug.qwz.nativescanfix` | 0, or the value of `qwzawdlscanfix` | The repair of the AirDrop interface after a Wi-Fi scan while running: 0 off, 1 to 4 as for `qwzawdlscanfix`. Counted in `QwzAWDLRadioStats` (`scanRepairs…`) |
| `debug.qwz.nativescanhold` | 0, or 1 with `qwzawdlscanhold=1` | 1 keeps ordinary scans from the firmware while the AirDrop radio is on the Wi-Fi channel |
| `debug.qwz.nativescanpromisc` | 1 (`qwzawdlscanrx=0` turns it off) | With the AirDrop radio on the Wi-Fi channel a scan also asks for promiscuous management reception. Tested on hardware: it does not keep the AirDrop interface hearing after the scan |
| `debug.qwz.nativehomelisten` | 0 (`qwzawdlhomelisten=1`) | Experimental: passive listens on the Wi-Fi channel itself through the scan engine. Never run on hardware |
| `debug.qwz.nativerxctl` | 0 (`qwzawdlrxctl=1`) | Experimental: asks the firmware for promiscuous reception. Does nothing on the tested firmware, which does not advertise that service |
| `debug.qwz.he160` | 0, or 1 with `-qwzhe160` | The 160 MHz switch while running. 0 keeps the next join at 80 MHz, without a reboot: turn Wi-Fi off and on afterwards |
| `debug.qwz.saehnp` | 1 | An access point that offers WPA3 without hash-to-element is joined with the older hunting-and-pecking derivation. 0 joins such a network as WPA2 |
| `debug.qwz.joinidle` | 1 | No full scan after leaving a network. 0 restores the scan |
| `debug.qwz.joinhint` | 1 | A join scans the channel macOS names first. 0 scans every channel |
| `debug.qwz.authfast` | 1 | An unacknowledged authentication frame is retried within a second. 0 waits 5 seconds |
| `debug.qwz.regcc` | 1 | The country code is set with the firmware's current-country command. 0 uses the init command only |

The other `debug.qwz.*` switches belong to experiments and diagnosis. Each one is described where it is declared, in [`wifi/qwz/qwz_sysctl.cpp`](../wifi/qwz/qwz_sysctl.cpp).
