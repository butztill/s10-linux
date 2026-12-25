#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Installs the second TEST USB 3 PHY module and a boot entry that uses it.
# Built from the default entry (keeps the SD slot), which is not changed.
# Does not reboot.
#
#   sudo sh setup-usb3b.sh            install
#   sudo sh setup-usb3b.sh --remove   remove the entry, put the old module back
#
# BOOT=/some/copy runs only the boot part against a scratch copy, without root.
set -eu
BOOT=${BOOT:-/boot}
HERE=$(dirname "$(readlink -f "$0")")
KVER=7.3.11-s10-panfrost1
SRC=$BOOT/loader/entries/s10-7311.conf
NEW=$BOOT/loader/entries/s10-usb3b.conf
DIR=$BOOT/s10-usb3b
MOD=/lib/modules/$KVER/extra/s10-usb3/s10-usbdp-phy.ko
OLD=$HERE/s10-usbdp-phy.ko.installed-before
KO=$HERE/mod/s10-usbdp-phy.ko
DWC=/soc@0/usb@10c00000
CON=/soc@0/usi@15d600c0/i2c@15d60000/typec@25/connector
HS=/soc@0/phy@10b00000
SS=/soc@0/usb3-phy@10ae0000
CMU=/soc@0/clock-controller@10a00000
PIN=/soc@0/pinctrl@10430000

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"

if [ "${1:-}" = --remove ]; then
	rm -f "$NEW" "$DIR/device.dtb"
	[ ! -d "$DIR" ] || rmdir "$DIR"
	if [ "$BOOT" = /boot ]; then
		if [ -f "$OLD" ]; then
			install -m 644 "$OLD" "$MOD"
			rm -f "$OLD"
		else
			rm -f "$MOD"
		fi
		depmod $KVER
	fi
	sync
	echo "USB 3 test (second module) removed."
	exit 0
fi

[ -f "$KO" ] || die "$KO not built"
[ -f "$SRC" ] || die "default entry not found"
rel=$(awk '$1 == "devicetree" { print $2 }' "$SRC")
[ -n "$rel" ] && [ -f "$BOOT$rel" ] || die "default device tree not found"
mkdir -p "$DIR"
dtb=$DIR/device.dtb
cp "$BOOT$rel" "$dtb"
if fdtget -p "$dtb" "$SS" >/dev/null 2>&1; then
	die "the default device tree already has a USB 3 PHY"
fi

max=0
for v in $(dtc -q -I dtb -O dts "$dtb" | sed -n 's/.*[[:space:]]phandle = <\(0x[0-9a-f]*\)>;.*/\1/p'); do
	[ $((v)) -le "$max" ] || max=$((v))
done
[ "$max" -gt 0 ] || die "could not read phandles"
next() { max=$((max + 1)); ph=$(printf '%x' $max); }
# existing phandle of a node, or a new one
handle() {
	ph=$(fdtget -t x "$dtb" "$1" phandle 2>/dev/null) || { next; fdtput -t x "$dtb" "$1" phandle $ph; }
}

pmu=$(fdtget -t x "$dtb" "$HS" samsung,pmu-syscon)
hsclk=$(fdtget -t x "$dtb" "$HS" clocks)
busclk=$(fdtget -t x "$dtb" "$DWC" clocks)
[ "$(fdtget "$dtb" "$HS" clock-names)" = "phy ref" ] || die "unexpected USB 2 PHY clocks"
[ "$(fdtget "$dtb" "$DWC" clock-names)" = "bus_early ref" ] || die "unexpected USB clocks"
handle "$HS";  hsph=$ph
handle "$CMU"; cmu=$ph
# the ids below count on from these three
[ "$hsclk $busclk" = "$cmu a ${hsclk##* } $cmu b $cmu c" ] || die "unexpected clock numbers"
handle "$PIN/gpg0-gpio-bank"; bank=$ph

# PHY_CON, the lane pair input of Samsung's board file
fdtput -c "$dtb" "$PIN/usb-phy-port-pins"
fdtput -t s "$dtb" "$PIN/usb-phy-port-pins" samsung,pins gpg0-4
fdtput -t x "$dtb" "$PIN/usb-phy-port-pins" samsung,pin-function 0
fdtput -t x "$dtb" "$PIN/usb-phy-port-pins" samsung,pin-pud 3
fdtput -t x "$dtb" "$PIN/usb-phy-port-pins" samsung,pin-drv 0
handle "$PIN/usb-phy-port-pins"; pins=$ph

fdtput -c "$dtb" "$SS"
fdtput -t s "$dtb" "$SS" compatible s10,exynos9820-usbdp-phy
# PMA, PCS, then the link controller shared with the USB 2 PHY driver
fdtput -t x "$dtb" "$SS" reg 10ae0000 2800 10af0000 800 10b00000 200
fdtput -t x "$dtb" "$SS" samsung,pmu-syscon $pmu
# new against the first test: PMA APB (e), PCS APB (f), PMA reference (d)
fdtput -t x "$dtb" "$SS" clocks $hsclk $busclk $cmu e $cmu f $cmu d
fdtput -t s "$dtb" "$SS" clock-names phy ref bus_early link_ref scl_pclk pcs_pclk pma_ref
fdtput -t s "$dtb" "$SS" pinctrl-names default
fdtput -t x "$dtb" "$SS" pinctrl-0 $pins
fdtput -t x "$dtb" "$SS" phy-port-gpios $bank 4 0
fdtput -t x "$dtb" "$SS" '#phy-cells' 0
fdtput "$dtb" "$SS" orientation-switch
fdtput -t s "$dtb" "$SS" status okay
handle "$SS"; ssph=$ph

fdtput -t x "$dtb" "$DWC/usb@0" phys $hsph 0 $ssph
fdtput -t s "$dtb" "$DWC/usb@0" phy-names usb2-phy usb3-phy
fdtput -t s "$dtb" "$DWC/usb@0" maximum-speed super-speed
fdtput "$dtb" "$DWC/usb@0" snps,dis_u3_susphy_quirk
fdtput "$dtb" "$DWC/usb@0" snps,dis_rxdet_inp3_quirk
fdtput -t x "$dtb" "$CON" orientation-switch $ssph

[ "$(fdtget -t x "$dtb" "$CON" orientation-switch)" = "$ssph" ] || die "edit failed"

if [ "$BOOT" = /boot ]; then
	if [ -f "$MOD" ] && [ ! -f "$OLD" ] && ! cmp -s "$MOD" "$KO"; then
		cp "$MOD" "$OLD"
	fi
	install -D -m 644 "$KO" "$MOD"
	depmod $KVER
fi

sed -e 's|^title .*|title TEST USB 3 (b)|' \
    -e 's|^sort-key .*|sort-key zzz-usb3b|' \
    -e 's|^devicetree .*|devicetree /s10-usb3b/device.dtb|' "$SRC" > "$NEW"
grep -q '^devicetree /s10-usb3b/device.dtb$' "$NEW" || die "entry not written"
sync
echo "USB 3 test entry installed. Boot it once with:"
echo "  sudo /home/user/s10-work/bin/s10-boot-next s10-usb3b.conf --reboot"
