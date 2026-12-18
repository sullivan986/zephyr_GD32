/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * GigaDevice GD32VW55x SPI master driver.
 *
 * SPI0 is clocked from APB2 and has a 3-bit prescaler (CK_APB2 / 2..256).
 * The port has no pinctrl driver, so the SCK, MOSI and MISO pins come from
 * the sck-port/sck-pin/sck-af, mosi-* and miso-* devicetree properties and
 * chip select is handled by the SPI context helpers through cs-gpios.
 *
 * Transfers are polled unless CONFIG_SPI_GD32VW55X_DMA is enabled and the node
 * provides "tx" and "rx" DMA specifiers, in which case the DMA controller moves
 * each contiguous chunk. Both TX and RX DMA channels are always programmed for
 * a full-duplex transfer; a dummy source/destination is used when the caller
 * supplies only one direction.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/dma.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#define LOG_LEVEL CONFIG_SPI_LOG_LEVEL
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(spi_gd32vw55x);

#include "spi_context.h"

#include <gd32vw55x_spi.h>
#include <soc.h>

#define DT_DRV_COMPAT gd_gd32vw55x_spi

#define SPI_GD32VW_PORT_A 0U
#define SPI_GD32VW_PORT_B 1U
#define SPI_GD32VW_PORT_C 2U

#define SPI_GD32VW_PRESCALE_MAX 7U

struct spi_gd32vw_config {
  uint32_t regs;
  uint8_t sck_port;
  uint8_t sck_pin;
  uint8_t sck_af;
  uint8_t mosi_port;
  uint8_t mosi_pin;
  uint8_t mosi_af;
  uint8_t miso_port;
  uint8_t miso_pin;
  uint8_t miso_af;
#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
  bool has_dma;
  const struct device *dma_dev;
  uint32_t dma_tx_channel;
  uint32_t dma_tx_slot;
  uint32_t dma_rx_channel;
  uint32_t dma_rx_slot;
#endif
};

struct spi_gd32vw_data {
  struct spi_context ctx;
#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
  struct k_sem dma_tx_sem;
  struct k_sem dma_rx_sem;
  int dma_err;
#endif
};

#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
static uint32_t spi_gd32vw_dummy_tx;
static uint32_t spi_gd32vw_dummy_rx;
#endif

static uint32_t spi_gd32vw_port_base(uint8_t port) {
  switch (port) {
  case SPI_GD32VW_PORT_A:
    return GPIOA;
  case SPI_GD32VW_PORT_B:
    return GPIOB;
  case SPI_GD32VW_PORT_C:
    return GPIOC;
  default:
    return 0U;
  }
}

static void spi_gd32vw_port_clock_enable(uint8_t port) {
  switch (port) {
  case SPI_GD32VW_PORT_A:
    rcu_periph_clock_enable(RCU_GPIOA);
    break;
  case SPI_GD32VW_PORT_B:
    rcu_periph_clock_enable(RCU_GPIOB);
    break;
  case SPI_GD32VW_PORT_C:
    rcu_periph_clock_enable(RCU_GPIOC);
    break;
  default:
    break;
  }
}

static int spi_gd32vw_pin_setup(uint8_t port, uint8_t pin, uint8_t af) {
  uint32_t base = spi_gd32vw_port_base(port);
  uint32_t mask;

  if (base == 0U) {
    return -EINVAL;
  }

  spi_gd32vw_port_clock_enable(port);

  mask = BIT(pin);
  gpio_af_set(base, (uint32_t)af, mask);
  gpio_mode_set(base, GPIO_MODE_AF, GPIO_PUPD_NONE, mask);
  gpio_output_options_set(base, GPIO_OTYPE_PP, GPIO_OSPEED_25MHZ, mask);

  return 0;
}

