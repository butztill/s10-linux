// SPDX-License-Identifier: GPL-2.0-only
#include "abi.h"
#include "m7.h"

#ifndef BOX	/* test.sh points it at an array */
#define BOX ((volatile unsigned char *)M7_BOX)
#endif

void putch(char c)
{
	volatile unsigned int *len = (volatile unsigned int *)(BOX + M7_LEN);

	if (*len < M7_TEXT_SIZE) {
		BOX[M7_TEXT + *len] = c;
		*len += 1;
	}
}

void print(const char *s)
{
	while (*s)
		putch(*s++);
}

void print_u(unsigned int v)
{
	if (v >= 10)
		print_u(v / 10);
	putch('0' + v % 10);
}

void print_hex(unsigned int v)
{
	int i;

	print("0x");
	for (i = 28; i >= 0; i -= 4)
		putch("0123456789abcdef"[(v >> i) & 0xf]);
}
