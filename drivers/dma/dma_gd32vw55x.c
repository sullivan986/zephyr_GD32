/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * GigaDevice GD32VW55x DMA controller driver.
 *
 * The controller has eight channels sharing one interrupt per channel. Each
 * channel moves one contiguous block and is triggered either by software
 * (memory-to-memory) or by one of the eight peripheral request lines selected
 * through DMA_CHxCTL.PERIEN. The vendor firmware library is used for register
 * setup; this file provides the Zephyr DMA API on top of it.
 *
 * Chained blocks, address decrement, gather/scatter and burst transfers are not
 * implemented. Single-data mode is used, which transfers one item per request.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/dma.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <gd32vw55x_dma.h>
#include <soc.h>

#define DT_DRV_COMPAT gd_gd32vw55x_dma

#define DMA_GD32VW_MAX_CHANNELS 8U
#define DMA_GD32VW_MAX_SLOT 7U

struct dma_gd32vw_config {
  uint32_t reg;
  uint8_t channels;
  void (*irq_config)(void);
};

struct dma_gd32vw_chan {
  dma_callback_t callback;
  void *user_data;
  uint32_t direction;
  uint32_t data_width;
  bool half_en;
  bool err_en;
  bool cyclic;
  bool busy;
};

struct dma_gd32vw_data {
  struct dma_gd32vw_chan chan[DMA_GD32VW_MAX_CHANNELS];
};

static uint32_t dma_gd32vw_memory_width(uint32_t size) {
  switch (size) {
  case 1U:
    return DMA_MEMORY_WIDTH_8BIT;
  case 2U:
    return DMA_MEMORY_WIDTH_16BIT;
  case 4U:
    return DMA_MEMORY_WIDTH_32BIT;
  default:
    return 0U;
  }
}

static uint32_t dma_gd32vw_periph_width(uint32_t size) {
  switch (size) {
  case 1U:
    return DMA_PERIPH_WIDTH_8BIT;
  case 2U:
    return DMA_PERIPH_WIDTH_16BIT;
  case 4U:
    return DMA_PERIPH_WIDTH_32BIT;
  default:
    return 0U;
  }
}

static bool dma_gd32vw_valid_width(uint32_t size) {
  return (size == 1U) || (size == 2U) || (size == 4U);
}

