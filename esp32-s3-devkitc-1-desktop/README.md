# 桌面版载板

桌面版连接 TFT、旋转编码器、麦克风、功放和 I²C 模块，通过共用网关完成语音对话。v1.0 硬件已焊接并投入使用，历次验证结果见验收记录。

| 用途 | 资料 |
| --- | --- |
| 查看或编辑原理图、PCB | [嘉立创 EDA 原生工程](hardware/design/esp32-s3-devkitc-1-demo/esp32-s3-devkitc-1-demo.eprj3) |
| 投板与采购 | [生产资料与工艺参数](hardware/fabrication/README.md) |
| 接线、装配和固定 | [接线与电源](docs/wiring.md)、[装配](docs/assembly.md)、[机械尺寸](docs/mechanical.md)、[引脚表](docs/pinmap.csv) |
| 配置、编译与烧录 | [固件说明](firmware/README.md) |
| 操作与开发 | [使用说明](firmware/docs/usage.md)、[运行设计](firmware/docs/architecture.md)、[开发规则](firmware/docs/development.md) |
| 上电、联调和验证 | [联调流程](docs/bring-up.md)、[整机验收](docs/acceptance.md)、[历史实测](docs/history/v1.0/README.md) |
| 部署语音服务 | [共用网关](../voice-gateway/README.md) |

## 硬件概览

| 项目 | 配置 |
| --- | --- |
| 主控开发板 | YD-ESP32-23，板卡版本 2022-V1.3，ESP32-S3-N16R8 配置 |
| 载板布局 | 下边缘预留天线开口，提供模块接口和安装孔 |
| 主控接口 | 两排 1×22，针距 2.54 mm，中心距 25.4 mm；两侧提供扩展排针 |
| 音频 | INMP441 I²S 录音、MAX98357A I²S 播放，支持麦克风声道及功放增益跳线选择 |
| 外接接口 | SPI TFT、并联 I²C 接口（SHT41 / DS3231）、旋转编码器、外部 5V 电源 |
| 供电 | 外部稳压 5V 或 USB 5V，JP1 连接开发板与系统 5V 电源网络 |

PCB 尺寸、板材、层数、铜厚和表面处理等工艺参数统一记录在 [v1.0 生产记录](hardware/fabrication/README.md#pcb-工艺记录)。

各接口电压、针序和跳线设置以接线文档为准；模块尺寸和安装孔坐标以机械记录为准。

## 实物与渲染图

### 装配运行效果

左侧 TFT 显示时钟，中央为 ESP32-S3 开发板，右侧安装功放、麦克风及通过排线连接的编码器。

![v1.0 实物正面运行效果](docs/images/assembly_v1.0_front.jpg)

### 裸板正反面

上方为顶面，下方为底面，可查看接口丝印、安装孔和下边缘天线开口。

![PCB v1.0 裸板正反面实物](docs/images/pcb_v1.0_bare_board.jpg)

### PCB 顶面渲染图

渲染图用于查看接口位置和丝印。绿色为渲染配色，实际生产采用哑黑阻焊。

![PCB v1.0 顶面渲染图](docs/images/pcb_v1.0_top.png)

### PCB 底面渲染图

![PCB v1.0 底面渲染图](docs/images/pcb_v1.0_bottom.png)

## 硬件文件维护

嘉立创 EDA 的 `.eprj3` 工程索引与同目录的 `sch/`、`pcb/`、`panel/` 一起保存。投板资料集中在 `hardware/fabrication/`，过往交付件通过 Git 提交追溯。外壳与支架 CAD 可随对应装配记录归档。
