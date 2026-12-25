// SPDX-License-Identifier: GPL-2.0-only
/*
 * Power, clock and bus glue for the Exynos 9820 MFC (video codec) on the
 * Galaxy S10, for a kernel that has no CMU_MFC clock block and whose power
 * domain driver does not do the secure monitor (TZPC) call.
 *
 * One device tree node ("s10,exynos9820-mfc-subsystem") describes the power
 * domain, CMU_MFC and SYSREG_MFC. The two SysMMUs and the codec are its child
 * nodes. Nothing is touched and no child device exists until this module is
 * loaded, so a boot with the node present but without the module does nothing.
 *
 * Register sequence from linux-samsung-s10-exynos9820 (clk-exynos9820.c,
 * clk-exynos-arm64.c, exynos-pm-domains.c); the /4 value of DIV_BUSP and the
 * need to set CONTROLLER_OPTION before a power-off from linux-beyond0lte.
 *
 * Off -> on: parent clock, PMU, SMC, then CMU, then SYSREG.
 * An access to 0x188xxxxx outside that window resets the phone.
 */
#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>

/* PMU */
#define PD_CONFIGURATION	0x0
#define PD_STATUS		0x4
#define PD_ON			BIT(0)

/* Secure monitor: save/restore the TrustZone protection of a power domain */
#define SMC_CMD_PREPARE_PD_ONOFF	0x82000410
#define PD_GOING_DOWN			0
#define PD_WOKEN_UP			1
#define RUNTIME_PM_TZPC_GROUP		2

/* CMU_MFC, only offsets that the stock clock tables define */
#define MUX_MFC_USER		0x0100
#define MUX_WFD_USER		0x0120
#define MUX_USER_SEL		BIT(4)
#define MUX_USER_BUSY		BIT(7)
#define CONTROLLER_OPTION	0x0800
#define OPTION_AUTO_GATING	(BIT(31) | BIT(30) | BIT(29) | BIT(28) | BIT(24))
#define DIV_BUSP		0x1804
#define DIV_BUSP_BY_4		3
#define DIV_BUSY		BIT(16)
#define QCH_MFC			0x3030

/* SYSREG_MFC */
#define SYSREG_DRCG_EN		0x104
#define SYSREG_MEMCLK		0x108
#define SYSREG_MEMCLK_EN	BIT(0)

struct s10_mfc_power {
	struct device *dev;
	void __iomem *pmu;
	void __iomem *cmu;
	void __iomem *sysreg;
	struct clk *clk;
	u32 tzpc;
	bool logged;
	struct generic_pm_domain pd;
};

static bool keep_on;
module_param(keep_on, bool, 0644);
MODULE_PARM_DESC(keep_on, "refuse to power the codec down again (diagnosis)");

static bool populate = true;
module_param(populate, bool, 0444);
MODULE_PARM_DESC(populate, "create the SysMMU and codec devices (0: one power cycle only)");

static int mfc_pd_smc(struct s10_mfc_power *p, bool up)
{
	struct arm_smccc_res res;

	arm_smccc_smc(SMC_CMD_PREPARE_PD_ONOFF, up ? PD_WOKEN_UP : PD_GOING_DOWN,
		      p->tzpc, RUNTIME_PM_TZPC_GROUP, 0, 0, 0, 0, &res);
	if (res.a0) {
		dev_err(p->dev, "secure monitor refused the %s call: %#lx\n",
			up ? "power-on" : "power-off", res.a0);
		return -EACCES;
	}
	return 0;
}

static int mfc_pmu_set(struct s10_mfc_power *p, bool on)
{
	u32 want = on ? PD_ON : 0;
	u32 val;
	int ret;

	writel_relaxed(want, p->pmu + PD_CONFIGURATION);
	ret = readl_relaxed_poll_timeout(p->pmu + PD_STATUS, val,
					 (val & PD_ON) == want, 90, 2000);
	if (ret)
		dev_err(p->dev, "power %s timed out, status %#x\n",
			on ? "on" : "off", val);
	return ret;
}

