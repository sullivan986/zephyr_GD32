# zephyr_GD32 — GigaDevice GD32VW55x out-of-tree Zephyr module

把 GD32VW553（Nuclei N307 内核）接入 Zephyr 的移植内容集中在
`~/dev/os/zephyr_GD32`，作为 **out-of-tree Zephyr module** 使用。
Zephyr 主仓库与 `west.yml` 不需要修改。

使用本模块的完整示例应用（GD32VW553-IOT-V2 + TMF8829 + ST7789）：
<https://github.com/sullivan986/gd32-zephyr-tmf8829>

## 使用方式

`zephyr/module.yml` 的 `settings` 会把本目录注册为 `soc_root`、
`board_root` 和 `dts_root`，应用只需要：

```cmake
list(APPEND ZEPHYR_EXTRA_MODULES $ENV{HOME}/dev/os/zephyr_GD32)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
```

然后按板子构建：

```sh
west build -p always -b gd32vw553hmq7 <app-dir>
```

## 目录结构

```
zephyr_GD32/
├── zephyr/module.yml           模块声明 + 三个构建根
├── CMakeLists.txt              挂载 vendor HAL 与驱动
├── Kconfig                     驱动开关
├── hal/gd32vw55x/              原厂标准外设库子集
│   ├── include/                gd32vw55x.h、gpio/usart/rcu/dma/spi 头文件
│   │                           nmsis_core.h 为空 shim（本子集不使用 NMSIS）
│   │                           gd32vw55x.h 的 BIT 宏加了 #ifndef 保护
│   ├── source/                 gd32vw55x_{gpio,usart,rcu,dma,spi}.c
│   └── LICENSE.txt             原厂 BSD-3-Clause
├── soc/gd/gd32vw/
│   ├── soc.yml                 family gd_gd32vw / series gd32vw55x / soc gd32vw553
│   ├── Kconfig.soc, Kconfig
│   └── gd32vw55x/
│       ├── Kconfig.soc          SOC_SERIES_GD32VW55X / SOC_GD32VW553
│       ├── Kconfig              selects RISCV, RISCV_HAS_CLIC, ...
│       ├── Kconfig.defconfig*   入口、IRQ 数、CLIC 对齐等
│       ├── entry.S              0x08000000 复位入口
│       ├── init.ld              ROM_START 段
│       ├── soc.c                160 MHz PLL 时钟初始化（IRC16M -> PLLDIG）
│       ├── soc.h, soc_context.h
│       └── soc_irq.S            ECLIC 中断上下文钩子
├── boards/gd/gd32vw553hmq7/     GD32VW553HMQ7 板级定义
├── dts/riscv/gd/gd32vw553.dtsi  SoC 级 devicetree
├── dts/bindings/                自有 compatible 的 binding
└── drivers/
    ├── serial/uart_gd32vw55x.c  USART0/UART1/UART2 轮询 + 中断驱动
    ├── gpio/gpio_gd32vw55x.c    GPIOA/B/C
    ├── dma/dma_gd32vw55x.c      8 通道 DMA 控制器
    └── spi/spi_gd32vw55x.c       SPI0 主机（轮询 / DMA）
```

## 时钟与定时器

- 系统时钟：优先使用板载 40 MHz 晶振 (HXTAL)，经 PLLDIG VCO 960 MHz ->
  480 MHz -> /3 = **160 MHz**；若晶振未起振（无晶振的板子），带超时回退到
  内部 IRC16M (16 MHz x60)，仍然得到 160 MHz。AHB=160 MHz，APB2=160 MHz，
  APB1=80 MHz。启动时同时使能 N307 的 I-Cache（与原厂 `_premain_init()` 一致）。
- 系统定时器：Nuclei `mtime` @ `0xD1000000`，时钟 = CK_SYS / 4 = 40 MHz，
  由 Zephyr 的 `nuclei,systimer` / `riscv,machine-timer` 驱动接管。
