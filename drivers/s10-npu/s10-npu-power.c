// SPDX-License-Identifier: GPL-2.0-only
/*
 * Power, clock and bus glue for the Exynos 9820 NPU on the Galaxy S10, for a
 * kernel that has no CMU_NPU0/1 clock blocks and whose power domain driver
 * does not do the secure monitor (TZPC) call. Same design as s10-mfc-power.
 *
 * One device tree node ("s10,exynos9820-npu-subsystem") describes both power
 * domains with their CMU and SYSREG; the SysMMU and the NPU are its children.
 * Without this module, or with stage=0, nothing is touched and no child exists.
 *
 * NPU1 is reached through NPU0, so the pair is one power domain here:
 * on NPU0 -> NPU1, off NPU1 -> NPU0. Per block: PMU, SMC, CMU, SYSREG.
 * Register names and values: Samsung 4.14 source, checked by check-stock.py.
 * An access to 0x179xxxxx/0x17axxxxx while the block is off resets the phone.
 *
 * The NPU's Cortex-M7 is released by test stage 5 only, to run a program from
 * /lib/firmware/s10-m7.bin (see m7/).
 */
#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/random.h>

#include "m7/abi.h"

/* PMU, relative to NPU0_CONFIGURATION */
#define NPU0_CONFIGURATION	0x00
#define NPU1_CONFIGURATION	0x80
#define PD_STATUS		0x04
#define PD_ON			BIT(0)

/* Secure monitor: save/restore the TrustZone protection of a power domain */
#define SMC_CMD_PREPARE_PD_ONOFF	0x82000410
#define PD_GOING_DOWN			0
#define PD_WOKEN_UP			1
#define RUNTIME_PM_TZPC_GROUP		2

/* CMU_NPU0 */
#define NPU0_MUX_BUS_USER	0x0100
#define NPU0_MUX_CPU_USER	0x0120
#define NPU0_DIV_BUSP		0x1800
#define NPU0_DIV_CPU		0x1804
#define NPU0_DMYQCH_NPUC	0x3000
#define NPU0_DMYQCH_NPUD	0x3004
#define NPU0_QCH_SMMU		0x30e8
/* CMU_NPU1 */
#define NPU1_MUX_BUS_USER	0x0100
#define NPU1_DIV_BUSP		0x1800
#define NPU1_DMYQCH_NPUD	0x3000
/* both */
#define CONTROLLER_OPTION	0x0800
#define OPTION_HWACG		(BIT(29) | BIT(28))	/* power management, auto gating */
/* The value that made power-off work for the MFC block (reads 0 when cold) */
#define OPTION_START		(BIT(31) | BIT(30) | OPTION_HWACG | BIT(24))
#define MUX_USER_SEL		BIT(4)
#define MUX_USER_BUSY		BIT(7)
#define DIV_BUSY		BIT(16)
#define QCH_ENABLE		BIT(0)
#define QCH_CLOCK_REQ		BIT(1)

/* SYSREG */
#define SYSREG_BUS_DRCG_EN	0x104
#define SYSREG_MEMCLK		0x108
#define SYSREG_MEMCLK_EN	BIT(0)
#define SYSREG_NPUC_DRCG_EN	0x404	/* NPU0 only */

/* Only used by the test stages; the non-EVT0 set of npu-config.h */
#define NPU_TCU_SRAM		0x19200000
#define NPU_TCU_SRAM_SIZE	0x80000
#define NPU_IDP_SRAM		0x19300000
#define NPU_IDP_SRAM_SIZE	0x100000
#define NPU_PMU_CPU		0x15862f00
#define NPU_PMU_CPU_OUT		0x20
#define NPU_BAAW		0x1a350000
#define NPU_BAAW_SIZE		0xa0

/* Stage 5: npu_cpu_on/off() and the CLKGate23 writes of npu-system-soc.c */
#define SYSREG_CM7_CFG1		0x40c	/* NPU0, SysTick calibration */
#define CM7_CFG1_STOCK		0x3f79f
#define NPU0_QCH_GATE23		0x30c0
#define NPU1_QCH_GATE23		0x307c
#define QCH_GATE23_MASK		0x7
#define QCH_GATE23_RUN		0x6
#define CPU_CONFIGURATION_ON	BIT(0)
#define CPU_OUT_RELEASE		BIT(0)
#define CPU_OUT_WDT		BIT(1)	/* left off: stock FORCE_WDT_DISABLE */

