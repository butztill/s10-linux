// SPDX-License-Identifier: GPL-2.0
/*
 * TEST SuperSpeed PHY for the Galaxy S10 (Exynos 9820). The high-speed PHY
 * stays with phy-exynos5-usbdrd; this only drives the USB/DP combo PHY,
 * using Samsung's register code.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/phy/phy.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/soc/samsung/exynos-pmu.h>
#include <linux/usb/typec_mux.h>
#include <linux/workqueue.h>

#include "phy-samsung-usb-cal.h"
#include "phy-exynos-usbdp-gen2.h"

void phy_exynos_usb_v3p1_g2_pma_ready(struct exynos_usbphy_info *info);
void phy_exynos_usb_v3p1_g2_pma_sw_rst_release(struct exynos_usbphy_info *info);
void phy_exynos_usb_v3p1_g2_link_pclk_sel(struct exynos_usbphy_info *info);
void phy_exynos_usb_v3p1_pipe_ovrd(struct exynos_usbphy_info *info);
void s10_usb_link_pclk_utmi(struct exynos_usbphy_info *info);

/*
 * All parameters can be written at run time and take effect at the next PHY
 * start (role change to host, plug turned, or a write to "restart").
 *
 * lane: 0 from the CC orientation, 1 from the PHY_CON pin gpg0-4 as Samsung
 * and the linux-beyond0lte tree do, 2 always lanes 0/1, 3 always lanes 2/3
 */
static int lane;
module_param(lane, int, 0644);

/*
 * Bring the PHY up again each time dwc3 enters host mode, after the xHCI is
 * registered. The older modules started it once, before the gadget ran.
 */
static bool modeinit = true;
module_param(modeinit, bool, 0644);

/*
 * Keep the SuperSpeed PHY off unless the controller is a host. With it on in
 * device mode the phone trains a link with the upstream port of a dock's hub,
 * after which the hub shows no USB 3 partner until the dock loses power.
 */
static bool hostonly = true;
module_param(hostonly, bool, 0644);

/* milliseconds of link state changes to record after each start in host mode */
static int trace_ms = 4000;
module_param(trace_ms, int, 0644);

/* apply Samsung's S10 board tuning; read at each PHY start */
static bool tune = true;
module_param(tune, bool, 0644);

/*
 * DWC3 link settings: 0 none (bits already set stay set), 1 those of the
 * linux-beyond0lte tree, 2 also Samsung's LLUCTL and LSKIPFREQ extras
 */
static int linkfix = 1;
module_param(linkfix, int, 0644);

/* DWC3 registers, vendor drivers/usb/dwc3/core.h */
#define XHCI_BASE		0x10c00000
#define XHCI_SIZE		0x8000
#define DWC3_BASE		0x10c0c100
#define DWC3_SIZE		0x1000
#define DWC3_REG(x)		((x) - 0xc100)
#define GCTL			DWC3_REG(0xc110)
#define GCTL_CORESOFTRESET	BIT(11)
#define GCTL_PRTCAP(x)		(((x) >> 12) & 3)
#define GCTL_PRTCAP_HOST	1
#define GSNPSID			DWC3_REG(0xc120)
#define VER_NUMBER		DWC3_REG(0xc1a0)
#define GUSB3PIPECTL		DWC3_REG(0xc2c0)
#define PIPECTL_DISRXDETINP3	BIT(28)
#define PIPECTL_UX_EXIT_PX	BIT(27)
#define PIPECTL_U1U2_EXITFAIL	BIT(25)
#define PIPECTL_ELASTIC_BUF	BIT(0)
#define LSKIPFREQ		DWC3_REG(0xd020)
#define LLUCTL			DWC3_REG(0xd024)
#define LLUCTL_FORCE_GEN1	BIT(10)

#define USBCON_LINKCTRL		0x04
#define USBCON_LINKPORT		0x08
#define USBCON_LTSTATE_HIS	0x14
#define USBCON_CLKRST		0x20
#define USBCON_COMBO_PMA_CTRL	0x48

/* xHCI PORTSC: bits that may be written back unchanged, and warm reset */
#define PORTSC_KEEP		(BIT(9) | GENMASK(15, 14) | GENMASK(27, 25))
#define PORTSC_WPR		BIT(31)

