#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Installs a TEST boot entry with the microSD slot described in the device tree.
# Built from the default entry, which is not changed. Does not reboot.
#
#   sudo sh setup-sd.sh            install
#   sudo sh setup-sd.sh --remove   remove
#
# BOOT=/some/copy works on a scratch copy, without root.
set -eu
PMIC=/firmware/power-management/pmic-1
BOOT=${BOOT:-/boot}
SRC=$BOOT/loader/entries/s10-7311.conf
NEW=$BOOT/loader/entries/s10-sd.conf
DIR=$BOOT/s10-sd
PIN=/soc@0/pinctrl@13c40000
CMU=/soc@0/clock-controller@13c00000
CD=/soc@0/pinctrl@15850000/gpa1-gpio-bank
MMC=/soc@0/mmc@13d00000

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"
if [ "${1:-}" = --remove ]; then
	rm -f "$NEW" "$DIR/device.dtb"
	[ ! -d "$DIR" ] || rmdir "$DIR"
	sync; echo "SD test entry removed."; exit 0
fi

[ -f "$SRC" ] || die "default entry not found"
rel=$(awk '$1 == "devicetree" { print $2 }' "$SRC")
[ -n "$rel" ] && [ -f "$BOOT$rel" ] || die "default device tree not found"
mkdir -p "$DIR"
dtb=$DIR/device.dtb
cp "$BOOT$rel" "$dtb"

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

# pin groups: function 2; pull 0 none, 3 up; drive 3 = SR4, 2 = SR3
pins() { # name pull drive pin...
	node=$PIN/$1; pull=$2; drv=$3; shift 3
	fdtput -c "$dtb" "$node"
	fdtput -t s "$dtb" "$node" samsung,pins "$@"
	fdtput -t x "$dtb" "$node" samsung,pin-function 2
	fdtput -t x "$dtb" "$node" samsung,pin-pud $pull
	fdtput -t x "$dtb" "$node" samsung,pin-drv $drv
	handle "$node"
}
pins sd2-clk-pins 0 3 gpf1-0;                       clk=$ph
pins sd2-cmd-pins 3 2 gpf1-1;                       cmd=$ph
pins sd2-bus-width1-pins 3 2 gpf1-2;                b1=$ph
pins sd2-bus-width4-pins 3 2 gpf1-3 gpf1-4 gpf1-5;  b4=$ph

# supplies, with the voltages from Samsung's S10 board file
supply() { # node name min-uV max-uV
	node=$PMIC/regulators/$1
	fdtput -c "$dtb" "$node"
	fdtput -t s "$dtb" "$node" regulator-name "$2"
	fdtput -t i "$dtb" "$node" regulator-min-microvolt $3
	fdtput -t i "$dtb" "$node" regulator-max-microvolt $4
	handle "$node"
}
fdtget -p "$dtb" "$PMIC/regulators" >/dev/null || die "PMIC regulators not found"
supply ldo2m vqmmc 1800000 2800000;   vqmmc=$ph
supply ldo15m vmmc 2800000 2800000;   vmmc=$ph

handle "$CMU"; cmu=$ph
handle "$CD";  cdbank=$ph

fdtput -c "$dtb" "$MMC"
fdtput -t s "$dtb" "$MMC" compatible samsung,exynos7-dw-mshc-smu samsung,exynos7-dw-mshc
fdtput -t x "$dtb" "$MMC" reg 13d00000 2000
fdtput -t x "$dtb" "$MMC" interrupts 0 fa 4
fdtput -t i "$dtb" "$MMC" '#address-cells' 1
fdtput -t i "$dtb" "$MMC" '#size-cells' 0
fdtput -t x "$dtb" "$MMC" clocks $cmu 15 $cmu 16
fdtput -t s "$dtb" "$MMC" clock-names biu ciu
fdtput -t x "$dtb" "$MMC" fifo-depth 40
fdtput -t i "$dtb" "$MMC" card-detect-delay 200
fdtput -t i "$dtb" "$MMC" samsung,dw-mshc-ciu-div 3
fdtput -t i "$dtb" "$MMC" samsung,dw-mshc-sdr-timing 0 4
fdtput -t i "$dtb" "$MMC" samsung,dw-mshc-ddr-timing 2 4
fdtput -t s "$dtb" "$MMC" pinctrl-names default
fdtput -t x "$dtb" "$MMC" pinctrl-0 $clk $cmd $b1 $b4
fdtput -t x "$dtb" "$MMC" vmmc-supply $vmmc
fdtput -t x "$dtb" "$MMC" vqmmc-supply $vqmmc
fdtput -t x "$dtb" "$MMC" cd-gpios $cdbank 5 1
fdtput -t i "$dtb" "$MMC" bus-width 4
fdtput "$dtb" "$MMC" cap-sd-highspeed
fdtput "$dtb" "$MMC" disable-wp
# UHS modes. The driver asks for 4 x the card clock and the PLL divider only
# rounds down: the default 200 MHz (800 MHz ciu) misses the 806 MHz PLL and gets
# half. 208 MHz asks for more than 806, giving 201.5 MHz on the card.
fdtput "$dtb" "$MMC" sd-uhs-sdr50
fdtput "$dtb" "$MMC" sd-uhs-sdr104
fdtput -t i "$dtb" "$MMC" max-frequency 208000000
fdtput -t s "$dtb" "$MMC" status okay

sed -e 's|^title .*|title TEST SD card|' \
    -e 's|^sort-key .*|sort-key zzz-sd|' \
    -e 's|^devicetree .*|devicetree /s10-sd/device.dtb|' "$SRC" > "$NEW"
grep -q '^devicetree /s10-sd/device.dtb$' "$NEW" || die "entry not written"
sync
echo "SD test entry installed. Boot it once with:"
echo "  sudo /home/user/s10-work/bin/s10-boot-next s10-sd.conf --reboot"
