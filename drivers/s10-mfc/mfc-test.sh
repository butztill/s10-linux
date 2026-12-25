#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Test steps for the MFC boot entry. Run them one at a time, in this order:
#   power   switch the codec block on and off twice, no codec, no IOMMU
#   load    load the drivers, show the video devices
#   codec   encode and decode H.264, HEVC and VP8 test pictures
#   ffmpeg  the same with ffmpeg from the Immich image (own container, no network)
# If the phone resets, it comes back with the default entry. Log: /var/log/s10-mfc.log
set -eu
LIB=/usr/local/lib/s10-mfc
LOG=/var/log/s10-mfc.log
SS=/proc/device-tree/soc@0/mfc-subsystem@15862600
PASSED=/run/s10-mfc-power-passed	# gone after a reboot

die() { echo "FAILED: $*" | tee -a "$LOG" >&2; sync; exit 1; }
say() { echo "$(date +%T) $*" | tee -a "$LOG"; sync; }
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
[ -d "$SS" ] || die "not booted with the MFC test entry"

mark=$(cut -d' ' -f1 /proc/uptime)
klog() { dmesg | awk -v t="$mark" '{ s = $0; sub(/^\[ */, "", s); if (s + 0 >= t + 0) print }'; }
BAD='PAGE FAULT|page fault|Oops|BUG:|WARNING:|SError|refused the|timed out|Timed out|Interrupt Error|Driver timeout'
check() {
	klog > /run/s10-mfc-klog.txt
	cat /run/s10-mfc-klog.txt >> "$LOG"; sync
	grep -iE 'mfc|sysmmu' /run/s10-mfc-klog.txt || true
	if grep -qE "$BAD" /run/s10-mfc-klog.txt; then die "kernel errors, see $LOG"; fi
}
finddev() {
	for d in /sys/class/video4linux/video*; do
		if [ "$(cat "$d/name")" = "$1" ]; then echo "/dev/${d##*/}"; return; fi
	done
}
devices() {
	dec=$(finddev s5p-mfc-dec)
	enc=$(finddev s5p-mfc-enc)
	[ -n "$dec" ] && [ -n "$enc" ] || die "video devices missing (run the load step)"
}
loaded() { grep -q "^$1 " /proc/modules; }

case ${1:-} in
power)
	if loaded s10_mfc_power; then die "drivers are already loaded"; fi
	say "power cycle test: a reset here means the power or clock sequence is wrong"
	insmod $LIB/s10-mfc-power.ko populate=0
	rmmod s10_mfc_power
	check
	grep -q 'power cycle test passed' /run/s10-mfc-klog.txt || die "no success message"
	: > $PASSED
	say "power: passed"
	;;
load)
	[ -f $PASSED ] || die "run the power step first"
	for m in videobuf2_common videobuf2_v4l2 videobuf2_dma_contig; do
		loaded $m || die "$m not loaded (s10-camera.service loads it)"
	done
	if ! loaded s10_mfc_power; then
		say "creating the SysMMU devices"
		insmod $LIB/s10-mfc-power.ko
	fi
	if ! loaded s5p_mfc; then
		say "loading the codec driver"
		insmod $LIB/s5p-mfc.ko
	fi
	sleep 2
	check
	devices
	say "load: passed, decoder $dec, encoder $enc"
	;;
codec)
	devices
	say "first firmware start"
	timeout 60 v4l2-ctl -d "$dec" --list-formats-out >> "$LOG" 2>&1 || die "decoder does not open"
	check
	say "encode and decode test pictures"
	ok=1
	timeout 120 $LIB/s10-mfc-test "$dec" "$enc" > /run/s10-mfc-codec.txt 2>&1 || ok=0
	tee -a "$LOG" < /run/s10-mfc-codec.txt
	check
	[ $ok = 1 ] || die "at least one case failed"
	say "codec: passed"
	;;
ffmpeg)
	devices
	img=$(docker inspect -f '{{.Config.Image}}' immich_server)
	W=$(mktemp -d /var/tmp/s10-mfc.XXXXXX)
	OUT=$W/ffmpeg.txt
	say "files in $W"
	ff() {
		r=0
		timeout 300 docker run --rm --pull never --network none --cpuset-cpus 4-7 \
			--device "$dec" --device "$enc" -v "$W:/w" --entrypoint ffmpeg "$img" \
			-hide_banner -nostdin -y -benchmark "$@" > "$OUT" 2>&1 || r=$?
		cat "$OUT" >> "$LOG"
		return $r
	}
	used() { grep -E '^bench: utime' "$OUT" | tail -n 1; }
	ff -f lavfi -i testsrc2=s=1920x1080:r=30:d=10 -c:v libx264 -preset veryfast -crf 18 \
		-pix_fmt yuv420p /w/src.mp4 || die "making the source file"

	ff -i /w/src.mp4 -pix_fmt yuv420p -f framemd5 /w/sw.md5 || die "software decode"
	say "software decode: $(used)"
	ff -c:v h264_v4l2m2m -i /w/src.mp4 -pix_fmt yuv420p -f framemd5 /w/hw.md5 || die "hardware decode"
	say "hardware decode: $(used)"
	check
	for x in sw hw; do awk '!/^#/ { print $NF }' "$W/$x.md5" > "$W/$x.txt"; done
	if cmp -s "$W/sw.txt" "$W/hw.txt"; then
		say "decode: identical, $(wc -l < "$W/hw.txt") frames"
	else
		say "decode: DIFFERENT, frames: software $(wc -l < "$W/sw.txt"), hardware $(wc -l < "$W/hw.txt")"
	fi

	# nv21 on purpose: for nv12 and yuv420p ffmpeg asks the driver for a
	# one-plane format that it does not have, and then finds no device.
	for s in 1280:720 720:1280; do
		o=${s%:*}
		ff -i /w/src.mp4 -vf "scale=$s,format=yuv420p" -c:v libx264 -preset ultrafast \
			-b:v 3M "/w/sw$o.mp4" || die "software encode $s"
		say "software encode $s: $(used)"
		ff -i /w/src.mp4 -vf "scale=$s,format=nv21" -c:v h264_v4l2m2m -b:v 3M -g 60 \
			-movflags +faststart "/w/hw$o.mp4" || die "hardware encode $s"
		say "hardware encode $s: $(used)"
		check
		ff -i "/w/hw$o.mp4" -i /w/src.mp4 -lavfi \
			"[1:v]scale=$s,format=yuv420p[r];[0:v][r]ssim" -f null - || die "result does not play"
		say "quality $s: $(grep -o 'SSIM.*' "$OUT" | tail -n 1)"
	done
	say "ffmpeg: done. Look at hw1280.mp4 and hw720.mp4 in $W"
	;;
*)
	sed -n '2,7p' "$0"
	exit 1
	;;
esac