/* the first four are needed for register access, the rest only by the PHY */
static const char * const s10_clk_names[] = {
	"phy", "ref", "bus_early", "link_ref",
	"scl_pclk", "pcs_pclk", "pma_ref",
};
#define NR_CLKS			ARRAY_SIZE(s10_clk_names)
#define NR_CLKS_NEEDED		4
#define NR_TRACE		48

/* exynos9820-beyond1lte_eur_open_*.dts ss_tune, host column; same in all revs */
static struct exynos_usb_tune_param s10_host_tune[] = {
	{ "ssrx_sqhs_th", 0x4 },
	{ "ssrx_lfps_th", 0x2 },
	{ "ssrx_mf_eq_en", 0x1 },
	{ "ssrx_mf_eq_ctrl_ss", 0x6 },
	{ "ssrx_hf_eq_ctrl_ss", 0xe },
	{ "ssrx_mf_eq_ctrl_ssp", 0x6 },
	{ "ssrx_hf_eq_ctrl_ssp", 0xe },
	{ "ssrx_dfe1_tap_ctrl", 0x2 },
	{ "ssrx_dfe2_tap_ctrl", 0x0 },
	{ "ssrx_dfe3_tap_ctrl", 0x0 },
	{ "ssrx_dfe4_tap_ctrl", 0x0 },
	{ "ssrx_dfe5_tap_ctrl", 0x0 },
	{ "ssrx_term_cal", 0xb },
	{ "sstx_amp", 0xb },
	{ "sstx_deemp", 0x5 },
	{ "sstx_pre_shoot", 0x3 },
	{ "sstx_idrv_up", 0x7 },
	{ "sstx_idrv_dn", 0x0 },
	{ "sstx_up_term", 0x3 },
	{ "sstx_dn_term", 0x3 },
	{ "", EXYNOS_USB_TUNE_LAST },
};

#define PMU_USBDP_CONTROL	0x704
#define PMU_PHY_ENABLE		BIT(0)

struct s10_usbdp {
	struct device *dev;
	struct mutex lock;
	struct regmap *pmu;
	void __iomem *dwc3;
	void __iomem *xhci;
	struct clk_bulk_data clks[NR_CLKS];
	struct gpio_desc *port_gpio;
	struct exynos_usbphy_info link;	/* DWC3 link controller */
	struct exynos_usbphy_info combo;	/* PMA and PCS */
	struct typec_switch_dev *sw;
	enum typec_orientation orientation;
	bool active;	/* phy_init() done, clocks on */
	bool running;	/* PLL locked */
	bool host;
	struct delayed_work trace;
	struct { u32 us, lt, sc; } log[NR_TRACE];
};

/* Clocks on. The xHCI registers are only read in host mode and out of reset. */
static bool s10_host_ready(struct s10_usbdp *s)
{
	u32 gctl = readl(s->dwc3 + GCTL);

	return READ_ONCE(s->host) && !(gctl & GCTL_CORESOFTRESET) &&
	       GCTL_PRTCAP(gctl) == GCTL_PRTCAP_HOST;
}

/* PORTSC of the first USB 3 root port, found through the protocol capability */
static void __iomem *s10_ss_portsc(struct s10_usbdp *s)
{
	u32 off = (readl(s->xhci + 0x10) >> 16) << 2, v;
	int i;

	for (i = 0; i < 16 && off && off < XHCI_SIZE - 16; i++) {
		v = readl(s->xhci + off);
		if ((v & 0xff) == 2 && (v >> 24) == 3) {
			u32 port = readl(s->xhci + off + 8) & 0xff;
			u32 reg = (readl(s->xhci) & 0xff) + 0x400 + (port - 1) * 16;

			return port && reg < XHCI_SIZE ? s->xhci + reg : NULL;
		}
		if (!((v >> 8) & 0xff))
			break;
		off += ((v >> 8) & 0xff) << 2;
	}
	return NULL;
}

static u32 s10_read_portsc(struct s10_usbdp *s)
{
	void __iomem *sc = s10_host_ready(s) ? s10_ss_portsc(s) : NULL;

	return sc ? readl(sc) : 0;
}

static int s10_port_pin(struct s10_usbdp *s)
{
	return s->port_gpio ? gpiod_get_value_cansleep(s->port_gpio) : -1;
}