#define M7_FIRMWARE		"s10-m7.bin"

struct npu_div {
	u16 reg;
	u16 mask;
	u16 val;
};

struct npu_block_desc {
	const char *name;
	u16 pmu;
	struct npu_div div[2];
	u16 mux[2];
	u16 drcg[2];
	u16 dump[8];	/* what stock saves too; 0 ends every list */
};

static const struct npu_block_desc npu_descs[] = {
	{
		.name = "NPU0",
		.pmu = NPU0_CONFIGURATION,
		/*
		 * TOP hands out the CPU clock undivided (666 MHz seen): use the
		 * divider of Samsung's lowest-voltage table for it.
		 */
		.div = { { NPU0_DIV_CPU, 0xf, 7 }, { NPU0_DIV_BUSP, 0xf, 3 } },
		.mux = { NPU0_MUX_BUS_USER, NPU0_MUX_CPU_USER },
		.drcg = { SYSREG_BUS_DRCG_EN, SYSREG_NPUC_DRCG_EN },
		.dump = { CONTROLLER_OPTION, NPU0_MUX_BUS_USER, NPU0_MUX_CPU_USER,
			  NPU0_DIV_BUSP, NPU0_DIV_CPU, NPU0_DMYQCH_NPUC,
			  NPU0_DMYQCH_NPUD, NPU0_QCH_SMMU },
	}, {
		.name = "NPU1",
		.pmu = NPU1_CONFIGURATION,
		.div = { { NPU1_DIV_BUSP, 0x7, 3 } },
		.mux = { NPU1_MUX_BUS_USER },
		.drcg = { SYSREG_BUS_DRCG_EN },
		.dump = { CONTROLLER_OPTION, NPU1_MUX_BUS_USER, NPU1_DIV_BUSP,
			  NPU1_DMYQCH_NPUD },
	},
};

#define NPU_BLOCKS	ARRAY_SIZE(npu_descs)

struct npu_block {
	const struct npu_block_desc *desc;
	void __iomem *pmu;
	void __iomem *cmu;
	void __iomem *sysreg;
	u32 tzpc;
	bool logged;
};

struct s10_npu_power {
	struct device *dev;
	struct npu_block blk[NPU_BLOCKS];
	struct clk_bulk_data clks[3];
	struct generic_pm_domain pd;
};

enum { STAGE_NONE, STAGE_POWER, STAGE_SRAM, STAGE_BAAW, STAGE_POPULATE, STAGE_M7 };

static int stage;
module_param(stage, int, 0444);
MODULE_PARM_DESC(stage, "0: do nothing (default), 1: two power cycles, 2: SRAM write/read, 3: read the BAAW windows, 4: provide the domain and create the SysMMU and NPU devices, 5: run s10-m7.bin on the Cortex-M7");

static unsigned int m7_ms = 2000;
module_param(m7_ms, uint, 0444);
MODULE_PARM_DESC(m7_ms, "stage 5: how long the program may run, at most 60000 ms");

/*
 * M7 clock = 666 MHz / (m7_div + 1). The bootloader leaves 3 (166 MHz). The
 * voltage is not changed, so a small value may hang the phone or compute wrong.
 */
static int m7_div = -1;
module_param(m7_div, int, 0444);
MODULE_PARM_DESC(m7_div, "stage 5: M7 clock divider 0..7, -1 (default) leaves it");

/*
 * A wrong access hangs the phone and loses the log. Announce each step and wait,
 * so that the line has left the phone (journalctl -kf over ssh) before it runs.
 */
static void npu_step(struct s10_npu_power *p, struct npu_block *b,
		     const char *what, unsigned int arg)
{
	dev_info(p->dev, "step: %s %s %#x\n", b->desc->name, what, arg);
	msleep(300);
}

