<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Exynos 9820 USB 3 PHY (USBDP)

`s10-usbdp-phy` for kernel `7.3.11-s10-panfrost1`. The `phy-*` files are
Samsung's GPL-2.0 code; `glue.c` and `usb3-link.c` connect them to mainline.
`install/` holds the boot entry scripts in the order they were used; they expect
the folder layout used during bring-up. Related: `drivers/s10-hubfix`,
`drivers/max77705-typec`, `scripts/usbhost`.

On the test phone a hub enumerated at SuperSpeed (5 Gbit/s).
