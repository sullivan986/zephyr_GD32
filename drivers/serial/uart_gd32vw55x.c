/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * GigaDevice GD32VW55x USART driver.
 *
 * Polled operation covers the console. With CONFIG_UART_INTERRUPT_DRIVEN the
 * standard Zephyr interrupt-driven UART API is also available, backed by the
 * USART0/UART1/UART2 interrupt line on the Nuclei ECLIC.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <soc.h>

#define DT_DRV_COMPAT gd_gd32vw55x_usart

#define GD32VW_PORT_A 0U
#define GD32VW_PORT_B 1U
#define GD32VW_PORT_C 2U

#define GD32VW_USART0 0x40004800U
#define GD32VW_UART1 0x40004400U
#define GD32VW_UART2 0x40011000U

struct uart_gd32vw_config {
  uint32_t regs;
  uint8_t tx_port;
  uint8_t tx_pin;
  uint8_t tx_af;
  uint8_t rx_port;
  uint8_t rx_pin;
  uint8_t rx_af;
  bool has_rx;
  uint32_t speed;
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
  void (*irq_config)(void);
#endif
};

struct uart_gd32vw_data {
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
  uart_irq_callback_user_data_t user_cb;
  void *user_data;
#endif
};

static uint32_t gd32vw_gpio_base(uint8_t port) {
  switch (port) {
  case GD32VW_PORT_A:
    return GPIOA;
  case GD32VW_PORT_B:
    return GPIOB;
  case GD32VW_PORT_C:
    return GPIOC;
  default:
    return 0U;
  }
}

static int gd32vw_gpio_clock_enable(uint8_t port) {
  switch (port) {
  case GD32VW_PORT_A:
    rcu_periph_clock_enable(RCU_GPIOA);
    return 0;
  case GD32VW_PORT_B:
    rcu_periph_clock_enable(RCU_GPIOB);
    return 0;
  case GD32VW_PORT_C:
    rcu_periph_clock_enable(RCU_GPIOC);
    return 0;
  default:
    return -EINVAL;
  }
}

static int gd32vw_usart_clock_enable(uint32_t regs) {
  switch (regs) {
  case GD32VW_USART0:
    rcu_periph_clock_enable(RCU_USART0);
    return 0;
  case GD32VW_UART1:
    rcu_periph_clock_enable(RCU_UART1);
    return 0;
  case GD32VW_UART2:
    rcu_periph_clock_enable(RCU_UART2);
    return 0;
  default:
    return -EINVAL;
  }
}

static int gd32vw_pin_mux(uint8_t port, uint8_t pin, uint8_t af) {
  uint32_t gpio = gd32vw_gpio_base(port);
  uint32_t mask = BIT(pin);
  int err;

  if ((gpio == 0U) || (pin >= 16U) || (af > 15U)) {
    return -EINVAL;
  }

  err = gd32vw_gpio_clock_enable(port);
  if (err != 0) {
    return err;
  }

  gpio_af_set(gpio, af, mask);
  gpio_mode_set(gpio, GPIO_MODE_AF, GPIO_PUPD_PULLUP, mask);
  gpio_output_options_set(gpio, GPIO_OTYPE_PP, GPIO_OSPEED_25MHZ, mask);

  return 0;
}

static int uart_gd32vw_init(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;
  int err;

  err = gd32vw_usart_clock_enable(cfg->regs);
  if (err != 0) {
    return err;
  }

  err = gd32vw_pin_mux(cfg->tx_port, cfg->tx_pin, cfg->tx_af);
  if (err != 0) {
    return err;
  }

  if (cfg->has_rx) {
    err = gd32vw_pin_mux(cfg->rx_port, cfg->rx_pin, cfg->rx_af);
    if (err != 0) {
      return err;
    }
  }

  usart_deinit(cfg->regs);
  usart_baudrate_set(cfg->regs, cfg->speed);
  usart_parity_config(cfg->regs, USART_PM_NONE);
  usart_word_length_set(cfg->regs, USART_WL_8BIT);
  usart_stop_bit_set(cfg->regs, USART_STB_1BIT);
  usart_receive_config(cfg->regs, cfg->has_rx ? USART_RECEIVE_ENABLE
                                              : USART_RECEIVE_DISABLE);
  usart_transmit_config(cfg->regs, USART_TRANSMIT_ENABLE);
  usart_enable(cfg->regs);

#ifdef CONFIG_UART_INTERRUPT_DRIVEN
  cfg->irq_config();
#endif

  return 0;
}