static int mfc_mux_set(struct s10_mfc_power *p, bool bus)
{
	u32 val;
	int ret;

	val = readl(p->cmu + MUX_MFC_USER) & ~MUX_USER_SEL;
	writel(val | (bus ? MUX_USER_SEL : 0), p->cmu + MUX_MFC_USER);
	ret = readl_poll_timeout(p->cmu + MUX_MFC_USER, val,
				 !(val & MUX_USER_BUSY), 10, 10000);
	if (ret)
		dev_err(p->dev, "clock mux timed out: %#x\n", val);
	return ret;
}

/* Power and secure access are up: bring CMU_MFC to its running state. */
static int mfc_cmu_start(struct s10_mfc_power *p)
{
	u32 val;
	int ret;

	if (!p->logged)
		dev_info(p->dev, "cold CMU: mfc mux %#x, wfd mux %#x, option %#x, busp div %#x, qch %#x\n",
			 readl(p->cmu + MUX_MFC_USER),
			 readl(p->cmu + MUX_WFD_USER),
			 readl(p->cmu + CONTROLLER_OPTION),
			 readl(p->cmu + DIV_BUSP), readl(p->cmu + QCH_MFC));

	/* Without these bits the later power-off handshake never completes. */
	writel(OPTION_AUTO_GATING, p->cmu + CONTROLLER_OPTION);

	/* Divider before the mux: the APB clock must never see the full rate. */
	writel(DIV_BUSP_BY_4, p->cmu + DIV_BUSP);
	ret = readl_poll_timeout(p->cmu + DIV_BUSP, val, !(val & DIV_BUSY),
				 10, 10000);
	if (ret) {
		dev_err(p->dev, "clock divider timed out: %#x\n", val);
		return ret;
	}

	ret = mfc_mux_set(p, true);
	if (ret)
		return ret;

	writel(~0U, p->sysreg + SYSREG_DRCG_EN);
	val = readl(p->sysreg + SYSREG_MEMCLK);
	writel(val & ~SYSREG_MEMCLK_EN, p->sysreg + SYSREG_MEMCLK);

	if (!p->logged) {
		dev_info(p->dev, "running: mfc mux %#x, option %#x, busp div %#x, parent %lu Hz\n",
			 readl(p->cmu + MUX_MFC_USER),
			 readl(p->cmu + CONTROLLER_OPTION),
			 readl(p->cmu + DIV_BUSP), clk_get_rate(p->clk));
		p->logged = true;
	}
	return 0;
}

static int mfc_pd_power_on(struct generic_pm_domain *domain)
{
	struct s10_mfc_power *p = container_of(domain, struct s10_mfc_power, pd);
	int ret;

	/* Prepared at probe: only the atomic half may run under the pd lock. */
	ret = clk_enable(p->clk);
	if (ret)
		return ret;

	ret = mfc_pmu_set(p, true);
	if (ret)
		goto err_pmu;

	ret = mfc_pd_smc(p, true);
	if (ret)
		goto err_pmu;	/* registers are still secure: do not touch them */

	ret = mfc_cmu_start(p);
	if (ret)
		goto err_smc;

	return 0;

err_smc:
	mfc_pd_smc(p, false);
err_pmu:
	mfc_pmu_set(p, false);
	clk_disable(p->clk);
	return ret;
}

static int mfc_pd_power_off(struct generic_pm_domain *domain)
{
	struct s10_mfc_power *p = container_of(domain, struct s10_mfc_power, pd);
	int ret;

	if (keep_on)
		return -EBUSY;

	/* The domain goes down on the oscillator, as the stock kernel does it. */
	ret = mfc_mux_set(p, false);
	if (ret)
		goto err_mux;

	ret = mfc_pd_smc(p, false);
	if (ret)
		goto err_mux;

	ret = mfc_pmu_set(p, false);
	if (ret)
		goto err_pmu;

	clk_disable(p->clk);
	return 0;

err_pmu:
	/* Still powered: ask for power again and give the registers back. */
	if (mfc_pmu_set(p, true) || mfc_pd_smc(p, true))
		return ret;
err_mux:
	mfc_mux_set(p, true);
	return ret;
}

