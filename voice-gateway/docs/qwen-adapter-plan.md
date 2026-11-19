# 千问（阿里云百炼）适配计划

状态：全部完成（2026-11-19）。步骤 1–7 已实施；步骤 8 的百炼真实接口验证与设备端联调均已通过。

## 1. 目标与范围

SenseAudio 停服后，WS 模式缺少流式 ASR 和流式 TTS，只能退回 HTTP 模式。本方案接入阿里云百炼的语音接口：WS 模式恢复实时链路，也就是边录边识别、边生成边播放；HTTP 模式多一个可选的供应商。

与现有的 SenseAudio、DeepSeek 一样，千问的每个阶段都提供 HTTP 和 WS 两种上游适配器：

| 阶段 | WS 适配器（`wss://`） | HTTP 适配器（`https://`） |
| --- | --- | --- |
| ASR | Qwen-Audio-ASR-Streaming（`qwen-audio-3.1-asr-flash-streaming`），实时识别 | Qwen-Audio-ASR（`qwen-audio-3.1-asr-flash`），整段同步识别 |
| TTS | Qwen-Audio-TTS WebSocket（`qwen-audio-3.1-tts-flash`），文本增量输入、音频流式输出 | Qwen-Audio-TTS HTTP（同一模型），整段文本输入、SSE 流式输出 |
| LLM | — | 千问对话模型，复用现有 `openai` 适配器，只加配置 |

现有三家对照：

| 厂商 | ASR | TTS |
| --- | --- | --- |
| SenseAudio | WS、HTTP | WS、HTTP |
| DeepSeek | HTTP | WS、HTTP |
| 千问（本方案） | WS、HTTP | WS、HTTP |

**不在本次范围内：**

- 实时全模态（Qwen-Omni-Realtime）、实时语音对话（Qwen-Audio-Realtime）。它们是端到端语音模型，会把 STT、LLM、TTS 合成一段，与现有管线架构不同。
- AOQ、WebRTC 接入。它们面向客户端 SDK，网关在服务端，用 WebSocket 和 HTTP 就够了。
- 录音文件转写（Filetrans，要求公网 URL、异步任务）、Fun-ASR、Paraformer、CosyVoice、Qwen-Audio-ASR-Message。需要时可以在同一模块里增加。
- 跨轮复用上游 WebSocket 连接。现有适配器都是每轮新建连接，先保持一致。
- 设备协议和固件改动。设备侧仍为 v1；固件接受 8000–48000 Hz 的播放采样率（`ws_transport.cpp` 中的 `audio_start` 校验），千问 TTS 的采样率都在这个范围内。

## 2. 上游协议要点

参考文档：

