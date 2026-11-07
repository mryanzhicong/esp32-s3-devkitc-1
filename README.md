# ESP32-S3 桌面语音设备

基于 ESP32-S3-N16R8 的桌面语音设备，集成 TFT 显示、INMP441 麦克风、MAX98357A 功放和旋转编码器，并提供 I²C 传感器接口。设备通过服务器网关完成语音识别、大模型对话和语音合成。

当前硬件为 **v1.0 生产版本，已完成焊接并投入使用，全部验收项目通过**。本仓库保存实际生产使用的硬件设计、生产资料、ESP-IDF 固件和服务器语音网关。

## 实物效果

![v1.0 实物运行效果](hardware/docs/images/assembly_v1.0_front.jpg)

左侧 TFT 显示时钟，中央为 ESP32-S3 开发板，右侧为功放、麦克风及通过排线连接的编码器。

![v1.0 裸板正反面](hardware/docs/images/pcb_v1.0_bare_board.jpg)

裸板照片上方为顶面，下方为底面；采用哑黑阻焊、白色丝印，下边缘预留天线开口。PCB 渲染图见 [硬件说明](hardware/README.md)。

## 硬件配置

| 部分 | 配置 |
| --- | --- |
| 主控 | YD-ESP32-23 开发板，板卡版本 2022-V1.3，ESP32-S3-N16R8 配置，两排 22 针接口 |
| 显示 | SPI TFT，支持时钟界面显示 |
| 录音 | INMP441 I²S 麦克风，跳线选择左/右声道 |
| 播放 | MAX98357A I²S 功放，跳线选择增益，GPIO 控制使能 |
| 输入 | 外接旋转编码器，支持旋转和按压 |
| 传感器接口 | J6/J7 并联 I²C 接口，可接 SHT41、DS3231 等模块 |
| 供电 | 外部稳压 5V 或 USB 5V，JP1 连接开发板与系统 5V 电源网络 |
| PCB | 130 × 66 mm，FR-4 双层，1.6 mm 板厚，外层铜厚 1 oz，有铅喷锡 |

GPIO、接口针序、供电路径和跳线设置见 [接线与电源](hardware/docs/wiring.md)，完整生产参数见 [v1.0 生产记录](hardware/fabrication/v1.0/README.md)。

## 设备固件

固件基于 ESP-IDF 6.1，包含 TFT 界面和时钟、编码器操作、SHT41 温湿度采集、DS3231 RTC 时间保持、I²S 录音与播放、Wi-Fi 手机配网、NTP 校时、天气缓存、资源监控及 HTTP/WS 语音对话。

源码和完整构建配置位于 `firmware/`，构建、烧录及本机网关配置见 [固件说明](firmware/README.md)。

固件重构已进行构建检查，上板功能复测单独记录，见[验收记录](docs/acceptance.md#固件重构后的复测)。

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
esp32-s3-devkitc-1/
├── hardware/
│   ├── README.md               # 硬件资料入口
│   ├── design/                 # 原理图和 PCB 原生工程
│   ├── fabrication/v1.0/       # Gerber、BOM、原理图 PDF、DFM
│   └── docs/
│       ├── wiring.md           # 接线、电源和跳线
│       ├── assembly.md         # 装配说明
│       ├── mechanical.md       # 机械尺寸和孔位
│       ├── pinmap.csv          # 完整引脚表
│       ├── images/             # 硬件实拍和渲染图
│       └── history/v1.0/       # 历史实测与检查资料
├── firmware/
│   ├── README.md               # 配置、构建和烧录
│   ├── AGENTS.md               # 固件修改约定
│   ├── main/                   # ESP-IDF 固件源码
│   └── docs/
│       ├── architecture.md     # 模块、调度和资源设计
│       ├── development.md      # 开发与适配规则
│       └── usage.md            # 设备操作和状态界面
├── gateway/                    # 网关源码、部署及接口说明
└── docs/
    ├── README.md               # 文档总导航与维护约定
    ├── architecture.md         # 系统整体架构
    ├── bring-up.md             # 上电和整机联调流程
    └── acceptance.md           # 历史验收与新版本复测
```

## 资料导航

| 用途 | 入口 |
| --- | --- |
| 查阅文档与维护规则 | [文档导航](docs/README.md) |
| 理解系统整体架构 | [系统架构](docs/architecture.md) |
| 查看或编辑硬件设计 | [硬件说明](hardware/README.md)、[原生工程入口](hardware/design/esp32-s3-devkitc-1-demo/esp32-s3-devkitc-1-demo.eprj3) |
| 查看生产资料与工艺 | [v1.0 生产记录](hardware/fabrication/v1.0/README.md) |
| 接线或配置 GPIO | [接线与电源](hardware/docs/wiring.md)、[完整引脚表](hardware/docs/pinmap.csv) |
| 装配与机械尺寸 | [装配说明](hardware/docs/assembly.md)、[机械记录](hardware/docs/mechanical.md) |
| 部署语音网关 | [网关说明](gateway/README.md) |
| 构建与烧录固件 | [固件说明](firmware/README.md) |
| 操作设备与手机配网 | [设备使用说明](firmware/docs/usage.md) |
| 理解固件运行与后续开发 | [运行设计](firmware/docs/architecture.md)、[开发规则](firmware/docs/development.md) |
| 查看 HTTP / WS 接口 | [HTTP 接口](gateway/README.md#http-模式)、[WS 接口](gateway/README.md#ws-模式) |
| 复刻与联调 | [上电与联调流程](docs/bring-up.md) |
| 查看测试结果 | [整机验收记录](docs/acceptance.md) |
