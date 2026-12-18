/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * GigaDevice GD32VW553 clock tree bring-up.
 *
 * The vendor SystemInit() blocks forever when an oscillator does not lock and
 * defaults to the external crystal. This port tries the 40 MHz crystal fitted
 * on GD32VW553-IOT-V2 first and falls back to the internal 16 MHz RC oscillator
 * (IRC16M), bounding every wait so a broken oscillator or PLL leaves the core
 * running with a console instead of hanging.
 *
 * Clock tree (either source gives the same result):
 *
 *   HXTAL 40 MHz * 24  or  IRC16M 16 MHz * 60 -> PLLDIG VCO 960 MHz
 *   PLLDIG (960 MHz) / 2 = 480 MHz -> / 3 = CK_SYS 160 MHz
 *   AHB = CK_SYS / 1 = 160 MHz
 *   APB2 = AHB / 1 = 160 MHz, APB1 = AHB / 2 = 80 MHz
 *   System timer (mtime) = CK_SYS / 4 = 40 MHz
 */

#include <stdbool.h>
#include <stdint.h>

#include <nuclei_csr.h>
#include <zephyr/arch/riscv/csr.h>
#include <zephyr/platform/hooks.h>

#include <soc.h>

#define GD32VW_IRC16M_HZ 16000000U
#define GD32VW_SYS_CLK_HZ 160000000U
#define GD32VW_PLLDIG_INT 60U
#define GD32VW_WAIT_STEPS 0x100000U

uint32_t SystemCoreClock = GD32VW_IRC16M_HZ;

static bool gd32vw_wait_bits(volatile uint32_t *reg, uint32_t mask,
                             uint32_t value) {
  for (uint32_t i = 0U; i < GD32VW_WAIT_STEPS; i++) {
    if ((*reg & mask) == value) {
      return true;
    }
  }

  return false;
}

void SystemCoreClockUpdate(void) {
  SystemCoreClock = rcu_clock_freq_get(CK_SYS);
}

static void gd32vw_icache_enable(void) {
  /* Same as the vendor _premain_init(): enable the I-Cache if present. */
  uint32_t mcfg = (uint32_t)csr_read_imm(0xFC2U); /* mcfg_info */

  if ((mcfg & MCFG_INFO_ICACHE) != 0U) {
    uint32_t ctl = (uint32_t)csr_read_imm(0x7CAU); /* mcache_ctl */

    csr_write_imm(0x7CAU, ctl | MCACHE_CTL_IC_EN);
  }
}

/*
 * Starts PLLDIG from the selected source and switches CK_SYS to it.
 * Every wait is bounded; returns false while CK_SYS stays on its old source.
 */
static bool gd32vw_pll_select(uint32_t pllsrc, uint32_t pllcfg1) {
  uint32_t cfg0;
  uint32_t pllcfg0;

  /* AHB = CK_SYS, APB2 = AHB, APB1 = AHB / 2. */
  cfg0 = RCU_CFG0;
  cfg0 &= ~(RCU_CFG0_AHBPSC | RCU_CFG0_APB1PSC | RCU_CFG0_APB2PSC);
  cfg0 |= RCU_AHB_CKSYS_DIV1 | RCU_APB1_CKAHB_DIV2 | RCU_APB2_CKAHB_DIV1;
  RCU_CFG0 = cfg0;

  RCU_PLL &= ~RCU_PLLSRC_HXTAL;
  RCU_PLL |= pllsrc;

  /* 960 MHz VCO, select 480 MHz PLLDIG output. */
  RCU_PLLDIGCFG1 = pllcfg1;

  pllcfg0 = RCU_PLLDIGCFG0;
  pllcfg0 &= ~(RCU_PLLDIGCFG0_PLLDIGOSEL | RCU_PLLDIGCFG0_PLLDIGDIV_SYS);
  pllcfg0 |= RCU_PLLDIG_480M | RCU_PLLDIG_SYS_DIV3;
  RCU_PLLDIGCFG0 = pllcfg0;

  RCU_CFG1 |= RCU_CFG1_BGPU;
  RCU_CTL |= RCU_CTL_PLLDIGEN | RCU_CTL_PLLDIGPU;
  if (!gd32vw_wait_bits(&RCU_CTL, RCU_CTL_PLLDIGSTB, RCU_CTL_PLLDIGSTB)) {
    RCU_CTL &= ~(RCU_CTL_PLLDIGEN | RCU_CTL_PLLDIGPU);
    return false;
  }

  cfg0 = RCU_CFG0;
  cfg0 &= ~RCU_CFG0_SCS;
  cfg0 |= RCU_CKSYSSRC_PLLDIG;
  RCU_CFG0 = cfg0;

  return gd32vw_wait_bits(&RCU_CFG0, RCU_CFG0_SCSS, RCU_SCSS_PLLDIG);
}

void soc_early_init_hook(void) {
  gd32vw_icache_enable();

  /* The internal RC oscillator is the reset clock source. */
  RCU_CTL |= RCU_CTL_IRC16MEN;
  if (!gd32vw_wait_bits(&RCU_CTL, RCU_CTL_IRC16MSTB, RCU_CTL_IRC16MSTB)) {
    return;
  }

  /*
   * GD32VW553-IOT-V2 fits a 40 MHz crystal; use it when it locks for an
   * accurate clock tree. Boards without a crystal fall back to IRC16M.
   */
  RCU_CTL |= RCU_CTL_HXTALPU;
  RCU_CTL |= RCU_CTL_HXTALEN;
  for (volatile uint32_t i = 0U; i < 0x2000U; i++) {
  }
  RCU_CTL |= RCU_CTL_HXTALREADY;

  if (gd32vw_wait_bits(&RCU_CTL, RCU_CTL_HXTALSTB, RCU_CTL_HXTALSTB)) {
    const uint32_t hxtal_cfg =
        ((960U << 21U) / (HXTAL_VALUE / 1000000U)) & 0x7FFFFFFFU;

    if (gd32vw_pll_select(RCU_PLLSRC_HXTAL, hxtal_cfg)) {
      SystemCoreClock = GD32VW_SYS_CLK_HZ;
      return;
    }
  }

  /* Fall back to IRC16M: 16 MHz * 60 = 960 MHz VCO. */
  if (gd32vw_pll_select(RCU_PLLSRC_IRC16M,
                        ((uint32_t)GD32VW_PLLDIG_INT << 21U) & 0x7FFFFFFFU)) {
    SystemCoreClock = GD32VW_SYS_CLK_HZ;
  }
}