/* Lock held, clocks on. */
static int s10_usbdp_print(struct s10_usbdp *s, char *buf, size_t len)
{
	return scnprintf(buf, len,
		"portsc %08x pls %u ltstate %08x | linkctrl %08x linkport %08x clkrst %08x pmactrl %08x | gctl %08x pipectl %08x lskip %08x lluctl %08x | host %d running %d lanes %d cc %d pin %d",
		s10_read_portsc(s), (s10_read_portsc(s) >> 5) & 0xf,
		readl(s->link.regs_base + USBCON_LTSTATE_HIS),
		readl(s->link.regs_base + USBCON_LINKCTRL),
		readl(s->link.regs_base + USBCON_LINKPORT),
		readl(s->link.regs_base + USBCON_CLKRST),
		readl(s->link.regs_base + USBCON_COMBO_PMA_CTRL),
		readl(s->dwc3 + GCTL), readl(s->dwc3 + GUSB3PIPECTL),
		readl(s->dwc3 + LSKIPFREQ), readl(s->dwc3 + LLUCTL),
		s->host, s->running, s->combo.used_phy_port, s->orientation,
		s10_port_pin(s));
}

static void s10_usbdp_show(struct s10_usbdp *s, const char *when)
{
	char buf[384];

	s10_usbdp_print(s, buf, sizeof(buf));
	dev_info(s->dev, "%s: %s\n", when, buf);
}

/*
 * Record every change of the link state for trace_ms, then print it. Runs
 * without the lock; phy_exit() stops it before the clocks go off.
 */
static void s10_usbdp_trace(struct work_struct *work)
{
	struct s10_usbdp *s = container_of(to_delayed_work(work),
					   struct s10_usbdp, trace);
	ktime_t t0 = ktime_get();
	int n = 0, i, total = 0;
	u32 lt, sc;
	s64 us;

	do {
		if (!READ_ONCE(s->active))
			break;
		lt = readl(s->link.regs_base + USBCON_LTSTATE_HIS);
		sc = s10_read_portsc(s);
		us = ktime_us_delta(ktime_get(), t0);
		if (!total || lt != s->log[n - 1].lt || sc != s->log[n - 1].sc) {
			/* keep the first ones and always the latest */
			if (n < NR_TRACE)
				n++;
			s->log[n - 1].us = us;
			s->log[n - 1].lt = lt;
			s->log[n - 1].sc = sc;
			total++;
		}
		usleep_range(100, 200);
	} while (us < (s64)clamp(trace_ms, 0, 20000) * 1000);

	dev_info(s->dev, "link trace: %d changes\n", total);
	for (i = 0; i < n; i++)
		dev_info(s->dev, "  %7u us ltstate %08x portsc %08x pls %u%s\n",
			 s->log[i].us, s->log[i].lt, s->log[i].sc,
			 (s->log[i].sc >> 5) & 0xf,
			 i == NR_TRACE - 1 && total > NR_TRACE ? " (last)" : "");
}

/* Lock held. What Samsung's dwc3_core_config() does for DWC_usb31 on the S10. */
static void s10_usbdp_linkfix(struct s10_usbdp *s)
{
	u32 reg;

	if (!linkfix || (readl(s->dwc3 + GSNPSID) >> 16) != 0x3331)
		return;

	reg = readl(s->dwc3 + GUSB3PIPECTL);
	reg |= PIPECTL_DISRXDETINP3 | PIPECTL_UX_EXIT_PX |
	       PIPECTL_U1U2_EXITFAIL | PIPECTL_ELASTIC_BUF;
	writel(reg, s->dwc3 + GUSB3PIPECTL);

	reg = readl(s->dwc3 + LLUCTL);
	reg |= LLUCTL_FORCE_GEN1;
	if (linkfix > 1)
		reg |= (0xb << 16) | BIT(15);
	writel(reg, s->dwc3 + LLUCTL);
	if (linkfix < 2)
		return;

	reg = readl(s->dwc3 + LSKIPFREQ);
	reg |= (0x9 << 20) | (0x5 << 24) | BIT(27);
	writel(reg, s->dwc3 + LSKIPFREQ);
}