static int dma_gd32vw_config(const struct device *dev, uint32_t channel,
                             struct dma_config *dma_cfg) {
  const struct dma_gd32vw_config *cfg = dev->config;
  struct dma_gd32vw_data *data = dev->data;
  const struct dma_block_config *blk;
  struct dma_gd32vw_chan *chan;
  dma_single_data_parameter_struct p;
  dma_channel_enum ch;
  uint32_t periph_addr;
  uint32_t memory_addr;
  uint32_t periph_size;
  uint32_t memory_size;
  uint32_t direction;
  bool periph_inc;
  bool memory_inc;

  if (channel >= cfg->channels) {
    return -EINVAL;
  }

  if ((dma_cfg->head_block == NULL) || (dma_cfg->block_count > 1U)) {
    return -ENOTSUP;
  }

  blk = dma_cfg->head_block;

  if ((blk->source_gather_en != 0U) || (blk->dest_scatter_en != 0U)) {
    return -ENOTSUP;
  }

  if ((blk->source_addr_adj == DMA_ADDR_ADJ_DECREMENT) ||
      (blk->dest_addr_adj == DMA_ADDR_ADJ_DECREMENT)) {
    return -ENOTSUP;
  }

  if (((blk->source_addr_adj != DMA_ADDR_ADJ_INCREMENT) &&
       (blk->source_addr_adj != DMA_ADDR_ADJ_NO_CHANGE)) ||
      ((blk->dest_addr_adj != DMA_ADDR_ADJ_INCREMENT) &&
       (blk->dest_addr_adj != DMA_ADDR_ADJ_NO_CHANGE))) {
    return -ENOTSUP;
  }

  if (!dma_gd32vw_valid_width(dma_cfg->source_data_size) ||
      !dma_gd32vw_valid_width(dma_cfg->dest_data_size)) {
    return -EINVAL;
  }

  if ((blk->block_size == 0U) || (blk->block_size > DMA_CHXCNT_CNT)) {
    return -EINVAL;
  }

  if (dma_cfg->channel_priority > 3U) {
    return -EINVAL;
  }

  if (dma_cfg->channel_direction > PERIPHERAL_TO_MEMORY) {
    return -ENOTSUP;
  }

  if ((dma_cfg->channel_direction != MEMORY_TO_MEMORY) &&
      (dma_cfg->dma_slot > DMA_GD32VW_MAX_SLOT)) {
    return -EINVAL;
  }

  switch (dma_cfg->channel_direction) {
  case MEMORY_TO_PERIPHERAL:
    direction = DMA_MEMORY_TO_PERIPH;
    memory_addr = blk->source_address;
    memory_size = dma_cfg->source_data_size;
    memory_inc = (blk->source_addr_adj == DMA_ADDR_ADJ_INCREMENT);
    periph_addr = blk->dest_address;
    periph_size = dma_cfg->dest_data_size;
    periph_inc = (blk->dest_addr_adj == DMA_ADDR_ADJ_INCREMENT);
    break;
  case PERIPHERAL_TO_MEMORY:
    direction = DMA_PERIPH_TO_MEMORY;
    periph_addr = blk->source_address;
    periph_size = dma_cfg->source_data_size;
    periph_inc = (blk->source_addr_adj == DMA_ADDR_ADJ_INCREMENT);
    memory_addr = blk->dest_address;
    memory_size = dma_cfg->dest_data_size;
    memory_inc = (blk->dest_addr_adj == DMA_ADDR_ADJ_INCREMENT);
    break;
  default:
    /* MEMORY_TO_MEMORY: PADDR is the source, M0ADDR the destination. */
    direction = DMA_MEMORY_TO_MEMORY;
    periph_addr = blk->source_address;
    periph_size = dma_cfg->source_data_size;
    periph_inc = (blk->source_addr_adj == DMA_ADDR_ADJ_INCREMENT);
    memory_addr = blk->dest_address;
    memory_size = dma_cfg->dest_data_size;
    memory_inc = (blk->dest_addr_adj == DMA_ADDR_ADJ_INCREMENT);
    break;
  }

  ch = (dma_channel_enum)channel;
  chan = &data->chan[channel];

  dma_deinit(ch);

  dma_single_data_para_struct_init(&p);
  p.periph_addr = periph_addr;
  p.periph_inc =
      periph_inc ? DMA_PERIPH_INCREASE_ENABLE : DMA_PERIPH_INCREASE_DISABLE;
  p.memory0_addr = memory_addr;
  p.memory_inc =
      memory_inc ? DMA_MEMORY_INCREASE_ENABLE : DMA_MEMORY_INCREASE_DISABLE;
  p.periph_memory_width = 0U;
  p.circular_mode = (dma_cfg->cyclic != 0U) ? DMA_CIRCULAR_MODE_ENABLE
                                            : DMA_CIRCULAR_MODE_DISABLE;
  p.direction = direction;
  p.number = blk->block_size;
  p.priority = CHCTL_PRIO(dma_cfg->channel_priority);
  dma_single_data_mode_init(ch, &p);

  /* The single-mode helper programs one width for both sides. */
  dma_periph_width_config(ch, dma_gd32vw_periph_width(periph_size));
  dma_memory_width_config(ch, dma_gd32vw_memory_width(memory_size));

  if (dma_cfg->channel_direction != MEMORY_TO_MEMORY) {
    dma_channel_subperipheral_select(ch,
                                     (dma_subperipheral_enum)dma_cfg->dma_slot);
  }

  chan->callback = dma_cfg->dma_callback;
  chan->user_data = dma_cfg->user_data;
  chan->direction = dma_cfg->channel_direction;
  chan->data_width = (dma_cfg->source_data_size > dma_cfg->dest_data_size)
                         ? dma_cfg->source_data_size
                         : dma_cfg->dest_data_size;
  chan->half_en = (dma_cfg->half_complete_callback_en != 0U);
  chan->err_en = (dma_cfg->error_callback_dis == 0U);
  chan->cyclic = (dma_cfg->cyclic != 0U);
  chan->busy = false;

  return 0;
}

