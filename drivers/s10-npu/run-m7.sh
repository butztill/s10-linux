#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run a program on the NPU's Cortex-M7: sudo sh run-m7.sh demo.bin [timeout_ms] [div]
# Clock = 666 MHz / (div + 1): 3 is what the phone boots with, 1 = 333, 0 = 666.
set -eu
cd "$(dirname "$(readlink -f "$0")")"
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run with sudo"
[ $# -ge 1 ] && [ -f "$1" ] || die "usage: sudo sh run-m7.sh program.bin [timeout_ms] [div]"
[ -d /proc/device-tree/soc@0/npu-subsystem@17900000 ] || die "boot the NPU test entry first"
fw=/lib/firmware/s10-m7.bin
trap 'rm -f $fw' EXIT
cp "$1" $fw
mark="s10-npu run-m7 $(date +%s)"
echo "$mark" > /dev/kmsg
sync
insmod ./s10-npu-power.ko stage=5 m7_ms="${2:-2000}" m7_div="${3:--1}"
dmesg | sed -n "/$mark\$/,\$p" > m7.log
chmod 644 m7.log
rmmod s10_npu_power
sed -n 's/.*s10-npu-power [^ ]*: m7| //p' m7.log
grep -v 'm7| \|step:' m7.log | grep 'M7\|stage' | sed 's/.*npu-subsystem: //'
