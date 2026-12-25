#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# sudo sh install.sh [--remove]
set -eu
HERE=$(dirname "$(readlink -f "$0")")
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
if [ "${1:-}" = --remove ]; then
	systemctl disable --now s10-dock-host.service || true
	rm -f /usr/local/sbin/s10-dock-host /etc/systemd/system/s10-dock-host.service
	systemctl daemon-reload; echo removed; exit 0
fi
install -m 755 "$HERE/s10-dock-host" /usr/local/sbin/s10-dock-host
install -m 644 "$HERE/s10-dock-host.service" /etc/systemd/system/s10-dock-host.service
systemctl daemon-reload
systemctl enable s10-dock-host.service
echo installed
