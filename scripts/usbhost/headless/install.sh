#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Headless mode: no desktop at boot, screen dark unless a key is pressed.
#   sudo sh install.sh            enable (then reboot)
#   sudo sh install.sh --remove   back to the desktop (then reboot)
set -eu
HERE=$(dirname "$(readlink -f "$0")")
LOGIND=/etc/systemd/logind.conf.d/10-s10-headless.conf
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
if [ "${1:-}" = --remove ]; then
	systemctl disable s10-screen.service || true
	rm -f /usr/local/sbin/s10-screen /etc/systemd/system/s10-screen.service "$LOGIND"
	systemctl unmask getty@tty1.service
	systemctl daemon-reload
	systemctl set-default graphical.target
	echo "Desktop restored after reboot."
	exit 0
fi
install -m 755 "$HERE/s10-screen" /usr/local/sbin/s10-screen
install -m 644 "$HERE/s10-screen.service" /etc/systemd/system/s10-screen.service
mkdir -p /etc/systemd/logind.conf.d
printf '[Login]\nHandlePowerKey=ignore\nHandlePowerKeyLongPress=ignore\nHandleSuspendKey=ignore\nIdleAction=ignore\n' > "$LOGIND"
systemctl daemon-reload
systemctl enable s10-screen.service
systemctl mask getty@tty1.service
systemctl set-default multi-user.target
echo "Headless mode set. Reboot when ready."