static int spi_gd32vw_configure(const struct device *dev,
                                const struct spi_config *spi_cfg) {
  struct spi_gd32vw_data *data = dev->data;
  spi_parameter_struct p;
  uint32_t word_size;
  uint32_t pclk;
  uint32_t psc;
  uint32_t mode;

  if (spi_context_configured(&data->ctx, spi_cfg)) {
    return 0;
  }

  if (SPI_OP_MODE_GET(spi_cfg->operation) != SPI_OP_MODE_CONTROLLER) {
    return -ENOTSUP;
  }

  if ((spi_cfg->operation & SPI_LINES_MASK) != SPI_LINES_SINGLE) {
    return -ENOTSUP;
  }

  if ((spi_cfg->operation & SPI_MODE_LOOP) != 0U) {
    return -ENOTSUP;
  }

  word_size = SPI_WORD_SIZE_GET(spi_cfg->operation);
  if ((word_size != 8U) && (word_size != 16U)) {
    return -EINVAL;
  }

  if (spi_cfg->frequency == 0U) {
    return -EINVAL;
  }

  /* CK_APB2 / 2^(psc + 1), pick the fastest clock not above the request. */
  pclk = rcu_clock_freq_get(CK_APB2);
  psc = SPI_GD32VW_PRESCALE_MAX;
  for (uint32_t i = 0U; i <= SPI_GD32VW_PRESCALE_MAX; i++) {
    if ((pclk >> (i + 1U)) <= spi_cfg->frequency) {
      psc = i;
      break;
    }
  }

  if ((pclk >> (psc + 1U)) > spi_cfg->frequency) {
    return -EINVAL;
  }

  mode = spi_cfg->operation & (SPI_MODE_CPOL | SPI_MODE_CPHA);

  spi_disable();

  spi_struct_para_init(&p);
  p.device_mode = SPI_MASTER;
  p.trans_mode = SPI_TRANSMODE_FULLDUPLEX;
  p.frame_size = (word_size == 16U) ? SPI_FRAMESIZE_16BIT : SPI_FRAMESIZE_8BIT;
  p.nss = SPI_NSS_SOFT;
  p.endian = ((spi_cfg->operation & SPI_TRANSFER_LSB) != 0U) ? SPI_ENDIAN_LSB
                                                             : SPI_ENDIAN_MSB;
  switch (mode) {
  case SPI_MODE_CPOL:
    p.clock_polarity_phase = SPI_CK_PL_HIGH_PH_1EDGE;
    break;
  case SPI_MODE_CPHA:
    p.clock_polarity_phase = SPI_CK_PL_LOW_PH_2EDGE;
    break;
  case (SPI_MODE_CPOL | SPI_MODE_CPHA):
    p.clock_polarity_phase = SPI_CK_PL_HIGH_PH_2EDGE;
    break;
  default:
    p.clock_polarity_phase = SPI_CK_PL_LOW_PH_1EDGE;
    break;
  }
  p.prescale = CTL0_PSC(psc);

  spi_init(&p);
  spi_enable();

  data->ctx.config = spi_cfg;

  return 0;
}

static int spi_gd32vw_clear_errors(void) {
  uint32_t stat = SPI_STAT;
  int ret = 0;

  if ((stat & SPI_STAT_RXORERR) != 0U) {
    /* Overrun is cleared by reading DATA followed by STAT. */
    (void)SPI_DATA;
    (void)SPI_STAT;
    ret = -EIO;
  }

  if ((stat & SPI_STAT_CONFERR) != 0U) {
    /* Mode fault is cleared by reading STAT then writing CTL0. */
    uint32_t ctl0 = SPI_CTL0;

    (void)SPI_STAT;
    SPI_CTL0 = ctl0;
    ret = -EIO;
  }

  if ((stat & SPI_STAT_CRCERR) != 0U) {
    spi_crc_error_clear();
    ret = -EIO;
  }

  if ((stat & SPI_STAT_FERR) != 0U) {
    spi_format_error_clear();
    ret = -EIO;
  }

  return ret;
}

static int spi_gd32vw_poll_chunk(const struct device *dev, uint8_t dfs) {
  struct spi_gd32vw_data *data = dev->data;
  struct spi_context *ctx = &data->ctx;

  while (spi_context_tx_on(ctx) || spi_context_rx_on(ctx)) {
    uint16_t tx = 0U;
    uint16_t rx;

    if (spi_context_tx_buf_on(ctx)) {
      if (dfs == 1U) {
        tx = ctx->tx_buf[0];
      } else {
        memcpy(&tx, ctx->tx_buf, sizeof(tx));
      }
    }

    while (spi_flag_get(SPI_FLAG_TBE) == RESET) {
    }
    spi_data_transmit(tx);

    while (spi_flag_get(SPI_FLAG_RBNE) == RESET) {
    }
    rx = spi_data_receive();

    if (spi_context_rx_buf_on(ctx)) {
      if (dfs == 1U) {
        ctx->rx_buf[0] = (uint8_t)rx;
      } else {
        memcpy(ctx->rx_buf, &rx, sizeof(rx));
      }
    }

    spi_context_update_tx(ctx, dfs, 1);
    spi_context_update_rx(ctx, dfs, 1);
  }

  while (spi_flag_get(SPI_FLAG_TRANS) == SET) {
  }

  return spi_gd32vw_clear_errors();
}

