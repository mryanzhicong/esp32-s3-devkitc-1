# 便携版载板

便携版计划使用官方 ESP32-S3-DevKitC-1-N32R16V，连接 SHT41 和 DS3231，通过设备热点上的网页操作。

载板尺寸为长 70 mm × 宽 39 mm，另提供可选装的 TFT、麦克风和功放接口。

| 用途 | 资料 |
| --- | --- |
| 查看或编辑原理图、PCB | [嘉立创 EDA 原生工程](hardware/design/esp32-s3-devkitc-1/ESP32-S3-DevKitC-1.eprj3) |
| 投板与采购 | [生产资料与工艺参数](hardware/fabrication/README.md) |
| 接线、装配和固定 | [接线与电源](docs/wiring.md)、[装配](docs/assembly.md)、[机械尺寸](docs/mechanical.md)、[引脚表](docs/pinmap.csv) |
| 配置、编译与烧录 | [便携版固件说明](firmware/README.md) |
| 上电、联调和验证 | [联调流程](docs/bring-up.md)、[整机验收](docs/acceptance.md) |

## PCB 正反面

![便携版 PCB 顶面](docs/images/top.png)

![便携版 PCB 底面](docs/images/bottom.png)
