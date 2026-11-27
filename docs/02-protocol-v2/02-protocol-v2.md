# 计划 02：设备协议 v2

状态：方案，待确认后实施。日期：2026-11-20。依赖：无。被依赖：[03 工具调用](../roadmap/03-tools.md)、[04 自动结束与唤醒词](../04-auto-stop-and-wake-word/04-auto-stop-and-wake-word.md)、[05 Opus](../roadmap/05-opus.md)。

## 1. 目标

v2 只预留后续功能需要的通道，本身不实现任何新功能。工具调用、自动结束录音、唤醒词、Opus 这几项都要在网关和设备之间增加消息，统一在这里设计一次，避免每做一项就改一次协议、两端来回跟着改。

**范围**：只改 WS 协议（`/ws/v1/turn`）。HTTP 一个请求对应一轮，中途无法下发消息，HTTP 需要的扩展（上下文、指令回传）在 [03](../roadmap/03-tools.md) 里用请求头和响应头单独解决。

## 2. 兼容约束（来自现有代码）

| 约束 | 出处 | 结论 |
| --- | --- | --- |
| 固件收到 `ready` 时要求 `protocol == 1`，不满足就断开并报 `WS PROTOCOL VERSION` | `ws_transport.cpp` 第 124 行 | `ready.protocol` 必须保持 `1`，v2 通过新字段声明 |
| 固件遇到不认识的服务端消息直接忽略 | `ws_transport.cpp` `control()` 的 else 分支 | 网关只在设备声明支持 v2 后才发新消息；旧固件不受影响 |
| 网关遇到不认识的客户端消息报 `PROTOCOL` 并断开 | `transports/ws.py` `serve()` | 新固件只有在 `ready.protocols` 含 2 时才发 `hello`，旧网关不会收到 |
| 固件在 `start` 中已经发送 `captions: true` | `ws_transport.cpp` 第 318 行 | 字幕功能已经存在，v2 不需要再为它改协议 |

由此得到四种组合的行为：

| 网关 \ 固件 | 旧固件（v1） | 新固件（v2） |
| --- | --- | --- |
| 旧网关 | 现状 | 固件看到 `ready` 中没有 `protocols`，按 v1 工作 |
| 新网关 | 设备没有发 `hello`，网关按 v1 工作 | v2 |

## 3. 消息设计

### 3.1 握手与能力协商

```jsonc
// 网关 → 设备（新增 protocols 字段，protocol 仍为 1）
{"type": "ready", "protocol": 1, "protocols": [1, 2], "audio_window_bytes": 65536}

// 设备 → 网关（仅当 ready.protocols 含 2；必须在第一轮 start/text 之前发送）
{"type": "hello", "protocol": 2, "firmware": "portable-1.4.0",
 "capabilities": ["turn_id", "keep_alive_on_error", "context", "commands", "speech_end"],
 "commands": ["timer.set", "timer.cancel", "timer.list", "alarm.set", "alarm.cancel", "alarm.list",
              "volume.set", "light.set"],
 "audio": {"downlink": ["pcm_s16le"], "uplink": ["pcm_s16le"]}}

// 网关 → 设备
{"type": "hello_ack", "protocol": 2,
 "enabled": ["turn_id", "keep_alive_on_error", "context", "commands", "speech_end"],
 "audio": {"downlink": "pcm_s16le", "uplink": "pcm_s16le"}}
```

选用 Opus 时，`hello_ack.audio` 还会带上 `window_ms`（按毫秒计的信用窗口），见 [05 §4](../roadmap/05-opus.md)。

规则：

- `enabled` 是网关支持的能力与设备声明的能力的交集。只有 `enabled` 中列出的能力才会生效。
- `hello` 只能发一次，且必须在第一轮之前；重复发送或在轮次开始后发送，按 `PROTOCOL` 处理。
- 设备在 5 秒内没有收到 `hello_ack`，就按 v1 工作，以兼容"网关声明了 v2 却没有实现"的情况。
- `firmware` 只写进日志和计时日志，网关不依据它做任何判断。

### 3.2 轮次编号（`turn_id`）

- 启用 `turn_id` 能力时，设备在 `start` / `text` 中带上编号。编号由设备自增生成，使用 1–32 个 `[A-Za-z0-9_-]` 字符。`commands` 和 `speech_end` 可独立协商。
- 网关在本轮的所有下行控制消息里原样带回 `turn_id`，包括 `recording`、`thinking`、`transcript`、`reply_text`、`audio_start`、`audio_end`、`done`、`error`、`speech_end`、`command`。
- 设备带 `turn_id` 发送的 `ack`、`finish`、`cancel`、`command_result`，网关会核对编号；编号不是当前轮次的消息直接丢弃，不报错。打断之后迟到的 ACK 就是这样被丢掉的。
- 二进制音频帧不带编号。网关在发出 `cancelled` 之后，不会再发送上一轮的音频；设备收到 `cancelled` 之前到达的音频直接丢弃。这和现在的行为一致。

