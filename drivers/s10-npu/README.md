<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Exynos 9820 NPU: own code on its Cortex-M7

Experimental, Galaxy S10 SM-G973F only, kernel `7.3.11-s10-panfrost1`. The NPU's
matrix hardware is **not** driven; this runs programs on the NPU's Cortex-M7 and
needs no vendor firmware.

**A wrong register access can freeze the phone.** The module does nothing without
`stage=` and is never loaded automatically.

| File | Purpose |
|---|---|
| `s10-npu-power.c` | test module: clocks, SRAM test, M7 release and stop |
| `s10-npu.dtsi`, `make-dtb.sh` | add the test nodes to the booted device tree |
| `setup-npu.sh` | separate boot entry; `--remove` deletes it |
| `run-stage.sh`, `run-m7.sh` | SRAM test; run an M7 program |
| `m7/` | C runtime, demo, `build.sh`, host check `test.sh` |
| `check-stock.py` | compare constants with Samsung's GPL sources (not included) |

## Use

Build the module against the running kernel and the demo with `m7/build.sh demo.c`
(clang and lld). Copy the results and scripts to one folder on the phone, then:

    sudo sh setup-npu.sh          # boot the added entry once
    sudo sh run-stage.sh 2
    sudo sh run-m7.sh demo.bin [timeout_ms] [clock_divider]

The M7 clock is 666 MHz / (divider + 1); the boot default 3 gives 166 MHz. The
voltage is not changed, so faster settings are at your own risk.

A program is `int main(void)` with `print`, `print_u`, `print_hex` and `putch`
(`m7/m7.h`, 16 KiB of output, read after it ends). No input, floating point or C
library. Program and data may use 256 KiB at address 0 (the NPU's TCU SRAM).
Caches are enabled; the SRAM is mapped write-back because of Arm erratum 1259864.

## Results on the phone

SRAM test passed. The demo gave correct results at 166 and 664 MHz; with caches it
took 23.6 ms and 14.6 ms. Each was a single short run, not a soak test.

**Known problem:** powering NPU0 off times out and the recovery hangs the phone.
Stages 1, 3 and 4 use that path and must not be run.
