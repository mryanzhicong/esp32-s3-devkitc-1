# 首包延迟整改计划：计时日志与千问 TTS 提前连接

状态：计时日志、提前建连和一次重连已实现，服务器部署和实际延迟验证待完成。按实施决定跳过单独部署基线版本。日期：2026-11-20。

## 1. 背景

实测时发现，用千问 TTS（`qwen.tts.ws`）时，回复的第一段声音明显比 SenseAudio 和 DeepSeek 来得慢。已经确认的原因：

| TTS 适配器 | 何时建立上游连接 | 握手被什么时间覆盖 |
| --- | --- | --- |
| `senseaudio.StreamingTTS` | `respond()` 一开始，与 LLM 请求同时 | LLM 首字延迟 |
| `deepseek.StreamingTTS` | `respond()` 一开始，与 LLM 请求同时 | LLM 首字延迟 |
| `dashscope.StreamingTTS`（千问） | LLM 输出第一段文字**之后** | 不被覆盖，直接计入首包延迟 |

- [dashscope.py](../gateway/providers/dashscope.py) 的 `StreamingTTS.synthesize` 会先等第一段文字，再建立连接、发送 `run-task`、等待 `task-started`。代码注释给出的理由是：上游连接空闲 23 秒会被断开，而 LLM 的首字可能晚于 23 秒。
- 在开发机上测了 5 次完整握手（TCP + TLS + WebSocket）到 `wss://dashscope.aliyuncs.com/api-ws/v1/inference`，耗时 215–283 ms。在此基础上，`run-task` → `task-started` 还要再加一个往返。

另有两个可能的原因，目前还没法量化：一是千问 TTS 服务端会把不完整的句子缓存起来，等句子完整了才合成；二是模型本身的首包耗时。

本计划包含两项改动：

1. **计时日志**：在框架层统一记录每一轮的关键时间点，所有供应商都适用，用来找出时间耗在哪一段。
2. **千问 TTS 提前连接**：改成和 SenseAudio、DeepSeek 一样，在 `respond()` 一开始就建立连接，等第一段文字到了再发 `run-task`。

**不改的部分：**

- DeepSeek、SenseAudio 的适配器不改。
- 管线和传输层的流程不改，也不新增配置项。
- 不做跨阶段的预连接框架（比如收到 `finish` 就开始连 TTS）。计时日志上线后，如果数据显示 LLM 首字延迟比握手还短、导致 `tts_ready` 依然晚于 `text_first`，再单独评估。

建议先上线计时日志，采集一份基线，再上线千问的改动，用同一组录音做对比。

## 2. 第一部分：计时日志

### 2.1 设计原则

- **放在框架层**：时间点由传输层和管线记录，与具体供应商无关。所有路由用同一套口径计时，结果可以直接横向比较。
- **只有一处需要适配器配合**：上游连接什么时候可用，只有适配器自己知道。适配器通过上下文变量调用 `timing.mark("tts_ready")` 来记录，不需要改函数签名；没有调用的适配器，这一项在日志里显示为 `-`。
- **每轮一行**：轮次结束时输出一行结构化日志，内容是各时间点相对轮次开始的毫秒数。成功和失败的轮次都会输出。
- **不记录内容**：日志里只有时间、路由名、状态和错误码，不包含识别文本、回复文本和音频。

### 2.2 新模块 `gateway/timing.py`

```python
current: ContextVar[Timeline | None]

class Timeline:
    def __init__(self, transport: str, routes: dict[str, str]): ...
    def mark(self, name: str): ...         # 同名只记第一次，存相对 start 的毫秒数
    def summary(self, status: str) -> str: ...

def mark(name: str):                        # 给适配器用；当前没有 Timeline 时直接返回
    if (timeline := current.get()) is not None:
        timeline.mark(name)

@contextmanager
def turn(transport, routes): ...            # 设置 current，退出时恢复
```

