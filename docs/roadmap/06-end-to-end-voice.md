# 计划 06：端到端实时语音框架

状态：方案，待确认后实施。日期：2026-11-20。依赖：无，可以和固件相关的计划同时进行。可选结合：[03 工具调用](03-tools.md)（共用工具注册表）、[05 Opus](05-opus.md)。

## 1. 目标

在现有的"STT → LLM → TTS"三段管线之外，再提供一条**实时语音管线**：设备录下的音频直接交给一个端到端语音模型，模型直接返回语音。

本计划做的是**与厂商无关的框架**，不是只给千问做一次接入：

- 网关定义一套统一的实时会话接口和事件格式。会话生命周期、轮次驱动、历史同步、打断、工具调用、计时、错误处理都在框架层实现一次。
- 每个厂商写一个适配器，只负责把自家协议翻译成统一接口，并声明自己支持哪些能力。
- 第一个适配器是千问 Qwen-Audio-Realtime，它的协议已经调研过，见 §5。之后接入其他厂商时，只需新增一个适配器文件，并通过同一套契约测试。
- 管线之间可以通过配置切换：三段管线、实时管线（厂商 A）、实时管线（厂商 B），并用[计时日志](https://github.com/mryanzhicong/esp32-s3-devkitc-1/blob/913ce9d59432a196deeb07ab2ca2c8eb962f0be6/voice-gateway/docs/latency-plan.md)横向对比。

设备协议不变：v1 设备直接可用；v2 的上下文、指令、自动结束会被框架用上，前提是对应厂商支持。

**不包含**：

- 说话打断播放（需要设备端做回声消除，见 [04 §3.1](04-auto-stop-and-wake-word.md)）。按键打断仍然可以用。
- 视频和图像输入（设备没有摄像头）。事件格式会给多模态输入留出扩展位置，但这次不实现。

## 2. 框架接口

### 2.1 能力声明

每个适配器用一个静态的 `RealtimeCaps` 说明自己能做什么。框架根据它决定怎么驱动轮次，配置校验也用它报错：

| 能力 | 取值 | 框架如何使用 |
| --- | --- | --- |
| `input_rates` | 例如 `{16000}`、`{24000}` | 设备录音固定为 16 kHz；如果厂商不接受 16 kHz，框架负责重采样 |
| `output_rate` | 例如 `24000` | 用作 `audio_start.sample_rate`；开启 Opus 时，必须是 Opus 支持的采样率，否则这个连接回退到 PCM |
| `turn_modes` | `manual`（按键说话）、`server`（服务端判断说完） | `manual` 对应设备的 `end_mode: manual`，`server` 对应 `end_mode: auto`。厂商不支持 `server` 时，`auto` 轮次直接报 `UNSUPPORTED` |
| `turn_mode_switch` | `live`（可以中途切换）、`reconnect`（切换时必须重建会话） | 决定结束方式变化时是否重建会话 |
| `text_input` | 布尔 | 是否支持文字轮次（`{"type":"text"}`） |
| `history` | `inject`（可以注入历史）、`none` | 新建会话时能否把网关历史同步过去 |
| `server_history` | 布尔 | 服务端是否保留会话内的历史。如果不保留，每轮都要由框架注入历史 |
| `tools` | 布尔 | 是否下发工具定义、处理工具调用 |
| `input_transcript` / `output_transcript` | 布尔 | 能否得到用户转写文本、回复文本。拿不到时，设备的 `transcript` 和字幕就留空，历史中写入 `[语音]` 占位 |
| `cancel` | 布尔 | 能否打断正在生成的回复。不支持时，框架丢弃剩余音频，并在会话空闲后再开始下一轮 |
| `instructions_update` | `live`、`reconnect`、`none` | 每轮更新设备上下文的方式 |
| `max_session_seconds` / `idle_timeout_seconds` | 数字或"未知" | 框架提前重建会话，或者在会话失效后自动重建 |

### 2.2 会话接口

```python
class RealtimeProvider(base.Provider):
    STAGE = "realtime"
    CAPS: ClassVar[RealtimeCaps]
    async def open(self, setup: SessionSetup) -> RealtimeSession: ...

@dataclass
class SessionSetup:
    instructions: str
    voice: str | None
    turn_mode: Literal["manual", "server"]
    tools: list[ToolSpec]            # 来自 03 的工具注册表，与厂商无关
    history: list[dict]              # 网关的文字历史
    input_rate: int                  # 框架实际送入的采样率

class RealtimeSession(Protocol):
    async def append_audio(self, pcm: bytes): ...
    async def end_input(self): ...                   # 按键说话：提交并请求回复
    async def send_text(self, text: str): ...        # 文字轮次
    async def cancel(self): ...
    async def send_tool_result(self, call_id: str, output: dict): ...
    async def update_instructions(self, text: str) -> bool: ...   # 返回 False 表示需要重建
    def events(self) -> AsyncIterator[RealtimeEvent]: ...
    async def close(self): ...
```

### 2.3 统一事件

| 事件 | 字段 | 框架的处理 |
| --- | --- | --- |
| `SpeechStarted` | — | 计时 |
| `SpeechStopped` | — | `server` 模式下向设备发送 `speech_end`；计时 `stt_done` |
| `InputTranscript` | `text`、`final` | 最终结果发给设备，作为 `transcript`；写入历史 |
| `ResponseStarted` | `response_id` | 向设备发送 `thinking` 和 `audio_start`；计时 `llm_first` |
| `AudioDelta` | `pcm`（已解码） | 经现有 `send_audio` 下发，复用信用窗口和 Opus；计时 `tts_first_audio` |
| `ReplyText` | `delta` | 转成 `reply_text` 字幕 |
| `ToolCall` | `call_id`、`name`、`arguments` | 执行 03 中注册的工具，再调用 `send_tool_result` |
| `ResponseDone` | `status`（`completed` / `cancelled` / `failed`）、`usage` | 结束本轮：`audio_end`、等待 ACK、`done`，然后写入历史 |
| `Error` | `code`、`fatal` | `fatal` 时标记会话失效；按网关统一错误码转给设备 |

适配器负责的事情：音频的 base64 编解码、事件名称和字段映射、厂商错误码转为 `GatewayError`。错误诊断信息只保留安全字段，规则与现有适配器相同。

## 3. 框架行为（与厂商无关）

### 3.1 会话生命周期

- **每条设备 WebSocket 连接对应一个上游会话**：第一轮开始时建立，设备断开时关闭。这样每轮不用重新握手，也能避免按建连次数计费或限流的厂商被频繁建连。
- **重建会话**的情况：
  - 结束方式变化，并且该厂商的 `turn_mode_switch` 为 `reconnect`；
  - 上游报了 `fatal` 错误，或者连接断开；
  - 会话时长快要达到 `max_session_seconds`，在两轮之间提前重建。
- **新建会话时同步历史**：当 `history` 为 `inject` 时，把网关 `Session.history` 中的文字历史写入上游。这样从三段管线或 HTTP 切换过来，对话能接上。
- **服务端不保留历史的厂商**（`server_history: false`）：每轮都由框架注入最近 N 轮历史。
- **网关历史始终是准**：每轮结束后，把用户转写和回复文本写入 `Session.history`。被取消的轮次不写。这样三段管线和实时管线可以随时互相切换。

### 3.2 一轮的流程

| 阶段 | 按键说话（`manual`） | 自动结束（`server`，需要 v2 设备） |
| --- | --- | --- |
| 开始 | 设备 `start` → 确认会话就绪（需要时更新上下文）→ 向设备发 `recording` | 同左 |
| 录音 | 音频按厂商建议的包大小（默认 100 ms）重新分包，需要时重采样，再 `append_audio` | 同左 |
| 结束 | 设备 `finish` → `end_input()` | 上游 `SpeechStopped` → 向设备发 `speech_end`，设备回 `finish`（不再转发音频） |
| 回复 | 统一事件按 §2.3 处理 | 同左 |
| 收尾 | `ResponseDone` → 等转写（最多 2 秒，见 §3.4）→ `audio_end`、等 ACK、`done` → 写入历史 | 同左 |

文字轮次：调用 `send_text()`，之后的流程同上；厂商 `text_input` 为 `false` 时报 `UNSUPPORTED`。

### 3.3 打断

设备发 `cancel` 时：

1. 调用 `session.cancel()`；
2. 丢弃本轮剩余的 `AudioDelta`，直到下一个 `ResponseStarted`；
3. 向设备回 `cancelled`。

厂商不支持取消时，框架只做第 2、3 步，并等 `ResponseDone` 到达后，才允许开始下一轮。

### 3.4 转写晚于回复到达

有的厂商（例如千问）会在回复已经开始、甚至结束之后，才发出用户转写。框架因此不假定事件顺序：转写一到就发给设备；等 `ResponseDone` 后最多再等 2 秒；仍然没有时，历史中写入 `[语音]` 占位，并在计时日志中记录 `transcript_late`。设备端也不能依赖 `transcript` 一定出现在 `audio_start` 之前。v1 固件目前对这两条消息的先后没有要求，实施时需要再确认一遍。

### 3.5 上下文与工具

- **设备上下文（v2）**：每轮开始前，把基础提示词和 [03 §4](03-tools.md) 的设备状态段落拼在一起，调用 `update_instructions()`。如果厂商不支持实时更新，就按 `instructions_update` 的取值处理：要么重建会话，要么不带设备状态。
- **工具**：工具定义来自 03 的注册表，由适配器转成厂商自己的格式。执行逻辑与 03 共用，每轮最多 3 次。

### 3.6 音频处理

- **重采样**：新增 `gateway/resample.py`，用于输入和输出的采样率转换。采用 `soxr`（python-soxr，提供预编译包）。只有当厂商要求的采样率与设备不一致时才启用。
- **重新分包**：设备每帧最多 3200 字节，框架按厂商建议的包大小重新打包。

### 3.7 计时与用量

计时日志沿用现有的时间点：`stt_ready` 对应会话就绪，`stt_done` 对应提交输入或 `SpeechStopped`，`llm_first` 对应 `ResponseStarted`，`tts_first_audio` 对应第一个 `AudioDelta`。另外新增以下字段：

- `pipeline=realtime`
- `realtime=<route>`
- `session_reused`（本轮是否复用了已有会话）
- `transcript_late`
- 用量：token 数等，从 `ResponseDone.usage` 中取。

## 4. 配置

```jsonc
"providers": {
  "qwen": {"realtime": {
    "protocol": "dashscope",
    "endpoint_url": "wss://{WorkspaceId}.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
    "options": {"model": "qwen-audio-3.1-realtime-flash", "voice": "longanqian_v3.1"}
  }}
},
"pipelines": {
  "ws": {"realtime": "qwen.realtime"}       // 与 stt/llm/tts 二选一
}
```

- `pipelines.<transport>` 只能二选一：要么写 `stt`、`llm`、`tts` 三项，要么只写 `realtime` 一项。混用时启动报错。
- 适配器按 `(realtime, protocol, URL 协议头)` 选择，与现有的注册表机制相同。
- 本计划只支持 WS 传输。HTTP 模式一次请求一轮，必须等全部生成完才能返回，用不上实时模型的优势；在 HTTP 管线里配置 `realtime` 时启动报错。
- 厂商的私有参数（语速、情感、热词、联网搜索等）写在 `options` 里，由各适配器自己的 pydantic 模型校验。

## 5. 第一个适配器：千问 Qwen-Audio-Realtime

资料来源：百炼文档的 `audio-realtime-websocket-access`、`fun-audiochat-client-events`、`qwen-audio-realtime-server-events`、`qwen-audio-realtime-user-guides` 和模型页。

| 能力 | 取值 | 依据 |
| --- | --- | --- |
| `input_rates` | `{16000}` | 输入只支持 `pcm`（16 kHz、16 位、单声道），以 base64 放在 `input_audio_buffer.append` 中，建议每包 100 ms |
| `output_rate` | `24000` | `response.audio.delta` 是 base64 编码的 24 kHz PCM；不支持 Opus |
| `turn_modes` | `manual`、`server` | `turn_detection: null` 为按键说话：`commit` 后再 `response.create`；`smart_turn_v2` 为服务端判断 |
| `turn_mode_switch` | `reconnect` | `turn_detection` 只能在会话空闲时设置 |
| `text_input` / `history` | `true` / `inject` | 可以用 `conversation.item.create` 插入 user、assistant、system 的文字消息 |
| `server_history` | `true` | `max_history_turns` 取值 1–50，默认 20；音频历史最多累计 300 秒 |
| `tools` | `true` | 采用 Chat Completions 风格的嵌套格式；结果用 `function_call_output` 写回，然后再 `response.create` |
| 转写 | 两种都支持 | 输入转写用的是 `fun-asr`，**可能晚于 `response.done` 到达**；回复转写为 `response.audio_transcript.*` |
| `cancel` | `true` | `response.cancel` 后 `status_details.reason` 为 `client_cancelled`；没有 truncate |
| `instructions_update` | **待实测** | 文档只说 `voice`、`turn_detection` 和输入格式不能中途修改，没有说明 `instructions` 能否修改 |
| `idle_timeout_seconds` | 未知 | 文档没有给出会话最长时长和空闲超时 |
| 错误 | — | `invalid_request_error` 时连接保持；`server_error` 时连接被终止，对应 `fatal` |
| 鉴权与地址 | — | `Authorization: Bearer`；`/api-ws/v1/realtime?model=…`；旧域名下的完整地址文档没有写，需要实测 |
| 限流与价格 | — | RPM 60，按建连次数计；flash 音频输入 6 元/百万 token，音频输出 12 元/百万 token |

适配器文件为 `gateway/providers/dashscope_realtime.py`，约 300 行，包含会话配置、事件解析、base64 编解码和错误映射。

## 6. 后续候选厂商

接入顺序以后再定。每个厂商接入前，先查清楚协议，再按 §2.1 填一张能力表：

| 候选 | 说明 |
| --- | --- |
| OpenAI Realtime | 事件模型与千问接近，适配工作量估计最小；需要确认国内网络是否可达，以及计费方式 |
| 豆包（火山引擎）端到端实时语音 | 国内厂商，协议需要调研 |
| Gemini Live | 需要确认网络可达性和音频格式 |
| 其他（如阶跃星辰、MiniMax 的实时语音接口） | 需要调研 |

以上信息都**没有核实**，只是给出调研方向。

## 7. 代码结构

| 文件 | 内容 |
| --- | --- |
| `gateway/realtime/base.py`（新增） | `RealtimeCaps`、`SessionSetup`、`RealtimeSession`、统一事件 |
| `gateway/realtime/pipeline.py`（新增） | `RealtimePipeline`：会话管理和轮次驱动，即 §3 的全部逻辑；对外接口与 `Pipeline.respond` 对齐，传输层用法一致 |
| `gateway/realtime/contract.py`（新增，测试用） | 适配器契约测试套件，见 §8 |
| `gateway/resample.py`（新增） | 基于 soxr 的重采样 |
| `gateway/providers/dashscope_realtime.py`（新增） | 千问适配器 |
| `gateway/providers/__init__.py` | 注册 `realtime` 阶段的适配器 |
| `gateway/config.py` | `realtime` 与 `stt`/`llm`/`tts` 的互斥校验；根据能力声明做校验（例如在 HTTP 中使用时报错） |
| `gateway/transports/ws.py` | `run_turn` 按管线类型分支；设备连接关闭时关闭上游会话 |
| `gateway/timing.py` | 增加 §3.7 中的字段 |

固件不需要改动。

## 8. 测试

**框架测试**（`tests/test_realtime_pipeline.py`）：用一个可配置能力的假适配器，覆盖以下情况：

- 会话复用：第二轮不重新建连；结束方式变化时，按 `turn_mode_switch` 决定是否重建。
- 历史：`inject` 时，新会话会写入网关历史；`server_history: false` 时每轮注入；被取消的轮次不写入历史。
- 按键说话和自动结束两种流程；`server` 模式下收到 `SpeechStopped` 后向设备发 `speech_end`。
- 转写晚到、完全没有转写，两种情况都能正确处理。
- 打断：厂商支持取消、不支持取消两条路径。
- 工具：`ToolCall` 触发执行，结果经 `send_tool_result` 回传。
- 重采样：`input_rates={24000}` 时，设备的 16 kHz 音频会被转换后再送出。
- 错误：普通错误后会话保留；`fatal` 错误后下一轮重建会话。
- 配置：`realtime` 与 `stt` 混用时报错；HTTP 管线中配置时报错；`auto` 轮次遇到不支持 `server` 的厂商时报 `UNSUPPORTED`。

**适配器契约测试**（`gateway/realtime/contract.py`）：每个适配器提供一个"按厂商文档模拟上游"的假服务端，然后跑同一套用例：建连、配置、一轮按键说话、文字轮、取消、工具调用、致命错误。新接入的厂商必须通过这套用例。

**千问适配器测试**（`tests/test_dashscope_realtime.py`）：

- 事件映射逐项核对：`append` 使用 base64 且每包 100 ms；`commit` 之后紧跟 `response.create`；`audio.delta` 被正确解码；`function_call_arguments.done` 转成 `ToolCall`。
- 错误映射：`server_error` 转成 `fatal`。
- 用本地真实 WebSocket 服务器跑一次端到端。

**实测**（需要你操作）：

- 用同一组录音，比较三段管线和千问实时管线的 `first_audio_after_input`，同时主观对比回答质量和语气。
- 实测 §5 中标为"待实测"的几项，结论回写到本文档。

## 9. 工作量

| 步骤 | 预计 |
| --- | --- |
| 框架：接口、事件、会话管理、轮次驱动、重采样、配置、WS 分支、计时 | 2 天 |
| 框架测试、契约测试套件 | 1 天 |
| 千问适配器及其测试 | 1 天 |
| 工具接入（在 03 完成后） | 半天 |
| 实测对比（需要你操作） | 半天 |
| 之后每增加一个厂商 | 调研半天，加上适配器和契约测试 0.5–1 天 |

## 10. 风险

| 项目 | 处理 |
| --- | --- |
| 统一接口无法覆盖某个厂商的特殊行为 | 用能力声明表达差异；接口只保留各家共有的部分，私有参数放在 `options` 里。接入第二个厂商时再审视接口，必要时调整 |
| 各家事件顺序不同（比如转写晚到） | 框架不假定事件顺序；契约测试覆盖乱序的情况 |
| 会话空闲超时未知 | 会话失效后自动重建；计时日志记录会话存活时长和重建次数 |
| 服务端历史与网关历史不一致 | 始终以网关历史为准；重建会话时用网关历史覆盖 |
| 成本 | 默认使用较便宜的模型档位；计时日志附带每轮用量 |
| 回答质量不如三段管线 | 两种管线可以随时切换，三段管线仍然是默认 |