static int npu_pd_smc(struct s10_npu_power *p, struct npu_block *b, bool up)
{
	struct arm_smccc_res res;

	npu_step(p, b, "secure monitor call, up =", up);
	arm_smccc_smc(SMC_CMD_PREPARE_PD_ONOFF, up ? PD_WOKEN_UP : PD_GOING_DOWN,
		      b->tzpc, RUNTIME_PM_TZPC_GROUP, 0, 0, 0, 0, &res);
	if ((int)res.a0) {
		dev_err(p->dev, "%s: secure monitor refused the %s call: %#lx\n",
			b->desc->name, up ? "power-on" : "power-off", res.a0);
		return -EACCES;
	}
	return 0;
}

static int npu_pmu_set(struct s10_npu_power *p, struct npu_block *b, bool on)
{
	u32 want = on ? PD_ON : 0;
	u32 val;
	int ret;

	npu_step(p, b, "PMU power, on =", on);
	val = readl(b->pmu) & ~PD_ON;
	writel(val | want, b->pmu);
	ret = readl_poll_timeout(b->pmu + PD_STATUS, val, (val & PD_ON) == want,
				 90, 2000);
	if (ret)
		dev_err(p->dev, "%s: power %s timed out, status %#x\n",
			b->desc->name, on ? "on" : "off", val);
	return ret;
}

/* Select the CMU_TOP clock or the oscillator for every input of the block. */
static int npu_mux_set(struct s10_npu_power *p, struct npu_block *b, bool top)
{
	int i, ret;
	u32 val;

	for (i = 0; i < ARRAY_SIZE(b->desc->mux) && b->desc->mux[i]; i++) {
		void __iomem *reg = b->cmu + b->desc->mux[i];

		npu_step(p, b, "clock mux", b->desc->mux[i]);
		val = readl(reg) & ~MUX_USER_SEL;
		writel(val | (top ? MUX_USER_SEL : 0), reg);
		ret = readl_poll_timeout(reg, val, !(val & MUX_USER_BUSY),
					 10, 10000);
		if (ret) {
			dev_err(p->dev, "%s: clock mux %#x timed out: %#x\n",
				b->desc->name, b->desc->mux[i], val);
			return ret;
		}
	}
	return 0;
}

/* Stock "clk_npu" (GATE_NPUC): request the clock unless hardware controls it. */
static void npu_npuc_request(struct npu_block *b, bool on)
{
	void __iomem *reg = b->cmu + NPU0_DMYQCH_NPUC;
	u32 val;

	if (b->desc->pmu != NPU0_CONFIGURATION)
		return;
	val = readl(reg);	/* announced by the caller */
	if (!(val & QCH_ENABLE))
		writel(on ? val | QCH_CLOCK_REQ : val & ~QCH_CLOCK_REQ, reg);
}

static void npu_block_dump(struct s10_npu_power *p, struct npu_block *b,
			   const char *when)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(b->desc->dump) && b->desc->dump[i]; i++) {
		npu_step(p, b, "read CMU", b->desc->dump[i]);
		dev_info(p->dev, "%s %s: CMU+%#06x = %#010x\n", b->desc->name,
			 when, b->desc->dump[i], readl(b->cmu + b->desc->dump[i]));
	}
}

/* Power and secure access are up: bring CMU and SYSREG to the running state. */
static int npu_cmu_start(struct s10_npu_power *p, struct npu_block *b)
{
	int i, ret;
	u32 val;

	if (!b->logged)
		npu_block_dump(p, b, "cold");

	/* Without these bits the later power-off handshake never completes. */
	npu_step(p, b, "write CONTROLLER_OPTION", CONTROLLER_OPTION);
	val = readl(b->cmu + CONTROLLER_OPTION);
	writel(val | OPTION_START, b->cmu + CONTROLLER_OPTION);

	/* Dividers before the muxes: nothing may ever see the full rate. */
	for (i = 0; i < ARRAY_SIZE(b->desc->div) && b->desc->div[i].reg; i++) {
		const struct npu_div *d = &b->desc->div[i];

		npu_step(p, b, "clock divider", d->reg);
		val = readl(b->cmu + d->reg) & ~d->mask;
		writel(val | d->val, b->cmu + d->reg);
		ret = readl_poll_timeout(b->cmu + d->reg, val, !(val & DIV_BUSY),
					 10, 10000);
		if (ret) {
			dev_err(p->dev, "%s: divider %#x timed out: %#x\n",
				b->desc->name, d->reg, val);
			return ret;
		}
	}

	ret = npu_mux_set(p, b, true);
	if (ret)
		return ret;
	npu_step(p, b, "NPUC clock request", NPU0_DMYQCH_NPUC);
	npu_npuc_request(b, true);

	npu_step(p, b, "SYSREG writes", SYSREG_MEMCLK);
	for (i = 0; i < ARRAY_SIZE(b->desc->drcg) && b->desc->drcg[i]; i++)
		writel(~0U, b->sysreg + b->desc->drcg[i]);
	val = readl(b->sysreg + SYSREG_MEMCLK);
	writel(val & ~SYSREG_MEMCLK_EN, b->sysreg + SYSREG_MEMCLK);

	if (!b->logged)
		npu_block_dump(p, b, "running");
	b->logged = true;
	return 0;
}