static int uart_gd32vw_poll_in(const struct device *dev, unsigned char *c) {
  const struct uart_gd32vw_config *cfg = dev->config;

  if (usart_flag_get(cfg->regs, USART_FLAG_RBNE) == RESET) {
    return -1;
  }

  *c = (unsigned char)usart_data_receive(cfg->regs);

  return 0;
}

static void uart_gd32vw_poll_out(const struct device *dev, unsigned char c) {
  const struct uart_gd32vw_config *cfg = dev->config;

  while (usart_flag_get(cfg->regs, USART_FLAG_TBE) == RESET) {
  }

  usart_data_transmit(cfg->regs, c);
}

static int uart_gd32vw_err_check(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;
  int err = 0;

  if (usart_flag_get(cfg->regs, USART_FLAG_PERR) == SET) {
    err |= UART_ERROR_PARITY;
  }
  if (usart_flag_get(cfg->regs, USART_FLAG_FERR) == SET) {
    err |= UART_ERROR_FRAMING;
  }
  if (usart_flag_get(cfg->regs, USART_FLAG_ORERR) == SET) {
    err |= UART_ERROR_OVERRUN;
  }

  if (usart_flag_get(cfg->regs, USART_FLAG_ORERR) == SET) {
    usart_flag_clear(cfg->regs, USART_FLAG_ORERR);
  }
  if (usart_flag_get(cfg->regs, USART_FLAG_PERR) == SET) {
    usart_flag_clear(cfg->regs, USART_FLAG_PERR);
  }
  if (usart_flag_get(cfg->regs, USART_FLAG_FERR) == SET) {
    usart_flag_clear(cfg->regs, USART_FLAG_FERR);
  }
  if (usart_flag_get(cfg->regs, USART_FLAG_NERR) == SET) {
    usart_flag_clear(cfg->regs, USART_FLAG_NERR);
  }

  return err;
}

#ifdef CONFIG_UART_INTERRUPT_DRIVEN

static void uart_gd32vw_isr(const struct device *dev) {
  struct uart_gd32vw_data *data = dev->data;

  if (data->user_cb != NULL) {
    data->user_cb(dev, data->user_data);
  }
}

static int uart_gd32vw_fifo_fill(const struct device *dev,
                                 const uint8_t *tx_data, int len) {
  const struct uart_gd32vw_config *cfg = dev->config;
  int num_tx = 0;

  while ((len - num_tx > 0) &&
         (usart_flag_get(cfg->regs, USART_FLAG_TBE) == SET)) {
    usart_data_transmit(cfg->regs, tx_data[num_tx]);
    num_tx++;
  }

  return num_tx;
}

static int uart_gd32vw_fifo_read(const struct device *dev, uint8_t *rx_data,
                                 const int size) {
  const struct uart_gd32vw_config *cfg = dev->config;
  int num_rx = 0;

  while ((size - num_rx > 0) &&
         (usart_flag_get(cfg->regs, USART_FLAG_RBNE) == SET)) {
    rx_data[num_rx++] = (uint8_t)usart_data_receive(cfg->regs);
  }

  return num_rx;
}

static void uart_gd32vw_irq_tx_enable(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  usart_interrupt_enable(cfg->regs, USART_INT_TC);
}

static void uart_gd32vw_irq_tx_disable(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  usart_interrupt_disable(cfg->regs, USART_INT_TC);
}

static int uart_gd32vw_irq_tx_ready(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  return (usart_flag_get(cfg->regs, USART_FLAG_TBE) == SET) &&
         (usart_interrupt_flag_get(cfg->regs, USART_INT_FLAG_TC) == SET);
}

static int uart_gd32vw_irq_tx_complete(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  return usart_flag_get(cfg->regs, USART_FLAG_TC) == SET;
}

static void uart_gd32vw_irq_rx_enable(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  usart_interrupt_enable(cfg->regs, USART_INT_RBNE);
}

static void uart_gd32vw_irq_rx_disable(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  usart_interrupt_disable(cfg->regs, USART_INT_RBNE);
}

static int uart_gd32vw_irq_rx_ready(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  return usart_flag_get(cfg->regs, USART_FLAG_RBNE) == SET;
}

static void uart_gd32vw_irq_err_enable(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  usart_interrupt_enable(cfg->regs, USART_INT_ERR);
  usart_interrupt_enable(cfg->regs, USART_INT_PERR);
}

static void uart_gd32vw_irq_err_disable(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  usart_interrupt_disable(cfg->regs, USART_INT_ERR);
  usart_interrupt_disable(cfg->regs, USART_INT_PERR);
}

