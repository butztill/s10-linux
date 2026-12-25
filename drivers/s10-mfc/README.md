<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Exynos 9820 video codec (MFC)

`s10-mfc-power.c` replaces the clock and power domain changes of
github.com/omnipha/linux-samsung-s10-exynos9820. `s5p-mfc-v13.patch` is that
project's change to mainline `s5p-mfc` (commit
f8041259983f16101087ac39fad4cf1fed0bd948, GPL-2.0); `tool/` is its test program.
`integrate/` loads the driver at boot and hooks it into Immich.

Build notes: `HOWTO-build.txt`. The Samsung firmware `mfc_fw.bin` is required and
not included. The scripts expect the folder layout used during bring-up.
