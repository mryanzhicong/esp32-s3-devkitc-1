# 便携版载板

2026-11-15 版载板配套 ESP32-S3-DevKitC-1 v1.1，通过共用网关完成语音对话。实物装配见[照片与安装方向](docs/hardware/assembly.md#实物照片)，上电和联调结果见[整机验收](docs/testing/acceptance.md)。

| 用途 | 资料 |
| --- | --- |
| 查看或编辑原理图、PCB | [嘉立创 EDA 原生工程](hardware/design/esp32-s3-devkitc-1-portable/esp32-s3-devkitc-1-portable.eprj3) |
| 投板与采购 | [生产资料与工艺记录](hardware/fabrication/README.md)、[模块和连接件](docs/hardware/assembly.md#模块和连接件) |
| 接线、装配和固定 | [接线与电源](docs/hardware/wiring.md)、[装配](docs/hardware/assembly.md)、[机械尺寸](docs/hardware/mechanical.md)、[引脚表](docs/hardware/pinmap.csv) |
| 配置、编译与烧录 | [便携版固件说明](firmware/README.md)、[手机管理页改版方案](docs/00-ui/web-ui-redesign.md)、[TFT 界面改版方案](docs/00-ui/tft-ui-redesign.md) |
| 上电、联调和验证 | [首次上电](docs/testing/bring-up.md)、[整机验收](docs/testing/acceptance.md) |
| 部署语音服务 | [共用网关](voice-gateway/README.md) |

便携版固件已按本版引脚、240 × 240 TFT 和两个独立按键配置。样机已点亮表盘，并完成按键发起的 WebSocket v2 语音对话。

根目录的 `firmware/`、`hardware/`、`simulator/` 和 `docs/` 分别存放固件、硬件、屏幕模拟器与手机网页预览、[项目文档](docs/README.md)。`voice-gateway/` 存放语音网关。开发计划见[路线图](docs/roadmap/README.md)，桌面版见[拆分前备份](https://github.com/mryanzhicong/esp32-s3-devkitc-1/tree/backup/pre-portable-restructure)。

## 硬件概览

| 项目 | 配置 |
| --- | --- |
| 主控开发板 | ESP32-S3-DevKitC-1 v1.1，固件目标为 N32R16V |
| 载板布局 | 开发板天线外伸，屏幕、传感器、麦克风和按键装在底面，功放装在顶面 |
| 主控接口 | 两排 1×22，针距 2.54 mm，中心距 22.86 mm，两侧各一排扩展 |
| 显示与输入 | 1.54 英寸 SPI TFT、两个常开按键 |
| 传感器与音频 | SHT41、DS3231、INMP441 录音、MAX98357A 播放 |
| 供电 | 开发板 USB 供电，外设使用 3V3，功放使用 5V |

板框、钻孔及制板参数见[生产记录](hardware/fabrication/README.md#pcb-工艺记录)，装配尺寸见[机械尺寸](docs/hardware/mechanical.md)。

## 组装实物

<img src="docs/hardware/images/assembled-display.jpg" alt="便携版样机的 TFT 表盘、麦克风、SHT41 和两颗按键" width="360">

[载板顶面与底面、开发板和 UART 接口](docs/hardware/assembly.md#实物照片)

## PCB 渲染图

| PCB 顶面 | PCB 底面 |
| :---: | :---: |
| <img src="docs/hardware/images/top.png" alt="便携版 PCB 顶面" width="300"> | <img src="docs/hardware/images/bottom.png" alt="便携版 PCB 底面" width="300"> |

## 硬件文件维护

嘉立创 EDA 的 `.eprj3` 工程索引与同目录的 `sch/`、`pcb/`、`panel/` 一起保存。生产资料归入 `hardware/fabrication/`，过往交付件通过 Git 提交追溯。
