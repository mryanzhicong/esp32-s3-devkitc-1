# ESP32-S3 语音网关

网关以单进程运行，通过 `config.json` 中的 `server.mode` 选择启用的接口：

- `http`：只启用 HTTP 接口，使用 `pipelines.http`。
- `ws` 或 `websocket`：只启用 WebSocket 接口，使用 `pipelines.ws`。
- `both`：同时启用两种接口，各用自己的管线。设备可以随时在 HTTP 与 WS 之间切换，网关无需重启。

修改配置后重启服务生效。未启用接口的管线不校验、不实例化。

会话历史保存在内存中，服务重启后清空。两种接口共用并发名额、频率限制和会话：同一个 `X-Session-Id` 无论走 HTTP 还是 WS，都延续同一段历史。

两种接口使用 [pipeline.py](gateway/pipeline.py) 中同一套流式管线逻辑：LLM 增量输出按句切分后送入 TTS，PCM 经有界缓存输出。HTTP 模式把 PCM 收集完后封装为 WAV 返回，WS 模式边生成边下发。设备侧协议为 v1；WS 还支持可选的 v2 协商（见下文「WS v2」）。

## API 地址速查

网关只提供下面几个路径，域名和端口由部署决定。生产环境通常由 Apache 反向代理提供 HTTPS/WSS，示例见 [deploy/apache.conf.example](deploy/apache.conf.example)；本机调试默认是 `127.0.0.1:8766`。

| 用途 | 方法 | 地址 | 认证 |
| --- | --- | --- | --- |
| 健康检查 | `GET` | `https://voice.example.com/health` | 无 |
| 文字一轮 | `POST` | `https://voice.example.com/v1/text-turn` | `X-Device-Token` |
| 语音一轮（WAV） | `POST` | `https://voice.example.com/v1/turn` | `X-Device-Token` |
| 语音流式 | `WS` | `wss://voice.example.com/ws/v1/turn` | `X-Device-Token` |

本机调试把域名换成 `127.0.0.1:8766`，协议相应改为 `http://` / `ws://`。`server.mode` 决定启用的接口：`http` 只有 HTTP 接口，`ws` 只有 WebSocket 接口，`both` 两种都有；`/health` 始终存在。

固件/网页端填写：

| 设置项 | 值 |
| --- | --- |
| 设置 → AI 网关 → HTTPS 地址 | `https://voice.example.com/v1/turn` |
| 设置 → AI 网关 → WSS 地址 | `wss://voice.example.com/ws/v1/turn` |
| 设置 → AI 网关 → 设备 Token | `config.json` 里的 `server.device_token` |


## 运行架构

![voice-gateway 运行架构](docs/architecture/voice-gateway-runtime.png)

图中是运行时主链路：设备经 Apache（生产部署可选）进入网关进程，由 HTTP v1 接口、WS v1/v2 状态机和运行时管控接入；语音管线通过上游适配器访问百炼、DeepSeek 或 SenseAudio，并逐轮记录延迟计时。可缩放的交互版是 [voice-gateway-runtime.html](docs/architecture/voice-gateway-runtime.html)（仓库里点开是源码，下载后用浏览器打开）。

## 文件结构

```text
gateway/
├── server.py                           # 唯一服务启动入口
├── gateway/
│   ├── __init__.py
│   ├── app.py                          # 应用装配与资源生命周期
│   ├── config.py                       # 统一配置校验
│   ├── runtime.py                      # 并发、限流、会话与历史
│   ├── errors.py                       # 认证、错误与日志脱敏
│   ├── audio.py                        # WAV 解析（含流式头）与立体声下混
│   ├── pipeline.py                     # 唯一的语音管线：STT → LLM → 分句 → TTS
│   ├── transports/
│   │   ├── http.py                     # HTTP v1 接口
│   │   ├── protocol.py                 # WS v2 消息校验
│   │   └── ws.py                       # WS v1/v2 状态机与播放确认窗口
│   └── providers/
│       ├── __init__.py                 # 适配器注册表
│       ├── base.py                     # 接口、公共字段与上游辅助
│       ├── openai.py                   # OpenAI 兼容 LLM（SSE）
│       ├── senseaudio.py               # SenseAudio ASR / TTS（WS 与 HTTP）
│       ├── deepseek.py                 # DeepSeek ASR / TTS
│       └── dashscope.py                # 千问（百炼）ASR / TTS（WS 与 HTTP）
├── tests/
│   ├── helpers.py                      # 测试配置与模拟 provider
│   ├── test_config.py                  # 配置校验
│   ├── test_pipeline.py                # 音频解析、分句、管线
│   ├── test_http.py                    # HTTP 接口与运行时
│   ├── test_ws.py                      # WS 接口与流控
│   ├── test_protocol_v2.py             # WS v2 协商、turn_id、上下文、指令与 speech_end
│   ├── test_modes.py                   # http / ws / both 模式
│   ├── test_upstream_ws.py             # 上游 WebSocket 握手、断开、超时
│   ├── test_providers.py               # 上游协议格式
│   └── test_dashscope.py               # 千问 ASR / TTS 协议与配置
├── deploy/
│   ├── apache.conf.example             # Apache 反向代理配置
│   └── voice-gateway.service.example   # systemd 服务配置
├── docs/
│   ├── qwen-adapter-plan.md            # 千问适配方案
│   └── architecture/
│       ├── voice-gateway-runtime.html  # 交互式运行架构图
│       └── voice-gateway-runtime.png   # README 用的静态架构图
├── config.example.json                 # 配置模板
├── requirements.txt                    # 运行依赖
├── requirements-dev.txt                # 测试依赖
├── README.md                           # 配置与部署说明
└── .gitignore
```

## 配置与运行

需要 Python 3.11 或更新版本。

复制 `config.example.json` 为 `config.json`，填写顶层 `server` 的模式、监听地址、端口和至少 32 字符的随机设备令牌；同时填写 `providers` 中的 `api_key`，并按 `pipelines` 选择各阶段 provider。

默认监听本机 `8766`，由 Apache 提供公网 HTTPS/WSS。

配置分成四层：

- `server`：监听、认证、并发、频率、会话和超时。
- `assistant`：提示词、历史长度和回答限制。
- `providers`：各厂商/各阶段的地址、协议、密钥和参数。
- `pipelines`：HTTP/WS 两条管线分别引用 `stt`、`llm`、`tts` 使用的 provider。

`providers` 和 `pipelines` 的写法见下文“provider 与 pipeline”。`server.mode` 决定启用哪些接口及对应管线；未启用的管线不会实例化。

密钥直接写入对应 provider 的 `api_key`。`api_key_env` 已移除；旧配置出现该字段会直接报错，不会静默忽略。

保存密钥的 `config.json` 应限制读取权限。

请求限制：

- HTTP 请求体上限为 3 MiB，WAV 时长另受 `server.max_record_seconds`（1–120 秒）限制。
- WS 录音上限取 `server.max_record_seconds` 与 15 秒中的较小值，因此 `both` 模式下可以给 HTTP 设更长的上限。
- DeepSeek ASR 单次最长 120 秒，且只支持 HTTP 模式；HTTP 模式的 3 MiB 请求体约对应 16 kHz 单声道 WAV 98 秒。需要更长录音时，要同时提高 [transports/http.py](gateway/transports/http.py) 的请求体上限。
- `server.turn_timeout_seconds` 限制整轮处理时间，超时取消上游调用并释放名额。

会话行为：

- 相同 HTTP 会话的并发请求按获取会话锁的顺序执行；WS 同一会话只接受一个活动轮次。
- 会话空闲超时后，在后续请求到达时清理；活动或排队的会话不会被清理。

