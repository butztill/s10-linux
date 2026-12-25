#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Step 2: gives the default entry (s10-7311) the tested MFC device tree.
# Kernel, initramfs, options and everything else in the device tree stay. No reboot.
#   sudo sh make-mfc-default.sh           switch
#   sudo sh make-mfc-default.sh --undo    back to the previous device tree
# BOOT=/some/copy works on a scratch copy, without root.
set -eu
BOOT=${BOOT:-/boot}
DEF=$BOOT/loader/entries/s10-7311.conf
TST=$BOOT/loader/entries/s10-mfc.conf
BAK=$BOOT/s10-7311.conf.before-mfc
NEWREL=/s10-mfc-default.dtb
SS=/soc@0/mfc-subsystem@15862600
OLDPD=/soc@0/power-domain@15862600

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"
dt() { awk '$1 == "devicetree" { print $2 }' "$1"; }
# Only the device tree line changes; the new entry is complete before it replaces the old
setdt() {
	sed "s|^devicetree[[:space:]].*|devicetree $1|" "$DEF" > "$DEF.new"
	if [ "$(dt "$DEF.new")" != "$1" ] || [ "$(wc -l < "$DEF.new")" != "$(wc -l < "$DEF")" ]; then
		rm -f "$DEF.new"; die "edit failed, nothing changed"
	fi
	sync; mv "$DEF.new" "$DEF"; sync
}
[ -f "$DEF" ] || die "default entry not found"
[ "$(grep -c '^devicetree[[:space:]]' "$DEF")" = 1 ] || die "unexpected default entry"
cur=$(dt "$DEF")

if [ "${1:-}" = --undo ]; then
	[ "$cur" = $NEWREL ] || die "the default entry does not use $NEWREL, nothing to undo"
	[ -f "$BAK" ] || die "no backup"
	old=$(dt "$BAK")
	[ -n "$old" ] && [ -f "$BOOT$old" ] || die "previous device tree $old not found"
	setdt "$old"
	echo "Default entry uses $old again. Reboot when ready."
	exit 0
fi
[ $# = 0 ] || die "unknown option: $1"
[ "$cur" != $NEWREL ] || { echo "Already done."; exit 0; }

[ -f "$TST" ] || die "test entry not found"
rest() { grep -vE '^(title|sort-key|devicetree|version)[[:space:]]' "$1"; }
[ "$(rest "$DEF")" = "$(rest "$TST")" ] || die "the entries differ in more than the device tree"
new=$(dt "$TST")
[ -f "$BOOT$cur" ] && [ -f "$BOOT$new" ] || die "device tree not found"

# Without the MFC parts, the tested tree must be exactly the current default one
# (USB 3, SD card and so on).
W=$(mktemp -d /tmp/s10-mfc.XXXXXX)
cp "$BOOT$new" "$W/check.dtb"
[ "$(fdtget "$W/check.dtb" $SS compatible)" = s10,exynos9820-mfc-subsystem ] || die "no MFC node in $new"
fdtput -r "$W/check.dtb" $SS
fdtput -d "$W/check.dtb" $OLDPD status
dtc -q -I dtb -O dts -s "$W/check.dtb" > "$W/check.dts"
dtc -q -I dtb -O dts -s "$BOOT$cur" > "$W/cur.dts"
cmp -s "$W/cur.dts" "$W/check.dts" ||
	die "the default device tree changed since the test; run setup-mfc.sh again and test"

cp "$DEF" "$BAK"
cp "$BOOT$new" "$BOOT$NEWREL"
sync
cmp -s "$BOOT$new" "$BOOT$NEWREL" || die "copy failed, entry not changed"
setdt $NEWREL
echo "Default entry now has the video codec. Reboot when ready."
echo "Switch off without undoing: add s10.mfc=off to the options line."
