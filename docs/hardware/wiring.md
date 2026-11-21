# 便携版接线

本页对应 2026-11-15 版载板。F1、M1 对应开发板 J1，F2、M2 对应开发板 J3。完整网络和引脚功能见[引脚表](pinmap.csv)。

## 外设针序

按 PCB 针号从 1 开始排列。实物插接方向见[装配说明](assembly.md)。

| 位号 | 用途 | 顺序 |
| --- | --- | --- |
| U1 | 1.54 英寸 SPI TFT | GND、3V3、SCK、MOSI、RES、DC、CS、BLK |
| U2 | DS3231 RTC | 3V3、SDA、SCL、NC、GND |
| U3 | SHT41 | 3V3、GND、SCL、SDA |
| J1 | MAX98357A | LRC、BCLK、DIN、GAIN、SD、GND、VIN |
| J2 | INMP441 | GND、3V3、SD、L/R、WS、BCLK |
| SW1、SW2 | 常开按键 | 按键信号、GND |

TFT 模块丝印的 SCL、SDA 分别对应 SPI 的 SCK、MOSI。MAX98357A 的 GAIN 和 INMP441 的 L/R 均接地，L/R 接地选择麦克风左声道。扬声器接功放的 SPK+ 和 SPK−。

## GPIO 分配

| 外设 | 信号与 GPIO |
| --- | --- |
| TFT | SCK 14，MOSI 13，RES 12，DC 11，CS 10，BLK 9 |
| RTC | SCL 8，SDA 18 |
| SHT41 | SCL 7，SDA 6 |
| INMP441 | SD 15，BCLK 16，WS 17 |
| MAX98357A | LRC 21，BCLK 47，DIN 48，SD 39 |
| 开关 | SW1 4，SW2 5 |

将屏幕摆正、TFT 排针朝上时，上方是 SW2（AI），下方是 SW1（屏幕）。固件为两个输入启用上拉，按下时接地。[实物照片](assembly.md#实物照片) · [当前按键操作](../../firmware/README.md)

RTC 和 SHT41 使用独立的 I²C 总线，各自上拉到 3.3 V。上拉由模块或外部电路提供。

## 供电

TFT、RTC、SHT41 和麦克风使用开发板的 3V3。功放 VIN 接开发板的 5V。首次上电使用开发板 USB 单路供电。烧录和查看串口日志时，接开发板上标为 `UART` 的 USB-to-UART 口。两个接口的位置见[开发板侧照片](assembly.md#实物照片)。