```sh
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt
python server.py --config config.json
```

## HTTP 模式

请求头使用 `X-Device-Token` 认证。

`X-Session-Id` 可选，缺省为 `default`，值限 1–64 个英文字母、数字、下划线或连字符；相同编号延续会话。

| 接口 | 请求 | 成功响应 |
| --- | --- | --- |
| `GET /health` | 无需令牌 | `{"status":"ready"}`；`both` 模式见下文 |
| `POST /v1/turn` | `audio/wav`，PCM16，单/双声道（双声道先下混为单声道），8–48 kHz 且须为所选 STT 支持的采样率，时长不超过配置上限 | 单声道 PCM16 WAV；响应头 `X-Transcript-Base64`、`X-Reply-Base64` |
| `POST /v1/text-turn` | `application/json`，`{"text":"..."}`，1–4000 字符 | 单声道 PCM16 WAV；响应头 `X-Reply-Base64` |

语音请求执行 STT → LLM → TTS；文字请求执行 LLM → TTS。失败不会写入会话历史。

回复超过 `assistant.max_reply_chars` 时，网关停止读取 LLM，并在上限内最后一个句号或逗号处截断，不报错。

Base64 响应头使用 UTF-8 文本编码。用 GET 访问两个 POST 接口会返回 405。

部署后按 8.2 执行文字测试，按 8.3 执行完整语音测试。

## WS 模式

连接 `/ws/v1/turn`，认证和会话头与 HTTP 相同。

`GET /health` 返回 `{"status":"ready","transport":"websocket","protocol":1}`。`both` 模式返回 `{"status":"ready","transports":["http","websocket"],"protocol":1}`。

语音请求按以下顺序发送：

1. 收到 `ready` 后，发送 `start` 控制帧，声明 `sample_rate:16000` 和 `channels:1`。
2. 收到 `recording` 后上传 PCM16LE，每帧最多 3200 字节。
3. 录音结束时发送 `finish`。录音范围为 0.3–15 秒，还需符合配置的时长上限。

文字请求可直接发送 `{"type":"text","text":"..."}`，跳过语音识别。

服务依次发送 `thinking`、`transcript`、`audio_start`，随后输出二进制单声道 PCM16LE，采样率由 `audio_start` 给出。

需要播放字幕的设备可在 `start` 或 `text` 控制帧加入 `"captions":true`。服务会以 `{"type":"reply_text","text":"…"}` 发送回复片段，每段在交给语音合成之前发出。客户端按顺序拼接片段，并以 `done.reply` 获取最终全文。

输出使用有界窗口，客户端以 `{"type":"ack","bytes":累计字节数}` 确认已消费的音频。服务发送 `audio_end` 后等待全部确认，再发送包含回复文本的 `done`。

发生错误时服务发送 `error` 并关闭连接（v2 启用 `keep_alive_on_error` 时轮次级错误不断开，见下文「WS v2」）。客户端可发送 `cancel` 打断当前轮次。网关停止本轮上游任务并清理状态后，在同一连接上回复 `cancelled`。客户端收到确认后可以开始下一轮。

### WS v2

网关在 `ready` 中增加 `protocols: [1, 2]`，`protocol` 仍为 `1`，`audio_window_bytes` 不变，所以旧固件不受影响。新固件看到 `protocols` 含 2 时，在**第一轮 `start`/`text` 之前**发送一次：

```json
{"type":"hello","protocol":2,"firmware":"portable-1.4.0",
 "capabilities":["turn_id","keep_alive_on_error","context","commands","speech_end"],
 "commands":["echo"],
 "audio":{"downlink":["pcm_s16le"],"uplink":["pcm_s16le"]}}
```

网关回复：

```json
{"type":"hello_ack","protocol":2,
 "enabled":["turn_id","keep_alive_on_error","context","commands","speech_end"],
 "audio":{"downlink":"pcm_s16le","uplink":"pcm_s16le"}}
```

- `enabled` 是网关支持能力与设备 `capabilities` 的交集，按设备声明顺序，重复项只保留一次；只有 `enabled` 中的能力生效。`audio` 是本次连接选用的编码，v2 只支持 `pcm_s16le`（`hello.audio.downlink` 和 `uplink` 都要包含它）。
- `hello` 只能发一次，且必须在第一轮之前；重复发送或在轮次开始后发送按 `PROTOCOL` 断开。设备 5 秒内收不到 `hello_ack` 时按 v1 工作。
- `firmware` 只写进网关日志，不参与判断。设备不发 `hello` 时网关按 v1 工作，消息格式和行为与原来一致。

**轮次字段**

- `turn_id`：能力启用时，`start` / `text` 必带，1–32 个 `[A-Za-z0-9_-]` 字符（未启用时网关不要求编号，也不回带和过滤）。网关在本轮所有下行控制消息中原样带回：`recording`、`thinking`、`transcript`、`reply_text`、`audio_start`、`audio_end`、`done`、`error`、`speech_end`、`command`；`cancelled` 不带编号。设备带 `turn_id` 发送的 `ack`、`finish`、`cancel`、`command_result` 会核对当前轮次，编号不符的消息静默丢弃、不报错；消息不带编号时按当前轮次处理。
- `context`：`start` / `text` 可选，字段为 `time`、`timezone`、`time_source`（`ntp`/`rtc`/`none`）、`indoor.temperature_c`、`indoor.humidity_pct`、`volume`、`light.on`。网关逐字段校验类型和范围，非法字段丢弃并记一条 debug 日志（只记字段名），本轮照常进行；序列化后超过 1 KiB 报 `PROTOCOL`。合法上下文整理成一段文字拼进本轮系统提示词，不写入会话历史，日志里不记录具体数值。
- `trigger`：`button` 或 `wake`，只在 `start` 中，仅用于日志与计时；`end_mode`：`manual`（默认）或 `auto`，同样只在 `start` 中。

**错误处理**

- `keep_alive_on_error` 启用后，轮次级错误（`TOO_SHORT`、`NO_SPEECH`、`UPSTREAM_*`、`PROVIDER_*`、`TIMEOUT` 等）发送 `error`，连接保持。仅启用 `turn_id` 时回带编号；网关丢弃该轮仍在传输的音频、`finish` 和 `ack`，设备可在同一连接开始下一轮。
- `PROTOCOL`、`UNAUTHORIZED`、帧格式错误和空闲超时仍然断开连接；未协商 v2 时行为与 v1 完全一致。
- 网关计时日志在原有字段之外增加 `protocol` 和 `trigger`。

**设备指令**

网关只下发设备在 `hello.commands` 中声明过的指令，格式为 `{"type":"command","turn_id":…,"id":…,"name":…,"args":{…}}`。设备须在 3 秒内回复 `{"type":"command_result","turn_id":…,"id":…,"ok":true,"data":{…}}` 或 `{"type":"command_result","turn_id":…,"id":…,"ok":false,"error":"UNSUPPORTED"}`；超时按失败处理，结果交给 LLM。通用错误码为 `UNSUPPORTED`、`INVALID_ARGS`、`BUSY`、`FAILED`；本计划的实现只定义通道，测试用指令是 `echo`。

**网关判定说完**

仅当 `hello_ack.enabled` 含 `speech_end` 且 `start.end_mode` 为 `auto` 时，网关判定用户说完后下发 `{"type":"speech_end","turn_id":…,"reason":"vad"|"no_speech"|"max_duration"}`；设备收到后停止采集并发送 `finish`，后续流程不变。`manual` 模式下不下发，行为与 v1 相同。

