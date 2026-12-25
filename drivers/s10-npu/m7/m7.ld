/* SPDX-License-Identifier: GPL-2.0-only */
ENTRY(reset)
SECTIONS
{
	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) }
	. = 0;
	.text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) }
	.data : { *(.data*) . = ALIGN(4); }
	.bss : { *(.bss*) *(COMMON) }
	ASSERT(. <= 0x40000, "program too big")
}
