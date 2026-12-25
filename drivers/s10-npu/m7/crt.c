// SPDX-License-Identifier: GPL-2.0-only
/*
 * Startup for the NPU's Cortex-M7. The loader clears the SRAM first, so bss is
 * already zero and data is already in place. No FPU: build with soft float.
 */
#include <stddef.h>
#include "abi.h"

#define REG(a)		(*(volatile unsigned int *)(a))
#define BOX(off)	REG(M7_BOX + (off))
#define SYST_CSR	REG(0xe000e010)
#define SYST_RVR	REG(0xe000e014)
#define SYST_CVR	REG(0xe000e018)
#define CPUID		REG(0xe000ed00)
#define TICK		0x1000000u	/* the whole 24 bit counter */

/*
 * MPU and caches. Normal memory at address 0 is write-through by default, which
 * r1p1 can get wrong (Arm erratum 1259864): map the SRAM write-back instead, and
 * what Linux reads (the box, 32 KiB) uncached, so nothing has to be cleaned.
 */
#define MPU_CTRL	REG(0xe000ed94)
#define MPU_RNR		REG(0xe000ed98)
#define MPU_RBAR	REG(0xe000ed9c)
#define MPU_RASR	REG(0xe000eda0)
#define RASR(size_log2)	(3u << 24 | 1u << 19 | ((size_log2) - 1) << 1 | 1)
#define RASR_WB		(1u << 17 | 1u << 16)	/* C, B */
#define RASR_XN		(1u << 28)
#define SCB_CCR		REG(0xe000ed14)
#define CCR_DC		(1u << 16)
#define CCR_IC		(1u << 17)
#define SCB_CCSIDR	REG(0xe000ed80)
#define SCB_CSSELR	REG(0xe000ed84)
#define ICIALLU		REG(0xe000ef50)
#define DCISW		REG(0xe000ef60)

_Static_assert(M7_TEXT + M7_TEXT_SIZE <= 0x8000 && !(M7_BOX & 0x7fff),
	       "the box must fit its MPU region");

static void sync(void)
{
	__asm__ volatile("dsb\n\tisb" ::: "memory");
}

static void caches_on(void)
{
	unsigned int id, sets, ways, set, way;

	MPU_RNR = 0;
	MPU_RBAR = 0;
	MPU_RASR = RASR(19) | RASR_WB;		/* all 512 KiB */
	MPU_RNR = 1;				/* wins over region 0 */
	MPU_RBAR = M7_BOX;
	MPU_RASR = RASR(15) | RASR_XN;
	sync();
	MPU_CTRL = 5;				/* on, default map for the rest */
	sync();

	ICIALLU = 0;
	sync();
	SCB_CCR |= CCR_IC;
	sync();

	SCB_CSSELR = 0;				/* level 1 data cache */
	sync();
	id = SCB_CCSIDR;
	sets = (id >> 13) & 0x7fff;		/* both are "count - 1" */
	ways = (id >> 3) & 0x3ff;
	for (set = 0; set <= sets; set++)
		for (way = 0; way <= ways; way++)
			DCISW = way << 30 | set << 5;	/* 4 ways, 32 B lines */
	sync();
	SCB_CCR |= CCR_DC;
	sync();
}

int main(void);
static volatile unsigned int ticks;

/* The compiler may call these even with -ffreestanding. */
void *memset(void *d, int c, size_t n)
{
	volatile char *p = d;

	while (n--)
		*p++ = c;
	return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
	volatile char *p = d;
	const char *q = s;

	while (n--)
		*p++ = *q++;
	return d;
}

static void finish(unsigned int state)
{
	__asm__ volatile("dsb" ::: "memory");
	BOX(M7_STATE) = state;		/* last: everything else is visible */
	__asm__ volatile("dsb" ::: "memory");
	for (;;)
		;
}

static void fault(void)
{
	finish(M7_FAULT);
}

static void systick(void)
{
	ticks++;
}

void reset(void)
{
	unsigned int t, v;

	BOX(M7_CPUID) = CPUID;
	caches_on();
	SYST_RVR = TICK - 1;
	SYST_CVR = 0;
	SYST_CSR = 7;			/* core clock, interrupt, on */
	BOX(M7_EXIT) = main();
	do {				/* consistent pair of ticks and counter */
		t = ticks;
		v = SYST_CVR;
	} while (t != ticks);
	SYST_CSR = 0;
	BOX(M7_CYCLES) = t * TICK + (v ? TICK - v : 0);
	finish(M7_DONE);
}

__attribute__((section(".vectors"), used))
static const void *const vectors[16] = {
	(void *)M7_BOX, (void *)reset,
	(void *)fault, (void *)fault, (void *)fault, (void *)fault, (void *)fault,
	[11] = (void *)fault, [14] = (void *)fault, [15] = (void *)systick,
};
