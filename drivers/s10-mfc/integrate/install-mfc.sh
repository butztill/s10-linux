#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Step 1: driver at boot, fixed device names. Loads nothing now, does not reboot.
#   sudo sh install-mfc.sh           install
#   sudo sh install-mfc.sh --undo    remove (undo immich-mfc.sh and make-mfc-default.sh first)
# Without the MFC device tree the service is skipped.
set -eu
HERE=$(dirname "$(readlink -f "$0")")
SRC=$HERE/../build/deliver
LIB=/usr/local/lib/s10-mfc-default
REL=7.3.11-s10-panfrost1
FW=/lib/firmware/mfc_fw.bin
FWSUM=806491e3764444ea3a6ee5226d153ec77ae4af6954fb85860b533b7ca1f78761
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run with sudo"

if [ "${1:-}" = --undo ]; then
	[ ! -e /etc/systemd/system/immich.service.d/mfc.conf ] || die "first: sudo sh immich-mfc.sh --undo"
	systemctl disable s10-mfc.service || :
	rm -f /etc/systemd/system/s10-mfc.service /etc/udev/rules.d/77-s10-mfc.rules
	rm -f /usr/local/lib/s10-mfc-default/load-mfc /usr/local/lib/s10-mfc-default/immich-override \
	      /usr/local/lib/s10-mfc-default/ffmpeg-mfc /usr/local/lib/s10-mfc-default/s10-mfc-power.ko \
	      /usr/local/lib/s10-mfc-default/s5p-mfc.ko
	[ ! -d /usr/local/lib/s10-mfc-default ] || rmdir /usr/local/lib/s10-mfc-default
	systemctl daemon-reload
	udevadm control --reload
	echo "Removed. The firmware $FW stays. Loaded modules go away with the next reboot."
	exit 0
fi
[ $# = 0 ] || die "unknown option: $1"

for f in s10-mfc-power.ko s5p-mfc.ko; do
	modinfo -F vermagic "$SRC/$f" | grep -q "^$REL " || die "$f is for another kernel"
done
[ "$(sha256sum < "$SRC/mfc_fw.bin" | cut -d' ' -f1)" = $FWSUM ] || die "firmware checksum differs"
if [ -f $FW ]; then cmp -s "$SRC/mfc_fw.bin" $FW || die "$FW exists and is different"; fi

mkdir -p $LIB
install -m 644 "$SRC/s10-mfc-power.ko" "$SRC/s5p-mfc.ko" $LIB/
install -m 755 "$HERE/load-mfc" "$HERE/immich-override" "$HERE/ffmpeg-mfc" $LIB/
[ -f $FW ] || install -m 644 "$SRC/mfc_fw.bin" $FW
# From now on "setup-mfc.sh --remove" must not take the firmware away.
rm -f /usr/local/lib/s10-mfc/.firmware-installed-by-us
install -m 644 "$HERE/s10-mfc.service" /etc/systemd/system/
install -m 644 "$HERE/77-s10-mfc.rules" /etc/udev/rules.d/
systemctl daemon-reload
systemctl enable s10-mfc.service
udevadm control --reload
udevadm trigger --subsystem-match=video4linux --attr-match=name='s5p-mfc-*'
udevadm settle -t 5
sync
ls -l /dev/video-mfc-* 2>/dev/null || echo "(no codec devices in this boot)"
echo "Installed. The driver loads at the next boot that has the MFC device tree."
