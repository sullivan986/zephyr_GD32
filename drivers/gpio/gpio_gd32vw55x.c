/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * GigaDevice GD32VW55x GPIO port driver.
 *
 * One device instance per port (GPIOA..GPIOC). The block has 16 pins per port;
 * set/reset/toggle go through BOP/BC/TG so they are atomic per register.
 * Pin interrupts are not implemented.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_utils.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <soc.h>

#define DT_DRV_COMPAT gd_gd32vw55x_gpio

#define GD32VW_GPIO_PINS 16U

struct gpio_gd32vw_config {
  /* gpio_driver_config must be first */
  struct gpio_driver_config common;
  uint32_t regs;
};

struct gpio_gd32vw_data {
  /* gpio_driver_data must be first */
  struct gpio_driver_data common;
  struct k_spinlock lock;
};

static int gpio_gd32vw_clock_enable(const struct device *dev) {
  const struct gpio_gd32vw_config *cfg = dev->config;

  switch (cfg->regs) {
  case GPIOA:
    rcu_periph_clock_enable(RCU_GPIOA);
    return 0;
  case GPIOB:
    rcu_periph_clock_enable(RCU_GPIOB);
    return 0;
  case GPIOC:
    rcu_periph_clock_enable(RCU_GPIOC);
    return 0;
  default:
    return -EINVAL;
  }
}

static int gpio_gd32vw_pin_configure(const struct device *dev, gpio_pin_t pin,
                                     gpio_flags_t flags) {
  const struct gpio_gd32vw_config *cfg = dev->config;
  struct gpio_gd32vw_data *data = dev->data;
  k_spinlock_key_t key;
  uint32_t mask = BIT(pin);
  uint32_t mode;
  uint32_t pupd;
  uint8_t otype;

  if (pin >= GD32VW_GPIO_PINS) {
    return -EINVAL;
  }

  if ((flags & (GPIO_PULL_UP | GPIO_PULL_DOWN)) ==
      (GPIO_PULL_UP | GPIO_PULL_DOWN)) {
    return -EINVAL;
  }

  if (((flags & GPIO_SINGLE_ENDED) != 0) &&
      ((flags & GPIO_LINE_OPEN_DRAIN) == 0)) {
    return -ENOTSUP;
  }

  key = k_spin_lock(&data->lock);

  if ((flags & GPIO_OUTPUT) != 0) {
    /* Program the output latch before switching the pin to output. */
    if ((flags & GPIO_OUTPUT_INIT_HIGH) != 0) {
      gpio_bit_write(cfg->regs, mask, SET);
    } else if ((flags & GPIO_OUTPUT_INIT_LOW) != 0) {
      gpio_bit_write(cfg->regs, mask, RESET);
    }
    mode = GPIO_MODE_OUTPUT;
  } else {
    mode = GPIO_MODE_INPUT;
  }

  if ((flags & GPIO_PULL_UP) != 0) {
    pupd = GPIO_PUPD_PULLUP;
  } else if ((flags & GPIO_PULL_DOWN) != 0) {
    pupd = GPIO_PUPD_PULLDOWN;
  } else {
    pupd = GPIO_PUPD_NONE;
  }

  otype = ((flags & GPIO_LINE_OPEN_DRAIN) != 0) ? GPIO_OTYPE_OD : GPIO_OTYPE_PP;

  gpio_mode_set(cfg->regs, mode, pupd, mask);
  gpio_output_options_set(cfg->regs, otype, GPIO_OSPEED_25MHZ, mask);

  k_spin_unlock(&data->lock, key);

  return 0;
}

static int gpio_gd32vw_port_get_raw(const struct device *dev,
                                    gpio_port_value_t *value) {
  const struct gpio_gd32vw_config *cfg = dev->config;

  *value = (gpio_port_value_t)gpio_input_port_get(cfg->regs);

  return 0;
}

static int gpio_gd32vw_port_set_masked_raw(const struct device *dev,
                                           gpio_port_pins_t mask,
                                           gpio_port_pins_t value) {
  const struct gpio_gd32vw_config *cfg = dev->config;
  struct gpio_gd32vw_data *data = dev->data;
  k_spinlock_key_t key;

  mask &= 0xFFFFU;
  value &= mask;

  key = k_spin_lock(&data->lock);
  gpio_bit_set(cfg->regs, value);
  gpio_bit_reset(cfg->regs, mask & ~value);
  k_spin_unlock(&data->lock, key);

  return 0;
}

static int gpio_gd32vw_port_set_bits_raw(const struct device *dev,
                                         gpio_port_pins_t mask) {
  const struct gpio_gd32vw_config *cfg = dev->config;

  gpio_bit_set(cfg->regs, mask & 0xFFFFU);

  return 0;
}

static int gpio_gd32vw_port_clear_bits_raw(const struct device *dev,
                                           gpio_port_pins_t mask) {
  const struct gpio_gd32vw_config *cfg = dev->config;

  gpio_bit_reset(cfg->regs, mask & 0xFFFFU);

  return 0;
}

static int gpio_gd32vw_port_toggle_bits(const struct device *dev,
                                        gpio_port_pins_t mask) {
  const struct gpio_gd32vw_config *cfg = dev->config;

  gpio_bit_toggle(cfg->regs, mask & 0xFFFFU);

  return 0;
}

static int gpio_gd32vw_init(const struct device *dev) {
  return gpio_gd32vw_clock_enable(dev);
}

static DEVICE_API(gpio, gpio_gd32vw_api) = {
    .pin_configure = gpio_gd32vw_pin_configure,
    .port_get_raw = gpio_gd32vw_port_get_raw,
    .port_set_masked_raw = gpio_gd32vw_port_set_masked_raw,
    .port_set_bits_raw = gpio_gd32vw_port_set_bits_raw,
    .port_clear_bits_raw = gpio_gd32vw_port_clear_bits_raw,
    .port_toggle_bits = gpio_gd32vw_port_toggle_bits,
};

#define GPIO_GD32VW_INST(n)                                                    \
  static const struct gpio_gd32vw_config gpio_gd32vw_cfg_##n = {               \
      .common =                                                                \
          {                                                                    \
              .port_pin_mask = GPIO_PORT_PIN_MASK_FROM_DT_INST(n),             \
          },                                                                   \
      .regs = DT_INST_REG_ADDR(n),                                             \
  };                                                                           \
                                                                               \
  static struct gpio_gd32vw_data gpio_gd32vw_data_##n;                         \
                                                                               \
  DEVICE_DT_INST_DEFINE(n, gpio_gd32vw_init, NULL, &gpio_gd32vw_data_##n,      \
                        &gpio_gd32vw_cfg_##n, PRE_KERNEL_1,                    \
                        CONFIG_GPIO_INIT_PRIORITY, &gpio_gd32vw_api);

DT_INST_FOREACH_STATUS_OKAY(GPIO_GD32VW_INST)
