# ESP32-S3 桌面语音设备

基于 ESP32-S3-N16R8 的桌面语音设备，集成 TFT 显示、INMP441 麦克风、MAX98357A 功放和旋转编码器，并提供 I²C 传感器接口。设备通过服务器网关完成语音识别、大模型对话和语音合成。

当前硬件为 **v1.0 生产版本，已完成焊接并投入使用，全部验收项目通过**。本仓库保存实际生产使用的硬件设计、生产资料、ESP-IDF 固件和服务器语音网关。

## 实物效果

![v1.0 实物运行效果](docs/images/assembly_v1.0_front.jpg)

左侧 TFT 显示时钟，中央为 ESP32-S3 开发板，右侧为功放、麦克风及通过排线连接的编码器。

![v1.0 裸板正反面](docs/images/pcb_v1.0_bare_board.jpg)

裸板照片上方为顶面，下方为底面；采用哑黑阻焊、白色丝印，下边缘预留天线开口。PCB 渲染图见 [硬件说明](hardware/README.md)。

## 硬件配置

| 部分 | 配置 |
| --- | --- |
| 主控 | YD-ESP32-23 开发板，板卡版本 2022-V1.3，ESP32-S3-N16R8 配置，两排 22 针接口 |
| 显示 | SPI TFT，支持时钟界面显示 |
| 录音 | INMP441 I²S 麦克风，跳线选择左/右声道 |
| 播放 | MAX98357A I²S 功放，跳线选择增益，GPIO 控制使能 |
| 输入 | 外接旋转编码器，支持旋转和按压 |
| 传感器接口 | J6/J7 并联 I²C 接口，可接 SHT41 等模块 |
| 供电 | 外部稳压 5V 或 USB 5V，JP1 连接开发板与系统 5V 电源网络 |
| PCB | 130 × 66 mm，FR-4 双层，1.6 mm 板厚，外层铜厚 1 oz，有铅喷锡 |

GPIO、接口针序、供电路径和跳线设置见 [接线与电源](docs/wiring.md)，完整生产参数见 [v1.0 生产记录](hardware/fabrication/v1.0/README.md)。

## 设备固件

固件基于 ESP-IDF 6.1，包含 TFT 界面和时钟、编码器操作、SHT41 温湿度采集、I²S 录音与播放、Wi-Fi 手机配网、NTP 校时、天气缓存、资源监控及 HTTP/WS 语音对话。

源码和完整构建配置位于 `firmware/`，构建、烧录及本机网关配置见 [固件说明](firmware/README.md)。

## 语音网关

```text
设备录音 → STT 语音识别 → LLM 生成回答 → TTS 语音合成 → 设备播放
```

网关使用 Python 3.11+、FastAPI 和 Uvicorn，通过配置选择 HTTP 或 WebSocket 模式，一次启用一种模式：

- HTTP：上传完整 WAV，返回回复 WAV；支持语音和文字请求。
- WebSocket：上传 PCM 音频，流式生成并返回语音；通过累计 ACK 控制发送窗口、确认音频消费完成。

网关包含设备令牌认证、会话历史、并发和频率限制、超时及异常清理。会话历史保存在进程内存，服务重启后清空。

配置模板、启动方式、Linux 部署及接口测试见 [网关说明](gateway/README.md)。

## 目录结构

```text
esp32-s3-devkitc-1-demo/
├── hardware/
│   ├── design/                 # 嘉立创 EDA 专业版原理图、PCB 原生工程
│   ├── fabrication/v1.0/       # 生产 Gerber、BOM、原理图 PDF、DFM 报告
│   └── docs/                   # 现版引脚表、机械尺寸及历史资料
│       ├── pinmap.csv          # 完整引脚表
│       ├── mechanical.md       # 当前机械尺寸、孔位记录
│       └── history/v1.0/       # 历史实测、检查及来源记录
├── firmware/                   # ESP-IDF 6.1 固件、分区表及构建配置
├── gateway/                    # Python 语音网关、测试和部署模板
└── docs/
    ├── architecture.md         # 系统架构概述
    ├── wiring.md               # GPIO、接口针序、供电和跳线
    ├── assembly.md             # 装配说明与实物照片
    ├── protocol.md             # 设备与网关协议导航
    ├── bring-up.md             # 复刻、上电和联调流程
    ├── acceptance.md           # 整机验收结果
    └── images/                 # 裸板、装配实拍及 PCB 渲染图
```

## 资料导航

| 用途 | 入口 |
| --- | --- |
| 查看或编辑硬件设计 | [硬件说明](hardware/README.md)、[原生工程入口](hardware/design/esp32-s3-devkitc-1-demo/esp32-s3-devkitc-1-demo.eprj3) |
| 查看生产资料与工艺 | [v1.0 生产记录](hardware/fabrication/v1.0/README.md) |
| 接线或配置 GPIO | [接线与电源](docs/wiring.md)、[完整引脚表](hardware/docs/pinmap.csv) |
| 装配与机械尺寸 | [装配说明](docs/assembly.md)、[机械记录](hardware/docs/mechanical.md) |
| 部署语音网关 | [网关说明](gateway/README.md) |
| 构建与烧录固件 | [固件说明](firmware/README.md) |
| 复刻与联调 | [上电与联调流程](docs/bring-up.md) |
| 查看测试结果 | [整机验收记录](docs/acceptance.md) |

装配、供电、启动与网络、TFT、I²C/传感器、编码器、录音与播放、模型链路、异常恢复及 WS 播放验收均已通过。后续可补充软件版本及测量详情，以及按需归档外壳或支架工程。