static int npu_block_off(struct s10_npu_power *p, struct npu_block *b)
{
	u32 val;
	int ret;

	/* Step 2 clears these while the firmware runs, stock sets them here. */
	npu_step(p, b, "power off begins", CONTROLLER_OPTION);
	val = readl(b->cmu + CONTROLLER_OPTION);
	writel(val | OPTION_HWACG, b->cmu + CONTROLLER_OPTION);

	npu_npuc_request(b, false);
	ret = npu_mux_set(p, b, false);
	if (ret)
		goto err_clk;
	ret = npu_pd_smc(p, b, false);
	if (ret)
		goto err_clk;
	ret = npu_pmu_set(p, b, false);
	if (!ret)
		return 0;

	/* Still powered: ask for power again and give the registers back. */
	if (npu_pmu_set(p, b, true) || npu_pd_smc(p, b, true))
		return ret;
err_clk:
	npu_mux_set(p, b, true);
	npu_npuc_request(b, true);
	return ret;
}

static int npu_block_on(struct s10_npu_power *p, struct npu_block *b)
{
	int ret;

	ret = npu_pmu_set(p, b, true);
	if (ret)
		goto err_pmu;
	ret = npu_pd_smc(p, b, true);
	if (ret)
		goto err_pmu;	/* registers are still secure: do not touch them */
	ret = npu_cmu_start(p, b);
	if (!ret)
		return 0;

	npu_pd_smc(p, b, false);
err_pmu:
	npu_pmu_set(p, b, false);
	return ret;
}

static int npu_pd_power_on(struct generic_pm_domain *domain)
{
	struct s10_npu_power *p = container_of(domain, struct s10_npu_power, pd);
	int ret;

	/* Prepared at probe: only the atomic half may run under the pd lock. */
	ret = clk_bulk_enable(ARRAY_SIZE(p->clks), p->clks);
	if (ret)
		return ret;
	ret = npu_block_on(p, &p->blk[0]);
	if (ret)
		goto err_clk;
	ret = npu_block_on(p, &p->blk[1]);
	if (!ret)
		return 0;

	/* If NPU0 stays on its clocks have to stay on, too. */
	if (npu_block_off(p, &p->blk[0]))
		return ret;
err_clk:
	clk_bulk_disable(ARRAY_SIZE(p->clks), p->clks);
	return ret;
}

static int npu_pd_power_off(struct generic_pm_domain *domain)
{
	struct s10_npu_power *p = container_of(domain, struct s10_npu_power, pd);
	int ret;

	ret = npu_block_off(p, &p->blk[1]);
	if (ret)
		return ret;
	ret = npu_block_off(p, &p->blk[0]);
	if (ret) {
		/* genpd now takes the domain as on: make that true again. */
		npu_block_on(p, &p->blk[1]);
		return ret;
	}
	clk_bulk_disable(ARRAY_SIZE(p->clks), p->clks);
	return 0;
}

/*
 * A block the bootloader left on is in an unknown state. Log what it set up
 * (the best reference there is), then take it down like stock does with an
 * unused domain.
 */
