#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Add the NPU test nodes to a device tree: make-dtb.sh IN.dtb OUT.dtb
# IN is only read. Take the file the default boot entry names on the phone.
set -eu
die() { echo "ERROR: $*" >&2; exit 1; }
[ $# = 2 ] || die "usage: $0 IN.dtb OUT.dtb"
[ "$1" != "$2" ] || die "IN and OUT are the same file"
in=$1
here=$(dirname "$(readlink -f "$0")")
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
ss=/soc@0/npu-subsystem@17900000
pd0=/soc@0/power-domain@15861d00
pd1=/soc@0/power-domain@15861d80

[ "$(fdtget "$in" /soc@0/clock-controller@1a240000 compatible)" = samsung,exynos9820-cmu-top ] ||
	die "clock controller not found"
[ "$(fdtget "$in" $pd0 label) $(fdtget "$in" $pd1 label)" = "NPU0 NPU1" ] ||
	die "NPU power domains not found"
if fdtget -p "$in" $ss >/dev/null 2>&1; then die "the NPU nodes are already there"; fi

dtc -q -I dtb -O dts -o "$W/in.dts" "$in"
# Nobody but NPU1 may use the domains that get disabled.
for pd in $pd0 $pd1; do
	ph=$(fdtget -t x "$in" $pd phandle 2>/dev/null) || continue
	n=$(grep -cE "power-domains = <0x0*$ph>" "$W/in.dts") || true
	[ "$pd" = $pd0 ] && [ "$n" = 1 ] || die "$pd has other users"
done

cat "$W/in.dts" "$here/s10-npu.dtsi" > "$W/out.dts"
dtc -I dts -O dtb -o "$W/out.dtb" "$W/out.dts" 2> "$W/dtc.log" || { cat "$W/dtc.log" >&2; exit 1; }
if grep -i npu "$W/dtc.log" >&2; then die "dtc complains about the new nodes"; fi

# Taking the additions away again must give exactly the input tree.
cp "$W/out.dtb" "$W/check.dtb"
fdtput -r "$W/check.dtb" $ss
fdtput -d "$W/check.dtb" $pd0 status
fdtput -d "$W/check.dtb" $pd1 status
dtc -q -I dtb -O dts -s -o "$W/check.dts" "$W/check.dtb"
dtc -q -I dtb -O dts -s -o "$W/in-sorted.dts" "$in"
cmp "$W/in-sorted.dts" "$W/check.dts" || die "unexpected device tree difference"
for r in dss_low@eb308000 dss_high@fd900000; do
	fdtget "$W/out.dtb" /reserved-memory/$r no-map >/dev/null || die "reservation $r missing"
done

cp "$W/out.dtb" "$2"
echo "$2 written"
