/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * GD32VW553 is a Nuclei N307 core; the ECLIC interrupt level is tracked in
 * mcause, so no extra per-context state is needed beyond the common ESF.
 */

#ifndef SOC_RISCV_GD_GD32VW_GD32VW553_SOC_CONTEXT_H_
#define SOC_RISCV_GD_GD32VW_GD32VW553_SOC_CONTEXT_H_

#ifdef CONFIG_RISCV_SOC_CONTEXT_SAVE

#define SOC_ESF_MEMBERS

#define SOC_ESF_INIT

#endif /* CONFIG_RISCV_SOC_CONTEXT_SAVE */

#endif /* SOC_RISCV_GD_GD32VW_GD32VW553_SOC_CONTEXT_H_ */