## Linux 部署

以下命令在服务器的 **root Bash 终端**执行，按使用 `httpd` 的 Linux 系统编写。

| 部署项 | 本文取值 |
| --- | --- |
| 项目目录 | `/opt/voice-gateway` |
| 服务账户 | `voicegw` |
| systemd 服务 | `voice-gateway.service` |
| 后端端口 | `8766` |
| 示例域名 | `voice.example.com` |

`voice.example.com` 为文档示例域名，部署和测试前请替换为你自己的域名；SSH 上传使用实际的服务器登录地址。

请求经过 `设备 → Apache HTTPS/WSS → 127.0.0.1:8766 → 模型服务`。

HTTP 和 WS 使用同一个后端端口，`both` 模式下两者同时可用。修改模式后只需重启一个 Python 服务，Apache 的代理规则无需随模式切换。

### 1. 确认环境和端口

```sh
python3 --version
httpd -v
systemctl status httpd --no-pager
ss -ltnp 'sport = :8766'
```

若 `python3` 低于 3.11，先安装新版 Python 和对应的 venv/pip 支持，后续建环境时使用 `python3.11` 等实际解释器。

端口有监听时，先核对 `ss` 输出中的进程与服务，安排停止占用端口的实例，再启动本项目。

若决定使用其他端口，必须同时修改 `config.json` 和 `deploy/apache.conf.example` 中的后端端口。

以下步骤假定 Apache 已安装。

使用 Debian/Ubuntu 的 Apache 安装时，管理命令通常为 `apache2ctl`、服务名为 `apache2`，模块通过该系统的 Apache 配置方式启用；文中的 `httpd` 命令需相应替换。

### 2. 创建账户并上传项目

```sh
getent group voicegw >/dev/null || groupadd --system voicegw
id voicegw >/dev/null 2>&1 || useradd --system --gid voicegw \
  --home-dir /opt/voice-gateway --no-create-home \
  --shell /sbin/nologin voicegw
install -d -o root -g voicegw -m 0750 /opt/voice-gateway
```

`nologin` 若位于 `/usr/sbin/nologin`，创建账户时使用本机实际路径。

通过 SFTP/SCP 将项目上传到 `/opt/voice-gateway`。该目录应直接包含 `server.py`，不要多嵌套一层同名目录。

上传范围：

- 运行与部署：`server.py`、整个 `gateway/`、`requirements.txt`、`config.example.json`、`deploy/`。
- 按需上传：`README.md`；服务器要执行回归测试时，再上传 `tests/` 和 `requirements-dev.txt`。
- 不上传：`bak/`、本地依赖、缓存和虚拟环境。

```sh
cd /opt/voice-gateway
ls -l server.py requirements.txt config.example.json
ls -l gateway/app.py deploy/voice-gateway.service.example
```

### 3. 安装依赖

使用确认过版本的解释器创建服务器自己的虚拟环境：

```sh
cd /opt/voice-gateway
python3 -m venv .venv
source .venv/bin/activate
python --version
pip install --upgrade pip
pip install -r requirements.txt
pip check
```

`pip check` 的预期输出为 `No broken requirements found`。

如果新版解释器名是 `python3.11`，将第一条建环境命令换成 `python3.11 -m venv .venv`。

后续交互命令均在已激活的虚拟环境中执行。

重新登录或新开终端后，先执行 `cd /opt/voice-gateway` 和 `source .venv/bin/activate`。

结束时可执行 `deactivate`。

systemd 独立启动进程，服务单元中的 `ExecStart` 使用虚拟环境解释器的绝对路径。

### 4. 创建并填写配置

仅首次创建配置，已有 `config.json` 时继续编辑它：

```sh
cd /opt/voice-gateway
umask 077
test -e config.json || cp config.example.json config.json
python -c 'import secrets; print(secrets.token_urlsafe(32))'
```

将随机输出填到 `server.device_token`，设备也使用同一个令牌。接着编辑 `config.json`：

| 字段 | 填写方式 |
| --- | --- |
| `server.host` / `server.port` | 使用当前代理时保持 `127.0.0.1` / `8766` |
| `server.mode` | `http`、`ws` 或 `both`；`websocket` 与 `ws` 等价。设备会在两种协议间切换时用 `both` |
| `server.device_token` | 至少 32 字符的独立设备令牌，替换模板占位值 |
| `providers` | 各厂商/阶段的地址、协议、`api_key` 和 `options` |
| `pipelines` | HTTP/WS 管线，按 `stt`、`llm`、`tts` 引用 provider |
| `assistant.system_prompt` | 助手提示词 |
| `assistant.history_turns` / `max_reply_chars` | 历史轮数与回复字符上限 |
| `assistant.text_chunk_chars` | 送给 TTS 的文本分段上限；优先在句末切分，其次在逗号、顿号或空格处，最后才按长度硬切 |
| `server.audio_window_bytes` | WS 音频确认窗口，4096–65536 范围内的偶数，模板为 65536 |

密钥直接写入 provider 的 `api_key`。各阶段可以使用同一厂商 key，也可以分别覆盖；模型名、音色及调用权限以实际账号为准。

#### provider 与 pipeline

`providers` 定义“怎么调用”，`pipelines` 定义“用谁”。路由格式为：

```text
vendor.stage            例如 deepseek.llm、senseaudio.stt
vendor.stage.variant    例如 deepseek.tts.ws、senseaudio.tts.http
```

公共字段放在 stage 外层：

| 字段 | 说明 |
| --- | --- |
| `protocol` | 适配器协议：`openai`、`senseaudio`、`deepseek`、`dashscope` |
| `endpoint_url` | STT/TTS 的完整 URL；LLM 使用 `base_url` |
| `api_key` | 直接写入的密钥；留空则不发送认证头。可放在 vendor 层作为默认值，stage 内同名值优先 |
| `timeout_seconds` | 该阶段超时，1–120 秒 |
| `options` | provider 私有参数，例如 `model`、`voice_id`、`sample_rate`。每个适配器只接受自己声明的字段，未知字段或越界取值在启动时报错 |

适配器由 `protocol` 和 URL 协议头共同决定：`wss://` 选择流式适配器，`https://` 选择 HTTP 适配器。可用组合：

| 阶段 | `protocol` | `ws(s)://` | `http(s)://` |
| --- | --- | --- | --- |
| `llm` | `openai` | — | Chat Completions（SSE） |
| `stt` | `senseaudio` | 实时识别，仅 16 kHz | 文件转写 |
| `stt` | `deepseek` | — | 整段识别 |
| `stt` | `dashscope` | 千问实时识别，任意采样率 | 千问整段识别 |
| `tts` | `senseaudio` | 流式合成 | 一次性合成 |
| `tts` | `deepseek` | 流式合成 | 整段合成（请求 PCM） |
| `tts` | `dashscope` | 流式合成（文本增量输入） | 流式合成（SSE 返回 Base64 PCM） |

SenseAudio TTS 的 `speed` 为 0.5–2、`vol` 为 0.01–10、`pitch` 为 −12–12，`sample_rate` 取 8000/16000/22050/24000/32000/44100。

示例配置的路由是：

- HTTP：`deepseek.stt.http` → `deepseek.llm` → `deepseek.tts.http`（三项都是 DeepSeek 原生 HTTP 接口）
- WS：`qwen.stt.ws` → `deepseek.llm` → `qwen.tts.ws`（WS 需要流式 ASR；SenseAudio 停服后由千问承担）

