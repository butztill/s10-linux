#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build an M7 program: ./build.sh demo.c  ->  demo.bin
set -eu
[ $# -ge 1 ] || { echo "usage: $0 program.c [more.c]" >&2; exit 1; }
here=$(dirname "$(readlink -f "$0")")
out=$(basename "${1%.c}")
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
clang --target=thumbv7em-none-eabi -mcpu=cortex-m7 -mfloat-abi=soft -O2 -Wall -Wextra \
	-meabi gnu -ffreestanding -fno-pic -nostdlib -fuse-ld=lld -I"$here" -Wl,-T,"$here/m7.ld" \
	"$here/crt.c" "$here/print.c" "$@" -o "$W/a.elf"
llvm-objcopy -O binary "$W/a.elf" "$W/a.bin"
truncate -s %4 "$W/a.bin"	# the loader copies whole words
# Word 0 must be the initial stack pointer, or the M7 faults at once.
[ "$(od -An -tx4 -N4 "$W/a.bin" | tr -d ' ')" = 00060000 ] || { echo "vector table is not at 0" >&2; exit 1; }
cp "$W/a.bin" "$out.bin"
echo "$out.bin: $(wc -c < "$out.bin") bytes"