/* Link clock from UTMI, PIPE signals forced, PMA in low power. */
static void s10_usbdp_park(struct s10_usbdp *s)
{
	s10_usb_link_pclk_utmi(&s->link);
	phy_exynos_usb_v3p1_pipe_ovrd(&s->link);
	s->running = false;
}

/* Lock held, clocks on. Parked and without power, as if there were no USB 3. */
static void s10_usbdp_off(struct s10_usbdp *s, const char *why)
{
	s10_usbdp_park(s);
	regmap_update_bits(s->pmu, PMU_USBDP_CONTROL, PMU_PHY_ENABLE, 0);
	s10_usbdp_show(s, why);
}

static int s10_usbdp_port(struct s10_usbdp *s)
{
	int pin;

	switch (lane) {
	case 1:
		pin = s10_port_pin(s);
		if (pin >= 0)
			return !!pin;
		break;
	case 2:
		return 0;
	case 3:
		return 1;
	}
	return s->orientation == TYPEC_ORIENTATION_REVERSE;
}

/*
 * Lock held, clocks on. A failed lock leaves the link on USB 2 rather than
 * failing. The linux-beyond0lte tree needs a second try at times.
 */
static void s10_usbdp_start(struct s10_usbdp *s, const char *why)
{
	int i, try, cdr, ret = -1;

	regmap_update_bits(s->pmu, PMU_USBDP_CONTROL, PMU_PHY_ENABLE,
			   PMU_PHY_ENABLE);

	s->combo.used_phy_port = s10_usbdp_port(s);
	s->combo.tune_param = tune ? s10_host_tune : NULL;

	/* before the link can train */
	s10_usbdp_linkfix(s);

	for (try = 1; try <= 2 && ret; try++) {
		s10_usbdp_park(s);
		phy_exynos_usb_v3p1_g2_pma_ready(&s->link);
		phy_exynos_usbdp_g2_enable(&s->combo);
		phy_exynos_usb_v3p1_g2_pma_sw_rst_release(&s->link);
		for (i = 0; i < 100 && ret; i++)
			ret = phy_exynos_usbdp_g2_check_pll_lock(&s->combo);
	}
	if (ret) {
		s10_usbdp_park(s);
		dev_warn(s->dev, "%s: PLL did not lock, staying on USB 2\n", why);
		return;
	}

	phy_exynos_usbdp_g2_run_lane(&s->combo);
	cdr = phy_exynos_usbdp_g2_rx_cdr_pll_lock(&s->combo);
	phy_exynos_usb_v3p1_g2_link_pclk_sel(&s->link);
	/* Samsung tunes a second time once the PHY runs */
	phy_exynos_g2_usbdp_tune(&s->combo);
	s->running = true;
	dev_info(s->dev, "%s: PHY up, try %d, cdr %d, lanes %s (lane=%d cc %d pin %d), tune %d linkfix %d\n",
		 why, try - 1, cdr, s->combo.used_phy_port ? "2/3" : "0/1",
		 lane, s->orientation, s10_port_pin(s), tune, linkfix);
	s10_usbdp_show(s, why);
	if (s->host && trace_ms > 0)
		schedule_delayed_work(&s->trace, 0);
}

static int s10_usbdp_init(struct phy *phy)
{
	struct s10_usbdp *s = phy_get_drvdata(phy);
	int ret;

	mutex_lock(&s->lock);
	ret = clk_bulk_prepare_enable(NR_CLKS, s->clks);
	if (!ret) {
		dev_info(s->dev, "pma_ref %lu Hz\n",
			 clk_get_rate(s->clks[NR_CLKS - 1].clk));
		if (hostonly)
			s10_usbdp_off(s, "init, off");
		else
			s10_usbdp_start(s, "init");
		s->active = true;
	}
	mutex_unlock(&s->lock);
	return ret;
}

static int s10_usbdp_exit(struct phy *phy)
{
	struct s10_usbdp *s = phy_get_drvdata(phy);

	mutex_lock(&s->lock);
	WRITE_ONCE(s->active, false);
	mutex_unlock(&s->lock);
	cancel_delayed_work_sync(&s->trace);

	mutex_lock(&s->lock);
	s10_usbdp_park(s);
	regmap_update_bits(s->pmu, PMU_USBDP_CONTROL, PMU_PHY_ENABLE, 0);
	clk_bulk_disable_unprepare(NR_CLKS, s->clks);
	s->host = false;
	mutex_unlock(&s->lock);
	return 0;
}

