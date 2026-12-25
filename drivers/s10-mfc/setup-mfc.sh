#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Hardware video codec (MFC) test for the Galaxy S10, kernel 7.3.11-s10-panfrost1.
# Adds a separate boot entry with its own device tree. Kernel, initramfs, options
# and the default entry stay as they are. Nothing is loaded and nothing reboots.
#
#   sudo sh setup-mfc.sh            install
#   sudo sh setup-mfc.sh --remove   remove everything this script added
#
# BOOT=/some/copy runs only the boot part against a scratch copy, without root.
set -eu
BOOT=${BOOT:-/boot}
HERE=$(dirname "$(readlink -f "$0")")
REL=7.3.11-s10-panfrost1
DEF=$BOOT/loader/entries/s10-7311.conf
NEW=$BOOT/loader/entries/s10-mfc.conf
DIR=$BOOT/s10-mfc
LIB=/usr/local/lib/s10-mfc
FW=/lib/firmware/mfc_fw.bin
FWSUM=806491e3764444ea3a6ee5226d153ec77ae4af6954fb85860b533b7ca1f78761
SS=/soc@0/mfc-subsystem@15862600
OLDPD=/soc@0/power-domain@15862600

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$BOOT" != /boot ] || [ "$(id -u)" = 0 ] || die "run with sudo"

if [ "${1:-}" = --remove ]; then
	if [ "$BOOT" = /boot ] && [ -d "/proc/device-tree$SS" ]; then
		die "the test entry is running; reboot into the default entry first"
	fi
	rm -f "${BOOT:?}/loader/entries/s10-mfc.conf" "${BOOT:?}/s10-mfc/device.dtb"
	[ ! -d "${BOOT:?}/s10-mfc" ] || rmdir "${BOOT:?}/s10-mfc"
	if [ "$BOOT" = /boot ]; then
		if [ -f /usr/local/lib/s10-mfc/.firmware-installed-by-us ]; then
			rm -f /lib/firmware/mfc_fw.bin
		fi
		rm -f /usr/local/lib/s10-mfc/s10-mfc-power.ko \
		      /usr/local/lib/s10-mfc/s5p-mfc.ko \
		      /usr/local/lib/s10-mfc/s10-mfc-test \
		      /usr/local/lib/s10-mfc/mfc-test.sh \
		      /usr/local/lib/s10-mfc/.firmware-installed-by-us
		[ ! -d /usr/local/lib/s10-mfc ] || rmdir /usr/local/lib/s10-mfc
	fi
	sync
	echo "MFC test removed. The default entry was never changed."
	exit 0
fi
[ $# = 0 ] || die "unknown option: $1"

[ -f "$DEF" ] || die "default entry not found"
[ "$(grep -c '^devicetree[[:space:]]' "$DEF")" = 1 ] || die "unexpected default entry"
grep -q '^linux[[:space:]]*/s10-7311/Image$' "$DEF" || die "default entry boots another kernel"
rel=$(awk '$1 == "devicetree" { print $2 }' "$DEF")
case $rel in *s10-mfc*) die "default entry already uses the MFC device tree" ;; esac
[ -f "$BOOT$rel" ] || die "device tree $rel not found"
[ "$(sha256sum < "$HERE/mfc_fw.bin" | cut -d' ' -f1)" = "$FWSUM" ] || die "firmware checksum differs"
if [ "$BOOT" = /boot ]; then
	[ "$(uname -r)" = "$REL" ] || die "this is not kernel $REL"
	for f in s10-mfc-power.ko s5p-mfc.ko; do
		modinfo -F vermagic "$HERE/$f" | grep -q "^$REL " || die "$f is for another kernel"
	done
	if [ -f "$FW" ]; then
		cmp -s "$HERE/mfc_fw.bin" "$FW" || die "$FW exists and is different"
	fi
fi

# Work files stay in a private directory under /tmp (cleared at reboot).
W=$(mktemp -d /tmp/s10-mfc.XXXXXX)
tmp=$W/new.dtb
cp "$BOOT$rel" "$tmp"

[ "$(fdtget "$tmp" $OLDPD label)" = MFC ] || die "MFC power domain not found"
if fdtget -p "$tmp" $SS >/dev/null 2>&1; then die "device tree already has the MFC node"; fi
if fdtget "$tmp" $OLDPD phandle >/dev/null 2>&1; then die "the old MFC domain has users"; fi
[ "$(fdtget "$tmp" /soc@0/clock-controller@1a240000 compatible)" = samsung,exynos9820-cmu-top ] ||
	die "clock controller not found"
top=$(fdtget -t x "$tmp" /soc@0/clock-controller@1a240000 phandle)

max=0
for v in $(dtc -q -I dtb -O dts "$tmp" | sed -n 's/.*[[:space:]]phandle = <\(0x[0-9a-f]*\)>;.*/\1/p'); do
	[ $((v)) -le "$max" ] || max=$((v))