- 中断控制器：Nuclei ECLIC @ `0xD2000000`，使用 Zephyr 的
  `nuclei,eclic` / `CLIC` 驱动，116 个中断源。

## 引脚

当前端口使用 `tx-port/tx-pin/tx-af` 和 `rx-port/rx-pin/rx-af` 描述
USART 引脚（与 HC32 port 一致），没有使用 Zephyr pinctrl。

默认板级 `gd32vw553hmq7` 的引脚按萤火工场 GD32VW553-IOT-V2 实际板子
（原理图 SCH20250527 V4）配置：

| 功能 | 引脚 | AF | 说明 |
|------|------|----|------|
| USART0_TX | PB15 | AF8 | 板载 CH340N USB-UART |
| USART0_RX | PA8  | AF2 | 板载 CH340N USB-UART |
| SPI0_SCK  | PA11 | AF0 | 排针 |
| SPI0_MOSI | PA9  | AF0 | 排针 |
| SPI0_MISO | PA10 | AF0 | 排针 |
| LED (D5)  | PB2  | GPIO | 高电平点亮 |
| KEY (K2)  | PB11 | GPIO | 低电平有效，10K 上拉 |
| BOOT0     | PC8  | - | SW1 DIP 拉高进 Bootloader |
| BOOT1     | PB1  | - | 默认 10K 下拉 |
| QSPI FLASH| PA4/PA5/PA6/PA7/PB3/PB4 | - | 板载 QSPI Flash，勿复用 |

SPI 引脚通过 `sck-port/sck-pin/sck-af`、`mosi-*`、`miso-*` 属性描述，
片选通过 `cs-gpios` 由软件控制（`SPI_NSS_SOFT`）；具体外设节点由应用
overlay 定义。

如果实际板子不同，请在应用的 `boards/<board>.overlay` 中覆盖 usart0 的
引脚属性或 LED 节点。

## DMA 与 SPI

- DMA：8 通道，每通道独立中断（`DMA_Channel0_IRQn` = 30 ..
  `DMA_Channel7_IRQn` = 37），devicetree 中 `#dma-cells = <2>`，两个 cell
  依次是通道号和片内外设请求号（`CHCTL.PERIEN`，对应手册表 10-2）。
  驱动实现 Zephyr DMA API 的 `config/start/stop/reload/get_status`，
  支持内存到外设、外设到内存、内存到内存，单块传输（不支持链式块、
  地址递减和 burst）。单数据模式（single data mode）下每来一次请求搬运一个数据项。
- SPI：SPI0 主机，时钟源 APB2=160 MHz，8 位或 16 位帧，所有 CPOL/CPHA
  组合、MSB/LSB 优先，`cs-gpios` 软件片选。默认使用 DMA 搬运数据：
  `CONFIG_SPI_GD32VW55X_DMA=y` 且节点带有 `dmas = <&dma0 3 3>, <&dma0 2 3>`
  （SPI_TX 使用 DMA 通道 3，SPI_RX 使用通道 2，请求号均为 3）时
  同时启动 TX/RX 两条 DMA 通道；否则退化为轮询收发。

## 已实现

- SoC/board 启动、ECLIC 中断、Nuclei 系统定时器
- USART 轮询 console 与 interrupt-driven API
- GPIOA/B/C 输入/输出、上下拉、开漏
- 8 通道 DMA 控制器驱动（单数据模式）
- SPI0 主机驱动（轮询 + DMA）
- 160 MHz 时钟初始化（带超时保护，失败则留在 IRC16M）

## 未实现

- Flash 控制器驱动（devicetree 里只有 `soc-nv-flash` 占位）
- I2C/Timer/ADC/PWM/Wi-Fi/BLE 等外设驱动
- SPI 从机模式、SPI 中断模式、硬件 NSS、多线（Dual/Quad）模式
- DMA 链式传输、突发传输未实现；循环模式已配置 CMEN 但未在硬件上验证
- 外部晶振（HXTAL）时钟源选项
- GPIO 中断（EXTI）
