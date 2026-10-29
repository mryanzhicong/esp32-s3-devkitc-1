# 系统架构

系统由设备硬件、ESP32 固件和服务器网关组成。

语音对话流程：设备采集音频，网关执行 STT → LLM → TTS，设备接收并播放回复。网关一次启用 HTTP 或 WebSocket 中的一种模式。

## 设备硬件

YD-ESP32-23 开发板（2022-V1.3，ESP32-S3-N16R8）连接 SPI TFT、INMP441 麦克风、MAX98357A 功放、旋转编码器及 I²C 传感器。外部 5V 或 USB 5V 供电，JP1 连接开发板与系统 5V 网络；针序和电源路径见 [接线与电源](wiring.md)。

## 固件

[ESP-IDF 6.1 工程](../firmware/README.md) 以 `app_main()` 调用初始化和界面主循环，`ui-input` 任务处理输入，`mic-capture` 任务持续采集音频，`weather` 任务更新天气。HTTP 对话使用 `ai-voice` 任务，WS 对话使用 `ai-ws` 及 `ai-ws-ack` 任务处理流式收发和消费确认。

Wi-Fi 管理、显示、传感器、音频、资源统计和日志分别由 `main/` 中对应模块实现。设备设置和网络凭据保存于 NVS；本机网关地址与令牌由不纳入 Git 的 `main/voice_gateway_config.h` 配置。

## 网关

服务器通过 FastAPI 暴露所选传输接口，维护进程内会话和历史，并调用上游 STT、LLM、TTS。设备与服务器须使用相同令牌及对应的传输模式，接口和部署见 [网关说明](../gateway/README.md)。
