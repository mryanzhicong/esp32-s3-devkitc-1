# 便携版接线

本页对应 2026-11-11 归档的便携版载板，配套开发板为 ESP32-S3-DevKitC-1 v1.1，计划使用 N32R16V。F1、M1 对应开发板 J1，F2、F3、M2 对应 J3。[完整引脚表](pinmap.csv) · [乐鑫开发板针表](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s3/esp32-s3-devkitc-1/user_guide_v1.1.html#header-block)

## 外设针序

下表按 CAD 针号从 1 开始排列。接线前核对板上丝印、焊盘 1 脚和模块实际针序。J9 为两排三针，底面插接方向见[装配说明](assembly.md)。

| 位号 | 用途 | 逐针顺序 |
| --- | --- | --- |
| U1 | DS3231 RTC | 1 SCL，2 SDA，3 3V3，4 GND |
| U2 | SHT41 | 1 3V3，2 GND，3 SCL，4 SDA |
| J4 | SPI TFT（选装） | 1 GND，2 3V3，3 SCK，4 MOSI，5 RES，6 DC，7 CS，8 BLK |
| J8 | MAX98357A（选装） | 1 LRC，2 BCLK，3 DIN，4 GAIN（接 GND），5 SD，6 GND，7 5V |
| J9 | INMP441（选装） | 1 GND，2 3V3，3 SD，4 L/R（接 GND），5 WS，6 BCLK |

J4 丝印的 `SCL` 和 `SDA` 对应 SPI 时钟和 MOSI。屏幕模块的 BLK 须支持逻辑电平控制。

J9 的 L/R 接地选择左声道。扬声器接功放模块的 SPK+ 和 SPK−。

## GPIO 分配

| 外设 | 信号与 GPIO |
| --- | --- |
| RTC | SCL 9，SDA 10 |
| SHT41 | SCL 17，SDA 18 |
| TFT | SCK 16，MOSI 15，RES 7，DC 6，CS 5，BLK 4 |
| MAX98357A | LRC 11，BCLK 12，DIN 13，SD 14 |
| INMP441 | SD 41，WS 40，BCLK 39 |

原理图的 SHT41 文字注释将 SCL 和 SDA 的 GPIO 编号写反。原理图连线和 PCB 网络一致，接线和固件配置采用 `SHT_SCL → GPIO17`、`SHT_SDA → GPIO18`。

RTC 和 SHT41 使用两条独立 I²C 总线。每条总线分别上拉到 3.3 V，上拉由对应模块或外部电路提供。

N32R16V 的 GPIO35、36、37 由模块内部存储使用，扩展排针上的对应脚位留空。v1.1 开发板的板载 RGB 使用 GPIO38。[乐鑫开发板说明](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s3/esp32-s3-devkitc-1/user_guide_v1.1.html)

## 供电

载板 3V3 由开发板 3V3 引脚提供。J8 的 5V 与开发板 5V 引脚相连。首次上电使用 USB 单路供电。[官方供电方式](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s3/esp32-s3-devkitc-1/user_guide_v1.1.html#power-supply-options)