### 3.3 单轮失败不断开（`keep_alive_on_error`）

- 现在：任何一轮失败，网关都会发 `error` 并以 1011 关闭连接（`ws.py` `run_turn`）。
- 启用后：轮次级错误（`TOO_SHORT`、`NO_SPEECH`、`UPSTREAM_*`、`PROVIDER_*`、`TIMEOUT` 等）发送 `error`（仅启用 `turn_id` 时带编号），连接保持。网关丢弃旧轮次仍在传输的音频、`finish` 和 `ack`，设备可在同一连接开始下一轮。
- 以下错误仍然断开连接：`PROTOCOL`、`UNAUTHORIZED`、帧格式错误、空闲超时。
- 固件收到 `error` 后，回到空闲状态并显示错误，不再走重连流程。

### 3.4 设备上下文（`context`）

```jsonc
{"type": "start", "turn_id": "t42", "sample_rate": 16000, "channels": 1, "captions": true,
 "trigger": "button",
 "context": {"time": "2026-11-20T21:05:12+08:00", "timezone": "Asia/Shanghai",
             "time_source": "ntp", "indoor": {"temperature_c": 22.4, "humidity_pct": 41.0},
             "volume": 12, "light": {"on": false}}}
```

- 所有字段都是可选的。网关会校验类型和取值范围，非法字段丢弃并记一条 debug 日志，不会让本轮失败。
- 大小限制：`context` 序列化后不超过 1 KiB。
- 网关的用法见 [03](../roadmap/03-tools.md)：整理成一段简短文字拼进系统提示词。上下文不写入会话历史，日志里也不记录具体数值。
- `time_source` 取值为 `ntp`、`rtc`、`none`，LLM 据此判断时间是否可信。

### 3.5 设备指令（`commands`）

```jsonc
// 网关 → 设备
{"type": "command", "turn_id": "t42", "id": "c1", "name": "timer.set",
 "args": {"seconds": 300, "label": "煮蛋"}}
// 设备 → 网关
{"type": "command_result", "turn_id": "t42", "id": "c1", "ok": true, "data": {"timer_id": 3}}
{"type": "command_result", "turn_id": "t42", "id": "c1", "ok": false, "error": "UNSUPPORTED"}
```

- 网关只会下发设备在 `hello.commands` 中声明过的指令。
- 设备收到后必须在 3 秒内回复，超时按失败处理；网关把结果交给 LLM，由 LLM 组织回复，见 [03](../roadmap/03-tools.md)。
- 指令的执行本身不阻塞音频播放：设备在主任务里处理指令，音频照常收发。
- 这次只定义指令的格式和通用错误码：`UNSUPPORTED`、`INVALID_ARGS`、`BUSY`、`FAILED`。具体有哪些指令、参数是什么，在 [03](../roadmap/03-tools.md) 中定义。v2 的实现只包含一个测试用指令 `echo`。

### 3.6 网关判定说完（`speech_end`）

```jsonc
// 设备 → 网关
{"type": "start", "turn_id": "t43", "sample_rate": 16000, "channels": 1, "trigger": "wake",
 "end_mode": "auto", "max_seconds": 15}
// 网关 → 设备
{"type": "speech_end", "turn_id": "t43", "reason": "vad"}
```

- `end_mode`：`manual`（默认，设备发送 `finish`，和现在一样）或 `auto`（由网关判定用户何时说完）。
- 04 固件要求网关同时在 `hello_ack.enabled` 确认 `speech_end` 与 `auto_end`。旧网关只宣告 `speech_end`，设备仍可长按录音。
- `auto` 模式下，网关根据流式 STT 的断句结果判断用户说完了，然后发 `speech_end`；设备收到后停止采集并发送 `finish`。具体怎么判断见 [04](../04-auto-stop-and-wake-word/04-auto-stop-and-wake-word.md)。
- 设备在 `auto` 模式下仍然可以主动发 `finish`，比如用户按了键，也受 `max_seconds` 约束。
- `trigger`：`button` 或 `wake`，只用于日志和计时，不影响处理逻辑。
- `speech_end.reason` 的取值：`vad`（检测到说完）、`no_speech`（一直没有检测到语音，网关随后按 `NO_SPEECH` 结束本轮）、`max_duration`（达到最长时长）。

### 3.7 音频格式（只定义格式，不实现）

- `hello.audio` 中声明设备支持的编码，`hello_ack.audio` 返回本连接实际选用的编码。
- 选用 `opus` 后：`audio_start.format = "opus"`，并增加 `frame_ms` 字段；每个二进制帧是一个 Opus 包；ACK 改为 `{"type":"ack","ms":N}`，表示已播放的累计毫秒数；`audio_end` 改为 `{"type":"audio_end","ms":N,"packets":M}`。
- 本计划只把这部分写进协议文档，代码中只接受 `pcm_s16le`。实现放在 [05](../roadmap/05-opus.md)。