static int npu_take_over(struct s10_npu_power *p)
{
	int i, ret;

	npu_step(p, &p->blk[0], "enable CMU_TOP clocks", 0);
	ret = clk_bulk_enable(ARRAY_SIZE(p->clks), p->clks);
	if (ret)
		return ret;
	for (i = NPU_BLOCKS - 1; i >= 0; i--) {
		struct npu_block *b = &p->blk[i];
		u32 status;

		npu_step(p, b, "read PMU status", PD_STATUS);
		status = readl(b->pmu + PD_STATUS);
		dev_info(p->dev, "%s is %s at load\n", b->desc->name,
			 status & PD_ON ? "on" : "off");
		if (!(status & PD_ON))
			continue;
		npu_block_dump(p, b, "bootloader");
		ret = npu_block_off(p, b);
		if (ret)
			return ret;	/* still on: leave the clocks on, too */
	}
	clk_bulk_disable(ARRAY_SIZE(p->clks), p->clks);
	return 0;
}

/* Runs with the domain on and the Cortex-M7 in reset, so nothing uses the SRAM. */
static int npu_test_sram(struct s10_npu_power *p)
{
	static const u32 where[] = {
		NPU_TCU_SRAM, NPU_TCU_SRAM + NPU_TCU_SRAM_SIZE - 4,
		NPU_IDP_SRAM, NPU_IDP_SRAM + NPU_IDP_SRAM_SIZE - 4,
	};
	void __iomem *mem[ARRAY_SIZE(where)];
	int i, ret = 0;

	for (i = 0; i < ARRAY_SIZE(where); i++) {
		mem[i] = devm_ioremap(p->dev, where[i], 4);
		if (!mem[i])
			return -ENOMEM;
	}
	npu_step(p, &p->blk[0], "SRAM write and read", 0);
	/* Write first, as stock does. All before the reads, to see aliases. */
	for (i = 0; i < ARRAY_SIZE(where); i++)
		writel(0x5a10c0d0 + i, mem[i]);
	for (i = 0; i < ARRAY_SIZE(where); i++) {
		u32 val = readl(mem[i]);

		dev_info(p->dev, "SRAM %#x: %#010x\n", where[i], val);
		if (val != 0x5a10c0d0 + i)
			ret = -EIO;
		writel(0, mem[i]);
	}
	return ret;
}

/*
 * Read only, on purpose: the table in the stock source is for EVT0. On this
 * chip its first addresses are CMU_NPU1, and stock does not write it either.
 */
static int npu_test_baaw(struct s10_npu_power *p)
{
	void __iomem *baaw = devm_ioremap(p->dev, NPU_BAAW, NPU_BAAW_SIZE);
	int i;

	if (!baaw)
		return -ENOMEM;
	for (i = 0; i < NPU_BAAW_SIZE; i += 0x10)
		dev_info(p->dev, "BAAW+%#04x: start %#08x end %#08x remap %#08x (4K pages) ctrl %#010x\n",
			 i, readl(baaw + i), readl(baaw + i + 4),
			 readl(baaw + i + 8), readl(baaw + i + 12));
	return 0;
}

static void npu_update(void __iomem *reg, u32 mask, u32 val)
{
	writel((readl(reg) & ~mask) | val, reg);
}

/* Clear the SRAM, copy the program to address 0 and check that it is there. */
static int npu_load_m7(struct s10_npu_power *p, void __iomem *tcu)
{
	const struct firmware *fw;
	const u32 *word;
	int i, ret;

	ret = request_firmware_direct(&fw, M7_FIRMWARE, p->dev);
	if (ret)
		return dev_err_probe(p->dev, ret, "no %s\n", M7_FIRMWARE);
	if (fw->size < 8 || fw->size > M7_LIMIT || fw->size % 4) {
		dev_err(p->dev, "%s: bad size %zu\n", M7_FIRMWARE, fw->size);
		ret = -EINVAL;
		goto out;
	}
	npu_step(p, &p->blk[0], "clear TCU SRAM and load the program", fw->size);
	memset_io(tcu, 0, NPU_TCU_SRAM_SIZE);
	word = (const u32 *)fw->data;
	__iowrite32_copy(tcu, word, fw->size / 4);
	for (i = 0; i < fw->size / 4; i++)
		if (readl(tcu + 4 * i) != word[i]) {
			dev_err(p->dev, "SRAM does not hold the program at %#x\n", 4 * i);
			ret = -EIO;
			break;
		}
out:
	release_firmware(fw);
	return ret;
}