`asyncio.TaskGroup` 创建子任务时会复制当前上下文，所以适配器在 TaskGroup 子任务里调用 `mark()`，结果仍会记到同一个 `Timeline` 对象上。

### 2.3 时间点

| 名称 | 含义 | 记录位置 | 适用范围 |
| --- | --- | --- | --- |
| （起点 0） | 轮次开始：WS 收到 `start` / `text`，HTTP 读完请求体 | `ws.run_turn`、`http.process` | 全部 |
| `stt_ready` | 流式 STT 上游就绪（收到 `task-started`） | STT 适配器 | WS STT |
| `record_end` | 设备发出 `finish` | `ws.serve` | WS 语音轮 |
| `stt_done` | STT 返回最终文本 | `Pipeline.recognize` | 语音轮 |
| `llm_first` | LLM 返回第一个非空增量 | `Pipeline.write` | 全部 |
| `text_first` | 第一段文字交给 TTS | `Pipeline.write` 中的 `emit` | 全部 |
| `tts_ready` | TTS 上游已能接收文本（握手完成，需要时 `task-started` 也已收到） | TTS 适配器 | WS TTS |
| `tts_first_audio` | 第一段 PCM 从上游到达网关 | `Pipeline.speak` 中的 `enqueue` | 全部 |
| `device_first_audio` | 第一段 PCM 发往设备 | `Pipeline.speak` 中的 `deliver` | 全部 |
| `llm_done` | LLM 流结束 | `Pipeline.write` | 全部 |
| `tts_done` | TTS 合成结束 | `Pipeline.speak` | 全部 |
| `audio_end` | 发出 `audio_end` | `ws.respond` | WS |
| `end` | 轮次结束（`done`、`error` 或取消） | `ws.run_turn`、`http.process` | 全部 |

需要在以下适配器里加 `mark()` 调用，每处只有一行：

- `dashscope.StreamingASR`、`senseaudio.StreamingASR`：收到 `task-started` 后记 `stt_ready`。
- `dashscope.StreamingTTS`：收到 `task-started` 后记 `tts_ready`，即第一段文字到达、`run-task` 完成之后。
- `senseaudio.StreamingTTS`：收到 `task_started` 后记 `tts_ready`。
- `deepseek.StreamingTTS`：连接建立后记 `tts_ready`（这个接口没有 `run-task`）。
- HTTP 适配器不记 `*_ready`。

### 2.4 日志格式

```
Voice turn timing: transport=ws status=ok stt=qwen.stt.ws llm=deepseek.llm tts=qwen.tts.ws
  stt_ready=180 record_end=3920 stt_done=4310 llm_first=4980 text_first=5050 tts_ready=5120
  tts_first_audio=5950 device_first_audio=5952 llm_done=7400 tts_done=8900 audio_end=8901 end=9650
  first_audio_after_input=2032
```

- 实际输出是一行，这里为了方便阅读拆成了几行。
- `status` 的取值是 `ok`、具体错误码（如 `PROVIDER_REJECTED`）或 `cancelled`。
- 没有发生的时间点写成 `-`。
- 末尾的派生值 `first_audio_after_input` 是用户实际感受到的等待时间：WS 语音轮取 `device_first_audio - record_end`，HTTP 语音轮和所有文字轮取 `device_first_audio`（即相对轮次开始）。
- 日志写到 `uvicorn.error` logger，级别为 INFO。

### 2.5 其他改动

- `config.Stage` 增加 `route: str` 字段，例如 `qwen.tts.ws`；`Pipeline` 保存三个阶段的路由名，供日志使用。
- 失败的轮次照常输出计时日志，原有的 `Voice turn failed` 日志保持不变。

## 3. 第二部分：千问 TTS 提前连接

### 3.1 改动后的流程

只改 `dashscope.StreamingTTS.synthesize`。管线在 `respond()` 一开始就调用 `synthesize`，这一点不变；改的是 `synthesize` 内部的先后顺序：

