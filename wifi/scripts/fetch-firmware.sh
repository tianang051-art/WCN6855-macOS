#!/bin/bash
# fetch-firmware.sh -> firmware/FwBinary.cpp
# Downloads the WCN6855 (FastConnect 6900) firmware from linux-firmware, checks it,
# and compiles it into a C++ table that loadfirmware() serves from.
# The firmware is Qualcomm's (LICENSE.QualcommAtheros_ath10k): redistributable
# in binary form, so it is fetched at build time and never committed.
set -euo pipefail
cd "$(dirname "$0")/.."
TAG=20260309
BASE=https://gitlab.com/kernel-firmware/linux-firmware/-/raw/$TAG
DL=firmware/dl
mkdir -p "$DL"

fetch() {  # fetch <path in linux-firmware> <local name>
  # gitlab.com is a single point of failure here, and one dropped connection
  # aborts the whole build; retry before giving up.
  [ -s "$DL/$2" ] || curl -fsSL --retry 5 --retry-delay 3 --retry-all-errors \
    -o "$DL/$2" "$BASE/$1"
}
fetch ath11k/WCN6855/hw2.0/amss.bin    qwx-wcn6855-hw2.0-amss
fetch ath11k/WCN6855/hw2.0/m3.bin      qwx-wcn6855-hw2.0-m3
fetch ath11k/WCN6855/hw2.0/board-2.bin qwx-wcn6855-hw2.0-board-2
fetch ath11k/WCN6855/hw2.0/regdb.bin   qwx-wcn6855-hw2.0-regdb
fetch LICENSE.QualcommAtheros_ath10k   LICENSE.QualcommAtheros_ath10k

if [ -f firmware/SHA256SUMS ]; then
  (cd "$DL" && shasum -a 256 -c ../SHA256SUMS)
else
  (cd "$DL" && shasum -a 256 qwx-* LICENSE.* > ../SHA256SUMS)
  echo "recorded firmware/SHA256SUMS (commit it)"
fi

python3 -I scripts/fw_gen.py firmware/FwBinary.cpp "$DL"/qwx-*
