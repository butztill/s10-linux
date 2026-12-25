#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Test entry for the fixed USB 3 PHY module: the SuperSpeed PHY is only on
# while the phone is USB host, and the USB gadget is limited to high speed.
# Built from the earlier test entry s10-usb3b. The default entry is untouched.
# Does not reboot.
#
#   sudo sh setup-usb3c.sh            install
#   sudo sh setup-usb3c.sh --remove   remove the entry, put the old module back
#
# BOOT=/some/copy runs only the boot part against a scratch copy, without root.
set -eu
BOOT=${BOOT:-/boot}
HERE=$(dirname "$(readlink -f "$0")")
KVER=7.3.11-s10-panfrost1
SRC=$BOOT/loader/entries/s10-usb3b.conf
SRCDTB=$BOOT/s10-usb3b/device.dtb
NEW=$BOOT/loader/entries/s10-usb3c.conf
DIR=$BOOT/s10-usb3c
MOD=/lib/modules/$KVER/extra/s10-usb3/s10-usbdp-phy.ko
OLD=$HERE/s10-usbdp-phy.ko.installed-before
KO=$HERE/mod/s10-usbdp-phy.ko
DWC=/soc@0/usb@10c00000/usb@0

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"

if [ "${1:-}" = --remove ]; then
	rm -f "$NEW" "$DIR/device.dtb"
	[ ! -d "$DIR" ] || rmdir "$DIR"
	if [ "$BOOT" = /boot ] && [ -f "$OLD" ]; then
		install -m 644 "$OLD" "$MOD"
		rm -f "$OLD"
		depmod $KVER
	fi
	sync
	echo "Fixed USB 3 test removed, earlier module back in place."
	exit 0
fi

[ -f "$KO" ] || die "$KO not built"
[ -f "$SRC" ] && [ -f "$SRCDTB" ] || die "earlier test entry s10-usb3b not found"
[ "$(fdtget "$SRCDTB" "$DWC" phy-names)" = "usb2-phy usb3-phy" ] || die "unexpected device tree"
mkdir -p "$DIR"
cp "$SRCDTB" "$DIR/device.dtb"
fdtput -t s "$DIR/device.dtb" "$DWC" maximum-speed high-speed
[ "$(fdtget "$DIR/device.dtb" "$DWC" maximum-speed)" = high-speed ] || die "edit failed"

if [ "$BOOT" = /boot ]; then
	if [ -f "$MOD" ] && [ ! -f "$OLD" ] && ! cmp -s "$MOD" "$KO"; then
		cp "$MOD" "$OLD"
	fi
	install -D -m 644 "$KO" "$MOD"
	depmod $KVER
fi

sed -e 's|^title .*|title TEST USB 3 (c)|' \
    -e 's|^sort-key .*|sort-key zzz-usb3c|' \
    -e 's|^devicetree .*|devicetree /s10-usb3c/device.dtb|' "$SRC" > "$NEW"
grep -q '^devicetree /s10-usb3c/device.dtb$' "$NEW" || die "entry not written"
sync
echo "Fixed USB 3 test entry installed. Boot it once with:"
echo "  sudo /home/user/s10-work/bin/s10-boot-next s10-usb3c.conf --reboot"