/* One line of the kernel log per line of program output. */
static void npu_print_m7(struct s10_npu_power *p, void __iomem *box)
{
	u32 len = min_t(u32, readl(box + M7_LEN), M7_TEXT_SIZE);
	char *text = kvzalloc(len + 1, GFP_KERNEL);
	char *next = text, *line;

	if (!text)
		return;
	memcpy_fromio(text, box + M7_TEXT, len);
	while ((line = strsep(&next, "\n")))
		if (*line || next)
			dev_info(p->dev, "m7| %s\n", line);
	kvfree(text);
}

static int npu_set_cpu_div(struct s10_npu_power *p, u32 val)
{
	void __iomem *reg = p->blk[0].cmu + NPU0_DIV_CPU;
	u32 v;

	npu_step(p, &p->blk[0], "M7 clock divider", val);
	writel((readl(reg) & ~0xf) | val, reg);
	return readl_poll_timeout(reg, v, !(v & DIV_BUSY), 10, 10000);
}

/* Both blocks are on. Runs the program on the M7, then stops the M7 again. */
static int npu_test_m7(struct s10_npu_power *p, void __iomem *cpu)
{
	void __iomem *tcu = devm_ioremap(p->dev, NPU_TCU_SRAM, NPU_TCU_SRAM_SIZE);
	void __iomem *qch0 = p->blk[0].cmu + NPU0_QCH_GATE23;
	void __iomem *qch1 = p->blk[1].cmu + NPU1_QCH_GATE23;
	void __iomem *box, *out = cpu + NPU_PMU_CPU_OUT;
	u32 old0, old1, memclk, state, olddiv, cycles;
	ktime_t start;
	s64 us;
	int i, ret;

	if (!tcu)
		return -ENOMEM;
	if (readl(cpu) & CPU_CONFIGURATION_ON) {
		dev_err(p->dev, "Cortex-M7 is already powered, leaving it alone\n");
		return -EBUSY;
	}
	box = tcu + M7_BOX;
	ret = npu_load_m7(p, tcu);
	if (ret)
		return ret;

	writel(CM7_CFG1_STOCK, p->blk[0].sysreg + SYSREG_CM7_CFG1);
	/* Stock clears it at power-on; the bootloader leaves it set. */
	npu_step(p, &p->blk[0], "clear MEMCLK bit", SYSREG_MEMCLK);
	memclk = readl(p->blk[0].sysreg + SYSREG_MEMCLK);
	writel(memclk & ~SYSREG_MEMCLK_EN, p->blk[0].sysreg + SYSREG_MEMCLK);
	for (i = 0; i < NPU_BLOCKS; i++) {
		npu_step(p, &p->blk[i], "clear HWACG", CONTROLLER_OPTION);
		npu_update(p->blk[i].cmu + CONTROLLER_OPTION, OPTION_HWACG, 0);
	}
	npu_step(p, &p->blk[0], "read QCH", NPU0_QCH_GATE23);
	old0 = readl(qch0);
	old1 = readl(qch1);

	olddiv = readl(p->blk[0].cmu + NPU0_DIV_CPU) & 0xf;
	if (m7_div >= 0 && m7_div <= 7) {
		ret = npu_set_cpu_div(p, m7_div);
		if (ret) {
			dev_err(p->dev, "M7 clock divider timed out\n");
			return ret;
		}
	}

	dev_info(p->dev, "releasing the Cortex-M7 with clock divider %u\n",
		 readl(p->blk[0].cmu + NPU0_DIV_CPU) & 0xf);
	npu_update(cpu, CPU_CONFIGURATION_ON, CPU_CONFIGURATION_ON);
	npu_update(out, CPU_OUT_RELEASE, CPU_OUT_RELEASE);
	npu_update(out, CPU_OUT_WDT, 0);
	npu_update(qch0, QCH_GATE23_MASK, QCH_GATE23_RUN);
	npu_update(qch1, QCH_GATE23_MASK, QCH_GATE23_RUN);

	start = ktime_get();
	ret = readl_poll_timeout(box + M7_STATE, state, state, 500,
				 clamp(m7_ms, 1U, 60000U) * 1000UL);
	us = ktime_us_delta(ktime_get(), start);
	dev_info(p->dev, "Cortex-M7: configuration %#x, out %#x\n",
		 readl(cpu), readl(out));

	writel(old0, qch0);
	writel(old1, qch1);
	for (i = 0; i < NPU_BLOCKS; i++)
		npu_update(p->blk[i].cmu + CONTROLLER_OPTION, OPTION_HWACG,
			   OPTION_HWACG);
	npu_update(out, CPU_OUT_RELEASE, 0);
	npu_update(cpu, CPU_CONFIGURATION_ON, 0);
	usleep_range(1000, 2000);
	writel(memclk, p->blk[0].sysreg + SYSREG_MEMCLK);
	if (m7_div >= 0 && m7_div <= 7)
		npu_set_cpu_div(p, olddiv);

	npu_print_m7(p, box);
	state = readl(box + M7_STATE);
	cycles = readl(box + M7_CYCLES);
	dev_info(p->dev, "M7 %s: CPUID %#010x, main() = %d, %u cycles in %lld us, about %lld MHz\n",
		 state == M7_DONE ? "done" : state == M7_FAULT ? "FAULT" : "TIMEOUT",
		 readl(box + M7_CPUID), (int)readl(box + M7_EXIT),
		 cycles, us, us ? cycles / us : 0);
	if (ret)
		return ret;
	return state == M7_DONE ? 0 : -EIO;
}

