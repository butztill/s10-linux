#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run one test stage and keep its log: sudo sh run-stage.sh 2
# Stage 5 (the Cortex-M7) is run by run-m7.sh.
# Stage 1 (power cycles) is not offered: NPU0 does not power off yet.
set -eu
cd "$(dirname "$(readlink -f "$0")")"
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run with sudo"
case ${1:-} in
2) ;;
*) die "usage: sudo sh run-stage.sh 2" ;;
esac
[ -d /proc/device-tree/soc@0/npu-subsystem@17900000 ] || die "boot the NPU test entry first"
mark="s10-npu run-stage $1 $(date +%s)"
echo "$mark" > /dev/kmsg
sync
insmod ./s10-npu-power.ko stage="$1"
dmesg | sed -n "/$mark\$/,\$p" > "stage$1.log"
chmod 644 "stage$1.log"
rmmod s10_npu_power
sync
cat "stage$1.log"