WS 模式要求流式 ASR：DeepSeek ASR、SenseAudio 文件转写和千问整段识别都是非流式接口，**WS 模式不接受 `deepseek.stt.http`、`senseaudio.stt.http` 和 `qwen.stt.http`**，配置校验会直接报错。需要它们时请配置在 `pipelines.http`。DeepSeek ASR 只接受 8000/16000/22050/24000/32000/44100/48000 Hz 的录音，其他采样率返回 422；千问 ASR 接受任意采样率。

DeepSeek TTS 固定输出 24 kHz 单声道 PCM。HTTP 适配器也请求 `pcm` 格式，由网关自己封装 WAV，避免流式 WAV 头的长度字段问题。

DeepSeek ASR 没有 `model`、`language` 参数；DeepSeek TTS 只接受 `voice_id`（`stella` 或 `tide`）和 `filter_markdown`，不支持 `model`、`speed`、`vol`、`pitch`、`format`、`sample_rate`。这些字段写在 DeepSeek stage 里会直接报错，不会静默忽略。

DeepSeek LLM 的 `options.model` 使用 `deepseek-flash`（V4.1-Flash）；ASR/TTS 是独立的 `/v1/tools/asr`、`/v1/tools/tts` 工具接口，不设置 `model`。如果改用 Chat Completions 的 `deepseek-flash` 内置工具方式来串联语音能力，那是另一套请求形态，不是当前网关的独立工具 API 路径。

#### 千问 / 百炼

千问语音接口走阿里云百炼（Model Studio）。在百炼控制台获取 API Key 和业务空间 ID，地域选华北 2（北京）。域名有两种写法：

- 专属域名：`{WorkspaceId}.cn-beijing.maas.aliyuncs.com`（文档建议使用；示例配置用 `{WorkspaceId}` 占位，部署前必须替换）
- 旧域名：`dashscope.aliyuncs.com`（仍可用）

四个接口的路径：

| 接口 | 路径 |
| --- | --- |
| WS ASR、WS TTS | `/api-ws/v1/inference`（两者共用，靠 `run-task` 里的 `task` 区分） |
| HTTP ASR | `/api/v1/services/aigc/multimodal-generation/generation` |
| HTTP TTS | `/api/v1/services/audio/tts/SpeechSynthesizer` |
| LLM | `/compatible-mode/v1`（OpenAI 兼容） |

模型与参数：

- ASR：WS 用 `qwen-audio-3.1-asr-flash-streaming`，HTTP 用 `qwen-audio-3.1-asr-flash`。
- TTS：`qwen-audio-3.1-tts-flash`，`voice` 以账号可用音色为准（示例配置用占位 `YOUR_VOICE_ID`）。`sample_rate` 取 8000/16000/22050/24000/44100/48000，HTTP TTS 还多一个 12000；`volume` 为 0–100，`rate`、`pitch` 为 0.5–2.0。
- ASR 可选 `language_hints`（最多 4 个）和 `keep_dialect`；WS ASR 另有 `vad_model`（`near_meeting_16k` / `far_field_meeting_16k`）和 `max_sentence_silence`（200–6000 ms）。
- LLM 使用 OpenAI 兼容地址，`protocol` 填 `openai`，模型名以控制台为准（示例为 `qwen4-max`）。

HTTP ASR 把整段录音封装成 WAV 后以 Base64 Data URI 提交，上游限制单条不超过 5 分钟；网关自身的 HTTP 请求体上限是 3 MiB，16 kHz 单声道约 98 秒，实际以这个为界。

千问 WS TTS 与 LLM 并行建立连接，在收到第一个文本块后才发送 `run-task`。如果发送 `run-task` 或等待 `task-started` 时连接关闭或超时，网关会重连一次，并保留首段文本。首次等待最多 5 秒，重连后使用配置的超时。任务启动后，两次文本提交间隔超过 23 秒时，上游仍可能断开。WS ASR 和 WS TTS 都不跨轮复用连接。

如果 WS 想用 DeepSeek TTS，只切换 TTS 一项即可：

```json
"ws": {
  "stt": "qwen.stt.ws",
  "llm": "deepseek.llm",
  "tts": "deepseek.tts.ws"
}
```

HTTP 想改用千问时，`pipelines.http` 换成 `qwen.stt.http`、`qwen.llm`（或继续用 `deepseek.llm`）、`qwen.tts.http`。

修改配置后运行：

```sh
python - <<'PY'
import json
from gateway.config import validate
with open('config.json', encoding='utf-8') as file:
    config = validate(json.load(file))
print('配置通过，模式:', config.server['mode'], '端口:', config.server['port'])
PY
```

### 5. 设置文件权限并验证配置

程序由 root 管理，服务账户只需读取和执行：

```sh
cd /opt/voice-gateway
chown -R root:voicegw /opt/voice-gateway
chmod -R u+rwX,g+rX,o-rwx /opt/voice-gateway
chmod 0750 /opt/voice-gateway
chmod 0640 config.json
runuser -u voicegw -- bash <<'SH'
source .venv/bin/activate
python - <<'PY'
import json
from gateway.config import validate
with open('config.json', encoding='utf-8') as file:
    config = validate(json.load(file))
print('配置通过，模式:', config.server['mode'], '端口:', config.server['port'])
PY
SH
```

预期输出示例：

```text
配置通过，模式: http 端口: 8766
```

输出显示当前模式和端口，`websocket` 统一显示为 `ws`。`both` 模式会同时校验两条管线。校验范围为 JSON、令牌、上游 URL 和参数范围。

若提示权限不足，用 `namei -l /opt/voice-gateway/config.json` 检查路径各层权限。

虚拟环境中的解释器需要执行权限，不应对全部文件统一设置 `0640`。

### 6. 安装 systemd 服务

首次安装：

```sh
install -o root -g root -m 0644 deploy/voice-gateway.service.example \
  /etc/systemd/system/voice-gateway.service
```

如果服务器已有同名服务，先备份现有单元并核对它的用途、`WorkingDirectory`、`ExecStart` 和自定义环境设置，再更新该单元。

模板使用绝对路径，部署目录变化时两处都要修改。

密钥已经写在 `config.json` 的 provider `api_key` 中，不需要额外的 systemd 环境文件。确认服务账户只能读取该文件：

```sh
chmod 0640 config.json
```

`api_key_env` 已不再支持；不要把密钥放进 `EnvironmentFile` 或 unit 的 `Environment=`，网关不会读取它们。

启动并检查：

```sh
systemctl daemon-reload
systemctl enable voice-gateway.service
systemctl restart voice-gateway.service
systemctl status voice-gateway.service --no-pager -l
journalctl -u voice-gateway.service -n 50 --no-pager
ss -ltnp 'sport = :8766'
curl -i http://127.0.0.1:8766/health
```

检查结果应满足：

- 服务状态为 `active (running)`。
- 后端只监听 `127.0.0.1:8766`。
- HTTP 模式的健康响应为 `{"status":"ready"}`；WS 模式另外包含 `transport: websocket` 和 `protocol: 1`；`both` 模式包含 `transports: ["http","websocket"]` 和 `protocol: 1`。

### 7. 接入 Apache HTTPS/WSS

本机 `/health` 正常后再配置代理。

确认域名 DNS 指向服务器，现有 HTTPS 虚拟主机的 `ServerName` 为 `voice.example.com`，证书覆盖该域名。

若域名和证书已经可用，直接修改现有虚拟主机的代理规则。

```sh
httpd -M | grep -E 'ssl_module|proxy_module|proxy_http_module|proxy_wstunnel_module'
httpd -S
```

