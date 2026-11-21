# 计划 03：工具调用（完整版）

状态：方案，待确认后实施。日期：2026-11-20。依赖：[02 协议 v2](../02-protocol-v2/02-protocol-v2.md)（设备上下文、指令通道）。

## 1. 目标

让助手能用上设备和外部信息：

- 回答"屋里多少度、湿度怎么样、现在几点"——数据来自设备上报的上下文，不需要工具调用。
- 执行"5 分钟后提醒我关火""明早 7 点叫我""声音小一点""把灯调成蓝色"——通过工具调用，由网关向设备下发指令。
- 回答"今天天气怎么样""最近有什么新闻"——使用 LLM 的联网搜索。

## 2. 依据

- DeepSeek `deepseek-flash` 支持 OpenAI 格式的 Tool Calls：`tools` 参数传入函数定义，模型返回 `tool_calls`，客户端执行后以 `{"role":"tool","tool_call_id":…,"content":…}` 回传，再请求一次得到自然语言回复（[Tool Calls 指南](https://api-docs.deepseek.com/guides/tool_calls/)）。文档示例中使用 `extra_body={"thinking": {"type": "disabled"}}` 关闭思考模式。
- DeepSeek 2026-11-13 起提供内置联网搜索 `deepseek_web_search`（仅非思考模式）和链接读取 `deepseek_read_url`，由服务端执行，另收工具费用（[公告](https://api-docs.deepseek.com/news/news261113/)）。
- 千问兼容模式（`compatible-mode/v1`）也使用 OpenAI 格式的 `tools`；千问实时语音模型同样支持工具调用，格式见 [06](06-end-to-end-voice.md)。所以工具注册表要做成与供应商无关的形式。
- 设备端已有 DS3231 时钟、SHT41 温湿度、音量设置、RGB 灯光控制（`main/devices`、`main/app/settings.h`）。

## 3. 整体流程

```
设备 start(context) ──► 网关组装提示词（含上下文）──► LLM（带 tools）
                                                        │
                    ┌───────── 文字增量 ──► 分句 ──► TTS ──► 设备
                    │
                    └── tool_calls ──► 执行工具 ──► 设备指令（command）/ 网关本地
                                         │                ▲
                                         └── 结果 ────────┘
                                         ▼
                                  再请求一次 LLM（带 tool 消息）──► 文字 ──► TTS
```

- 一轮里最多 3 次工具往返，超过后直接让 LLM 给出回复（不再带 `tools`）。
- 工具调用前 LLM 吐出的文字（比如"好的，我来设置"）照常送去 TTS，这样用户不会等太久。
- 写入会话历史的只有最终的用户文本和助手回复文本。工具调用过程不写入历史，因为 Chat Completions 不支持在对话中途插入工具调用（[Tool Calls 指南](https://api-docs.deepseek.com/guides/tool_calls/)），把它们留在历史里也容易超长。历史里不记 `timer_id`，需要时用 `timer.list` 查询。

## 4. 上下文（不需要工具）

设备通过 v2 的 `start.context` 上报以下字段（定义见 [02 §3.4](../02-protocol-v2/02-protocol-v2.md)），网关在系统提示词末尾追加一段：

```
【设备状态】当前时间 2026-11-20 21:05（周四，北京时间，来源 NTP）；室内 22.4°C，湿度 41%；音量 12/20；灯光关闭。
```

- 时间来源为 `rtc` 时注明"可能不准"；为 `none` 时不提供时间。
- 上下文只拼进本轮的提示词，不写入会话历史，日志里也不记录具体数值。
- HTTP 模式：设备可以在请求头 `X-Device-Context-Base64` 中携带同样的 JSON，网关同样处理。

## 5. 工具清单

### 5.1 设备工具（经 v2 指令通道执行）

| 工具名 | 参数 | 设备行为 | 返回 |
| --- | --- | --- | --- |
| `timer.set` | `seconds`（10–86400）、`label`（≤16 字） | 创建倒计时，到点响铃、亮屏、显示标签 | `timer_id` |
| `timer.cancel` | `timer_id` 或 `all: true` | 取消 | 取消数量 |
| `timer.list` | — | — | 列表：`id`、`label`、剩余秒数 |
| `alarm.set` | `time`（`HH:MM`）、`repeat`（`once`/`daily`/`weekdays`/`weekends`）、`label` | 按 RTC 时间响铃，写入 NVS，重启后保留 | `alarm_id` |
| `alarm.cancel` | `alarm_id` 或 `all: true` | 取消 | 取消数量 |
| `alarm.list` | — | — | 列表 |
| `volume.set` | `level`（0–20）或 `delta`（−20–20） | 修改音量并保存，与管理页一致 | 新音量 |
| `light.set` | `on`、`color`（预设色名）、`brightness`（0–100） | 修改 RGB 灯并保存 | 新状态 |

- 设备在 `hello.commands` 中声明支持的工具，网关只向 LLM 提供设备声明过的工具。旧固件没有声明，所以拿不到设备工具。
- 参数先由网关按 JSON Schema 校验，设备再校验一次。校验失败返回 `INVALID_ARGS`，由 LLM 向用户解释。
- 限制：倒计时最多 8 个，闹钟最多 8 个；超出时返回 `BUSY`。
- 设备没有电池时钟以外的定时手段，所以倒计时在断电后丢失，闹钟依赖 RTC，NTP 未同步时以 RTC 为准。

### 5.2 网关工具

| 工具 | 实现 | 说明 |
| --- | --- | --- |
| 联网搜索 | DeepSeek 内置 `deepseek_web_search` | 由 DeepSeek 服务端执行，网关只需在请求里开启；费用另计；只在非思考模式可用 |
| 天气 | 先用联网搜索；如需更稳定，再接 Open-Meteo（免费、无需密钥）做成 `weather.get` | 城市可在配置中设默认值 |

联网搜索默认关闭，通过配置开启，原因是要额外付费，还需要满足 DeepSeek 对公开应用的安全检查要求。

## 6. 网关设计

### 6.1 工具注册表 `gateway/tools/`

```python
class Tool:
    name: str
    description: str
    parameters: dict            # JSON Schema
    where: Literal["device", "gateway"]
    async def run(self, args: dict, ctx: ToolContext) -> dict: ...

class ToolContext:
    commands: CommandChannel | None   # v2 指令通道（见 02）
    device_commands: set[str]         # 设备声明的指令
    timezone: str
```

- 设备工具的 `run` 统一实现为：通过 `ctx.commands.call(name, args, timeout=3)` 下发，返回 `command_result.data`；失败时返回 `{"error": code}`，交给 LLM 组织回复。
- `tools.openai_schema(available)` 生成 Chat Completions 格式；[06](06-end-to-end-voice.md) 的实时框架使用同一份 `ToolSpec`，由各厂商适配器转换成自己的格式。

### 6.2 LLM 适配器

`providers/openai.py`：

- `stream(messages, tools=None, extra=None)` 产出两类事件：`TextDelta(text)` 和 `ToolCalls([...])`。
- 解析 `delta.tool_calls`：按 `index` 累加 `function.arguments` 片段，`finish_reason == "tool_calls"` 时一次性产出 `ToolCalls`。
- `extra` 用来传各供应商特有的请求参数，比如 DeepSeek 的 `thinking` 和内置搜索开关。配置中的 `options.extra_body` 原样合并进请求体。

### 6.3 管线

`Pipeline.write` 改成循环：

1. 带 `tools` 调用 LLM。文字增量照常进入分句器和 TTS。
2. 收到 `ToolCalls` 后，依次执行工具（一轮里的多个工具按顺序执行），追加 assistant 的 `tool_calls` 消息和各个 `tool` 消息。
3. 再次调用 LLM，最多重复 3 次；第 3 次请求不再带 `tools`。
4. 计时日志增加 `tool_rounds`、`tool_ms`；每个工具记录名称和结果状态，不记录参数内容。

回复上限 `max_reply_chars` 按整轮累计。工具执行期间不送任何内容给 TTS。如果执行时间超过 1 秒并且 LLM 之前没有输出任何文字，可以先播放一句本地提示（"稍等"），这一点作为可选项，看实测体验再决定。

### 6.4 配置

```jsonc
"assistant": {
  "tools": {
    "enabled": ["timer", "alarm", "volume", "light"],   // 设备工具按组开启
    "web_search": false,
    "max_rounds": 3
  }
}
```

### 6.5 HTTP 模式

HTTP 模式没有指令通道，无法等待设备返回结果。处理方式：

- HTTP 模式只提供不需要设备执行的工具（联网搜索）。
- 设备工具在 HTTP 模式下不提供给 LLM。如果以后需要，可以改成"假定成功、在响应头 `X-Commands-Base64` 中下发，由设备在播放结束后执行"，这一点另行评估。

## 7. 固件设计

| 模块 | 内容 |
| --- | --- |
| `main/voice/commands.cpp`（02 中新建的分发器） | 注册 `timer.*`、`alarm.*`、`volume.set`、`light.set`，在 `hello.commands` 中声明 |
| `main/app/reminders.{h,cpp}`（新增） | 倒计时和闹钟管理：倒计时只放在内存里；闹钟写入 NVS；每秒检查一次（基于 `clock` 模块的当前时间）；到点后触发响铃 |
| 响铃 | 用扬声器循环播放一段本地生成的提示音，屏幕显示标签，RGB 灯闪烁；按任意键停止；1 分钟后自动停止。响铃时，如果正在进行语音轮次，等本轮结束后再响 |
| `main/display` | 新增"提醒"页：显示正在进行的倒计时和下一个闹钟；响铃全屏页 |
| `main/web/index.html` | 设置页增加"提醒"列表：查看、删除 |
| 音量、灯光 | 复用 `AppSettings::save()`，与管理页、按键的行为一致 |

## 8. 测试

**网关**

- 工具注册表：只提供设备声明过的工具；参数校验失败时，返回给 LLM 的结果为 `INVALID_ARGS`。
- LLM 适配器：用假的 SSE 流，覆盖分片 `tool_calls` 的拼接（多个 `index`、`arguments` 分多段到达）、`finish_reason: tool_calls`、文字和工具调用混合出现的情况。
- 管线：
  - 一次工具往返后正常回复；
  - 达到 3 次上限后，最后一次请求不带 `tools`；
  - 设备 3 秒内没有回应时，返回超时结果；
  - 工具调用前的文字送进了 TTS；
  - 会话历史只包含最终文本。
- 上下文：拼进提示词的格式正确；不写入会话历史；日志里不出现具体数值。
- v2 端到端：用一个假设备回复 `command_result`，验证 `timer.set` 完整走通。

**固件**：在主机端测试倒计时、闹钟的时间计算（跨午夜、`weekdays` 重复规则）；实板测试响铃、按键停止、重启后闹钟仍在、NTP 未同步时以 RTC 为准。

## 9. 工作量

| 步骤 | 预计 |
| --- | --- |
| 网关：上下文拼接、工具注册表、LLM 适配器、管线循环、测试 | 1.5 天 |
| 固件：指令处理、提醒管理、响铃、提醒页 | 2 天 |
| 管理页提醒列表 | 半天 |
| 实板验收（需要你操作） | 半天 |

## 10. 风险

| 项目 | 处理 |
| --- | --- |
| 工具往返增加延迟 | 工具调用前的文字先播；计时日志记录 `tool_ms`；必要时加本地"稍等"提示 |
| LLM 误调用工具（比如把闲聊当成定时请求） | 工具描述写清楚使用条件；设备工具执行后，由 LLM 用语音复述结果，用户能马上发现并纠正 |
| 思考模式与工具、内置搜索的兼容性 | 默认关闭思考模式（`thinking: disabled`），与官方示例一致 |
| 闹钟依赖准确的时间 | 优先用 NTP 时间，没有 NTP 时用 RTC 并在回复中提示"时间可能不准" |
| 联网搜索费用 | 默认关闭；开启后在计时日志中记录调用次数 |