| 步骤 | 现在 | 改动后 |
| --- | --- | --- |
| 1 | 等第一段文字 | **建立 WebSocket 连接**（与 LLM 首字延迟重叠） |
| 2 | 建立连接 | 等第一段文字 |
| 3 | 发 `run-task`，等 `task-started` | 发 `run-task`，等 `task-started` |
| 4 | 发文字、收音频 | 发文字、收音频（不变） |

```python
async def synthesize(self, text, output):
    chunks = text.__aiter__()
    async with base.upstream(url, headers, "TTS") as ws:      # 1. 先连接
        first = await 第一段文字(chunks)                      # 2. 再等文字；没有文字时按现有逻辑报错
        ws = await self.started(ws, first)                     # 3. run-task；失效时重连一次，见 3.2
        mark("tts_ready")
        ……发 continue-task / finish-task，收音频（逻辑不变）……
```

- `run-task` 仍然等第一段文字到了再发，所以连接只是"握了手、没开任务"地空闲一段时间，时长约等于 LLM 首字延迟，正常情况下远小于 23 秒。
- 第一段文字已经从迭代器里取出来了，要先保存好，不管后面是否重连，都由它作为第一个 `continue-task` 发出去。
- 如果 LLM 一段文字都没有输出，就关闭这条连接，设备收到的错误和现在一样：LLM 报 `LLM_STREAM`，或者 TTS 报 `AUDIO_FORMAT`。

### 3.2 失效重连

如果 LLM 首字特别慢，或者上游的空闲限制比文档写的更严格，连接可能在发 `run-task` 之前就被关掉了。处理规则：

- **触发条件**：发 `run-task` 或等 `task-started` 的过程中出现 `UPSTREAM_CLOSED`（上游关闭连接）或 `UPSTREAM_TIMEOUT`（没有响应）。
- **处理方式**：关闭旧连接，新建一次连接，重新发 `run-task`。重连只做一次；新连接再失败就照常报错。
- **为什么安全**：这时还没收到任何音频，重连不会造成声音重复或丢失。
- **不重连的情况**：`task-failed`（上游拒绝请求，换一条连接结果也一样）、握手阶段就失败（握手是第一步，失败时还没开始等待，直接报错）。
- 发生重连时，在日志里记一条 INFO，内容是 `TTS connection went stale before run-task; reconnected`，并带上空闲时长，便于观察上游的实际空闲限制。

### 3.3 代价

- 每一轮都会在 LLM 出字之前占用一条上游连接。这和 SenseAudio、DeepSeek 现在的行为一样，连接数受 `max_concurrent_turns` 限制。
- 如果 LLM 失败或轮次被取消，这条连接只完成了握手，没发 `run-task`，应该不会计费；随 `synthesize` 退出而关闭。

## 4. 测试计划

**计时日志（`tests/test_timing.py`）**

- `Timeline`：同名只记第一次；`summary` 按固定顺序输出，缺失的时间点写 `-`；派生值计算正确；没有当前 Timeline 时调用 `mark()` 不报错。
- 上下文传递：在 TaskGroup 子任务里调用 `mark()`，记录能落到外层的 `Timeline`。
- WS 语音轮：用假的 STT、LLM、TTS 跑一轮，只输出一行 `Voice turn timing`，包含 `transport=ws status=ok`、三个路由名和各时间点，且时间点单调递增。
- WS 失败轮次的 `status` 为错误码；被取消的轮次 `status=cancelled`。
- HTTP 语音轮和文字轮各输出一行。
- 日志里不出现识别文本和回复文本。
- 适配器的 `*_ready`：千问的 ASR 和 TTS 在收到 `task-started` 后记录，SenseAudio 和 DeepSeek 的 WS TTS 也记录（复用现有的假 socket）。

**千问 TTS（补充到 `tests/test_dashscope.py`）**

