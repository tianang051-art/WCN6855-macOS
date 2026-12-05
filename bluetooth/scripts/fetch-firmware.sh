#!/bin/bash
# fetch-firmware.sh -> kext/FwData.cpp
# Downloads the WCN785x and WCN6855 Bluetooth firmware (RAM patch + NVM variants)
# from linux-firmware, checks it against firmware/SHA256SUMS, and embeds it into the kext.
# The firmware is Qualcomm's (LICENSE.QualcommAtheros_ath10k): redistributable in binary form,
# so it is fetched at build time and never committed.
set -euo pipefail
cd "$(dirname "$0")/.."
TAG=20260309
BASE=https://gitlab.com/kernel-firmware/linux-firmware/-/raw/$TAG
DL=firmware/dl
mkdir -p "$DL"

# --retry: gitlab.com drops connections often enough that a single failure
# should not abort a build.
fetch() { [ -s "$DL/$2" ] || curl -fsSL --retry 5 --retry-delay 3 --retry-all-errors \
  -o "$DL/$2" "$BASE/$1"; }
# WCN785x (ROM 0x00190200)
fetch qca/rampatch_usb_00190200.bin rampatch_usb_00190200.bin
for v in "" _0104 _0106 _0108 _0109 _010a _010c _010e _0110 _0111 _0112; do
  fetch qca/nvm_usb_00190200$v.bin nvm_usb_00190200$v.bin
done
# WCN6855 2.0 (ROM 0x00130200)
fetch qca/rampatch_usb_00130200.bin rampatch_usb_00130200.bin
for v in "" _0104 _0105 _0106 _0107 _0109 _0110; do
  fetch qca/nvm_usb_00130200$v.bin nvm_usb_00130200$v.bin
done
# WCN6855 2.1 (ROM 0x00130201)
fetch qca/rampatch_usb_00130201.bin rampatch_usb_00130201.bin
for v in "" _010a _010b _0303 _gf _gf_010a _gf_010b _gf_0303; do
  fetch qca/nvm_usb_00130201$v.bin nvm_usb_00130201$v.bin
done
fetch qca/NOTICE.txt NOTICE.txt
fetch LICENSE.QualcommAtheros_ath10k LICENSE.QualcommAtheros_ath10k

if [ -f firmware/SHA256SUMS ]; then
  (cd "$DL" && shasum -a 256 -c ../SHA256SUMS)
else
  (cd "$DL" && shasum -a 256 * > ../SHA256SUMS)
  echo "recorded firmware/SHA256SUMS (commit it)"
fi

python3 -I scripts/fw_gen.py kext/FwData.cpp "$DL"/rampatch_usb_*.bin "$DL"/nvm_usb_*.bin
