# 便携版载板

2026-11-15 版载板尺寸为 **43 × 70 mm**，配套 ESP32-S3-DevKitC-1 v1.1，支持 1.54 英寸 SPI TFT、DS3231、SHT41、INMP441、MAX98357A 和两个外部按键。

| 用途 | 资料 |
| --- | --- |
| 查看或编辑原理图、PCB | [嘉立创 EDA 原生工程](hardware/design/esp32-s3-devkitc-1/ESP32-S3-DevKitC-1.eprj3) |
| 投板 | [生产资料](hardware/fabrication/README.md) |
| 接线与装配 | [接线与电源](docs/wiring.md)、[装配](docs/assembly.md)、[机械尺寸](docs/mechanical.md)、[引脚表](docs/pinmap.csv) |
| 上电与验证 | [首次上电](docs/bring-up.md)、[整机验收](docs/acceptance.md) |

[现有便携版固件](firmware/README.md)使用上一版的 GPIO 分配和 0.96 英寸屏幕配置。新版载板的固件适配待验证，接线以本页链接的新版引脚表为准。

## PCB 正反面

![便携版 PCB 顶面](docs/images/top.png)

![便携版 PCB 底面](docs/images/bottom.png)
