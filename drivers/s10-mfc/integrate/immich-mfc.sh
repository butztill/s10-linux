#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Step 3: Immich encodes videos on the codec. compose.yaml is not touched: a small
# script writes compose.override.yaml before each start of immich.service, and only
# while the encoder exists.
#   sudo sh immich-mfc.sh           set up
#   sudo sh immich-mfc.sh --undo    remove
# Does not restart Immich.
set -eu
LIB=/usr/local/lib/s10-mfc-default
DROP=/etc/systemd/system/immich.service.d
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run with sudo"
[ -x $LIB/immich-override ] || die "run install-mfc.sh first"
[ -f /var/lib/immich/compose.yaml ] || die "Immich not found"

case ${1:-} in
--undo)
	rm -f /etc/systemd/system/immich.service.d/mfc.conf
	[ ! -d $DROP ] || rmdir $DROP 2>/dev/null || :
	$LIB/immich-override off
	;;
'')
	mkdir -p $DROP
	cat > $DROP/mfc.conf <<END
[Unit]
After=s10-mfc.service

[Service]
# The minus: Immich starts even if this fails
ExecStartPre=-$LIB/immich-override
END
	$LIB/immich-override
	if ! docker compose --project-directory /var/lib/immich config -q; then
		$LIB/immich-override off
		rm -f /etc/systemd/system/immich.service.d/mfc.conf
		systemctl daemon-reload
		die "compose does not accept the change; removed again"
	fi
	;;
*) die "unknown option: $1" ;;
esac
systemctl daemon-reload
echo "Takes effect with: sudo systemctl restart immich.service"
