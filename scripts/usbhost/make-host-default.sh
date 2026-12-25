#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Gives the default entry (s10-7311) the tested USB host device tree.
# Kernel, initramfs and options stay. Does not reboot.
#
#   sudo sh make-host-default.sh           switch
#   sudo sh make-host-default.sh --undo    restore the original entry
#
# BOOT=/some/copy works on a scratch copy, without root.
set -eu
BOOT=${BOOT:-/boot}
DEF=$BOOT/loader/entries/s10-7311.conf
TST=$BOOT/loader/entries/s10-usbhost.conf
BAK=$BOOT/s10-7311.conf.before-usbhost
NEWREL=/s10-host-default.dtb

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"

if [ "${1:-}" = --undo ]; then
	[ -f "$BAK" ] || die "no backup, nothing to undo"
	cp "$BAK" "$DEF"
	sync
	echo "Original s10-7311 entry restored."
	exit 0
fi

[ -f "$DEF" ] && [ -f "$TST" ] || die "entries not found"
rest() { grep -vE '^(title|sort-key|devicetree|version)[[:space:]]' "$1"; }
[ "$(rest "$DEF")" = "$(rest "$TST")" ] ||
	die "the two entries differ in more than the device tree; not changing anything"
rel=$(awk '$1 == "devicetree" { print $2 }' "$TST")
[ -n "$rel" ] && [ -f "$BOOT$rel" ] || die "test device tree not found"
[ "$(grep -c '^devicetree[[:space:]]' "$DEF")" = 1 ] || die "unexpected default entry"

[ -f "$BAK" ] || cp "$DEF" "$BAK"
cp "$BOOT$rel" "$BOOT$NEWREL"
sed "s|^devicetree[[:space:]].*|devicetree $NEWREL|" "$BAK" > "$DEF"
grep -q "^devicetree $NEWREL\$" "$DEF" || { cp "$BAK" "$DEF"; die "edit failed, restored"; }
sync
echo "Default entry now uses the USB host device tree. Reboot when ready."