## 4. 网关改动

| 文件 | 改动 |
| --- | --- |
| `gateway/transports/ws.py` | `ready` 增加 `protocols`；处理 `hello` / `hello_ack`；为 `Connection` 增加 `protocol` 和 `enabled` 字段；所有下行消息经过同一个 `control()`，按需自动带上 `turn_id`；校验上行消息的 `turn_id`；启用 `keep_alive_on_error` 时 `run_turn` 出错不关闭连接；`command` / `command_result` 收发；`speech_end` 下发 |
| `gateway/transports/protocol.py`（新增） | 用 pydantic 定义 v2 消息，统一负责校验：`turn_id`、`context`、`command_result` 的大小和类型 |
| `gateway/pipeline.py` | `respond(..., context=None, commands=None)`：`context` 传给提示词组装；`commands` 是一个可以等待结果的发送接口，供工具调用使用（本计划只实现接口） |
| `gateway/providers/base.py` | `STT.transcribe` 增加可选参数 `on_speech_end`，给能提供断句事件的适配器使用（本计划只接口，实现见 04） |
| `gateway/timing.py` | 计时日志增加 `protocol`、`trigger` 字段 |

## 5. 固件改动

| 文件 | 改动 |
| --- | --- |
| `main/voice/ws_transport.cpp` | 解析 `ready.protocols`，发送 `hello`，等待 `hello_ack`（5 秒超时则回退 v1）；`start` / `text` 带上 `turn_id`、`context`、`trigger`、`end_mode`；按 `turn_id` 过滤下行消息；启用 `keep_alive_on_error` 后，收到 `error` 不再重连；处理 `command`（交给分发器）和 `speech_end` |
| `main/voice/device_context.{h,cpp}`（新增） | 从时钟（时间、时间来源）、SHT41（温湿度）、设置（音量、灯光）读取当前值，生成 `context` JSON |
| `main/voice/commands.{h,cpp}`（新增） | 指令分发器：按名称注册处理函数，统一回复 `command_result`；本计划只注册 `echo` |
| `main/diagnostics` | 诊断计数增加 v2 协商结果和指令收发次数 |

desktop 板的固件使用同一套语音传输代码时，同样适用本计划；如果代码已经分叉，单独评估。

## 6. 测试

**网关**（`tests/test_protocol_v2.py`）

- 兼容组合：设备不发 `hello` 时，行为和现有 v1 测试完全一致，现有 WS 测试全部通过；设备发 `hello` 后收到正确的 `hello_ack`（取交集）。
- `hello` 重复发送、轮次开始后才发送：报 `PROTOCOL`。
- `turn_id`：每条下行消息都带编号；旧编号的 `ack` 被丢弃；打断后进入下一轮，计数不会串。
- `keep_alive_on_error`：`TOO_SHORT`、`UPSTREAM_HTTP` 之后连接保持，可以接着跑下一轮；`PROTOCOL` 仍然断开。
- `context`：合法字段原样传入管线；非法字段被丢弃，本轮正常进行；超过 1 KiB 报 `PROTOCOL`。
- `command`：`echo` 往返成功；超过 3 秒没有回复按失败处理；没有声明的指令不会下发。
- `speech_end`：用一个会触发断句回调的假 STT，验证网关下发 `speech_end`，设备回 `finish` 后本轮正常结束。

**固件**：在主机端测 JSON 生成和解析（沿用 `tests/` 下现有的检查方式）；实板上分别测"新固件 + 旧网关"和"新固件 + 新网关"。

## 7. 工作量与步骤

| 步骤 | 内容 | 预计 |
| --- | --- | --- |
| 1 | 把协议写进 [网关 README](../../voice-gateway/README.md)，单独设一个"WS v2"小节 | 2 小时 |
| 2 | 网关：协商、`turn_id`、单轮失败不断开、上下文、指令通道、`speech_end` 接口；测试 | 1 天 |
| 3 | 固件：`hello`、`turn_id`、错误处理、上下文、指令分发器、`speech_end` | 1–2 天 |
| 4 | 实板验证四种新旧组合（需要你操作） | 半天 |

## 8. 风险

| 项目 | 处理 |
| --- | --- |
| 新旧组合下出现协商错误 | 设备 5 秒内收不到 `hello_ack` 就回退 v1；兼容矩阵的四种组合都要测 |
| `turn_id` 过滤逻辑写错，导致正常消息被丢 | 网关和固件都加诊断计数，统计"因编号不符被丢弃"的消息数 |
| 上下文泄露隐私 | 上下文只拼进提示词，不写入历史，日志里不记录具体数值 |
| 断线重连时设备状态不一致 | 每条新连接都重新握手，`hello` 必须再发一次 |
