# SPDX-License-Identifier: Apache-2.0
#
# GigaDevice GD32VW55x out-of-tree port for Zephyr.
#
# This module provides:
#   - the vendor firmware library subset under hal/gd32vw55x/
#   - the SoC definition under soc/gd/<family>/<series>/
#   - the board under boards/gd/
#   - the devicetree bindings under dts/bindings/
#   - the Zephyr drivers under drivers/<class>/
#
# zephyr/module.yml registers soc/, boards/ and dts/ as build roots, so an
# application only has to add this directory to ZEPHYR_EXTRA_MODULES.

add_subdirectory(hal/gd32vw55x)

if(CONFIG_UART_GD32VW55X)
  if(TARGET drivers__serial)
    target_sources(drivers__serial PRIVATE drivers/serial/uart_gd32vw55x.c)
  else()
    zephyr_library_sources(drivers/serial/uart_gd32vw55x.c)
  endif()
endif()

if(CONFIG_GPIO_GD32VW55X)
  if(TARGET drivers__gpio)
    target_sources(drivers__gpio PRIVATE drivers/gpio/gpio_gd32vw55x.c)
  else()
    zephyr_library_sources(drivers/gpio/gpio_gd32vw55x.c)
  endif()
endif()

if(CONFIG_DMA_GD32VW55X)
  if(TARGET drivers__dma)
    target_sources(drivers__dma PRIVATE drivers/dma/dma_gd32vw55x.c)
  else()
    zephyr_library_sources(drivers/dma/dma_gd32vw55x.c)
  endif()
endif()

if(CONFIG_SPI_GD32VW55X)
  # spi_context.h is a private Zephyr driver helper; an out-of-tree driver
  # has to add its directory to the include path.
  zephyr_include_directories(${ZEPHYR_BASE}/drivers/spi)
  if(TARGET drivers__spi)
    target_sources(drivers__spi PRIVATE drivers/spi/spi_gd32vw55x.c)
  else()
    zephyr_library_sources(drivers/spi/spi_gd32vw55x.c)
  endif()
endif()