- 连接先于第一段文字建立：用一个会阻塞的文本迭代器验证，文字到达之前假 socket 已经连上，但还没收到 `run-task`。
- 文字到达后依次发 `run-task`、`continue-task`（第一段文字）、后续文字和 `finish-task`，整轮只建立一条连接。
- `run-task` 之后第一次 `recv` 抛出 `ConnectionClosed` 时，会新建连接，第二条连接上的 `run-task` 和第一段文字完整，音频不重复，并输出重连日志。
- 第二条连接也失败时，报 `UPSTREAM_CLOSED`，不会再重试。
- `task-failed` 不触发重连，报 `PROVIDER_REJECTED`。
- 文本迭代器为空（LLM 没有输出）时，连接被关闭，行为和现在一致。
- 轮次在等待第一段文字时被取消，连接被关闭（假 socket 的 `closed` 为 `True`）。
- `test_upstream_ws.py` 中加一例：用本地真实 WebSocket 服务器，在 `run-task` 之前主动关闭连接，网关能重连成功。

**回归**：现有 138 个测试全部保持通过；DeepSeek 和 SenseAudio 的测试只新增 `tts_ready` 断言，其他不变。

## 5. 实施步骤

| 步骤 | 内容 | 验收 |
| --- | --- | --- |
| 1 | `timing.py`、`Stage.route`，管线和传输层记录时间点 | 计时测试通过，现有测试全部通过 |
| 2 | 各适配器记录 `stt_ready`、`tts_ready` | 适配器计时测试通过 |
| 3 | **部署计时日志，采集基线**（需要你操作） | 千问路由跑 5–10 轮，保存日志；如果方便，DeepSeek TTS 也跑几轮作对照 |
| 4 | 千问 `StreamingTTS` 提前连接和失效重连 | 千问 TTS 测试通过 |
| 5 | 更新 README：计时日志的格式和字段说明 | — |
| 6 | **部署千问改动，与基线对比**（需要你操作） | 见第 6 节 |

预计工作量：步骤 1–2 约 2–3 小时，步骤 4–5 约 1 小时。

## 6. 验收标准

用同一组录音，在同一台服务器上，比较步骤 3 和步骤 6 的计时日志：

- 千问路由的 `tts_ready - text_first` 从约 300 ms 降到接近一次 `run-task` 往返的时间。这时握手已经和 LLM 首字延迟重叠，不在关键路径上了。
- 千问路由的 `first_audio_after_input` 中位数下降，预期下降约 0.2–0.3 秒，也就是一次握手的时间。
- 如果下降之后，千问的 `tts_first_audio - text_first` 仍明显大于 DeepSeek，说明剩下的延迟来自千问服务端的句子缓冲或模型本身。到时可以再考虑调整分句，比如让第一段文字尽量在句号处结束，或者缩短第一句。这部分不在本计划范围内。

## 7. 风险

| 项目 | 说明 | 处理 |
| --- | --- | --- |
| 发 `run-task` 前的空闲限制 | 文档只写明 `continue-task` 的发送间隔不能超过 23 秒，没说发 `run-task` 之前的空闲怎么算 | 失效时自动重连一次，并记录空闲时长，用实际数据确认 |
| LLM 首字超过 23 秒 | 少见；一旦发生，连接会在 `run-task` 前被关闭 | 走重连逻辑，代价是这一轮多一次握手，和现在的行为相当 |
| 连接占用 | LLM 失败或轮次取消时，会关闭一条没用上的连接 | 只握手、不开任务，应该不计费；连接数受 `max_concurrent_turns` 限制 |
| 计时日志的开销 | 每轮多几次 `monotonic()` 调用和一行日志 | 可以忽略 |
| 上下文变量传递 | 依赖 TaskGroup 复制上下文 | 有专门的测试覆盖 |

## 8. 回退

- 千问改动只涉及 `dashscope.StreamingTTS.synthesize` 一个方法，出问题时回退这一个提交即可，不影响其他供应商。临时绕过的办法是把 `pipelines.ws.tts` 指向 `deepseek.tts.ws`。
- 计时日志只读，不影响业务逻辑，不需要回退。
