# 计划 05：Opus 音频压缩

状态：方案，待确认后实施。日期：2026-11-20。依赖：[02 协议 v2](../02-protocol-v2/02-protocol-v2.md)（`hello.audio` 协商、§3.7 的格式定义）、[01 OTA](../01-ota/01-ota.md)（方便升级固件）。

## 1. 目标与范围

- **下行（网关 → 设备）**：回复音频从 PCM16 改为 Opus。24 kHz 单声道 PCM16 是 384 kbps（48 KB/s），换成 24–32 kbps 的 Opus 后约小 12–16 倍。弱网下更不容易卡顿，手机热点的流量也会少很多。
- **上行（设备 → 网关）**：本计划不做，理由见 §6。
- **HTTP 模式**：不变，仍然返回 WAV。

## 2. 现状（来自代码）

| 位置 | 现在的做法 |
| --- | --- |
| 网关 `providers/base.py` `PcmStream` | 上游 PCM 切成 2048 字节一段，作为 WS 二进制消息 |
| 网关 `transports/ws.py` `send_audio` | 按字节计算信用：`sent - played + len ≤ audio_window_bytes`（默认 65536 字节，24 kHz 下约 1.37 秒） |
| 设备 `ws_transport.cpp` | 二进制帧写入 128 KiB 环形缓冲；预缓冲 240 ms（不超过窗口的一半）；每次最多取 2048 字节写入 I2S；写完后在 `ai-ws-ack` 任务中发送 `ack{bytes}`，表示已写入 I2S 的累计字节数 |
| `audio_end` | `bytes` 必须等于设备实际收到的字节数 |
| 采样率 | DeepSeek TTS 和千问 TTS 默认 24 kHz；SenseAudio 默认 32 kHz |

## 3. 选型（来自调研）

### 3.1 网关自己编码，不直接转发上游的 Opus

| 方案 | 结论 |
| --- | --- |
| 直接转发上游的 Opus | 不采用。DeepSeek 返回的是"没有容器的 Opus 包"，但帧长、码率都没有写明；千问没有说明是原始包还是 Ogg；SenseAudio 不支持 Opus。各家格式不一致，设备就得分别适配 |
| **网关统一编码** | **采用**。上游继续输出 PCM，网关在 WS 传输层编码成固定格式：24 kHz、单声道、60 ms 一帧、24 kbps。设备只需要处理这一种格式 |

### 3.2 网关编码库

| 选项 | 说明 | 结论 |
| --- | --- | --- |
| `opuslib-next` 1.3.1（BSD-3，2026-08） | 基于 ctypes 封装系统的 libopus，API 直接按"一帧 PCM → 一个包"工作 | **首选**。服务器需要安装 libopus（`dnf install opus` / `apt install libopus0`） |
| `av`（PyAV）19.0.2 | 预编译包可能自带 FFmpeg 和 libopus（未核实） | 备选，适合不方便装系统库的环境 |
| ffmpeg 子进程、PyOgg | 每轮要起一个进程；PyOgg 仍是 alpha | 不采用 |

编码的 CPU 开销在服务器上可以忽略。

### 3.3 设备解码库

| 选项 | 说明 | 结论 |
| --- | --- | --- |
| `espressif/esp_audio_codec` 2.6.2 | 乐鑫官方，闭源二进制，许可证限定只能用于乐鑫芯片；支持 8/12/16/24/48 kHz；只接受完整的 Opus 包。官方实测 48 kHz 立体声解码占用 26.6 KB 堆、约 5.9% CPU | **首选**。24 kHz 单声道的开销应当更低（估算，未实测） |
| `78/esp-opus` 1.0.5（MIT） | libopus 的移植版，xiaozhi-esp32 项目在用 | 备选，需要开源许可证时用这个 |

## 4. 协议（落实 [02 §3.7](../02-protocol-v2/02-protocol-v2.md)）

```jsonc
// hello
"audio": {"downlink": ["opus", "pcm_s16le"], "uplink": ["pcm_s16le"]}
// hello_ack：网关选定
"audio": {"downlink": "opus", "uplink": "pcm_s16le", "window_ms": 1360}
// 每轮
{"type": "audio_start", "turn_id": "t42", "format": "opus", "sample_rate": 24000, "channels": 1,
 "frame_ms": 60, "bitrate": 24000}
// 二进制帧：一条消息就是一个 Opus 包，不加长度前缀（WebSocket 本身保留消息边界）
{"type": "ack", "turn_id": "t42", "ms": 1440}
{"type": "audio_end", "turn_id": "t42", "ms": 5160, "packets": 86}
```

- **信用改为按毫秒计算**：网关每发出一个包，累计已发送毫秒数加 60；需要满足 `sent_ms − played_ms + 60 ≤ window_ms`。`window_ms` 默认 1360，和现在 65536 字节在 24 kHz 下的时长相同。
- **ACK**：设备仍然在写入 I2S 之后上报，只是把已播放字节数换算成毫秒：`ms = bytes × 1000 / (rate × 2)`。
- **`audio_end`**：同时带 `ms` 和 `packets`。设备核对收到的包数，替代原来的字节数校验。
- **帧长取 60 ms**：每秒约 17 条 WS 消息；如果用 20 ms，每秒是 50 条。代价是首包多等约 40 ms，可以接受，xiaozhi 用的也是 60 ms。
- **回退**：设备没有声明 `opus`、网关未启用 Opus，或者 TTS 采样率不是 Opus 支持的值时，`hello_ack` 选择 `pcm_s16le`，行为和现在完全一致。

