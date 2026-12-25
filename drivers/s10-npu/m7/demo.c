// SPDX-License-Identifier: GPL-2.0-only
/* Hello, a prime sieve and a Mandelbrot picture, all on the NPU's Cortex-M7. */
#include "m7.h"

#define LIMIT 100000
static unsigned char composite[LIMIT];

static void primes(void)
{
	unsigned int i, j, n = 0, last = 0;

	for (i = 2; i < LIMIT; i++) {
		if (composite[i])
			continue;
		n++;
		last = i;
		for (j = i * 2; j < LIMIT; j += i)
			composite[j] = 1;
	}
	print("Primes below 100000: ");
	print_u(n);		/* 9592 */
	print(", largest: ");
	print_u(last);		/* 99991 */
	putch('\n');
}

static void mandelbrot(void)
{
	int x, y, i, a, b, t;

	for (y = -12; y <= 12; y++) {		/* 4.12 fixed point */
		for (x = 0; x < 72; x++) {
			int cr = -8600 + x * 160, ci = y * 390;

			for (a = b = i = 0; i < 60; i++) {
				if (a * a + b * b > 4 << 24)
					break;
				t = ((a * a - b * b) >> 12) + cr;
				b = ((a * b) >> 11) + ci;
				a = t;
			}
			putch(i == 60 ? '@' : " .:-=+*#%"[i < 8 ? i : 8]);
		}
		putch('\n');
	}
}

int main(void)
{
	print("Hello from C on the NPU Cortex-M7!\n");
	primes();
	mandelbrot();
	return 0;
}
