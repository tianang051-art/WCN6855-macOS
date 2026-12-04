#!/bin/bash
#
# Add or remove a boot argument in the OpenCore config.plist that this machine
# boots from.  The EFI system partition is mounted by its default mount point,
# every change is backed up under ~/EFI-backups, and the plist is linted before
# the partition is unmounted again.
#
# Usage:
#   set-bootargs-wcn6855.sh add    -itlawdlhideinfra
#   set-bootargs-wcn6855.sh remove -itlawdlhideinfra
#   set-bootargs-wcn6855.sh list
#
# Must run as root (osascript ... with administrator privileges).

set -u

PART=${WCN6855_ESP:-disk0s1}
NVRAM_GUID=7C436110-AB2A-4BBB-A880-FE41995C9F82
PB=/usr/libexec/PlistBuddy

action=${1:-list}
arg=${2:-}

die() { echo "error: $*" >&2; exit 1; }

mount_esp() {
	diskutil unmount "$PART" >/dev/null 2>&1
	diskutil mount "$PART" >/dev/null 2>&1 || die "could not mount $PART"
	MP=$(mount | awk -v p="$PART" '$1 ~ p { sub(/^.* on /, ""); sub(/ \(.*$/, ""); print; exit }')
	[ -n "$MP" ] || die "could not find the mount point of $PART"
	CFG="$MP/EFI/OC/config.plist"
	[ -f "$CFG" ] || die "no config.plist at $CFG"
}

unmount_esp() {
	diskutil unmount "$PART" >/dev/null 2>&1
}

mount_esp

current=$("$PB" -c "Print :NVRAM:Add:$NVRAM_GUID:boot-args" "$CFG" 2>/dev/null) \
	|| die "boot-args not found in $CFG"

case "$action" in
list)
	echo "config:     $CFG"
	echo "boot-args:  $current"
	echo
	echo "AirDrop arguments present:"
	for a in itlawdlnativeup itlawdlcoexdata itlawdlmitx itlawdlelicit itlawdlhideinfra; do
		case " $current " in
		*" -$a "*) echo "  -$a  yes" ;;
		*)         echo "  -$a  no" ;;
		esac
	done
	unmount_esp
	exit 0
	;;
add)
	[ -n "$arg" ] || die "add needs an argument name"
	case " $current " in
	*" $arg "*)
		echo "$arg already present; nothing to do"
		unmount_esp
		exit 0
		;;
	esac
	new="$current $arg"
	;;
remove)
	[ -n "$arg" ] || die "remove needs an argument name"
	new=$(printf '%s' "$current" | tr ' ' '\n' | grep -vx -- "$arg" | paste -sd' ' -)
	[ -n "$new" ] || die "refusing to leave boot-args empty"
	[ "$new" != "$current" ] || { echo "$arg not present; nothing to do"; unmount_esp; exit 0; }
	;;
*)
	die "unknown action $action (use add, remove or list)"
	;;
esac

backup="$HOME/EFI-backups/bootargs-$(date +%Y%m%d-%H%M%S)"
/bin/mkdir -p "$backup" || die "could not create $backup"
/bin/cp "$CFG" "$backup/config.plist" || die "backup failed"

"$PB" -c "Set :NVRAM:Add:$NVRAM_GUID:boot-args $new" "$CFG" || die "could not set boot-args"

plutil -lint "$CFG" || die "config.plist no longer lints"

echo "backup:     $backup/config.plist"
echo "old:        $current"
echo "new:        $("$PB" -c "Print :NVRAM:Add:$NVRAM_GUID:boot-args" "$CFG")"
echo
echo "kext in EFI:"
for k in "$MP"/EFI/OC/Kexts/AirportWCN6855.kext "$MP"/EFI/OC/Kexts/BluetoothWCN6855.kext; do
	[ -f "$k/Contents/MacOS/$(basename "$k" .kext)" ] && \
		printf '  %-24s %s\n' "$(basename "$k")" "$(md5 -q "$k/Contents/MacOS/$(basename "$k" .kext)" | cut -c1-8)"
done

unmount_esp
echo "unmounted; reboot to apply"
