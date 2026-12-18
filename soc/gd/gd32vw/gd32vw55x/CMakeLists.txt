# SPDX-License-Identifier: Apache-2.0

zephyr_sources(entry.S)
zephyr_sources(soc.c)
zephyr_sources(soc_irq.S)

zephyr_include_directories(.)

# Must sort after arch/common/rom_start_offset.ld (0x0) and before
# arch/riscv/core/vector_table.ld (0x0vectors). A module is processed before
# arch/common, so the same 0x0 key would place .init.* before the offset reset.
zephyr_linker_sources(ROM_START SORT_KEY 0x0init init.ld)

set(SOC_LINKER_SCRIPT ${ZEPHYR_BASE}/include/zephyr/arch/riscv/common/linker.ld
    CACHE INTERNAL "")
