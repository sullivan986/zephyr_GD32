/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Minimal replacement for the NMSIS core header that gd32vw55x.h includes.
 * Only the standard peripheral subset of the firmware library is built in
 * this module and it does not use any NMSIS core or ECLIC helpers: Zephyr
 * provides the RISC-V architecture code and the CLIC interrupt controller
 * driver. Keeping this header empty also avoids the NMSIS CSR and register
 * macros clashing with Zephyr's own RISC-V headers.
 */

#ifndef GD32VW55X_NMSIS_CORE_SHIM_H_
#define GD32VW55X_NMSIS_CORE_SHIM_H_

#endif /* GD32VW55X_NMSIS_CORE_SHIM_H_ */