static int npu_run_test(struct s10_npu_power *p)
{
	void __iomem *cpu = devm_ioremap(p->dev, NPU_PMU_CPU, 0x100);
	int cycle, off, ret = 0;

	if (!cpu)
		return -ENOMEM;
	for (cycle = 1; cycle <= 2 && !ret; cycle++) {
		ret = npu_pd_power_on(&p->pd);
		if (ret)
			break;
		if (cycle == 1)
			dev_info(p->dev, "Cortex-M7: configuration %#x, out %#x\n",
				 readl(cpu), readl(cpu + NPU_PMU_CPU_OUT));
		if (stage == STAGE_BAAW && cycle == 1)
			ret = npu_test_baaw(p);
		off = npu_pd_power_off(&p->pd);
		if (!ret)
			ret = off;
	}
	if (ret)
		dev_err(p->dev, "stage %d FAILED: %d\n", stage, ret);
	else
		dev_info(p->dev, "stage %d passed\n", stage);
	return ret ? ret : -ENODEV;	/* never stay bound after a test */
}

/*
 * Stages 2 and 5: the bootloader leaves both blocks on, so use them as they are.
 * No PMU, SMC or clock mux access: NPU0 refused to power off (seen on the phone),
 * and undoing that hung it. Only the CMU_TOP clocks are held on meanwhile.
 */
static int npu_run_as_booted(struct s10_npu_power *p)
{
	void __iomem *cpu = devm_ioremap(p->dev, NPU_PMU_CPU, 0x100);
	int i, ret;

	if (!cpu)
		return -ENOMEM;
	for (i = 0; i < NPU_BLOCKS; i++) {
		npu_step(p, &p->blk[i], "read PMU status", PD_STATUS);
		if (!(readl(p->blk[i].pmu + PD_STATUS) & PD_ON)) {
			dev_err(p->dev, "%s is off, not touching it\n",
				p->blk[i].desc->name);
			return -ENXIO;
		}
	}
	npu_step(p, &p->blk[0], "enable CMU_TOP clocks", 0);
	ret = clk_bulk_enable(ARRAY_SIZE(p->clks), p->clks);
	if (ret)
		return ret;
	npu_step(p, &p->blk[0], "read SYSREG", SYSREG_MEMCLK);
	dev_info(p->dev, "SYSREG MEMCLK %#x, M7 configuration %#x, out %#x\n",
		 readl(p->blk[0].sysreg + SYSREG_MEMCLK), readl(cpu),
		 readl(cpu + NPU_PMU_CPU_OUT));
	ret = stage == STAGE_SRAM ? npu_test_sram(p) : npu_test_m7(p, cpu);
	clk_bulk_disable(ARRAY_SIZE(p->clks), p->clks);

	if (ret)
		dev_err(p->dev, "stage %d FAILED: %d\n", stage, ret);
	else
		dev_info(p->dev, "stage %d passed\n", stage);
	return ret ? ret : -ENODEV;
}

