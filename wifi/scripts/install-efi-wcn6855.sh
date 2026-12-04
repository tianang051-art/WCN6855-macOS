#!/bin/bash
# install-efi-wcn6855.sh: put the freshly built AirportWCN6855.kext on the OpenCore EFI.
#
# Unlike install-nvme-efi.sh (which is stale: it installs AirportWCN7850.kext), this one
#   * installs AirportWCN6855.kext -- the bundle id this machine actually loads,
#   * never removes or rewrites unrelated Kernel>Add entries,
#   * only adds the AirportWCN6855 entry when it is missing; otherwise it just makes sure it is enabled.
#
# Usage:  sudo wifi/scripts/install-efi-wcn6855.sh [kext path]
#
# Notes learned the hard way on this machine:
#   * `diskutil mount -mountPoint /Volumes/<name>` fails with exit 13 here, while
#     `diskutil unmount` + `diskutil mount` lands on the default /Volumes/NO NAME;
#   * an elevated shell started from an IDE is under TCC, so ~/Documents is not
#     writable -- backups go to ~/EFI-backups instead;
#   * `rm`/`cp`/`mkdir` may be shadowed by wrappers in such a shell, so use the
#     absolute /bin paths.
set -euo pipefail
cd "$(dirname "$0")/.."

SRC=${1:-build/AirportWCN6855.kext}
[ -d "$SRC/Contents/MacOS" ] || { echo "STOP: $SRC not built"; exit 1; }
SRC=$(cd "$SRC" && pwd)

# The EFI partition of the disk that holds the running system.
sys=$(diskutil info / | awk -F': *' '/Part of Whole/{print $2}')
phys=$(diskutil info "$sys" | awk -F': *' '/APFS Physical Store/{print $2}' | head -1)
disk=${phys%s*}
part=$(diskutil list "$disk" | awk '/EFI/{print $NF; exit}')
[ -n "$part" ] || { echo "STOP: no EFI partition on $disk"; exit 1; }
echo "system disk $disk, EFI $part"

# Find where the ESP already is, otherwise mount it on the default mount point.
mountpoint_of() {
	mount | awk -v p="$part" '$1 ~ p' | sed 's/^[^ ]* on //; s/ (.*$//' | head -1
}
mp=$(mountpoint_of)
if [ -z "$mp" ]; then
	diskutil unmount "$part" >/dev/null 2>&1 || true
	diskutil mount "$part" >/dev/null
	mp=$(mountpoint_of)
fi
[ -n "$mp" ] || { echo "STOP: could not mount $part"; exit 1; }
echo "mounted at $mp"

CFG=$mp/EFI/OC/config.plist
KEXTS=$mp/EFI/OC/Kexts
[ -f "$CFG" ] || { echo "STOP: $CFG not found"; exit 1; }

BK=~/EFI-backups/nvme-EFI-$(date +%Y%m%d-%H%M%S)
/bin/mkdir -p "$BK"
/bin/cp "$CFG" "$BK/config.plist"
/bin/cp -R "$KEXTS" "$BK/Kexts"
echo "backup: $BK"

# Keep the previous kext beside the backup rather than deleting it outright.
if [ -d "$KEXTS/AirportWCN6855.kext" ]; then
	echo -n "old kext: "
	shasum -a 256 "$KEXTS/AirportWCN6855.kext/Contents/MacOS/AirportWCN6855" | cut -c1-8
	/bin/rm -rf "$KEXTS/AirportWCN6855.kext"
fi
/bin/cp -R "$SRC" "$KEXTS/AirportWCN6855.kext"
echo -n "new kext: "
shasum -a 256 "$KEXTS/AirportWCN6855.kext/Contents/MacOS/AirportWCN6855" | cut -c1-8

python3 - "$CFG" <<'PY'
import plistlib, sys
cfg = sys.argv[1]
d = plistlib.load(open(cfg, 'rb'))
add = d['Kernel']['Add']
idx = next((n for n, k in enumerate(add) if k['BundlePath'] == 'AirportWCN6855.kext'), None)
if idx is None:
    add.append({'Arch': 'Any', 'BundlePath': 'AirportWCN6855.kext',
                'Comment': 'Qualcomm WCN6855 Wi-Fi (AirportWCN6855)', 'Enabled': True,
                'ExecutablePath': 'Contents/MacOS/AirportWCN6855',
                'MaxKernel': '', 'MinKernel': '25.0.0', 'PlistPath': 'Contents/Info.plist'})
    print('ADDED AirportWCN6855.kext entry')
else:
    add[idx]['Enabled'] = True
    print('entry already present at index', idx, '- left as is, only ensured Enabled=true')
d['Kernel']['Add'] = add
plistlib.dump(d, open(cfg, 'wb'))
for k in d['Kernel']['Add']:
    if 'WCN6855' in k['BundlePath']:
        print('KEXT', k['BundlePath'], 'Enabled=%s' % k['Enabled'],
              'Exec=%s' % k.get('ExecutablePath'), 'MinKernel=%s' % k.get('MinKernel'))
PY

plutil -lint "$CFG"
sync
for i in 1 2 3 4 5; do
	diskutil unmount "$mp" >/dev/null 2>&1 && { echo "unmounted $part"; break; }
	sleep 3
done
echo "done; reboot to apply"
