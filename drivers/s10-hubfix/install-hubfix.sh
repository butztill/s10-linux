#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Installs the S10 USB hub fix so it loads at every boot. --remove undoes it.
set -eu
HERE=$(dirname "$(readlink -f "$0")")
MOD=/lib/modules/7.3.11-s10-panfrost1/extra/s10-hubfix/s10-hubfix.ko
CONF=/etc/modules-load.d/s10-hubfix.conf
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
if [ "${1:-}" = --remove ]; then
	rm -f "$MOD" "$CONF"; depmod 7.3.11-s10-panfrost1; echo removed; exit 0
fi
install -D -m 644 "$HERE/s10-hubfix.ko" "$MOD"
depmod 7.3.11-s10-panfrost1
echo s10-hubfix > "$CONF"
rmmod s10_hubfix 2>/dev/null || true
modprobe s10-hubfix
echo installed