/*
 * dwc3 calls this last in a role switch: after its core soft reset, and for
 * host mode after the xHCI is registered. usb_add_hcd() calls it earlier with
 * PHY_MODE_USB_HOST_SS, which is left alone.
 */
static int s10_usbdp_set_mode(struct phy *phy, enum phy_mode mode, int submode)
{
	struct s10_usbdp *s = phy_get_drvdata(phy);

	if (mode != PHY_MODE_USB_HOST && mode != PHY_MODE_USB_DEVICE)
		return 0;

	mutex_lock(&s->lock);
	if (s->active && hostonly && mode == PHY_MODE_USB_DEVICE) {
		/* before dwc3_gadget_init(), so the gadget never sees USB 3 */
		s->host = false;
		s10_usbdp_off(s, "device, off");
	} else if (s->active && s->host != (mode == PHY_MODE_USB_HOST)) {
		s->host = mode == PHY_MODE_USB_HOST;
		if (!s->host) {
			s10_usbdp_linkfix(s);
		} else {
			s10_usbdp_show(s, "host, before");
			if (modeinit || !s->running) {
				s10_usbdp_start(s, "host");
			} else {
				s10_usbdp_linkfix(s);
				if (trace_ms > 0)
					schedule_delayed_work(&s->trace, 0);
			}
		}
	}
	mutex_unlock(&s->lock);
	return 0;
}

static const struct phy_ops s10_usbdp_ops = {
	.set_mode = s10_usbdp_set_mode,
	.init	= s10_usbdp_init,
	.exit	= s10_usbdp_exit,
	.owner	= THIS_MODULE,
};

static int s10_usbdp_orientation(struct typec_switch_dev *sw,
				 enum typec_orientation orientation)
{
	struct s10_usbdp *s = typec_switch_get_drvdata(sw);

	if (orientation == TYPEC_ORIENTATION_NONE)
		return 0;

	mutex_lock(&s->lock);
	s->orientation = orientation;
	if (s->active && (s->host || !hostonly) && (!s->running ||
			  s10_usbdp_port(s) != s->combo.used_phy_port))
		s10_usbdp_start(s, "plug");
	mutex_unlock(&s->lock);
	return 0;
}

static ssize_t state_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct s10_usbdp *s = dev_get_drvdata(dev);
	int n;

	mutex_lock(&s->lock);
	if (s->active) {
		n = s10_usbdp_print(s, buf, PAGE_SIZE - 1);
		buf[n++] = '\n';
	} else {
		n = scnprintf(buf, PAGE_SIZE, "off\n");
	}
	mutex_unlock(&s->lock);
	return n;
}
static DEVICE_ATTR_RO(state);

/* any write: bring the PHY up again with the current parameters */
static ssize_t restart_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct s10_usbdp *s = dev_get_drvdata(dev);
	ssize_t ret = -ENODEV;

	mutex_lock(&s->lock);
	if (s->active && (s->host || !hostonly)) {
		s10_usbdp_start(s, "restart");
		ret = count;
	}
	mutex_unlock(&s->lock);
	return ret;
}
static DEVICE_ATTR_WO(restart);

/* any write: warm reset of the USB 3 root port, host mode only */
static ssize_t warm_reset_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct s10_usbdp *s = dev_get_drvdata(dev);
	void __iomem *sc = NULL;

	mutex_lock(&s->lock);
	if (s->active && s->host && s10_host_ready(s))
		sc = s10_ss_portsc(s);
	if (sc) {
		writel((readl(sc) & PORTSC_KEEP) | PORTSC_WPR, sc);
		if (trace_ms > 0)
			schedule_delayed_work(&s->trace, 0);
	}
	mutex_unlock(&s->lock);
	return sc ? count : -ENODEV;
}
static DEVICE_ATTR_WO(warm_reset);

static struct attribute *s10_usbdp_attrs[] = {
	&dev_attr_state.attr,
	&dev_attr_restart.attr,
	&dev_attr_warm_reset.attr,
	NULL,
};
ATTRIBUTE_GROUPS(s10_usbdp);

static void s10_usbdp_unregister_switch(void *data)
{
	typec_switch_unregister(data);
}