- [Realtime API 概述](https://docs.bailian.console.aliyun.com/zh/model-studio/realtime-api-overview)
- WS ASR：[WebSocket 接入](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-asr-streaming-websocket-api)、[客户端事件](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-asr-streaming-client-events)、[服务端事件](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-asr-streaming-server-events)
- WS TTS：[WebSocket 接入](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-tts-websocket-api)、[客户端事件](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-tts-client-events)、[服务端事件](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-tts-server-events)
- HTTP ASR：[Qwen-Audio-ASR HTTP API](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-asr-http-api)、[非实时语音识别使用限制](https://docs.bailian.console.aliyun.com/zh/model-studio/non-realtime-speech-recognition-user-guide)
- HTTP TTS：[Qwen-Audio-TTS HTTP API](https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-tts-http-api)
- [地域与接入域名](https://docs.bailian.console.aliyun.com/zh/model-studio/regions)

### 2.1 公共部分

- 域名：华北 2（北京）的业务空间专属域名为 `{WorkspaceId}.cn-beijing.maas.aliyuncs.com`；旧域名 `dashscope.aliyuncs.com` 仍可用，文档建议迁移到专属域名。
- 鉴权：请求头 `Authorization: Bearer <API Key>`。WebSocket 在握手时校验，密钥无效或缺失时返回 HTTP 401/403。
- 四个接口的地址：

| 接口 | 地址（专属域名下的路径） |
| --- | --- |
| WS ASR、WS TTS | `wss://…/api-ws/v1/inference`（两者共用，用 `run-task` 中的 `task` 区分） |
| HTTP ASR | `POST https://…/api/v1/services/aigc/multimodal-generation/generation` |
| HTTP TTS | `POST https://…/api/v1/services/audio/tts/SpeechSynthesizer` |
| LLM | `https://…/compatible-mode/v1`（OpenAI 兼容） |

### 2.2 WS ASR（Qwen-Audio-ASR-Streaming）

WebSocket 控制消息为 JSON 文本帧，结构是 `{"header": {...}, "payload": {...}}`；音频为二进制帧。`run-task`、`finish-task` 的 `header` 带同一个 `task_id`（UUID）和 `"streaming": "duplex"`，服务端事件名在 `header.event`。

交互顺序：

1. 发送 `run-task`：`payload` 中 `task_group: "audio"`、`task: "asr"`、`function: "recognition"`、`model`、`parameters`、`input: {}`。
2. 收到 `task-started` 后才能发送音频。
3. 持续发送二进制 PCM，同时接收 `result-generated`。
4. 音频发完后发送 `finish-task`（`payload.input: {}`），继续接收结果。
5. 收到 `task-finished`，任务结束；失败时收到 `task-failed`，带 `header.error_code`、`header.error_message`，连接随后关闭。

`parameters` 中网关使用的字段：

| 字段 | 取值 | 网关处理 |
| --- | --- | --- |
| `format` | `pcm` | 固定 |
| `sample_rate` | 任意采样率 | 取录音实际采样率；WS 模式下为 16000 |
| `language_hints` | 最多 4 个语言代码 | 可选配置 |
| `vad_model` | `near_meeting_16k` / `far_field_meeting_16k`（默认） | 可选配置，仅 3.1 模型 |
| `max_sentence_silence` | 200–6000 ms，默认 800 | 可选配置 |
| `keep_dialect` | 布尔 | 可选配置，仅 3.1 模型 |

`result-generated.payload.output.sentence` 的关键字段：

- `sentence_id`：从 1 开始递增；心跳包固定为 0。
- `text`：本句当前文本，中间结果会被后续结果覆盖。
- `sentence_end`：`true` 表示本句的最终结果，不表示任务结束。
- `heartbeat`：`true` 时跳过。

### 2.3 WS TTS（Qwen-Audio-TTS WebSocket）

协议结构与 WS ASR 相同，`run-task` 中 `task: "tts"`、`function: "SpeechSynthesizer"`。

交互顺序：

1. 发送 `run-task`，收到 `task-started`。
2. 按顺序发送 `continue-task`（`payload.input.text`），同时接收二进制音频帧和 `result-generated`。`result-generated` 只包含句子元信息，忽略即可。
3. 文本发完后发送 `finish-task`，继续接收剩余音频，直到收到 `task-finished`。

`parameters`：

| 字段 | 取值 | 网关默认值 |
| --- | --- | --- |
| `text_type` | 固定 `PlainText` | 固定 |
| `voice` | 账号可用音色，例如 `longanhuan_v3.1` | 必填 |
| `format` | `pcm` / `wav` / `mp3` / `opus` | 固定 `pcm` |
| `sample_rate` | 8000 / 16000 / 22050 / 24000 / 44100 / 48000 | 24000 |
| `volume` | 0–100 | 50 |
| `rate` | 0.5–2.0 | 1.0 |
| `pitch` | 0.5–2.0 | 1.0 |
| `language_hints` | 数组，只取第一个 | 可选 |
| `instruction` | 方言、情感、角色控制指令 | 可选 |

限制：

- 单次 `continue-task` 最多 20000 字符，累计最多 200000 字符；网关回复上限是 4000 字符，不会触发。
- 两次 `continue-task` 的间隔不得超过 23 秒，否则连接超时（见第 8 节）。
- 服务端自行分句，不完整的句子会缓存，攒够一句再合成。
- 不开启 `enable_ssml`，开启后整个任务只能发一次 `continue-task`。

### 2.4 HTTP ASR（Qwen-Audio-ASR）

请求：`Content-Type: application/json`，`X-DashScope-SSE: disable`。

```json
{
  "model": "qwen-audio-3.1-asr-flash",
  "input": {"messages": [{"role": "user", "content": [
    {"type": "input_audio", "input_audio": {"data": "data:audio/wav;base64,<...>"}}
  ]}]},
  "parameters": {"format": "wav", "sample_rate": "16000", "language_hints": ["zh"]}
}
```

- 音频以 Base64 Data URI 传入，不需要公网 URL。网关把单声道 PCM 封装成 WAV 后编码。
- 注意：`sample_rate` 在这个接口里是**字符串**。
- 限制：单次一个文件，不超过 5 分钟，任意采样率。网关 HTTP 请求体上限是 3 MiB（`gateway/transports/http.py` 的 `MAX_BODY`），16 kHz 单声道约 98 秒，是这个上限先起作用；上游 5 分钟限制不会触发。
- 可选参数：`language_hints`（最多 4 个）、`keep_dialect`。说话人分离、热词、上下文增强先不开放。
- 响应：`output.text` 是完整识别文本；`output.sentence` 是句子明细，网关不用。错误时返回非 2xx，响应体是 JSON，包含 `code`、`message`、`request_id`。

### 2.5 HTTP TTS（Qwen-Audio-TTS HTTP）

- 非流式模式只返回 `output.audio.url`，是一个 24 小时有效的 OSS 下载地址，网关还需要再发一次下载请求，而且这个地址是 `http://`。**不采用。**
- 流式模式：请求头 `X-DashScope-SSE: enable`，响应是 SSE 流，每个事件的 `data` 是 JSON，`output.audio.data` 是 Base64 编码的音频块，`output.finish_reason` 为 `stop` 时表示结束。**采用这种模式。**

请求体（按文档 curl 示例，合成参数放在 `input` 内）：

```json
{
  "model": "qwen-audio-3.1-tts-flash",
  "input": {"text": "...", "voice": "YOUR_VOICE_ID", "format": "pcm", "sample_rate": 24000,
            "volume": 50, "rate": 1.0, "pitch": 1.0}
}
```

- `sample_rate` 比 WS 接口多一个 12000，可选 8000 / 12000 / 16000 / 22050 / 24000 / 44100 / 48000。
- SSE 事件格式是 `id:` / `event:` / `:HTTP_STATUS/200` / `data:`。现有 `openai.sse_events` 只读取 `data:` 行，可以直接复用。
- 子事件 `output.type` 有三种：`sentence-begin`、`sentence-synthesis`、`sentence-end`。网关只关心 `audio.data` 和 `finish_reason`。

## 3. 代码设计

### 3.1 新模块 `gateway/providers/dashscope.py`

结构与 `senseaudio.py` 对称：WS 协议辅助，加四个适配器。

**WS 协议辅助**

```python
def message(action: str, task_id: str, payload: dict) -> str
    # {"header": {"action", "task_id", "streaming": "duplex"}, "payload": payload}

def checked(value: dict, label: str) -> dict
    # header 必须是对象，event 必须是字符串，否则报 PROVIDER_PROTOCOL。
    # event 用白名单 KNOWN_EVENTS（task-started / task-finished / task-failed /
    # result-generated）收敛，诊断里只写 known 或 unknown。
    # event == "task-failed" 时报 PROVIDER_REJECTED "{label} rejected the request"，
    # diagnostics 只保留 provider、event、error_code（安全字符）、task_id。

async def event(ws: base.Upstream, label, seconds) -> dict
    # recv → decode_json → checked。ASR 收到二进制帧时报 PROVIDER_PROTOCOL。

async def start(ws, label, seconds, task_id, payload)
    # 发送 run-task，要求下一条事件是 task-started，否则报 PROVIDER_PROTOCOL。
```

**HTTP 辅助**

```python
def rejected_body(value: dict, label) -> None
    # HTTP 200 的 JSON 或 SSE 事件中，顶层出现 code 且 output 里没有 audio / finish_reason
    # 时，报 PROVIDER_REJECTED；diagnostics 保留 code（安全字符）和 request_id，不保留 message。
```

非 2xx 响应已由 `base.rejected` 处理。它会读取顶层的 `code`，DashScope 的错误体正好是这种结构，日志会得到 `status` 和 `code`。

**适配器一览**

| 类 | 阶段 | `SCHEMES` | `STREAMING` | `RATES` |
| --- | --- | --- | --- | --- |
| `StreamingASR` | stt | `ws`、`wss` | `True` | `None`（任意） |
| `FileASR` | stt | `http`、`https` | `False` | `None`（任意） |
| `StreamingTTS` | tts | `ws`、`wss` | — | — |
| `HttpTTS` | tts | `http`、`https` | — | — |

四个类的 `PROTOCOL` 都是 `"dashscope"`。注册表按 `(阶段, protocol, URL 协议头)` 选择适配器，和 SenseAudio 的方式一致。

`StreamingTTS` 和 `HttpTTS` 都实现 `sample_rate` 属性（返回 `config.sample_rate`）：`Pipeline.sample_rate` 和 WS 的 `audio_start` 都依赖它。

**配置模型**

```python
class ASRBase(base.EndpointConfig):
    model: str                                   # 必填
    language_hints: list[str] | None             # 最多 4 个
    keep_dialect: bool | None

class StreamingASRConfig(ASRBase):
    vad_model: Literal["near_meeting_16k", "far_field_meeting_16k"] | None
    max_sentence_silence: int | None             # 200..6000

class FileASRConfig(ASRBase):
    pass

class TTSBase(base.EndpointConfig):
    model: str
    voice: str
    volume: int = Field(50, ge=0, le=100)
    rate: float = Field(1.0, ge=0.5, le=2.0)
    pitch: float = Field(1.0, ge=0.5, le=2.0)
    language_hints: list[str] | None             # 只用第一个
    instruction: str | None

class StreamingTTSConfig(TTSBase):
    sample_rate: Literal[8000, 16000, 22050, 24000, 44100, 48000] = 24000

class HttpTTSConfig(TTSBase):
    sample_rate: Literal[8000, 12000, 16000, 22050, 24000, 44100, 48000] = 24000
```

所有模型都继承 `extra="forbid"`，未知字段在启动时报错。

**`StreamingASR.transcribe(rate, audio, ready)`**

1. 用 `base.upstream(endpoint_url, bearer, "STT")` 建立连接，握手失败沿用 `UPSTREAM_HTTP`、`UPSTREAM_FAILED`。
2. 用 `start()` 发送 `run-task`（`format: pcm`，`sample_rate: rate`，加上已配置的可选参数），等待 `task-started`。
3. 调用 `ready()`，设备这时才会收到 `recording` 并开始上传。
4. 在 TaskGroup 中并行执行：
   - `upload`：逐块发送二进制音频，结束后发送 `finish-task`。
   - `receive`：处理 `result-generated`，跳过 `heartbeat` 或 `sentence_id == 0` 的心跳包；校验 `sentence_id` 是整数、`text` 是字符串，按 `parts[sentence_id] = text` 覆盖保存。超过 128 句或总长超过 4000 字符时报 `TRANSCRIPT_LIMIT`。收到 `task-finished` 时，如果还没发 `finish-task` 就报 `PROVIDER_PROTOCOL`，否则结束。
5. 按 `sentence_id` 顺序拼接后调用 `base.require_text`，结果为空时报 `NO_SPEECH`。

**`FileASR.transcribe(rate, audio, ready)`**

1. `base.collect(audio, ready)` 收齐录音，`pcm_wav(rate, pcm)` 封装成 WAV，再做 Base64 编码，拼成 `data:audio/wav;base64,…`。
2. 用 `base.post` 发送 JSON 请求，带 `X-DashScope-SSE: disable`；`parameters.sample_rate` 用字符串 `str(rate)`。
3. `decode_json`，然后 `rejected_body`，取 `output.text` 交给 `require_text`。

`base.post` 目前只设置 `Authorization`，需要支持额外请求头，见 3.3。

**`StreamingTTS.synthesize(text, output)`**

1. 先取到第一个文本块，再用 `base.upstream(endpoint_url, bearer, "TTS")` 建立连接；`start()` 发送 `run-task`（`text_type: PlainText`，`format: pcm`，以及音色和音频参数），等待 `task-started`。这样上游 23 秒的空闲窗口从首块开始算，LLM 首 token 慢时不会先被上游断开。段间停顿仍受同一限制，见第 8 节。
2. 在 TaskGroup 中并行执行：
   - `send`：每收到一个文本块就发一次 `continue-task`，文本结束后发送 `finish-task`。
   - `receive`：二进制帧交给 `base.PcmStream.feed`；文本帧经 `checked` 处理，忽略 `result-generated`；收到 `task-finished` 时，如果还没发 `finish-task` 就报 `PROVIDER_PROTOCOL`，否则调用 `pcm.finish()`。

**`HttpTTS.synthesize(text, output)`**

1. 收齐全部文本，与 DeepSeek、SenseAudio 的 HTTP TTS 做法一致。
2. 用 `base.post_stream` 发送请求，带 `X-DashScope-SSE: enable`，用 `openai.sse_events(response)` 逐个读取事件。
3. 对每个事件：`decode_json`，然后 `rejected_body`；`output.audio.data` 不为空时做 Base64 解码，交给 `PcmStream.feed`；`finish_reason == "stop"` 时记为已完成。
4. 流结束后，如果没有收到 `stop`，报 `PROVIDER_PROTOCOL` "TTS stream ended early"；否则调用 `pcm.finish()`。传输中途断开时，`post_stream` 会报 `UPSTREAM_FAILED`。

### 3.2 注册与配置选择

- `providers/__init__.py`：把四个类加入 `ADAPTERS`，`protocols()` 会自动包含 `dashscope`。
- WS 模式要求 ASR 必须是流式的，这条校验不用改：`FileASR.STREAMING = False`，配到 `pipelines.ws.stt` 时会在启动时报错。
- HTTP 模式两种 ASR 都可以用。默认用 `FileASR`，`StreamingASR` 在 HTTP 模式下的风险见第 8 节。

### 3.3 公共代码的小改动

- `base.post_stream` 和 `base.post` 增加可选参数 `headers: dict | None`，与 `Authorization` 合并后发送，用来加 `X-DashScope-SSE`。现有调用方不传这个参数，行为不变。
- `openai.sse_events` 原样复用。如果后续觉得跨模块引用不合适，再挪到 `base`。

### 3.4 示例配置

`config.example.json` 新增 `qwen` 厂商，结构和 `senseaudio` 一样，按 `http`、`ws` 分开写：

```json
"qwen": {
  "api_key": "",
  "llm": {
    "protocol": "openai",
    "base_url": "https://{WorkspaceId}.cn-beijing.maas.aliyuncs.com/compatible-mode/v1",
    "timeout_seconds": 60,
    "options": {"model": "qwen4-max"}
  },
  "stt": {
    "http": {
      "protocol": "dashscope",
      "endpoint_url": "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation",
      "timeout_seconds": 60,
      "options": {"model": "qwen-audio-3.1-asr-flash", "language_hints": ["zh"]}
    },
    "ws": {
      "protocol": "dashscope",
      "endpoint_url": "wss://dashscope.aliyuncs.com/api-ws/v1/inference",
      "timeout_seconds": 60,
      "options": {"model": "qwen-audio-3.1-asr-flash-streaming", "language_hints": ["zh"]}
    }
  },
  "tts": {
    "http": {
      "protocol": "dashscope",
      "endpoint_url": "https://dashscope.aliyuncs.com/api/v1/services/audio/tts/SpeechSynthesizer",
      "timeout_seconds": 60,
      "options": {"model": "qwen-audio-3.1-tts-flash", "voice": "YOUR_VOICE_ID", "sample_rate": 24000}
    },
    "ws": {
      "protocol": "dashscope",
      "endpoint_url": "wss://dashscope.aliyuncs.com/api-ws/v1/inference",
      "timeout_seconds": 60,
      "options": {"model": "qwen-audio-3.1-tts-flash", "voice": "YOUR_VOICE_ID", "sample_rate": 24000}
    }
  }
}
```

- 示例用 `{WorkspaceId}` 占位符写专属域名，部署前必须替换；README 说明两种写法。
- LLM 的 `qwen4-max` 是示例模型，以控制台可用模型为准。
- 路由：`qwen.stt.http`、`qwen.stt.ws`、`qwen.tts.http`、`qwen.tts.ws`、`qwen.llm`。
- 示例 `pipelines` 的调整：
  - `ws`：`qwen.stt.ws → deepseek.llm → qwen.tts.ws`，代替已停服的 SenseAudio。
  - `http`：保持 `deepseek.stt.http → deepseek.llm → deepseek.tts.http`，这条链路已经用真实密钥验证过。README 会写明可以换成 `qwen.stt.http`、`qwen.tts.http`。
  - SenseAudio 的配置保留，服务恢复后可以切回去。

## 4. 错误与诊断

| 情况 | 设备收到的 `code` / 消息 | 日志诊断 |
| --- | --- | --- |
| WS 握手 401/403/404 | `UPSTREAM_HTTP` / `STT returned HTTP 401` | `provider`、`status` |
| HTTP 非 2xx | `UPSTREAM_HTTP` / `TTS returned HTTP 400` | `provider`、`status`、`code` |
| 连接失败 | `UPSTREAM_FAILED` / `TTS is unavailable` | `provider` |
| WS 中途断开 | `UPSTREAM_CLOSED` / `TTS closed the connection` | `close_code` |
| 无响应超时 | `UPSTREAM_TIMEOUT` / `STT timed out` | `provider` |
| WS `task-failed`，或 HTTP 200 / SSE 中带 `code` | `PROVIDER_REJECTED` / `TTS rejected the request` | `event` 或 `code`、`error_code`、`task_id`、`request_id` |
| 事件或字段结构不对、SSE 提前结束 | `PROVIDER_PROTOCOL` | — |

前五行已由 `base.upstream` 和 `base.rejected` 处理，本次只新增 `PROVIDER_REJECTED` 的两种来源。`code`、`error_code` 只接受安全字符，`message` 和 `error_message` 可能包含用户文本或账号信息，不写入日志。

## 5. 测试计划

新增 `tests/test_dashscope.py`。WS 部分复用 `helpers.FakeSocket` 和 `fake_ws`，HTTP 部分使用 `httpx.MockTransport`。

**配置校验**

- 示例中的四个路由能解析到对应的适配器；`qwen.llm` 走 `openai.Chat`。
- `voice`、`model` 缺失时报错；WS TTS 的 `sample_rate` 填 12000 或 32000 报错，HTTP TTS 填 12000 通过；`volume`、`rate`、`pitch`、`max_sentence_silence` 越界报错；`language_hints` 超过 4 个报错；`vad_model` 填在 HTTP ASR 里报错（未知字段）。
- `pipelines.ws.stt` 配 `qwen.stt.http` 时报"不支持 WebSocket 流式"。

**WS ASR**

- `run-task` 结构正确，所有消息的 `task_id` 相同；`ready()` 在 `task-started` 之后才调用；最后一帧是 `finish-task`。
- 同一句的中间结果被最终结果覆盖，两句按 `sentence_id` 顺序拼接，心跳包被跳过。
- `task-finished` 早于 `finish-task` 时报 `PROVIDER_PROTOCOL`；结果为空时报 `NO_SPEECH`；`task-failed` 报 `PROVIDER_REJECTED`，诊断中有 `error_code`，没有 `error_message`。

**HTTP ASR**

- 请求带 `X-DashScope-SSE: disable`；`input.messages[0].content[0].input_audio.data` 以 `data:audio/wav;base64,` 开头，解码后是单声道 WAV，采样率正确；`parameters.sample_rate` 是字符串。
- 返回 `output.text` 时正常识别；`text` 为空时报 `NO_SPEECH`；返回 400 加 `{"code": "InvalidParameter", "message": "private"}` 时报 `UPSTREAM_HTTP`，诊断中有 `code`，没有 `message`。

**WS TTS**

- `run-task` 参数正确，每个文本块对应一次 `continue-task`，最后是 `finish-task`。
- 奇数长度的二进制帧能正确拼接，`result-generated` 被忽略。
- 收到 `task-finished` 但没有音频、或末尾残留半个采样时，报 `AUDIO_FORMAT`；`task-failed` 报 `PROVIDER_REJECTED`。

**HTTP TTS**

- 请求带 `X-DashScope-SSE: enable`；`input` 中有 `text`、`voice`、`format: pcm` 和采样率。
- 多个 SSE 事件中的 Base64 音频按顺序解码、拼接；`sentence-begin` 这类没有音频的事件被忽略；收到 `finish_reason: stop` 后正常结束。
- 流在 `stop` 之前结束时报 `PROVIDER_PROTOCOL`；事件中带 `code` 时报 `PROVIDER_REJECTED`；Base64 非法时报 `PROVIDER_PROTOCOL`。

**真实网络**

- 在 `test_upstream_ws.py` 中增加一个本地假服务端，按百炼文档实现 WS ASR 和 WS TTS，用真实 `websockets` 库跑通两者。
- 用网关 WS v1 走一遍端到端，`qwen.stt.ws → 假 LLM → qwen.tts.ws` 应该收到 `done`。
- 用网关 HTTP v1 走一遍端到端，`qwen.stt.http → 假 LLM → qwen.tts.http` 使用 MockTransport，应返回 WAV（放在 `test_dashscope.py`）。

**回归**：改动前实测 100 passed；新增 `tests/test_dashscope.py`（36 条）和 `test_upstream_ws.py` 里的本地真实 WS 端到端测试后，实测 137 passed，现有测试全部保持通过；`base.post` / `post_stream` 新增可选参数后，DeepSeek 和 SenseAudio 的 HTTP 测试不受影响。示例配置的 WS 路由改为千问后，原先依赖默认路由的 SenseAudio 测试已改为显式指定 `senseaudio.stt.ws` / `senseaudio.tts.ws`。

## 6. 文档更新

`README.md`：

- 适配器组合表新增 `dashscope`：`stt`、`tts` 都同时有 `ws(s)://` 和 `http(s)://` 适配器。
- 新增"千问 / 百炼"小节，说明：
  - 如何获取 API Key 和 Workspace ID，地域选华北 2（北京）；
  - 旧域名和专属域名的写法，四个接口各自的路径；
  - ASR 和 TTS 的模型名、音色，TTS 采样率的可选值（HTTP 比 WS 多一个 12000）；
  - LLM 使用 OpenAI 兼容地址；
  - HTTP ASR 单条不超过 5 分钟。
- 示例路由：WS 使用 `qwen.stt.ws → deepseek.llm → qwen.tts.ws`；HTTP 保持 DeepSeek，并写明可以换成千问。
- 故障定位表补充 `task-failed` 和 `code` 两种诊断来源。
- 测试说明补充 `test_dashscope.py`。

## 7. 实施步骤与验收

| 步骤 | 内容 | 验收 |
| --- | --- | --- |
| 1 | `base.post` / `post_stream` 支持额外请求头 | 现有测试全部通过 |
| 2 | `dashscope.py`：WS 协议辅助、`StreamingASR` | WS ASR 单元测试通过 |
| 3 | `StreamingTTS` | WS TTS 单元测试通过 |
| 4 | `FileASR`、`HttpTTS` | HTTP ASR、HTTP TTS 单元测试通过 |
| 5 | 注册、示例配置、配置校验测试 | 配置测试通过，示例配置在三种模式下都能启动 |
| 6 | 本地真实网络测试，HTTP 和 WS 端到端 | 端到端测试分别收到 `done` 和 WAV |
| 7 | 更新 README | — |
| 8 | 服务器上用真实密钥验证（需要你操作） | 已通过：百炼真实接口 + 设备端联调（2026-11-19） |

预计工作量：步骤 1–7 约一天，其中 HTTP 部分约增加三小时。

步骤 1–8 已完成：回归 137 passed；百炼真实接口验证（WS 与 HTTP 链路）和设备端联调于 2026-11-19 通过。

步骤 8 在服务器上进行：

1. 在 `config.json` 中填写 `providers.qwen.api_key` 和 `voice`，把各个 `endpoint_url` 和 `base_url` 改成专属域名；`server.mode` 设为 `both`。
2. **WS**：`pipelines.ws` 设为 `qwen.stt.ws → deepseek.llm → qwen.tts.ws`，跑 README 8.5 的文字测试和录音测试。`transcript` 应与录音内容一致，下载 `/tmp/voice-ws-reply.wav` 试听。
3. **HTTP**：临时把 `pipelines.http` 改成 `qwen.stt.http → deepseek.llm → qwen.tts.http`，跑 8.2 和 8.3。验证完是否保留千问由你决定，也可以改回 DeepSeek。
4. 用设备验收：短句、长回答、连续多轮、中途打断（`cancel`）、HTTP 与 WS 之间切换后对话能否接续。

## 8. 风险与待确认事项

| 项目 | 说明 | 处理 |
| --- | --- | --- |
| 账号与模型权限 | 模型需要在百炼控制台开通，音色以账号的可用列表为准 | 已确认：API Key、模型和音色可用（2026-11-19） |
| 文档与实际行为不一致 | 没有真实密钥，只能按文档写模拟测试 | 已用真实密钥验证，未发现需要按日志调整的偏差（2026-11-19） |
| HTTP TTS 参数位置 | 参数表没有写清楚 `voice`、`format` 等字段放在顶层还是 `input` 内，curl 示例放在 `input` 内 | 已实测通过：参数放在 `input` 内（2026-11-19） |
| HTTP TTS SSE 中的错误格式 | 文档没有给出 SSE 流中途出错的事件示例 | 按 DashScope 通用错误格式（`code`、`message`）处理；真实调用未触发中途错误，遇到偏差再修正 |
| WS TTS 首段等待 | LLM 首个 token 可能超过 23 秒，上游会断开空闲连接 | 已实现：先拿到第一个文本块再建连，23 秒窗口从首块开始算 |
| WS TTS 段间停顿 | 设备已开始播放后，如果 LLM 两次输出间隔超过 23 秒，上游仍会断开；设备可能在播了一半后收到 `UPSTREAM_CLOSED`，且不会重放已输出的部分 | 风险保留：段间不做硬截断，避免误伤生成较慢的正常回答（整轮已有 210 秒上限）；实测遇到后再加拉保活或更明确的错误提示 |
| HTTP 模式下使用流式 ASR | 整段录音会快速连续发出，文档示例按 100 ms 实时节奏发送 | HTTP 模式默认用 `FileASR`；流式 ASR 只在 WS 模式使用 |
| 服务端分句与网关分句叠加 | 服务端要等句子完整才合成，在逗号处切出的文本块可能不会立刻出声 | 不影响正确性；首包延迟以实测为准 |
| Base64 体积 | HTTP ASR 的音频经 Base64 编码后约增大 33% | 16 kHz 单声道可提交约 98 秒（受网关 3 MiB 请求体上限限制），Base64 后约 4 MiB，远低于上游 5 分钟限制 |
| 计费 | ASR 3.1 和 TTS 3.1 flash 按 Token 计费 | 部署前确认额度 |
| 域名 | 旧域名可用，文档建议迁移到专属域名 | 示例用 `{WorkspaceId}` 占位符，部署时替换成实际工作空间 ID |

## 9. 回退

- 实施期间只给 `base.post` / `post_stream` 加一个可选参数，SenseAudio、DeepSeek、OpenAI 适配器的行为不变；新功能只在新增模块和示例配置里。
- 千问出问题时，把 `pipelines` 指回 DeepSeek，SenseAudio 恢复后也可以指回 SenseAudio；或者把 `server.mode` 改回 `http`。都不需要回滚代码。
