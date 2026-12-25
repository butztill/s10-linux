#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Gives the default entry the tested USB 3 device tree. Does not reboot.
#   sudo sh make-usb3-default.sh          switch
#   sudo sh make-usb3-default.sh --undo   back to the previous default
set -eu
DEF=/boot/loader/entries/s10-7311.conf
TST=/boot/loader/entries/s10-usb3c.conf
BAK=/boot/s10-7311.conf.before-usb3
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run with sudo"
if [ "${1:-}" = --undo ]; then
	[ -f "$BAK" ] || die "no backup"
	cp "$BAK" "$DEF"; sync; echo "Previous default restored."; exit 0
fi
[ -f "$DEF" ] && [ -f "$TST" ] || die "entries not found"
rest() { grep -vE '^(title|sort-key|devicetree|version)[[:space:]]' "$1"; }
[ "$(rest "$DEF")" = "$(rest "$TST")" ] || die "entries differ in more than the device tree"
[ -f /boot/s10-usb3c/device.dtb ] || die "USB 3 device tree not found"
fdtget -p /boot/s10-usb3c/device.dtb /soc@0/mmc@13d00000 >/dev/null || die "device tree lacks the SD slot"
[ -f "$BAK" ] || cp "$DEF" "$BAK"
cp /boot/s10-usb3c/device.dtb /boot/s10-usb3-default.dtb
sed 's|^devicetree[[:space:]].*|devicetree /s10-usb3-default.dtb|' "$BAK" > "$DEF"
grep -q '^devicetree /s10-usb3-default.dtb$' "$DEF" || { cp "$BAK" "$DEF"; die "edit failed, restored"; }
sync
echo "Default entry now has USB 3."
