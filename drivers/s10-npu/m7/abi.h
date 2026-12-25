/* SPDX-License-Identifier: GPL-2.0-only
 * Shared by the M7 programs and s10-npu-power.c. All offsets are in the TCU SRAM,
 * which the M7 sees at address 0: program below M7_LIMIT, stack below M7_BOX.
 * The M7 caches everything except the 32 KiB at M7_BOX (see crt.c).
 */
#define M7_LIMIT	0x40000		/* program, data and bss */
#define M7_BOX		0x60000		/* also the initial stack pointer */
#define M7_STATE	0x00		/* M7_DONE, M7_FAULT or 0 (running) */
#define M7_CPUID	0x04
#define M7_EXIT		0x08		/* return value of main() */
#define M7_CYCLES	0x0c		/* core clock cycles spent in main() */
#define M7_LEN		0x10		/* bytes of text */
#define M7_TEXT		0x20
#define M7_TEXT_SIZE	0x4000
#define M7_DONE		0x454e4f44	/* "DONE" */
#define M7_FAULT	0x544c4146	/* "FALT" */