static int dma_gd32vw_reload(const struct device *dev, uint32_t channel,
                             uint32_t src, uint32_t dst, size_t size) {
  const struct dma_gd32vw_config *cfg = dev->config;
  struct dma_gd32vw_data *data = dev->data;
  struct dma_gd32vw_chan *chan;
  dma_channel_enum ch;

  if (channel >= cfg->channels) {
    return -EINVAL;
  }

  if ((size == 0U) || (size > DMA_CHXCNT_CNT)) {
    return -EINVAL;
  }

  chan = &data->chan[channel];
  if (chan->busy) {
    return -EBUSY;
  }

  ch = (dma_channel_enum)channel;
  dma_channel_disable(ch);
  dma_transfer_number_config(ch, (uint32_t)size);

  if (chan->direction == MEMORY_TO_PERIPHERAL) {
    dma_memory_address_config(ch, DMA_MEMORY_0, src);
    dma_periph_address_config(ch, dst);
  } else {
    dma_periph_address_config(ch, src);
    dma_memory_address_config(ch, DMA_MEMORY_0, dst);
  }

  return 0;
}

static int dma_gd32vw_start(const struct device *dev, uint32_t channel) {
  const struct dma_gd32vw_config *cfg = dev->config;
  struct dma_gd32vw_data *data = dev->data;
  struct dma_gd32vw_chan *chan;
  dma_channel_enum ch;

  if (channel >= cfg->channels) {
    return -EINVAL;
  }

  chan = &data->chan[channel];
  if (chan->busy) {
    return 0;
  }

  ch = (dma_channel_enum)channel;

  dma_flag_clear(ch, DMA_FLAG_FTF | DMA_FLAG_HTF | DMA_FLAG_TAE | DMA_FLAG_SDE |
                         DMA_FLAG_FEE);
  /*
   * SDEIF and FEEIF are non-fatal exceptions in single data mode: the manual
   * states the transfer continues and data stays correct. Only the transfer
   * error interrupt is enabled, so a FIFO exception cannot abort a transfer.
   */
  dma_interrupt_enable(ch, DMA_INT_FTF | DMA_INT_TAE);
  if (chan->half_en) {
    dma_interrupt_enable(ch, DMA_INT_HTF);
  }

  chan->busy = true;
  dma_channel_enable(ch);

  return 0;
}

static int dma_gd32vw_stop(const struct device *dev, uint32_t channel) {
  const struct dma_gd32vw_config *cfg = dev->config;
  struct dma_gd32vw_data *data = dev->data;
  dma_channel_enum ch;

  if (channel >= cfg->channels) {
    return -EINVAL;
  }

  ch = (dma_channel_enum)channel;

  dma_interrupt_disable(ch,
                        DMA_INT_FTF | DMA_INT_HTF | DMA_INT_TAE | DMA_INT_SDE);
  dma_interrupt_disable(ch, DMA_INT_FEE);
  dma_channel_disable(ch);
  dma_flag_clear(ch, DMA_FLAG_FTF | DMA_FLAG_HTF | DMA_FLAG_TAE | DMA_FLAG_SDE |
                         DMA_FLAG_FEE);
  data->chan[channel].busy = false;

  return 0;
}

static int dma_gd32vw_get_status(const struct device *dev, uint32_t channel,
                                 struct dma_status *status) {
  const struct dma_gd32vw_config *cfg = dev->config;
  struct dma_gd32vw_data *data = dev->data;
  uint32_t remaining;

  if (channel >= cfg->channels) {
    return -EINVAL;
  }

  remaining = dma_transfer_number_get((dma_channel_enum)channel);

  status->dir = (enum dma_channel_direction)data->chan[channel].direction;
  status->busy = data->chan[channel].busy;
  status->pending_length = remaining * data->chan[channel].data_width;
  status->free = 0U;
  status->write_position = 0U;
  status->read_position = 0U;
  status->total_copied = 0U;

  return 0;
}