#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
static void spi_gd32vw_dma_cb(const struct device *dma_dev, void *user_data,
                              uint32_t channel, int status) {
  const struct device *dev = user_data;
  const struct spi_gd32vw_config *cfg = dev->config;
  struct spi_gd32vw_data *data = dev->data;

  ARG_UNUSED(dma_dev);

  if (status < 0) {
    /* Unblock both waiters; the caller stops the other channel. */
    data->dma_err = status;
    k_sem_give(&data->dma_tx_sem);
    k_sem_give(&data->dma_rx_sem);
    return;
  }

  if (channel == cfg->dma_tx_channel) {
    k_sem_give(&data->dma_tx_sem);
  } else if (channel == cfg->dma_rx_channel) {
    k_sem_give(&data->dma_rx_sem);
  }
}

static int spi_gd32vw_dma_chunk(const struct device *dev, uint8_t dfs) {
  const struct spi_gd32vw_config *cfg = dev->config;
  struct spi_gd32vw_data *data = dev->data;
  struct spi_context *ctx = &data->ctx;
  struct dma_block_config tx_blk = {0};
  struct dma_block_config rx_blk = {0};
  struct dma_config tx_cfg = {0};
  struct dma_config rx_cfg = {0};
  size_t chunk_len = spi_context_max_continuous_chunk(ctx);
  uint32_t data_reg = cfg->regs + 0x0CU;
  int ret;

  if (chunk_len == 0U) {
    return 0;
  }

  if (chunk_len > 0xFFFFU) {
    chunk_len = 0xFFFFU;
  }

  spi_dma_disable(SPI_DMA_TRANSMIT);
  spi_dma_disable(SPI_DMA_RECEIVE);
  (void)spi_gd32vw_clear_errors();

  tx_blk.block_size = (uint32_t)chunk_len;
  tx_blk.dest_address = data_reg;
  tx_blk.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
  if (spi_context_tx_buf_on(ctx)) {
    tx_blk.source_address = (uint32_t)(uintptr_t)ctx->tx_buf;
    tx_blk.source_addr_adj = DMA_ADDR_ADJ_INCREMENT;
  } else {
    tx_blk.source_address = (uint32_t)(uintptr_t)&spi_gd32vw_dummy_tx;
    tx_blk.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
  }
  tx_cfg.dma_slot = cfg->dma_tx_slot;
  tx_cfg.channel_direction = MEMORY_TO_PERIPHERAL;
  tx_cfg.source_data_size = dfs;
  tx_cfg.dest_data_size = dfs;
  tx_cfg.block_count = 1U;
  tx_cfg.head_block = &tx_blk;
  tx_cfg.dma_callback = spi_gd32vw_dma_cb;
  tx_cfg.user_data = (void *)dev;

  rx_blk.block_size = (uint32_t)chunk_len;
  rx_blk.source_address = data_reg;
  rx_blk.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
  if (spi_context_rx_buf_on(ctx)) {
    rx_blk.dest_address = (uint32_t)(uintptr_t)ctx->rx_buf;
    rx_blk.dest_addr_adj = DMA_ADDR_ADJ_INCREMENT;
  } else {
    rx_blk.dest_address = (uint32_t)(uintptr_t)&spi_gd32vw_dummy_rx;
    rx_blk.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
  }
  rx_cfg.dma_slot = cfg->dma_rx_slot;
  rx_cfg.channel_direction = PERIPHERAL_TO_MEMORY;
  rx_cfg.source_data_size = dfs;
  rx_cfg.dest_data_size = dfs;
  rx_cfg.block_count = 1U;
  rx_cfg.head_block = &rx_blk;
  rx_cfg.dma_callback = spi_gd32vw_dma_cb;
  rx_cfg.user_data = (void *)dev;

  ret = dma_config(cfg->dma_dev, cfg->dma_tx_channel, &tx_cfg);
  if (ret < 0) {
    return ret;
  }

  ret = dma_config(cfg->dma_dev, cfg->dma_rx_channel, &rx_cfg);
  if (ret < 0) {
    return ret;
  }

  k_sem_reset(&data->dma_tx_sem);
  k_sem_reset(&data->dma_rx_sem);
  data->dma_err = 0;

  ret = dma_start(cfg->dma_dev, cfg->dma_tx_channel);
  if (ret < 0) {
    return ret;
  }

  ret = dma_start(cfg->dma_dev, cfg->dma_rx_channel);
  if (ret < 0) {
    (void)dma_stop(cfg->dma_dev, cfg->dma_tx_channel);
    return ret;
  }

  /* The DMA channels are armed before the SPI requests are enabled. */
  spi_dma_enable(SPI_DMA_TRANSMIT);
  spi_dma_enable(SPI_DMA_RECEIVE);

  (void)k_sem_take(&data->dma_tx_sem, K_FOREVER);
  (void)k_sem_take(&data->dma_rx_sem, K_FOREVER);

  spi_dma_disable(SPI_DMA_TRANSMIT);
  spi_dma_disable(SPI_DMA_RECEIVE);
  (void)dma_stop(cfg->dma_dev, cfg->dma_tx_channel);
  (void)dma_stop(cfg->dma_dev, cfg->dma_rx_channel);

  if (data->dma_err < 0) {
    return data->dma_err;
  }

  while (spi_flag_get(SPI_FLAG_TRANS) == SET) {
  }

  spi_context_update_tx(ctx, dfs, chunk_len);
  spi_context_update_rx(ctx, dfs, chunk_len);

  return spi_gd32vw_clear_errors();
}
#endif