本项目示例使用 `mod_proxy`、`mod_proxy_http` 和 `mod_proxy_wstunnel`，HTTPS 还需要 `mod_ssl`。按系统实际配置启用缺失模块。

较新 Apache 的 WebSocket 升级也可由 `mod_proxy_http` 处理。[Apache WebSocket 代理说明](https://httpd.apache.org/docs/2.4/mod/mod_proxy_wstunnel.html)。

编辑 `httpd -S` 所示的域名 HTTPS 虚拟主机，将其中的代理规则替换为 `deploy/apache.conf.example` 的内容，放在 `<VirtualHost ...:443>` 内。

示例文件只包含代理规则。保留虚拟主机现有的 `ServerName`、证书路径和日志设置，并移除重复的 `ProxyPass /`。

模板的 `/ws/` 和 `/` 都指向 `8766`。

代理规则的顺序如下：

- `/ws/` 放在 `/` 前面，先匹配的规则生效。
- `/` 为其余路径兜底，包括 `/health`。

[Apache 代理匹配顺序](https://httpd.apache.org/docs/2.4/mod/mod_proxy.html#proxypass)。

```sh
httpd -t && systemctl reload httpd
curl -i https://voice.example.com/health
```

预期语法检查返回 `Syntax OK`，公网 `/health` 与本机响应一致。

公网开放 HTTPS 的 443 端口；8766 保持本机监听。

若本机正常而公网返回 503，检查 Apache 错误日志和系统审计日志。

启用 SELinux 的系统只有在日志明确显示 httpd 连接后端被拒绝时，才按服务器策略配置 `httpd_can_network_connect` 等权限。

### 8. 验证真实模型与设备

按“本机服务 → 公网代理 → 模型链路 → 设备”的顺序测试，上一层正常后再检查下一层。只执行当前模式对应的测试，真实模型调用可能产生费用。

先进入项目目录并激活虚拟环境：

```sh
cd /opt/voice-gateway
source .venv/bin/activate
```

若服务器 curl 版本不支持 `--fail-with-body`，可去掉该参数，依据输出的 HTTP 状态码判断结果；非 200 响应应作为错误处理。

测试步骤按用途选择：

| 测试目的 | 执行步骤 |
| --- | --- |
| HTTP 文字链路 | 8.1 → 8.2 |
| HTTP 完整语音链路 | 准备真实录音 → 8.1 → 8.3 |
| WS 文字链路 | 8.1 → 8.4 → 8.5 的文字测试 |
| WS 完整语音链路 | 准备真实录音 → 8.1 → 8.4 → 8.5 的录音测试 |

两种模式共用下面的录音准备流程。只做健康检查或文字测试时可跳过。

分别验收两种接口时，可以直接用 `both` 模式，不必切换重启；也可以按第 9 步切换并重启服务，再执行对应模式的测试。

#### 准备真实录音：HTTP / WS 通用

**第一步，在电脑或手机上录音。**

录制 3–5 秒语音，例如朗读“你好，请告诉我你能做什么”。保存为 `voice-source.wav` 或 `voice-source.m4a`，播放确认人声清晰。

**第二步，从电脑上传到服务器。**

在电脑终端进入录音所在文件夹，按文件格式选择一条命令。

WAV：

```sh
scp ./voice-source.wav root@voice.example.com:/tmp/voice-source.wav
```

M4A：

```sh
scp ./voice-source.m4a root@voice.example.com:/tmp/voice-source.m4a
```

SSH 地址、账户和端口按实际登录方式填写。也可通过 SFTP 上传到服务器的 `/tmp/` 目录。

**第三步，回到服务器终端，确认上传成功。**

```sh
cd /opt/voice-gateway
source .venv/bin/activate
```

按上传文件设置源路径，选择一条：

```sh
VOICE_SOURCE=/tmp/voice-source.wav
```

```sh
VOICE_SOURCE=/tmp/voice-source.m4a
```

检查源文件和转换工具：

```sh
ls -lh "$VOICE_SOURCE"
ffmpeg -version
```

确认录音文件存在且大小非零、ffmpeg 已安装，再继续转换。

**第四步，在服务器转换为统一测试格式。**

输出固定为 `/tmp/voice-input.wav`，保留原录音文件。

下面的 `-y` 允许覆盖之前生成的同名测试输出。

```sh
VOICE_RECORD_LIMIT=$(python -c 'import json; c=json.load(open("config.json", encoding="utf-8")); print(min(15, c["server"].get("max_record_seconds", 15)))')
ffmpeg -hide_banner -y -i "$VOICE_SOURCE" \
  -ar 16000 -ac 1 -c:a pcm_s16le \
  -t "$VOICE_RECORD_LIMIT" /tmp/voice-input.wav
```

WAV 源文件的实际转换输出示例：

```text
[aist#0:0/pcm_s16le @ 0x5633f9774a80] Guessed Channel Layout: mono
Input #0, wav, from '/tmp/voice-source.wav':
  Duration: 00:00:07.52, bitrate: 512 kb/s
  Stream #0:0: Audio: pcm_s16le ([1][0][0][0] / 0x0001), 32000 Hz, 1 channels, s16, 512 kb/s
Stream mapping:
  Stream #0:0 -> #0:0 (pcm_s16le (native) -> pcm_s16le (native))
Press [q] to stop, [?] for help
Output #0, wav, to '/tmp/voice-input.wav':
  Metadata:
    ISFT            : Lavf60.16.100
  Stream #0:0: Audio: pcm_s16le ([1][0][0][0] / 0x0001), 16000 Hz, mono, s16, 256 kb/s
    Metadata:
      encoder         : Lavc60.31.102 pcm_s16le
[out#0/wav @ 0x5633f974df80] video:0kB audio:235kB subtitle:0kB other streams:0kB global headers:0kB muxing overhead: 0.032414%
size=     235kB time=00:00:07.51 bitrate= 256.1kbits/s speed=1.38e+03x
```

核对 `Output` 下的音频格式为 `pcm_s16le`、`16000 Hz`、`mono`、`s16`，输出文件为 `/tmp/voice-input.wav`。

转换保留录音开头，最长为配置上限和 15 秒中的较小值。

**第五步，校验转换结果。**

```sh
python - <<'PY'
import json
import wave
from pathlib import Path
path = Path('/tmp/voice-input.wav')
assert path.is_file() and path.stat().st_size > 0, '缺少转换后的录音文件'
with open('config.json', encoding='utf-8') as file:
    limit = min(15, json.load(file)['server'].get('max_record_seconds', 15))
with wave.open(str(path), 'rb') as wav:
    assert (wav.getnchannels(), wav.getsampwidth(), wav.getframerate(),
            wav.getcomptype()) == (1, 2, 16000, 'NONE'), '录音格式不符合要求'
    frames = wav.getnframes()
    assert 4800 <= frames <= 16000 * limit, '录音时长不符合要求'
    assert len(wav.readframes(frames)) == frames * 2, '录音文件不完整'
    print('输入录音校验通过:', path)
    print('WAV: 1 声道, 16 位, 16000 Hz, 时长:', round(frames / 16000, 2), '秒')
PY
```

预期输出示例，时长以实际音频为准：

```text
输入录音校验通过: /tmp/voice-input.wav
WAV: 1 声道, 16 位, 16000 Hz, 时长: 7.52 秒
```

通过后，HTTP 和 WS 均使用 `/tmp/voice-input.wav` 发送语音请求。

#### 8.1 服务与代理检查：不调用模型

```sh
cd /opt/voice-gateway
systemctl is-active voice-gateway.service
curl --fail-with-body -sS http://127.0.0.1:8766/health; echo
curl --fail-with-body -sS https://voice.example.com/health; echo
journalctl -u voice-gateway.service -n 30 --no-pager
```

`systemctl is-active` 预期输出：

```text
active
```

HTTP 模式的健康响应：

```json
{"status":"ready"}
```

WS 模式（`ws` 或 `websocket`）的健康响应：

```json
{"status":"ready","transport":"websocket","protocol":1}
```

`both` 模式的健康响应：

```json
{"status":"ready","transports":["http","websocket"],"protocol":1}
```

本机和公网应返回当前启用模式的相同响应。

本机失败时先查看 Python 服务日志；本机正常而公网失败时，再检查 Apache、域名和证书。

健康检查通过后，继续执行对应模式的模型链路测试。

在同一个终端读取设备令牌，后面的模型测试共用它：

```sh
read -rsp '设备令牌: ' DEVICE_TOKEN; echo
export DEVICE_TOKEN
```

#### 8.2 HTTP 文字测试：验证 LLM → TTS

仅在 `mode: http` 时执行。先测试本机：

```sh
VOICE_HTTP_URL=http://127.0.0.1:8766
```

执行文字请求：

```sh
: "${DEVICE_TOKEN:?请先按8.1读取并导出设备令牌}"
curl --fail-with-body -sS --max-time 240 \
  -D /tmp/voice-test-headers.txt -o /tmp/voice-text-reply.wav \
  -w 'HTTP %{http_code}\n' \
  -H "X-Device-Token: $DEVICE_TOKEN" \
  -H 'X-Session-Id: server-check' -H 'Content-Type: application/json' \
  --data '{"text":"你好，请用一句话介绍自己"}' \
  "$VOICE_HTTP_URL/v1/text-turn"
```

预期输出：

```text
HTTP 200
```

测试输出文件：

- `/tmp/voice-test-headers.txt`：响应头，应包含 `Content-Type: audio/wav` 和 `X-Reply-Base64`。
- `/tmp/voice-text-reply.wav`：响应音频。

解码回答并检查 WAV：

```sh
python - <<'PY'
import base64
import wave
from pathlib import Path
for line in Path('/tmp/voice-test-headers.txt').read_text().splitlines():
    key, sep, value = line.partition(':')
    if sep and key.lower() in ('x-transcript-base64', 'x-reply-base64'):
        print(key, base64.b64decode(value.strip()).decode('utf-8'))
with wave.open('/tmp/voice-text-reply.wav', 'rb') as wav:
    print('WAV:', wav.getnchannels(), '声道,', wav.getsampwidth() * 8,
          '位,', wav.getframerate(), 'Hz,', wav.getnframes(), '帧')
    assert wav.getnchannels() == 1 and wav.getsampwidth() == 2 and wav.getnframes() > 0
PY
```

预期输出示例，回复内容和音频长度以实际结果为准：

```text
x-reply-base64 你好，我是你的桌面语音助手，可以陪你聊天、回答问题，也能帮你处理一些日常小任务。
WAV: 1 声道, 16 位, 32000 Hz, 240640 帧
```

接下来执行：

1. 下载 `/tmp/voice-text-reply.wav` 试听，确认声音正常。
2. 本机通过后执行 `VOICE_HTTP_URL=https://voice.example.com`，重新执行文字请求及 WAV 检查命令，验证公网链路。不要重新执行设置本机地址的命令。

请求失败时查看响应文件和服务日志。

#### 8.3 HTTP 录音测试：验证 STT → LLM → TTS

仅在 `mode: http` 时执行。前置条件：已校验 `/tmp/voice-input.wav`，并在 8.1 读取、导出了 `DEVICE_TOKEN`。

在服务器终端先测试本机：

```sh
VOICE_HTTP_URL=http://127.0.0.1:8766
```

发送录音请求：

```sh
: "${DEVICE_TOKEN:?请先按8.1读取并导出设备令牌}"
curl --fail-with-body -sS --max-time 240 \
  -D /tmp/voice-test-headers.txt -o /tmp/voice-audio-reply.wav \
  -w 'HTTP %{http_code}\n' \
  -H "X-Device-Token: $DEVICE_TOKEN" \
  -H 'X-Session-Id: server-check' -H 'Content-Type: audio/wav' \
  --data-binary @/tmp/voice-input.wav \
  "$VOICE_HTTP_URL/v1/turn"
```

预期终端输出：

```text
HTTP 200
```

非 200 时先查看 `/tmp/voice-audio-reply.wav` 中的错误响应和服务日志；只有请求成功后再执行下面的解码、WAV 检查：

```sh
python - <<'PY'
import base64
import wave
from pathlib import Path
headers = {}
for line in Path('/tmp/voice-test-headers.txt').read_text().splitlines():
    key, sep, value = line.partition(':')
    if sep:
        headers[key.lower()] = value.strip()
for key in ('x-transcript-base64', 'x-reply-base64'):
    assert key in headers, '响应缺少 ' + key
    print(key, base64.b64decode(headers[key]).decode('utf-8'))
with wave.open('/tmp/voice-audio-reply.wav', 'rb') as wav:
    assert wav.getnchannels() == 1 and wav.getsampwidth() == 2 and wav.getnframes() > 0
    print('WAV:', wav.getnchannels(), '声道,', wav.getsampwidth() * 8,
          '位,', wav.getframerate(), 'Hz,', wav.getnframes(), '帧')
PY
```

预期输出示例，识别文字、回答和音频长度以实际结果为准：

```text
x-transcript-base64 你好，我是运行在你电脑上的中文语音助手。可以帮你查信息解答问题也能陪你聊天。
x-reply-base64 哈哈，这像我的自我介绍——不过我是你的语音助手，你才是这台电脑的主人。有什么想让我帮忙的？
WAV: 1 声道, 16 位, 32000 Hz, 209920 帧
```

逐项检查：

- `x-transcript-base64` 解码后的文字应符合实际录音内容。
- `x-reply-base64` 解码后的回答应符合录音提出的问题。
- 下载 `/tmp/voice-audio-reply.wav` 试听，确认声音清楚、完整。

本机通过后执行 `VOICE_HTTP_URL=https://voice.example.com`，重新执行本节的 curl 请求及解码检查命令，验证公网完整链路。重复请求时不要再次执行设置本机地址的那一行。

#### 8.4 WS 握手检查：不调用模型

仅在 `mode: ws` 或 `websocket` 时执行。先设置本机地址：

```sh
export VOICE_WS_URL=ws://127.0.0.1:8766/ws/v1/turn
```

执行握手检查：

```sh
: "${DEVICE_TOKEN:?请先按8.1读取并导出设备令牌}"
python - <<'PY'
import asyncio
import json
import os
from websockets.asyncio.client import connect
async def main():
    async with connect(os.environ['VOICE_WS_URL'],
                       additional_headers={'X-Device-Token': os.environ['DEVICE_TOKEN'],
                                           'X-Session-Id': 'server-check'},
                       proxy=None, open_timeout=15) as socket:
        event = json.loads(await asyncio.wait_for(socket.recv(), 15))
        print(event)
        assert event.get('type') == 'ready' and event.get('protocol') == 1
asyncio.run(main())
PY
```

预期输出如下（窗口大小与 `server.audio_window_bytes` 配置一致）：

```text
{'type': 'ready', 'protocol': 1, 'audio_window_bytes': 65536}
```

本机通过后执行 `export VOICE_WS_URL=wss://voice.example.com/ws/v1/turn`，只重复执行握手检查命令块，验证公网握手。不要重新执行设置本机地址的命令。

#### 8.5 WS 模型链路测试：接收 PCM、发送 ACK、保存 WAV

**第一步，设置测试地址。**

```sh
export VOICE_WS_URL=ws://127.0.0.1:8766/ws/v1/turn
```

**第二步，选择一种输入。以下两项只执行一项。**

**录音测试：STT → LLM → TTS。** 使用前面已转换并校验的 `/tmp/voice-input.wav`：

```sh
export VOICE_TEST_WAV=/tmp/voice-input.wav
```

**文字测试：LLM → TTS。** 使用代码中的固定文字：

```sh
unset VOICE_TEST_WAV
```

**第三步，执行共用测试代码。** 更改地址或输入后，只重新执行这个 Python 命令块：

```sh
: "${DEVICE_TOKEN:?请先按8.1读取并导出设备令牌}"
python - <<'PY'
import asyncio
import json
import os
import tempfile
import wave
from pathlib import Path
from websockets.asyncio.client import connect

async def main():
    source = os.environ.get('VOICE_TEST_WAV')
    pcm = None
    if source:
        with wave.open(source, 'rb') as wav:
            assert (wav.getnchannels(), wav.getsampwidth(), wav.getframerate(),
                    wav.getcomptype()) == (1, 2, 16000, 'NONE'), '输入须为16kHz单声道PCM16'
            frames = wav.getnframes()
            assert 4800 <= frames <= 240000, '录音须为0.3～15秒'
            pcm = wav.readframes(frames)
            assert len(pcm) == frames * 2, '录音不完整'
    output = Path('/tmp/voice-ws-reply.wav')
    assert not source or Path(source).resolve() != output, '输入和输出不能相同'
    ready = asyncio.Event()
    sender = writer = temporary = None
    received, ended = 0, False

    async def upload(socket):
        await ready.wait()
        for offset in range(0, len(pcm), 3200):
            await socket.send(pcm[offset:offset + 3200])
            await asyncio.sleep(0.1)
        await socket.send(json.dumps({'type': 'finish'}))

    try:
        async with connect(os.environ['VOICE_WS_URL'], additional_headers={
            'X-Device-Token': os.environ['DEVICE_TOKEN'], 'X-Session-Id': 'server-check'
        }, proxy=None, compression=None, open_timeout=15) as socket:
            hello = json.loads(await asyncio.wait_for(socket.recv(), 15))
            assert hello.get('type') == 'ready' and hello.get('protocol') == 1
            command = ({'type': 'start', 'sample_rate': 16000, 'channels': 1}
                       if pcm is not None else
                       {'type': 'text', 'text': '你好，请用一句话介绍自己'})
            await socket.send(json.dumps(command, ensure_ascii=False))
            if pcm is not None:
                sender = asyncio.create_task(upload(socket))
            async with asyncio.timeout(240):
                async for message in socket:
                    if isinstance(message, bytes):
                        assert writer and not ended and len(message) % 2 == 0
                        writer.writeframesraw(message)
                        received += len(message)
                        await socket.send(json.dumps({'type': 'ack', 'bytes': received}))
                        continue
                    event = json.loads(message)
                    print(event)
                    kind = event.get('type')
                    if kind == 'error':
                        raise RuntimeError(event)
                    if kind == 'recording':
                        ready.set()
                    elif kind == 'audio_start':
                        assert writer is None and event['channels'] == 1 and event['format'] == 'pcm_s16le'
                        fd, temporary = tempfile.mkstemp(prefix='voice-ws-', suffix='.partial', dir='/tmp')
                        os.close(fd)
                        writer = wave.open(temporary, 'wb')
                        writer.setparams((1, 2, int(event['sample_rate']), 0, 'NONE', 'not compressed'))
                    elif kind == 'audio_end':
                        assert event['bytes'] == received
                        ended = True
                    elif kind == 'done':
                        assert writer and ended and received > 0, '回复音频不完整'
                        if sender:
                            await sender
                        writer.close()
                        writer = None
                        os.replace(temporary, output)
                        temporary = None
                        print('成功，音频保存到', output)
                        return
                raise RuntimeError('连接在done之前关闭')
    finally:
        if sender:
            sender.cancel()
            await asyncio.gather(sender, return_exceptions=True)
        if writer:
            writer.close()
        if temporary:
            Path(temporary).unlink(missing_ok=True)

asyncio.run(main())
PY
```

文字测试的预期输出示例（回复文本和音频字节数以实际结果为准）：

```text
{'type': 'thinking'}
{'type': 'transcript', 'text': '你好，请用一句话介绍自己'}
{'type': 'audio_start', 'sample_rate': 32000, 'channels': 1, 'format': 'pcm_s16le'}
{'type': 'audio_end', 'bytes': 409600}
{'type': 'done', 'reply': '你好，我是运行在桌面设备上的中文语音助手，可以实时用语音陪你聊天、回答问题。'}
成功，音频保存到 /tmp/voice-ws-reply.wav
```

录音测试的实际输出示例：

```text
{'type': 'recording', 'sample_rate': 16000, 'channels': 1}
{'type': 'thinking'}
{'type': 'transcript', 'text': '你好，我是运行在你电脑上的中文语音助手。可以帮你查信息解答问题也能陪你聊天'}
{'type': 'audio_start', 'sample_rate': 32000, 'channels': 1, 'format': 'pcm_s16le'}
{'type': 'audio_end', 'bytes': 552960}
{'type': 'done', 'reply': '哈哈，这句像是我的台词——我才是运行在你电脑上的中文语音助手，有什么想查或想聊的尽管说吧。'}
成功，音频保存到 /tmp/voice-ws-reply.wav
```

其中 `transcript` 应符合 `/tmp/voice-input.wav` 的语音内容。

**第四步，检查结果并测试公网。** 下载 `/tmp/voice-ws-reply.wav` 试听。本机通过后切换地址：

```sh
export VOICE_WS_URL=wss://voice.example.com/ws/v1/turn
```

保留所选输入，只重新执行第三步的 Python 命令块，验证公网链路。

验收结果：收到 `done`，生成非空 WAV，识别内容和回答正确，音频可正常播放。

#### 8.6 设备验收与测试结束

服务端测试通过后，设备按启用模式选择地址：

- HTTP：`https://voice.example.com/v1/turn`
- WS：`wss://voice.example.com/ws/v1/turn`

设备必须使用相同的网关令牌并校验服务器 TLS 证书。

设备验收项目：

- 两种模式：短句、较长回答、同一会话连续多轮、录音上限、断网恢复。
- WS 模式：输出连续、尾音完整，设备持续发送累计 ACK。

测试结束清除终端变量，按需删除 `/tmp/voice-*.wav` 等测试生成的文件：

```sh
unset DEVICE_TOKEN VOICE_HTTP_URL VOICE_WS_URL VOICE_TEST_WAV VOICE_RECORD_LIMIT VOICE_SOURCE
```

任何一步失败时，先查看 `journalctl -u voice-gateway.service -n 80 --no-pager`，再按故障范围定位：

| 测试现象 | 优先检查 |
| --- | --- |
| HTTP 文字成功、录音失败 | STT 配置与录音格式 |
| 本机 WS 完整链路成功、公网失败 | Apache WebSocket 升级代理 |
| 服务端音频正常、设备无声 | 设备录音、缓存与播放链路 |

### 9. 日常更新和模式切换

代码、`config.json` 或环境文件修改后执行：

```sh
systemctl restart voice-gateway.service
systemctl status voice-gateway.service --no-pager -l
journalctl -u voice-gateway.service -n 50 --no-pager
curl -i http://127.0.0.1:8766/health
```

其他更新操作：

- systemd 单元或 drop-in：执行 `systemctl daemon-reload`，再重启服务。
- Apache 配置：执行 `httpd -t`，通过后执行 `systemctl reload httpd`。
- 运行依赖：在服务器虚拟环境里执行 `pip install -r requirements.txt`。

上传新代码时保留已填好的 `config.json`。

设备需要在 HTTP 与 WS 之间切换时，使用 `both` 模式：两条管线都填好后重启一次，之后设备切换不再需要改网关。只用一种协议时，先填好目标模式的模型设置，再修改 `server.mode` 并重启服务；设备同时改用对应接口 URL。端口保持不变时，Apache 无需修改。

服务重启会清空内存会话历史。

### 10. 常见部署问题

| 现象 | 检查方法 |
| --- | --- |
| `217/USER`、`216/GROUP` | `id voicegw`，核对单元 User/Group |
| `203/EXEC`、解释器不存在 | 核对 ExecStart、Python 版本和虚拟环境执行权限 |
| 配置校验失败、服务反复重启 | 查看 journal；检查令牌、mode、URL 和偶数音频窗口 |
| `Address already in use` | 用 `ss -ltnp 'sport = :8766'` 确认占用进程 |
| 本机健康检查失败 | 先检查 Python 服务与配置，暂不排查 Apache |
| 本机正常，公网 502/503 | 核对代理端口、Apache 错误日志、SELinux 审计信息 |
| HTTP 401、WS 握手被拒绝 | 检查设备令牌、会话 ID、当前启用模式 |
| HTTP 404 | 检查路径、当前模式；根路径没有首页 |
| HTTP 405 | 浏览器 GET 访问了 POST 接口，应按契约提交请求 |
| HTTP 415/422 | 核对 Content-Type、JSON 文本或 PCM16 WAV 格式 |
| HTTP 429/503 | 达到会话数、频率或并发上限 |
| WS 音频中断、等待后关闭 | 检查设备 ACK、网络、上游报错与服务日志 |
| 健康正常但对话失败 | 检查所选模式的地址、模型、密钥、权限、额度及音色 |

## 上游故障定位

每个已受理的语音或文字轮次会在 INFO 级别输出一行 `Voice turn timing`。日志包含传输协议、STT/LLM/TTS 路由、结束状态和各阶段相对轮次起点的毫秒数。未发生的事件显示为 `-`。

- `stt_ready`、`record_end`、`stt_done` 分别记录流式识别就绪、收到设备的录音结束指令和最终识别结果返回。
- `llm_first`、`text_first`、`llm_done` 分别记录首个非空增量、首段文字进入 TTS 队列和 LLM 流结束。
- `tts_ready` 记录上游可以接收文本的时点，`tts_first_audio` 和 `tts_done` 记录收到首段 PCM 及合成结束。HTTP 适配器没有单独的就绪标记。
- `device_first_audio` 对 WS 是首段 PCM 发送完成，对 HTTP 是首段 PCM 进入响应缓冲。WS 的 `audio_end` 记录音频结束消息发出，`end` 记录轮次退出。
- `first_audio_after_input` 对 WS 语音轮从收到录音结束指令算起，其他轮次从轮次起点算起。它衡量网关侧延迟，设备缓存和扬声器启动另计。

上游错误会标明阶段（`STT`、`LLM`、`TTS`），设备收到的 `error` 与服务日志一致：

| `code` | 设备消息示例 | 含义 |
| --- | --- | --- |
| `UPSTREAM_HTTP` | `TTS returned HTTP 404` | HTTP 请求或 WebSocket 握手返回非 2xx。404 多为地址错误或上游服务下线，401/403 多为密钥或权限问题 |
| `UPSTREAM_FAILED` | `STT is unavailable` | 连不上上游：DNS、TLS、端口或网络故障 |
| `UPSTREAM_CLOSED` | `TTS closed the connection` | 上游在结束事件前关闭了 WebSocket，日志含 `close_code` |
| `UPSTREAM_TIMEOUT` | `TTS timed out` | 上游在阶段的 `timeout_seconds` 内没有响应 |
| `PROVIDER_REJECTED` | `TTS rejected the request` | 上游返回业务错误，见下文 |

设备只收到 `Voice service unavailable` 时，说明是未归类的异常，查看服务日志中的 `details`。

### 业务错误来源

`PROVIDER_REJECTED` 有四种来源：

- SenseAudio 返回非零 `base_resp.status_code` 或 `task_failed`（WS 与 HTTP 都检查）；
- DeepSeek WS 的 `finish.code` 不是 `success`；
- 千问 WS 的 `task-failed` 事件（`header.error_code`）；
- 千问 HTTP 200 响应体或 SSE 事件中出现 `code`（且不带音频 / `finish_reason`）。

上游返回非 2xx 时为 `UPSTREAM_HTTP`。服务日志的 `details` 保留以下诊断字段：

| 字段 | 用途 |
| --- | --- |
| `provider`、`event`、`status_code` | 上游阶段、事件和数值错误码 |
| `status`、`code` | HTTP 状态码及上游错误体中的错误码（如 DeepSeek 的 `invalid_input`、千问的 `InvalidParameter`） |
| `error_code`、`task_id` | 千问 WS `task-failed` 的错误码与任务编号 |
| `trace_id`、`request_id` | 上游提供且符合长度及字符限制的追踪编号 |
| `tts_text_chunks`、`tts_text_chars` | 已送入 TTS 的文本片段数和字符数 |
| `tts_audio_bytes` | 已收到上游音频的字节数 |

这些诊断字段只写入服务端脱敏日志，设备仍接收固定错误码与简短消息。上游 `status_msg`、`error_message`、错误消息、响应正文、对话文本和音频内容不写入上述诊断。

`sent_bytes` 和 `ack_bytes` 是网关到设备的计数；`tts_audio_bytes` 是上游到网关的计数。发送窗口满时，网关仍在有界缓存内继续读取上游音频，因此未确认字节数接近窗口上限不等于 ACK 故障。结合错误类别判断是上游拒绝、播放确认超时还是其他异常。

管线过滤纯空白文本片段。上游失败时保留原始错误类别，关闭设备连接、释放轮次，不提交失败轮次的历史，也不自动重放已部分输出的回答；设备重连后可发起新轮次。

排查时记录 `status_code` 与追踪编号，按实际上游服务的错误定义进一步处理。不能仅凭 `TTS rejected the request` 判断限流、配额或内容问题。

更新网关源码后重启服务，再复现并检查日志：

```sh
systemctl restart voice-gateway.service
journalctl -u voice-gateway.service -n 80 --no-pager
```

## 本地测试

```sh
source .venv/bin/activate
pip install -r requirements-dev.txt
python -m pytest tests -q
```

测试使用模拟上游，不调用真实模型，覆盖：

- 配置：模式选择、各适配器的字段与取值范围、密钥继承、明文传输限制。
- 音频与管线：流式 WAV 头、立体声下混、分句、回复截断、空白片段过滤、设备阻塞时继续读取上游。
- HTTP / WS v1 接口：历史、限流、失败清理、流控、取消、断线回收、部分音频输出后的失败与重连。
- 上游协议：按 DeepSeek、SenseAudio 和千问官方文档构造的请求格式、PCM 拼接、`base_resp`、`finish.code`、`task-failed`、SSE Base64 音频与诊断脱敏。

模拟上游无法发现真实服务的行为差异。修改 provider 后，应按第 8 节用真实密钥完成一次文字和语音测试。