static int s10_mfc_power_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct s10_mfc_power *p;
	u32 status;
	int ret;

	if (!of_machine_is_compatible("samsung,beyond1lte"))
		return -ENODEV;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;

	ret = of_property_read_u32(np, "samsung,tzpc-addr", &p->tzpc);
	if (ret)
		return dev_err_probe(dev, ret, "samsung,tzpc-addr missing\n");

	/* Mapping is not an access. The PMU window belongs to a syscon too. */
	p->pmu = devm_of_iomap(dev, np, 0, NULL);
	if (IS_ERR(p->pmu)) {
		struct resource res;

		ret = of_address_to_resource(np, 0, &res);
		if (ret)
			return ret;
		p->pmu = devm_ioremap(dev, res.start, resource_size(&res));
		if (!p->pmu)
			return -ENOMEM;
	}
	p->cmu = devm_platform_ioremap_resource(pdev, 1);
	if (IS_ERR(p->cmu))
		return PTR_ERR(p->cmu);
	p->sysreg = devm_platform_ioremap_resource(pdev, 2);
	if (IS_ERR(p->sysreg))
		return PTR_ERR(p->sysreg);

	p->clk = devm_clk_get_prepared(dev, "mfc");
	if (IS_ERR(p->clk))
		return dev_err_probe(dev, PTR_ERR(p->clk), "no parent clock\n");

	status = readl_relaxed(p->pmu + PD_STATUS);
	dev_info(dev, "domain is %s at load, parent clock %lu Hz\n",
		 status & PD_ON ? "on" : "off", clk_get_rate(p->clk));
	if (status & PD_ON) {
		/*
		 * Left on by the bootloader in an unknown state. Take it over
		 * the way the stock kernel does when it finds it unused.
		 */
		ret = clk_enable(p->clk);
		if (ret)
			return ret;
		ret = mfc_pd_smc(p, false);
		if (!ret)
			ret = mfc_pmu_set(p, false);
		clk_disable(p->clk);
		if (ret)
			return ret;
	}

	p->pd.name = "MFC-S10";
	p->pd.power_on = mfc_pd_power_on;
	p->pd.power_off = mfc_pd_power_off;

	if (!populate) {
		/* First contact without IOMMU or codec: two full cycles. */
		int i;

		for (i = 1; i <= 2; i++) {
			ret = mfc_pd_power_on(&p->pd);
			if (!ret)
				ret = mfc_pd_power_off(&p->pd);
			if (ret)
				break;
		}
		if (ret)
			dev_err(dev, "power cycle %d failed: %d\n", i, ret);
		else
			dev_info(dev, "power cycle test passed (2 of 2)\n");
		return ret ? ret : -ENODEV;
	}

	ret = pm_genpd_init(&p->pd, NULL, true);
	if (ret)
		return ret;
	ret = of_genpd_add_provider_simple(np, &p->pd);
	if (ret)
		goto err_pd;

	ret = of_platform_populate(np, NULL, NULL, dev);
	if (ret)
		goto err_provider;

	platform_set_drvdata(pdev, p);
	return 0;

err_provider:
	of_genpd_del_provider(np);
err_pd:
	pm_genpd_remove(&p->pd);
	return ret;
}

static const struct of_device_id s10_mfc_power_match[] = {
	{ .compatible = "s10,exynos9820-mfc-subsystem" },
	{ }
};
MODULE_DEVICE_TABLE(of, s10_mfc_power_match);

static struct platform_driver s10_mfc_power_driver = {
	.probe = s10_mfc_power_probe,
	.driver = {
		.name = "s10-mfc-power",
		.of_match_table = s10_mfc_power_match,
		.suppress_bind_attrs = true,
	},
};

static int __init s10_mfc_power_init(void)
{
	int ret = platform_driver_register(&s10_mfc_power_driver);

	/*
	 * With devices populated the module has to stay: the SysMMU driver
	 * cannot unbind. The power cycle test leaves nothing behind.
	 */
	if (!ret && populate)
		__module_get(THIS_MODULE);
	return ret;
}
module_init(s10_mfc_power_init);

static void __exit s10_mfc_power_exit(void)
{
	platform_driver_unregister(&s10_mfc_power_driver);
}
module_exit(s10_mfc_power_exit);

MODULE_DESCRIPTION("Exynos 9820 MFC power, clock and bus glue for the Galaxy S10");
MODULE_LICENSE("GPL");
