/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * GD32VW553 reset entry. The SoC resets to 0x08000000 and the first section
 * placed there is .init (see init.ld), which holds this entry point. Set up
 * the Nuclei specific MMISC_CTL bit and hand over to Zephyr's RISC-V start
 * code in vector.S, which programs mtvec for ECLIC non-vectored mode.
 */

#include <nuclei_csr.h>

#include <zephyr/toolchain.h>
#include <zephyr/arch/riscv/csr.h>

GTEXT(__gd32vw_start)
SECTION_FUNC(init, __gd32vw_start)
        /* Disable global interrupts. */
        csrc mstatus, MSTATUS_MIE

        /*
         * Jump to the logical address first to keep working when the image is
         * executed from a location other than 0x08000000.
         */
        la      a0, __gd32vw_start
        li      a1, 1
        slli    a1, a1, 29              /* 0x2000_0000 */
        bleu    a1, a0, _start0800
        srli    a1, a1, 2               /* 0x0800_0000 */
        bleu    a1, a0, _start0800
        la      a0, _start0800
        add     a0, a0, a1
        jr      a0

_start0800:
        /* Share the NMI vector base with mtvec. */
        li      t0, MMISC_CTL_NMI_CAUSE_FFF
        csrs    CSR_MMISC_CTL, t0

        /* Disable cycle and instruction-retired counters. */
        csrsi   mcountinhibit, 0x5

        tail    __start
