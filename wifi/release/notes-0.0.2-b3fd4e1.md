Third build of 0.0.2. Fixes the Wi-Fi slowdown that needed an interface toggle, and
the one-way AirDrop discovery. Built from `b3fd4e1`.

**AirportWCN6855-0.0.2-b3fd4e1.zip** contains the kext with the firmware embedded;
nothing else is needed. Install as before: copy to `EFI/OC/Kexts`, add it under
`Kernel → Add` with `MinKernel` 25.0.0, reboot.

Boot arguments this build expects (they were already in `boot-args` on the test
machine, and AirDrop needs the first three):

```
-qwzawdlnative -itlawdlnativeup -itlawdlhideinfra qwzawdlsamechan=2
```

Changes since the 0.0.2 release

- A link that fell to a few Mbit/s part-way through an association stays up.
  net80211 arms a Block Ack inactivity timer only in the software-reorder path and
  when a BlockAck reaches net80211; this driver does both in firmware, so the timer
  fired on a healthy link, a DELBA killed RX aggregation, and the ADDBA was never
  retried. `ieee80211_ba_keepalive()` now re-arms every AGREED TID from the RX path.
  Measured after the fix: 34 MSDUs per interrupt under load against 0.87 before,
  407 to 438 Mbit/s single stream, 4.3 ms average RTT, `rx_to`/`tx_to` at 0.
- AirDrop is no longer one-way. With the AirDrop radio on the Wi-Fi channel, the
  Data Path State TLV told the peer which infrastructure network the Mac was on and
  the iPhone stopped answering Block Ack: 13% of data frames acknowledged. The new
  `-itlawdlhideinfra` boot argument strips that TLV down to the country and social
  channel map. Acknowledged frames: 98% (115/117, then 201/205).
- The AirDrop radio no longer takes the channel away from Wi-Fi for half the time
  when nothing is being transferred: one 64 ms visit after at least 940 ms in idle,
  about 6% duty, and a transfer wakes the old profile immediately.
  `debug.qwz.nativeidlevisit=0` restores the old behaviour while running.
- `debug.qwz.health=1` prints one snapshot of the data path and the per-TID Block
  Ack state. It goes to the `QwzMacLog` I/O Registry property, not to unified
  logging; `wifi/scripts/qwz-dump-health.sh` reads it.

Known, not a defect: the iPhone lists the Mac about 30 seconds after a reboot. That
is macOS bringing `sharingd` up and the AirDrop peer timing locking on.

Tested on macOS 26.7.3 (25G342), WCN6855 on channel 149, one Wi-Fi 6 router.
Not tested with this build: sleep and wake, 160 MHz, 6 GHz, scans during a transfer.