static int s10_npu_power_probe(struct platform_device *pdev)
{
	static const char * const clk_names[] = { "npu0_bus", "npu0_cpu", "npu1_bus" };
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct s10_npu_power *p;
	struct resource *res;
	void __iomem *pmu;
	int i, ret;

	if (!of_machine_is_compatible("samsung,beyond1lte"))
		return -ENODEV;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;

	/* Mapping is not an access. The PMU window belongs to a syscon too. */
	res = platform_get_resource(pdev, IORESOURCE_MEM, 2 * NPU_BLOCKS);
	if (!res)
		return -EINVAL;
	pmu = devm_ioremap(dev, res->start, resource_size(res));
	if (!pmu)
		return -ENOMEM;

	for (i = 0; i < NPU_BLOCKS; i++) {
		struct npu_block *b = &p->blk[i];

		b->desc = &npu_descs[i];
		b->pmu = pmu + b->desc->pmu;
		b->cmu = devm_platform_ioremap_resource(pdev, 2 * i);
		if (IS_ERR(b->cmu))
			return PTR_ERR(b->cmu);
		b->sysreg = devm_platform_ioremap_resource(pdev, 2 * i + 1);
		if (IS_ERR(b->sysreg))
			return PTR_ERR(b->sysreg);
		ret = of_property_read_u32_index(np, "samsung,tzpc-addr", i, &b->tzpc);
		if (ret)
			return dev_err_probe(dev, ret, "samsung,tzpc-addr missing\n");
	}

	for (i = 0; i < ARRAY_SIZE(p->clks); i++) {
		p->clks[i].id = clk_names[i];
		p->clks[i].clk = devm_clk_get_prepared(dev, clk_names[i]);
		if (IS_ERR(p->clks[i].clk))
			return dev_err_probe(dev, PTR_ERR(p->clks[i].clk),
					     "no clock %s\n", clk_names[i]);
		dev_info(dev, "%s: %lu Hz from CMU_TOP\n", clk_names[i],
			 clk_get_rate(p->clks[i].clk));
	}

	if (stage == STAGE_SRAM || stage == STAGE_M7)
		return npu_run_as_booted(p);

	ret = npu_take_over(p);
	if (ret)
		return ret;

	if (stage != STAGE_POPULATE)
		return npu_run_test(p);

	p->pd.name = "NPU-S10";
	p->pd.power_on = npu_pd_power_on;
	p->pd.power_off = npu_pd_power_off;
	ret = pm_genpd_init(&p->pd, NULL, true);
	if (ret)
		return ret;
	ret = of_genpd_add_provider_simple(np, &p->pd);
	if (ret)
		goto err_pd;
	ret = of_platform_populate(np, NULL, NULL, dev);
	if (ret)
		goto err_provider;
	return 0;

err_provider:
	of_genpd_del_provider(np);
err_pd:
	pm_genpd_remove(&p->pd);
	return ret;
}

/* No MODULE_DEVICE_TABLE: this must never be loaded automatically. */
static const struct of_device_id s10_npu_power_match[] = {
	{ .compatible = "s10,exynos9820-npu-subsystem" },
	{ }
};

static struct platform_driver s10_npu_power_driver = {
	.probe = s10_npu_power_probe,
	.driver = {
		.name = "s10-npu-power",
		.of_match_table = s10_npu_power_match,
		.suppress_bind_attrs = true,
	},
};

static int __init s10_npu_power_init(void)
{
	int ret;

	if (stage <= STAGE_NONE || stage > STAGE_M7) {
		pr_info("s10-npu-power: nothing done, choose a stage (1-5)\n");
		return -EINVAL;
	}
	ret = platform_driver_register(&s10_npu_power_driver);

	/* The SysMMU driver cannot unbind, so its power domain has to stay. */
	if (!ret && stage == STAGE_POPULATE)
		__module_get(THIS_MODULE);
	return ret;
}
module_init(s10_npu_power_init);

static void __exit s10_npu_power_exit(void)
{
	platform_driver_unregister(&s10_npu_power_driver);
}
module_exit(s10_npu_power_exit);

MODULE_DESCRIPTION("Exynos 9820 NPU power, clock and bus glue for the Galaxy S10");
MODULE_LICENSE("GPL");