done
[ "$max" -gt 0 ] || die "could not read phandles"
pd=$(printf %x $((max + 1)))
m0=$(printf %x $((max + 2)))
m1=$(printf %x $((max + 3)))
clk="$top 62"	# CLK_DOUT_CMU_MFC_MFC = 98 in this kernel's exynos9820.h

fdtput -t s "$tmp" $OLDPD status disabled

fdtput -c "$tmp" $SS
fdtput -t s "$tmp" $SS compatible s10,exynos9820-mfc-subsystem
fdtput -t x "$tmp" $SS reg 15862600 20 18800000 8000 18810000 1000
fdtput -t x "$tmp" $SS '#address-cells' 1
fdtput -t x "$tmp" $SS '#size-cells' 1
fdtput "$tmp" $SS ranges
fdtput -t x "$tmp" $SS '#power-domain-cells' 0
fdtput -t x "$tmp" $SS clocks $clk
fdtput -t s "$tmp" $SS clock-names mfc
fdtput -t x "$tmp" $SS samsung,tzpc-addr 18820204
fdtput -t x "$tmp" $SS phandle $pd

mmu() {	# address, SPI number (hex), phandle
	n=$SS/sysmmu@$1
	fdtput -c "$tmp" "$n"
	fdtput -t s "$tmp" "$n" compatible samsung,exynos-sysmmu
	fdtput -t x "$tmp" "$n" reg "$1" 9000
	fdtput -t x "$tmp" "$n" interrupts 0 "$2" 4
	fdtput -t x "$tmp" "$n" clocks $clk
	fdtput -t s "$tmp" "$n" clock-names sysmmu
	fdtput -t x "$tmp" "$n" power-domains $pd
	fdtput -t x "$tmp" "$n" '#iommu-cells' 0
	fdtput -t x "$tmp" "$n" phandle "$3"
}
# Codec first, SysMMUs after it: fdtput -c puts a new node in front of its
# siblings, and the SysMMU devices have to be created before the codec.
c=$SS/video-codec@188d0000
fdtput -c "$tmp" $c
fdtput -t s "$tmp" $c compatible samsung,exynos9820-mfc
fdtput -t x "$tmp" $c reg 188d0000 10000
fdtput -t x "$tmp" $c interrupts 0 152 4
fdtput -t x "$tmp" $c clocks $clk
fdtput -t s "$tmp" $c clock-names mfc
fdtput -t x "$tmp" $c iommus $m0 $m1
fdtput -t x "$tmp" $c power-domains $pd
mmu 188b0000 159 $m1
mmu 18890000 157 $m0

[ "$(fdtget -l "$tmp" $SS | tr '\n' ' ')" = "sysmmu@18890000 sysmmu@188b0000 video-codec@188d0000 " ] ||
	die "node order wrong"
for r in dss_low@eb308000 dss_high@fd900000; do
	[ "$(fdtget -t x "$tmp" /reserved-memory/$r reg)" = "$(fdtget -t x "$BOOT$rel" /reserved-memory/$r reg)" ] ||
		die "reservation $r changed"
	fdtget "$tmp" /reserved-memory/$r no-map >/dev/null || die "reservation $r lost no-map"
done

# Taking the additions away again must give exactly the default tree.
cp "$tmp" "$W/check.dtb"
fdtput -r "$W/check.dtb" $SS
fdtput -d "$W/check.dtb" $OLDPD status
dtc -q -I dtb -O dts -s "$W/check.dtb" > "$W/check.dts"
dtc -q -I dtb -O dts -s "$BOOT$rel" | cmp -s - "$W/check.dts" || die "unexpected device tree difference"

if [ "$BOOT" = /boot ]; then
	mkdir -p "$LIB"
	install -m 644 "$HERE/s10-mfc-power.ko" "$HERE/s5p-mfc.ko" "$LIB/"
	install -m 755 "$HERE/s10-mfc-test" "$HERE/mfc-test.sh" "$LIB/"
	if [ ! -f "$FW" ]; then
		: > "$LIB/.firmware-installed-by-us"
		install -m 644 "$HERE/mfc_fw.bin" "$FW"
	fi
fi
mkdir -p "$DIR"
cp "$tmp" "$DIR/device.dtb"
sed -e 's|^title .*|title TEST video codec (MFC)|' \
    -e 's|^sort-key .*|sort-key zzz-mfc|' \
    -e 's|^devicetree .*|devicetree /s10-mfc/device.dtb|' "$DEF" > "$NEW"
grep -q '^devicetree /s10-mfc/device.dtb$' "$NEW" || die "entry not written correctly, run --remove"
sync
echo "MFC test entry installed. Boot it once with:"
echo "  sudo /home/user/s10-work/bin/s10-boot-next s10-mfc.conf --reboot"
echo "Then run, one at a time:"
for s in power load codec ffmpeg; do echo "  sudo $LIB/mfc-test.sh $s"; done
