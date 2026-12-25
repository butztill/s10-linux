#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare the constants of s10-npu-power.c with Samsung's 4.14 source.

  check-stock.py [KERNEL-SOURCE]     default: ../../stock-fw/gpl/kernel
"""
import re, sys
from pathlib import Path

here = Path(__file__).resolve().parent
stock = Path(sys.argv[1]) if len(sys.argv) > 1 else here / '../../stock-fw/gpl/kernel'
cal = 'drivers/soc/samsung/cal-if/exynos9820/'
text = lambda p: (stock / p).read_text(errors='replace')
own = (here / 's10-npu-power.c').read_text()
dt = (here / 's10-npu.dtsi').read_text()
bad = 0


def check(what, ok):
    global bad
    bad += not ok
    print('ok  ' if ok else 'FAIL', what)


def const(name):
    m = re.search(rf'^#define {name}\s+(0x[0-9a-f]+|\d+)\b', own, re.M)
    return int(m[1], 0)


sfr = text(cal + 'cmucal-sfr.c')
base = {m[1]: int(m[2], 16) for m in re.finditer(r'SFR_BLOCK\((\w+), (0x\w+),', sfr)}
regs = {m[1]: (int(m[2], 16), m[3]) for m in re.finditer(r'SFR\((\w+), (0x\w+), (\w+)\)', sfr)}
fields = {m[1]: (int(m[2]), int(m[3])) for m in
          re.finditer(r'SFR_ACCESS\((\w+), (\d+), (\d+), \w+\)', sfr)}
check('CMU bases', base['CMU_NPU0'] == 0x17900000 and base['CMU_NPU1'] == 0x17a00000)
for name, reg, block in (
        ('NPU0_MUX_BUS_USER', 'PLL_CON0_MUX_CLKCMU_NPU0_BUS_USER', 'CMU_NPU0'),
        ('NPU0_MUX_CPU_USER', 'PLL_CON0_MUX_CLKCMU_NPU0_CPU_USER', 'CMU_NPU0'),
        ('NPU0_DIV_BUSP', 'CLK_CON_DIV_DIV_CLK_NPU0_BUSP', 'CMU_NPU0'),
        ('NPU0_DIV_CPU', 'CLK_CON_DIV_DIV_CLK_NPU0_CPU', 'CMU_NPU0'),
        ('NPU0_DMYQCH_NPUC', 'DMYQCH_CON_NPUC_QCH', 'CMU_NPU0'),
        ('NPU0_DMYQCH_NPUD', 'DMYQCH_CON_NPUD_UNIT0_QCH', 'CMU_NPU0'),
        ('NPU0_QCH_SMMU', 'QCH_CON_SMMU_NPU0_QCH', 'CMU_NPU0'),
        ('NPU1_MUX_BUS_USER', 'PLL_CON0_MUX_CLKCMU_NPU1_BUS_USER', 'CMU_NPU1'),
        ('NPU1_DIV_BUSP', 'CLK_CON_DIV_DIV_CLK_NPU1_BUSP', 'CMU_NPU1'),
        ('NPU1_DMYQCH_NPUD', 'DMYQCH_CON_NPUD_UNIT1_QCH', 'CMU_NPU1'),
        ('CONTROLLER_OPTION', 'NPU0_CMU_NPU0_CONTROLLER_OPTION', 'CMU_NPU0'),
        ('CONTROLLER_OPTION', 'NPU1_CMU_NPU1_CONTROLLER_OPTION', 'CMU_NPU1')):
    check(f'{name} = {reg}', regs.get(reg) == (const(name), block))
for field, want in (
        ('PLL_CON0_MUX_CLKCMU_NPU0_BUS_USER_MUX_SEL', (4, 1)),
        ('PLL_CON0_MUX_CLKCMU_NPU0_BUS_USER_BUSY', (7, 1)),
        ('CLK_CON_DIV_DIV_CLK_NPU0_CPU_DIVRATIO', (0, 4)),
        ('CLK_CON_DIV_DIV_CLK_NPU0_BUSP_DIVRATIO', (0, 4)),
        ('CLK_CON_DIV_DIV_CLK_NPU1_BUSP_DIVRATIO', (0, 3)),
        ('CLK_CON_DIV_DIV_CLK_NPU1_BUSP_BUSY', (16, 1)),
        ('DMYQCH_CON_NPUC_QCH_ENABLE', (0, 1)),
        ('DMYQCH_CON_NPUC_QCH_CLOCK_REQ', (1, 1))):
    check(f'field {field} = {want}', fields.get(field) == want)

# lower case: the addresses are written both ways there
flex = re.sub(r'\s', '', text(cal + 'flexpmu_cal_local_exynos9820.h')).lower()
for name, page, off in (('NPU0_CONFIGURATION', '0x15860000', 0x1d00),
                        ('NPU0_STATUS', '0x15860000', 0x1d04),
                        ('NPU1_CONFIGURATION', '0x15860000', 0x1d80),
                        ('NPU1_STATUS', '0x15860000', 0x1d84)):
    check(f'PMU {name}', f'"{name}",{page},{off:#06x},(0x1<<0)'.lower() in flex)
for n, page in ((0, '0x17910000'), (1, '0x17a10000')):
    check(f'SYSREG_NPU{n} DRCG', f'"SYSREG_NPU{n}_BUS_COMPONENT_DRCG_EN",{page},{const("SYSREG_BUS_DRCG_EN"):#06x},'.lower() in flex)
    check(f'SYSREG_NPU{n} MEMCLK', f'"SYSREG_NPU{n}_MEMCLK",{page},{const("SYSREG_MEMCLK"):#06x},(0x1<<0),(0x0<<0)'.lower() in flex)
check('SYSREG_NPU0 NPUC DRCG', f'"SYSREG_NPU0_NPUC_DRCG_EN",0x17910000,{const("SYSREG_NPUC_DRCG_EN"):#06x},'.lower() in flex)

smc = text('include/linux/smc.h')
check('SMC number', re.search(r'SMC_CMD_PREAPRE_PD_ONOFF\s+\(?0x82000410', smc) is not None
      and const('SMC_CMD_PREPARE_PD_ONOFF') == 0x82000410)
mon = text('drivers/soc/samsung/exynos-el3_mon.c') + text('include/soc/samsung/exynos-el3_mon.h')
for name, own_name in (('EXYNOS_GET_IN_PD_DOWN', 'PD_GOING_DOWN'), ('EXYNOS_WAKEUP_PD_DOWN', 'PD_WOKEN_UP'),
                       ('RUNTIME_PM_TZPC_GROUP', 'RUNTIME_PM_TZPC_GROUP')):
    m = re.search(rf'#define\s+{name}\s+\(?(\d+)', mon)
    check(f'SMC argument {name}', m is not None and int(m[1]) == const(own_name))

sdt = text('arch/arm64/boot/dts/exynos/exynos9820.dts')
node = lambda n: re.search(rf'{re.escape(n)} \{{(.*?)\n\t\}};', sdt, re.S)[1].lower()
for n, addr in (('pd-npu0@15861d00', '0x17920204'), ('pd-npu1@15861d80', '0x17a20204')):
    check(f'{n} need_smc', re.search(rf'need_smc = <{addr}>', node(n)) is not None and addr in dt)
for n, irqs in (('sysmmu@17930000', (0x1bf,)), ('npu@17800000', (0x1b0, 0x1b1))):
    check(f'{n} interrupts', all(re.search(rf'\b(0x0*{i:x}|{i})\b', node(n)) and f'<0 {i:#x} 4>' in dt for i in irqs))

cfg = text('drivers/vision/npu/soc/9820/include/npu-config.h').lower()
for a in ('0x19200000', '0x19300000', '0x15862f00', '0x178b0000', '0x1a350000'):
    check(f'npu-config.h {a}', a in cfg)
sys.exit(f'{bad} mismatches' if bad else 0)
