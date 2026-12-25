// SPDX-License-Identifier: GPL-2.0
/*
 * Galaxy S10: DWC3 comes up with GFLADJ.REFCLK_LPM_SEL set, so the xHCI frame
 * counter runs too fast and devices behind hubs fail to enumerate. Clear it
 * whenever a root hub appears (fix taken from the linux-beyond0lte tree).
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/usb.h>

#define GFLADJ		0x10c0c630
#define REFCLK_LPM_SEL	BIT(23)

static void __iomem *gfladj;

/* only called with a root hub present, so the controller is powered */
static void s10_hubfix_apply(void)
{
	u32 old = readl(gfladj);

	if (!(old & REFCLK_LPM_SEL))
		return;
	writel(old & ~REFCLK_LPM_SEL, gfladj);
	pr_info("s10-hubfix: GFLADJ %08x -> %08x\n", old, readl(gfladj));
}

static int s10_hubfix_notify(struct notifier_block *nb, unsigned long action,
			     void *data)
{
	struct usb_device *udev = data;

	if (action == USB_DEVICE_ADD && !udev->parent)
		s10_hubfix_apply();
	return NOTIFY_OK;
}

static struct notifier_block s10_hubfix_nb = {
	.notifier_call = s10_hubfix_notify,
};

static int s10_hubfix_existing(struct usb_device *udev, void *data)
{
	if (!udev->parent)
		s10_hubfix_apply();
	return 0;
}

static int __init s10_hubfix_init(void)
{
	if (!of_machine_is_compatible("samsung,exynos9820"))
		return -ENODEV;
	gfladj = ioremap(GFLADJ, 4);
	if (!gfladj)
		return -ENOMEM;
	usb_register_notify(&s10_hubfix_nb);
	usb_for_each_dev(NULL, s10_hubfix_existing);
	return 0;
}

static void __exit s10_hubfix_exit(void)
{
	usb_unregister_notify(&s10_hubfix_nb);
	iounmap(gfladj);
}

module_init(s10_hubfix_init);
module_exit(s10_hubfix_exit);
MODULE_DESCRIPTION("Galaxy S10 USB hub fix");
MODULE_LICENSE("GPL");
