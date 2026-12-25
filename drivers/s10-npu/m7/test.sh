#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run demo.c and print.c on this PC against a fake mailbox.
set -eu
cd "$(dirname "$0")"
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
cat > "$W/host.c" <<'E'
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "abi.h"
static _Alignas(4) unsigned char box[M7_TEXT + M7_TEXT_SIZE];
#define BOX box
#include "print.c"
int demo_main(void);
int main(void)
{
	assert(demo_main() == 0);
	const char *s = (char *)box + M7_TEXT;
	fwrite(s, 1, *(unsigned int *)(box + M7_LEN), stdout);
	assert(strstr(s, "9592") && strstr(s, "99991"));
	return 0;
}
E
clang -Wall -I. -Dmain=demo_main -c demo.c -o "$W/demo.o"
clang -Wall -I. "$W/host.c" "$W/demo.o" -o "$W/t"
"$W/t"