static int s10_usbdp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct typec_switch_desc desc = { };
	struct phy_provider *provider;
	void __iomem *pma, *pcs, *link;
	struct resource *res;
	struct s10_usbdp *s;
	struct phy *phy;
	int i, ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	mutex_init(&s->lock);
	INIT_DELAYED_WORK(&s->trace, s10_usbdp_trace);
	platform_set_drvdata(pdev, s);

	pma = devm_platform_ioremap_resource(pdev, 0);
	pcs = devm_platform_ioremap_resource(pdev, 1);
	if (IS_ERR(pma) || IS_ERR(pcs))
		return -ENOMEM;
	/* shared with the high-speed PHY driver: map, do not claim */
	res = platform_get_resource(pdev, IORESOURCE_MEM, 2);
	if (!res)
		return -EINVAL;
	link = devm_ioremap(dev, res->start, resource_size(res));
	if (!link)
		return -ENOMEM;

	/* test only: belongs to dwc3, mapped without claiming it */
	s->dwc3 = devm_ioremap(dev, DWC3_BASE, DWC3_SIZE);
	s->xhci = devm_ioremap(dev, XHCI_BASE, XHCI_SIZE);
	if (!s->dwc3 || !s->xhci)
		return -ENOMEM;

	s->pmu = exynos_get_pmu_regmap_by_phandle(dev->of_node,
						  "samsung,pmu-syscon");
	if (IS_ERR(s->pmu))
		return dev_err_probe(dev, PTR_ERR(s->pmu), "PMU\n");

	/* without the extra clocks or the pin the older behaviour remains */
	for (i = 0; i < NR_CLKS; i++) {
		s->clks[i].id = s10_clk_names[i];
		s->clks[i].clk = devm_clk_get_optional(dev, s10_clk_names[i]);
		if (!IS_ERR_OR_NULL(s->clks[i].clk))
			continue;
		if (i < NR_CLKS_NEEDED)
			return dev_err_probe(dev, s->clks[i].clk ?
					     PTR_ERR(s->clks[i].clk) : -ENOENT,
					     "clock %s\n", s10_clk_names[i]);
		dev_warn(dev, "no clock %s\n", s10_clk_names[i]);
		s->clks[i].clk = NULL;
	}
	s->port_gpio = devm_gpiod_get_optional(dev, "phy-port", GPIOD_IN);
	if (IS_ERR(s->port_gpio)) {
		dev_warn(dev, "no PHY_CON pin: %ld\n", PTR_ERR(s->port_gpio));
		s->port_gpio = NULL;
	}

	s->link.dev = dev;
	s->link.regs_base = link;
	s->combo.dev = dev;
	s->combo.regs_base = pma;
	s->combo.regs_base_2nd = pcs;
	s->combo.refsel = USBPHY_REFSEL_CLKCORE;
	s->combo.version = 0x400;

	phy = devm_phy_create(dev, NULL, &s10_usbdp_ops);
	if (IS_ERR(phy))
		return PTR_ERR(phy);
	phy_set_drvdata(phy, s);
	provider = devm_of_phy_provider_register(dev, of_phy_simple_xlate);
	if (IS_ERR(provider))
		return PTR_ERR(provider);

	desc.drvdata = s;
	desc.fwnode = dev_fwnode(dev);
	desc.set = s10_usbdp_orientation;
	s->sw = typec_switch_register(dev, &desc);
	if (IS_ERR(s->sw))
		return dev_err_probe(dev, PTR_ERR(s->sw), "orientation switch\n");
	ret = devm_add_action_or_reset(dev, s10_usbdp_unregister_switch, s->sw);
	return ret;
}

static const struct of_device_id s10_usbdp_match[] = {
	{ .compatible = "s10,exynos9820-usbdp-phy" },
	{ }
};
MODULE_DEVICE_TABLE(of, s10_usbdp_match);

static struct platform_driver s10_usbdp_driver = {
	.probe	= s10_usbdp_probe,
	.driver	= {
		.name		= "s10-usbdp-phy",
		.of_match_table	= s10_usbdp_match,
		.dev_groups	= s10_usbdp_groups,
	},
};
module_platform_driver(s10_usbdp_driver);

MODULE_DESCRIPTION("Galaxy S10 USB 3 PHY (test)");
MODULE_LICENSE("GPL");