static int spi_gd32vw_transceive(const struct device *dev,
                                 const struct spi_config *spi_cfg,
                                 const struct spi_buf_set *tx_bufs,
                                 const struct spi_buf_set *rx_bufs) {
  struct spi_gd32vw_data *data = dev->data;
  uint8_t dfs;
  bool cs_on = false;
  int ret = 0;

  if ((spi_cfg->operation & SPI_OP_MODE_PERIPHERAL) != 0U) {
    return -ENOTSUP;
  }

  dfs = (SPI_WORD_SIZE_GET(spi_cfg->operation) == 16U) ? 2U : 1U;

  spi_context_lock(&data->ctx, false, NULL, NULL, spi_cfg);

  ret = spi_gd32vw_configure(dev, spi_cfg);
  if (ret < 0) {
    goto out;
  }

  spi_context_buffers_setup(&data->ctx, tx_bufs, rx_bufs, dfs);

  spi_context_cs_control(&data->ctx, true);
  cs_on = true;

#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
  {
    const struct spi_gd32vw_config *cfg = dev->config;

    if (cfg->has_dma) {
      while (spi_context_tx_on(&data->ctx) || spi_context_rx_on(&data->ctx)) {
        ret = spi_gd32vw_dma_chunk(dev, dfs);
        if (ret < 0) {
          break;
        }
      }
      goto cs_done;
    }
  }
#endif

  ret = spi_gd32vw_poll_chunk(dev, dfs);

#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
cs_done:
#endif
  if (cs_on) {
    spi_context_cs_control(&data->ctx, false);
  }

out:
  spi_context_release(&data->ctx, ret);

  return ret;
}

static int spi_gd32vw_release(const struct device *dev,
                              const struct spi_config *spi_cfg) {
  struct spi_gd32vw_data *data = dev->data;

  ARG_UNUSED(spi_cfg);

  spi_context_unlock_unconditionally(&data->ctx);

  return 0;
}

static DEVICE_API(spi, spi_gd32vw_api) = {
    .transceive = spi_gd32vw_transceive,
    .release = spi_gd32vw_release,
};

