#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Installs the TEST USB 3 PHY module and a third boot entry that uses it.
# Built from the s10-usbhost entry. Default entry unchanged. Does not reboot.
#
#   sudo sh setup-usb3.sh            install
#   sudo sh setup-usb3.sh --remove   remove entry and module
#
# BOOT=/some/copy runs only the boot part against a scratch copy, without root.
set -eu

BOOT=${BOOT:-/boot}
HERE=$(dirname "$(readlink -f "$0")")
SRC=$BOOT/loader/entries/s10-usbhost.conf
NEW=$BOOT/loader/entries/s10-usb3.conf
DIR=$BOOT/s10-usb3
MODDIR=/lib/modules/7.3.11-s10-panfrost1/extra/s10-usb3
DWC=/soc@0/usb@10c00000
CON=/soc@0/usi@15d600c0/i2c@15d60000/typec@25/connector
HS=/soc@0/phy@10b00000
SS=/soc@0/usb3-phy@10ae0000

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"

if [ "${1:-}" = --remove ]; then
	rm -f "$NEW" "$DIR/device.dtb"
	[ ! -d "$DIR" ] || rmdir "$DIR"
	if [ "$BOOT" = /boot ]; then
		rm -f /lib/modules/7.3.11-s10-panfrost1/extra/s10-usb3/s10-usbdp-phy.ko
		depmod 7.3.11-s10-panfrost1
	fi
	sync
	echo "USB 3 test removed."
	exit 0
fi

[ -f "$SRC" ] || die "install the USB 2 test entry first (setup-usb-host.sh)"
rel=$(awk '$1 == "devicetree" { print $2 }' "$SRC")
[ -f "$BOOT$rel" ] || die "device tree of s10-usbhost not found"
mkdir -p "$DIR"
dtb=$DIR/device.dtb
cp "$BOOT$rel" "$dtb"

pmu=$(fdtget -t x "$dtb" "$HS" samsung,pmu-syscon)
hsclk=$(fdtget -t x "$dtb" "$HS" clocks)
busclk=$(fdtget -t x "$dtb" "$DWC" clocks)
hsph=$(fdtget -t x "$dtb" "$HS" phandle)

max=0
for v in $(dtc -q -I dtb -O dts "$dtb" | sed -n 's/.*[[:space:]]phandle = <\(0x[0-9a-f]*\)>;.*/\1/p'); do
	[ $((v)) -le "$max" ] || max=$((v))
done
[ "$max" -gt 0 ] || die "could not read phandles"
ssph=$(printf '%x' $((max + 1)))

fdtput -c "$dtb" "$SS"
fdtput -t s "$dtb" "$SS" compatible s10,exynos9820-usbdp-phy
# PMA, PCS, then the link controller shared with the USB 2 PHY driver
fdtput -t x "$dtb" "$SS" reg 10ae0000 2800 10af0000 800 10b00000 200
fdtput -t x "$dtb" "$SS" samsung,pmu-syscon $pmu
fdtput -t x "$dtb" "$SS" clocks $hsclk $busclk
fdtput -t x "$dtb" "$SS" '#phy-cells' 0
fdtput "$dtb" "$SS" orientation-switch
fdtput -t x "$dtb" "$SS" phandle $ssph
fdtput -t s "$dtb" "$SS" status okay

fdtput -t x "$dtb" "$DWC/usb@0" phys $hsph 0 $ssph
fdtput -t s "$dtb" "$DWC/usb@0" phy-names usb2-phy usb3-phy
fdtput "$dtb" "$DWC/usb@0" snps,dis_u3_susphy_quirk
fdtput -t x "$dtb" "$CON" orientation-switch $ssph

[ "$(fdtget -t x "$dtb" "$CON" orientation-switch)" = "$ssph" ] || die "edit failed"

if [ "$BOOT" = /boot ]; then
	install -D -m 644 "$HERE/s10-usbdp-phy.ko" "$MODDIR/s10-usbdp-phy.ko"
	depmod 7.3.11-s10-panfrost1
fi

sed -e 's|^title .*|title TEST USB 3|' \
    -e 's|^sort-key .*|sort-key zzz-usb3|' \
    -e 's|^devicetree .*|devicetree /s10-usb3/device.dtb|' "$SRC" > "$NEW"
grep -q '^devicetree /s10-usb3/device.dtb$' "$NEW" || die "entry not written"
sync
echo "USB 3 test entry installed. Boot it once with:"
echo "  sudo /home/user/s10-work/bin/s10-boot-next s10-usb3.conf --reboot"