static void dma_gd32vw_isr(const struct device *dev) {
  const struct dma_gd32vw_config *cfg = dev->config;
  struct dma_gd32vw_data *data = dev->data;

  for (uint32_t i = 0U; i < cfg->channels; i++) {
    struct dma_gd32vw_chan *chan = &data->chan[i];
    dma_channel_enum ch = (dma_channel_enum)i;
    bool err;
    bool ftf;
    bool htf;

    err = (dma_flag_get(ch, DMA_FLAG_TAE) == SET);
    ftf = (dma_flag_get(ch, DMA_FLAG_FTF) == SET);
    htf = (dma_flag_get(ch, DMA_FLAG_HTF) == SET);

    if (!err && !ftf && !htf) {
      continue;
    }

    if (!chan->busy) {
      dma_flag_clear(ch, DMA_FLAG_FTF | DMA_FLAG_HTF | DMA_FLAG_TAE |
                             DMA_FLAG_SDE | DMA_FLAG_FEE);
      continue;
    }

    if (!err && !ftf) {
      if (htf) {
        dma_flag_clear(ch, DMA_FLAG_HTF);
        if (chan->half_en && (chan->callback != NULL)) {
          chan->callback(dev, chan->user_data, i, DMA_STATUS_HALF_COMPLETE);
        }
      }
      continue;
    }

    dma_flag_clear(ch, DMA_FLAG_FTF | DMA_FLAG_HTF | DMA_FLAG_TAE |
                           DMA_FLAG_SDE | DMA_FLAG_FEE);
    if (!chan->cyclic) {
      dma_channel_disable(ch);
      chan->busy = false;
    }

    if (chan->callback != NULL) {
      if (err) {
        if (chan->err_en) {
          chan->callback(dev, chan->user_data, i, -EIO);
        }
      } else {
        chan->callback(dev, chan->user_data, i, DMA_STATUS_COMPLETE);
      }
    }
  }
}

static DEVICE_API(dma, dma_gd32vw_api) = {
    .config = dma_gd32vw_config,
    .reload = dma_gd32vw_reload,
    .start = dma_gd32vw_start,
    .stop = dma_gd32vw_stop,
    .get_status = dma_gd32vw_get_status,
};

static int dma_gd32vw_init(const struct device *dev) {
  const struct dma_gd32vw_config *cfg = dev->config;

  rcu_periph_clock_enable(RCU_DMA);

  for (uint32_t i = 0U; i < cfg->channels; i++) {
    dma_channel_enum ch = (dma_channel_enum)i;

    dma_interrupt_disable(ch, DMA_INT_FTF | DMA_INT_HTF | DMA_INT_TAE |
                                  DMA_INT_SDE);
    dma_deinit(ch);
  }

  cfg->irq_config();

  return 0;
}

#define DMA_GD32VW_IRQ_CONNECT(n, inst)                                        \
  IRQ_CONNECT(DT_INST_IRQ_BY_IDX(inst, n, irq),                                \
              DT_INST_IRQ_BY_IDX(inst, n, priority), dma_gd32vw_isr,           \
              DEVICE_DT_INST_GET(inst), 0);                                    \
  irq_enable(DT_INST_IRQ_BY_IDX(inst, n, irq));

#define DMA_GD32VW_IRQ_ALL(inst, n) LISTIFY(n, DMA_GD32VW_IRQ_CONNECT, (), inst)

#define DMA_GD32VW_INST(inst)                                                  \
  static void dma_gd32vw_irq_config_##inst(void) {                             \
    DMA_GD32VW_IRQ_ALL(inst, DT_NUM_IRQS(DT_DRV_INST(inst)));                  \
  }                                                                            \
  static const struct dma_gd32vw_config dma_gd32vw_cfg_##inst = {              \
      .reg = DT_INST_REG_ADDR(inst),                                           \
      .channels = DT_INST_PROP(inst, dma_channels),                            \
      .irq_config = dma_gd32vw_irq_config_##inst,                              \
  };                                                                           \
  static struct dma_gd32vw_data dma_gd32vw_data_##inst;                        \
  DEVICE_DT_INST_DEFINE(inst, dma_gd32vw_init, NULL, &dma_gd32vw_data_##inst,  \
                        &dma_gd32vw_cfg_##inst, POST_KERNEL,                   \
                        CONFIG_DMA_INIT_PRIORITY, &dma_gd32vw_api);

DT_INST_FOREACH_STATUS_OKAY(DMA_GD32VW_INST)
