#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Gives the default entry the tested SD card device tree. Does not reboot.
#   sudo sh make-sd-default.sh           switch
#   sudo sh make-sd-default.sh --undo    back to the previous default
# BOOT=/some/copy works on a scratch copy, without root.
set -eu
BOOT=${BOOT:-/boot}
DEF=$BOOT/loader/entries/s10-7311.conf
TST=$BOOT/loader/entries/s10-sd.conf
BAK=$BOOT/s10-7311.conf.before-sd
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"
if [ "${1:-}" = --undo ]; then
	[ -f "$BAK" ] || die "no backup"
	cp "$BAK" "$DEF"; sync; echo "Previous default restored."; exit 0
fi
[ -f "$DEF" ] && [ -f "$TST" ] || die "entries not found"
rest() { grep -vE '^(title|sort-key|devicetree|version)[[:space:]]' "$1"; }
[ "$(rest "$DEF")" = "$(rest "$TST")" ] || die "entries differ in more than the device tree"
[ -f "$BOOT/s10-sd/device.dtb" ] || die "SD device tree not found"
[ -f "$BAK" ] || cp "$DEF" "$BAK"
cp "$BOOT/s10-sd/device.dtb" "$BOOT/s10-sd-default.dtb"
sed 's|^devicetree[[:space:]].*|devicetree /s10-sd-default.dtb|' "$BAK" > "$DEF"
grep -q '^devicetree /s10-sd-default.dtb$' "$DEF" || { cp "$BAK" "$DEF"; die "edit failed, restored"; }
sync
echo "Default entry now includes the SD slot. Reboot when ready."