static int spi_gd32vw_init(const struct device *dev) {
  const struct spi_gd32vw_config *cfg = dev->config;
  struct spi_gd32vw_data *data = dev->data;
  int ret;

  rcu_periph_clock_enable(RCU_SPI);

  ret = spi_gd32vw_pin_setup(cfg->sck_port, cfg->sck_pin, cfg->sck_af);
  if (ret < 0) {
    return ret;
  }

  ret = spi_gd32vw_pin_setup(cfg->mosi_port, cfg->mosi_pin, cfg->mosi_af);
  if (ret < 0) {
    return ret;
  }

  ret = spi_gd32vw_pin_setup(cfg->miso_port, cfg->miso_pin, cfg->miso_af);
  if (ret < 0) {
    return ret;
  }

  spi_deinit();

#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
  k_sem_init(&data->dma_tx_sem, 0, 1);
  k_sem_init(&data->dma_rx_sem, 0, 1);
  if (cfg->has_dma) {
    if (cfg->dma_tx_channel == cfg->dma_rx_channel) {
      return -EINVAL;
    }
    if (!device_is_ready(cfg->dma_dev)) {
      return -ENODEV;
    }
  }
#endif

  ret = spi_context_cs_configure_all(&data->ctx);
  if (ret < 0) {
    return ret;
  }

  spi_context_unlock_unconditionally(&data->ctx);

  return 0;
}

#if IS_ENABLED(CONFIG_SPI_GD32VW55X_DMA)
#define SPI_GD32VW_DMA_INIT(inst)                                              \
  .has_dma =                                                                   \
      DT_INST_DMAS_HAS_NAME(inst, tx) && DT_INST_DMAS_HAS_NAME(inst, rx),      \
  .dma_dev = COND_CODE_1(DT_INST_DMAS_HAS_NAME(inst, tx),                      \
                         (DEVICE_DT_GET(DT_INST_DMAS_CTLR_BY_NAME(inst, tx))), \
                         (NULL)),                                              \
  .dma_tx_channel =                                                            \
      COND_CODE_1(DT_INST_DMAS_HAS_NAME(inst, tx),                             \
                  (DT_INST_DMAS_CELL_BY_NAME(inst, tx, channel)), (0U)),       \
  .dma_tx_slot =                                                               \
      COND_CODE_1(DT_INST_DMAS_HAS_NAME(inst, tx),                             \
                  (DT_INST_DMAS_CELL_BY_NAME(inst, tx, slot)), (0U)),          \
  .dma_rx_channel =                                                            \
      COND_CODE_1(DT_INST_DMAS_HAS_NAME(inst, rx),                             \
                  (DT_INST_DMAS_CELL_BY_NAME(inst, rx, channel)), (0U)),       \
  .dma_rx_slot =                                                               \
      COND_CODE_1(DT_INST_DMAS_HAS_NAME(inst, rx),                             \
                  (DT_INST_DMAS_CELL_BY_NAME(inst, rx, slot)), (0U)),
#else
#define SPI_GD32VW_DMA_INIT(inst)
#endif

#define SPI_GD32VW_INST(inst)                                                  \
  static const struct spi_gd32vw_config spi_gd32vw_cfg_##inst = {              \
      .regs = DT_INST_REG_ADDR(inst),                                          \
      .sck_port = DT_INST_PROP(inst, sck_port),                                \
      .sck_pin = DT_INST_PROP(inst, sck_pin),                                  \
      .sck_af = DT_INST_PROP(inst, sck_af),                                    \
      .mosi_port = DT_INST_PROP(inst, mosi_port),                              \
      .mosi_pin = DT_INST_PROP(inst, mosi_pin),                                \
      .mosi_af = DT_INST_PROP(inst, mosi_af),                                  \
      .miso_port = DT_INST_PROP(inst, miso_port),                              \
      .miso_pin = DT_INST_PROP(inst, miso_pin),                                \
      .miso_af = DT_INST_PROP(inst, miso_af),                                  \
      SPI_GD32VW_DMA_INIT(inst)};                                              \
  static struct spi_gd32vw_data spi_gd32vw_data_##inst = {                     \
      SPI_CONTEXT_INIT_LOCK(spi_gd32vw_data_##inst, ctx),                      \
      SPI_CONTEXT_INIT_SYNC(spi_gd32vw_data_##inst, ctx),                      \
      SPI_CONTEXT_CS_GPIOS_INITIALIZE(DT_DRV_INST(inst), ctx)};                \
  SPI_DEVICE_DT_INST_DEFINE(inst, spi_gd32vw_init, NULL,                       \
                            &spi_gd32vw_data_##inst, &spi_gd32vw_cfg_##inst,   \
                            POST_KERNEL, CONFIG_SPI_INIT_PRIORITY,             \
                            &spi_gd32vw_api);

DT_INST_FOREACH_STATUS_OKAY(SPI_GD32VW_INST)