## 5. 实现

### 5.1 网关

| 文件 | 改动 |
| --- | --- |
| `gateway/audio_codec.py`（新增） | `OpusPacketizer(rate, frame_ms, bitrate)`：累积 PCM，凑满一帧就编码成一个包；`flush()` 时把最后不满一帧的部分补零后编码；统计包数和毫秒数 |
| `gateway/transports/ws.py` | 协商下行格式；`send_audio` 在 Opus 模式下先打包再发送，信用按毫秒计算；`audio_end` 发送 `ms` 和 `packets`；ACK 支持 `ms` 字段 |
| `gateway/config.py` | `server.opus`：`enabled`（默认 `false`）、`bitrate`（默认 24000）、`frame_ms`（20/40/60，默认 60）、`window_ms` |
| 采样率 | Opus 只支持 8/12/16/24/48 kHz。TTS 采样率不在其中（比如 SenseAudio 的 32000）时，回退到 PCM，并在启动日志中提示"改用 24000 可启用 Opus"。本计划不在网关做重采样 |
| `requirements.txt` | 增加 `opuslib-next`；README 写明需要安装系统的 libopus |

管线（`pipeline.py`）不变：上游仍然输出 PCM，编码只发生在 WS 传输层。所以计时日志的 `device_first_audio` 会包含编码第一帧所需的等待（最多 60 ms）。

### 5.2 固件

| 文件 | 改动 |
| --- | --- |
| `main/idf_component.yml` | 增加 `espressif/esp_audio_codec: "~2.6"` |
| `main/voice/opus_decoder.{h,cpp}`（新增） | 封装 `esp_opus_dec_open/decode/close`；每轮按 `audio_start` 的参数打开，轮次结束时关闭 |
| `main/voice/ws_transport.cpp` | `hello` 声明 `downlink: ["opus","pcm_s16le"]`；`audio_start` 接受 `format: "opus"`；收到二进制消息后先解码，把 PCM 写入现有的环形缓冲（播放和预缓冲逻辑不变）；ACK 换算成毫秒；`audio_end` 改为核对包数 |
| 分片重组 | `esp_websocket_client` 的接收缓冲区是 2048 字节。60 ms、24 kbps 的包约 180 字节，正常不会分片，但仍要按 `payload_offset` 重组，防止出现特殊大小的包 |
| 资源 | 解码器常驻约 30 KB 堆；解码放在 WS 接收任务中执行，要观察栈水位 |
| 诊断 | 增加解码错误数、包数、平均包大小 |

## 6. 为什么不做上行 Opus

- 上行码率是 256 kbps，只在录音期间产生，对 Wi-Fi 压力不大。
- 设备端编码比解码贵得多：乐鑫实测 48 kHz 立体声编码约 25% CPU、需要约 40 KB 栈。这会和 [04](../04-auto-stop-and-wake-word/04-auto-stop-and-wake-word.md) 的 AFE、唤醒词争抢同一个核心。
- 网关收到 Opus 后，还要按供应商分别转换：SenseAudio 和 DeepSeek ASR 要先解码回 PCM，千问 ASR 要求 Opus 封装在 Ogg 里。

等下行稳定、并且确实遇到上行带宽问题时，再单独评估。

## 7. 测试

**网关**

- `OpusPacketizer`：编码再解码（用 opuslib 解码）后，时长误差不超过一帧；包数与 `ms` 一致；`flush()` 补零正确。
- 协商：
  - 设备声明 Opus 且网关启用 → 选 Opus；
  - 设备没有声明 → 选 PCM；
  - TTS 采样率为 32000 → 回退到 PCM 并记录日志。
- 信用：窗口按毫秒阻塞，ACK 中的 `ms` 推进信用；旧的 `bytes` ACK 在 Opus 模式下按协议错误处理。
- `audio_end` 的 `ms` 和 `packets` 与实际发送一致；PCM 模式的现有测试全部通过。

**实板**

- 音质：同一句话分别用 PCM 和 Opus 播放，主观对比。
- 开销：解码 CPU 占用和栈水位。
- 弱网：限速到 100 kbps，PCM 模式会卡顿，Opus 模式应当流畅。
- 长回复：2 分钟的长回复中，包数校验和播放进度正常。

## 8. 工作量

| 步骤 | 预计 |
| --- | --- |
| 网关：编码器、协商、按毫秒计算的信用、测试 | 1 天 |
| 固件：解码器、接收路径、ACK 换算、诊断 | 1–1.5 天 |
| 实板测试（需要你操作） | 半天 |

## 9. 风险

| 项目 | 处理 |
| --- | --- |
| 服务器缺少 libopus | 启动时检测；检测不到就自动禁用 Opus 并记录日志，设备仍然走 PCM |
| `esp_audio_codec` 与 IDF 6.1 的兼容性 | 先做构建验证；不行就改用 `78/esp-opus` |
| 60 ms 帧增加首包延迟 | 帧长可以配置；用计时日志对比 20 ms 和 60 ms 的效果 |
| 设备解码太慢导致断音 | 预缓冲按解码后的毫秒数计算，仍为 240 ms；诊断信息中观察欠载次数 |
| 闭源编解码库的许可证 | 只在 ESP32 上使用，符合许可证；需要开源时切换到 `78/esp-opus` |
