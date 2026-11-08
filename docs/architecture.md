# 系统架构

系统由设备硬件、ESP32 固件和服务器网关组成。

语音对话流程：设备采集音频，网关执行 STT → LLM → TTS，设备接收并播放回复。

网关一次启用 HTTP 或 WebSocket 中的一种模式。

## 设备硬件

YD-ESP32-23 开发板（2022-V1.3，ESP32-S3-N16R8）连接 SPI TFT、INMP441 麦克风、MAX98357A 功放、旋转编码器及 I²C 总线。I²C 总线上接 SHT41 温湿度和 DS3231 RTC。

外部 5V 或 USB 5V 供电，JP1 连接开发板与系统 5V 网络；针序和电源路径见 [接线与电源](../hardware/docs/wiring.md)。

## 固件

[ESP-IDF 6.1 工程](../firmware/README.md) 由 `app_main()` 完成初始化，独立于界面刷新调度传感器、网络维护和语音状态。

上电先从 DS3231 读取时间，再初始化界面；联网后按 NTP 规则校时并回写 RTC；长时间无 NTP 时用 RTC 兜底校正系统时间。RTC 无效时不采用，等待 NTP 成功。设置页可关闭 Wi-Fi 和 AI 语音；关闭 Wi-Fi 会联动关闭 AI，关闭 AI 时释放语音任务与缓存，本地时钟和 RTC 继续。Wi-Fi 未连接时 AI 保持开启但暂停语音 WebSocket 客户端，连接恢复后自动继续。

AI 回复播放时，短按编码器可打断。WS 模式在网关确认取消后复用连接，HTTP 模式结束当前播放请求。

| 任务 | 职责 |
| --- | --- |
| `ui-input` | 输入处理 |
| `mic-capture` | 持续采集音频 |
| `weather` | 天气更新 |
| `ai-voice` | HTTP 对话 |
| `ai-ws` / `ai-ws-ack` | WS 流式收发与消费确认 |

输入、界面控制、设置、显示驱动与页面绘制、网络服务、外设、音频及诊断分别由 `main/` 下对应目录实现。任务、资源和故障边界见[固件运行设计](../firmware/docs/architecture.md)。

设备设置和网络凭据保存于 NVS。

本机 DNS、热点密码、服务参数和网关地址与令牌集中在不纳入 Git 的 `firmware/config.h`。

## 网关

服务器通过 FastAPI 暴露所选传输接口，维护进程内会话和历史，并调用上游 STT、LLM、TTS。

设备与服务器须使用相同令牌及对应的传输模式，接口和部署见 [网关说明](../gateway/README.md)。
