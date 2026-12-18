# SPDX-License-Identifier: Apache-2.0

# The vendor headers are consumed by the SoC and driver code outside this
# directory as well.
zephyr_include_directories(include)

zephyr_library()

# Only the blocks needed to boot, print on USART and toggle GPIO are built.
zephyr_library_sources(
  source/gd32vw55x_dma.c
  source/gd32vw55x_gpio.c
  source/gd32vw55x_rcu.c
  source/gd32vw55x_spi.c
  source/gd32vw55x_usart.c
)
