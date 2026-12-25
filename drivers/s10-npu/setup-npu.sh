#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Add a separate boot entry with the NPU test nodes. The default entry, kernel
# and initramfs stay as they are; no module is installed, nothing reboots.
#
#   sudo sh setup-npu.sh            add the entry
#   sudo sh setup-npu.sh --remove   remove it again
#
# BOOT=/some/copy works on a scratch copy, without root.
set -eu
BOOT=${BOOT:-/boot}
here=$(dirname "$(readlink -f "$0")")
DEF=$BOOT/loader/entries/s10-7311.conf
NEW=$BOOT/loader/entries/s10-npu.conf
DIR=$BOOT/s10-npu
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"

if [ "${1:-}" = --remove ]; then
	if [ "$BOOT" = /boot ] && [ -d /proc/device-tree/soc@0/npu-subsystem@17900000 ]; then
		die "the test entry is running; reboot into the default entry first"
	fi
	rm -f "$NEW" "$DIR/device.dtb"
	[ ! -d "$DIR" ] || rmdir "$DIR"
	sync
	echo "NPU test entry removed."
	exit 0
fi
[ $# = 0 ] || die "unknown option: $1"

[ -f "$DEF" ] || die "default entry not found"
grep -q '^linux[[:space:]]*/s10-7311/Image$' "$DEF" || die "default entry boots another kernel"
# The module is built for this kernel only, and the copy keeps DEF's kernel.
[ "$BOOT" != /boot ] || [ "$(uname -r)" = 7.3.11-s10-panfrost1 ] || die "other kernel running"
[ "$(grep -c '^devicetree[[:space:]]' "$DEF")" = 1 ] || die "unexpected default entry"
rel=$(awk '$1 == "devicetree" { print $2 }' "$DEF")

mkdir -p "$DIR"
sh "$here/make-dtb.sh" "$BOOT$rel" "$DIR/device.dtb" || { rmdir "$DIR" 2>/dev/null || :; exit 1; }
sed -e 's|^title .*|title TEST NPU|' \
    -e 's|^sort-key .*|sort-key zzz-npu|' \
    -e 's|^devicetree .*|devicetree /s10-npu/device.dtb|' "$DEF" > "$NEW"
sync
echo "Added. Boot it once with:"
echo "  sudo /home/user/s10-work/bin/s10-boot-next s10-npu.conf --reboot"