static int uart_gd32vw_irq_is_pending(const struct device *dev) {
  const struct uart_gd32vw_config *cfg = dev->config;

  return ((usart_flag_get(cfg->regs, USART_FLAG_RBNE) == SET) &&
          (usart_interrupt_flag_get(cfg->regs, USART_INT_FLAG_RBNE) == SET)) ||
         ((usart_flag_get(cfg->regs, USART_FLAG_TC) == SET) &&
          (usart_interrupt_flag_get(cfg->regs, USART_INT_FLAG_TC) == SET));
}

static void uart_gd32vw_irq_update(const struct device *dev) {
  ARG_UNUSED(dev);
}

static void uart_gd32vw_irq_callback_set(const struct device *dev,
                                         uart_irq_callback_user_data_t cb,
                                         void *user_data) {
  struct uart_gd32vw_data *data = dev->data;

  data->user_cb = cb;
  data->user_data = user_data;
}

#endif /* CONFIG_UART_INTERRUPT_DRIVEN */

static DEVICE_API(uart, uart_gd32vw_api) = {
    .poll_in = uart_gd32vw_poll_in,
    .poll_out = uart_gd32vw_poll_out,
    .err_check = uart_gd32vw_err_check,
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
    .fifo_fill = uart_gd32vw_fifo_fill,
    .fifo_read = uart_gd32vw_fifo_read,
    .irq_tx_enable = uart_gd32vw_irq_tx_enable,
    .irq_tx_disable = uart_gd32vw_irq_tx_disable,
    .irq_tx_ready = uart_gd32vw_irq_tx_ready,
    .irq_tx_complete = uart_gd32vw_irq_tx_complete,
    .irq_rx_enable = uart_gd32vw_irq_rx_enable,
    .irq_rx_disable = uart_gd32vw_irq_rx_disable,
    .irq_rx_ready = uart_gd32vw_irq_rx_ready,
    .irq_err_enable = uart_gd32vw_irq_err_enable,
    .irq_err_disable = uart_gd32vw_irq_err_disable,
    .irq_is_pending = uart_gd32vw_irq_is_pending,
    .irq_update = uart_gd32vw_irq_update,
    .irq_callback_set = uart_gd32vw_irq_callback_set,
#endif
};

#ifdef CONFIG_UART_INTERRUPT_DRIVEN
#define UART_GD32VW_IRQ_CONFIG(n)                                              \
  static void uart_gd32vw_irq_config_##n(void) {                               \
    IRQ_CONNECT(DT_INST_IRQN(n), DT_INST_IRQ(n, priority), uart_gd32vw_isr,    \
                DEVICE_DT_INST_GET(n), 0);                                     \
    irq_enable(DT_INST_IRQN(n));                                               \
  }
#define UART_GD32VW_IRQ_CONFIG_FUNC(n) .irq_config = uart_gd32vw_irq_config_##n,
#else
#define UART_GD32VW_IRQ_CONFIG(n)
#define UART_GD32VW_IRQ_CONFIG_FUNC(n)
#endif

#define UART_GD32VW_INST(n)                                                    \
  UART_GD32VW_IRQ_CONFIG(n)                                                    \
  static const struct uart_gd32vw_config uart_gd32vw_cfg_##n = {               \
      .regs = DT_INST_REG_ADDR(n),                                             \
      .tx_port = DT_INST_PROP(n, tx_port),                                     \
      .tx_pin = DT_INST_PROP(n, tx_pin),                                       \
      .tx_af = DT_INST_PROP(n, tx_af),                                         \
      .has_rx = DT_INST_NODE_HAS_PROP(n, rx_port),                             \
      .rx_port = COND_CODE_1(DT_INST_NODE_HAS_PROP(n, rx_port),                \
                             (DT_INST_PROP(n, rx_port)), (0U)),                \
      .rx_pin = COND_CODE_1(DT_INST_NODE_HAS_PROP(n, rx_port),                 \
                            (DT_INST_PROP(n, rx_pin)), (0U)),                  \
      .rx_af = COND_CODE_1(DT_INST_NODE_HAS_PROP(n, rx_port),                  \
                           (DT_INST_PROP(n, rx_af)), (0U)),                    \
      .speed = DT_INST_PROP(n, current_speed),                                 \
      UART_GD32VW_IRQ_CONFIG_FUNC(n)};                                         \
                                                                               \
  static struct uart_gd32vw_data uart_gd32vw_data_##n;                         \
                                                                               \
  DEVICE_DT_INST_DEFINE(n, uart_gd32vw_init, NULL, &uart_gd32vw_data_##n,      \
                        &uart_gd32vw_cfg_##n, PRE_KERNEL_1,                    \
                        CONFIG_SERIAL_INIT_PRIORITY, &uart_gd32vw_api);

DT_INST_FOREACH_STATUS_OKAY(UART_GD32VW_INST)
