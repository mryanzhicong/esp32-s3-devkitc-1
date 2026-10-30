# ESP32-S3 主板固件（ESP-IDF）

本项目直接使用 ESP-IDF 6.1，不依赖 Arduino Core。

`main/` 中实现了屏幕界面、旋转编码器操作、SHT41 温湿度、INMP441 麦克风、MAX98357A 扬声器、Wi-Fi / NTP、Open-Meteo 天气缓存，以及通过 HTTPS 或 WSS 网关完成的 AI 语音对话。

适用开发板为 YD-ESP32-23，板卡版本 2022-V1.3，ESP32-S3-N16R8 配置。GPIO 与 [v1.0 接线表](../hardware/docs/wiring.md) 一致。

工程从 `DevKitC-Demo` 导入，保留原 CMake 项目名及分区布局。

后续新增功能、替换硬件及调整任务时，按[固件开发与适配规则](docs/development.md)执行；AI 编程助手的目录约定见 [AGENTS.md](AGENTS.md)。

## 构建与烧录

在已激活 ESP-IDF 6.1 环境的终端中，从仓库根目录进入 `firmware/`：

```sh
cd firmware
idf.py build
idf.py -p COM3 flash monitor
```

`COM3` 替换为实际设备串口。退出串口监视器使用 `Ctrl+]`。

`sdkconfig` 已指定 `esp32s3`，通常无需再运行 `set-target`。

首次配置会按 `main/idf_component.yml` 和 `dependencies.lock` 下载组件，生成本机的 `managed_components/` 和 `build/`。

完整生产构建配置 `sdkconfig` 与默认配置 `sdkconfig.defaults` 一并纳入版本管理；`sdkconfig.old`、构建输出和下载的组件不提交。

应用使用性能优化 `-O2`，保留断言检查。Bootloader 和 mbedTLS 沿用各自的体积优化配置。

原目录的 Git 历史、缓存及带本机路径的编辑器配置未导入。

## 统一配置

DNS、热点密码、服务参数、网关地址和设备令牌统一保存在工程根目录的 `config.h`，该文件由 Git 忽略。新环境按模板创建：

```powershell
Copy-Item config.h.example config.h
```

填写 `VoiceGatewayConfig::URL` 和 `DEVICE_TOKEN`，令牌与仓库根目录 `gateway/config.json` 中的 `server.device_token` 一致：

- WS：`wss://voice.example.com/ws/v1/turn`，对应网关 `server.mode: ws`。
- HTTP：`https://voice.example.com/v1/turn`，对应网关 `server.mode: http`。

配置项按用途分组：

| 分组或字段 | 用途 |
| --- | --- |
| `VoiceGatewayConfig` | 网关地址和设备令牌 |
| `WifiConfig::SETUP_AP_PASSWORD` | 热点密码；留空则随机生成 |
| `WifiConfig::USE_CUSTOM_DNS` | `true` 使用 `DNS_PRIMARY` / `DNS_SECONDARY`，`false` 使用路由器 DHCP 提供的 DNS |
| `AppSettings` | 刷新、采样、重连、校时、定位和天气服务参数 |
| `APP_LOG_LEVEL` | 业务日志等级，默认 `3`（INFO），排障时可改为 `4`（DEBUG） |
| `APP_DIAGNOSTICS_ENABLED` | 额外诊断采集开关，默认 `1`；设为 `0` 后编译时移除专用统计与耗时测量 |

示例域名替换为实际部署域名。已有本机配置时直接编辑，配置变更后重新构建烧录。

缺少本机配置时使用 `config.h.example` 中的默认参数，AI 页面显示未配置状态。

## 源码结构

```text
firmware/
├── CMakeLists.txt
├── sdkconfig / sdkconfig.defaults
├── partitions.csv
├── config.h.example             # 统一配置模板
├── config.h                     # 本机配置，Git 忽略
├── dependencies.lock
├── docs/                       # 运行设计、开发规则和设备使用
├── tests/
│   ├── test_logic.cpp           # 编译期边界检查
│   └── check_config_build.py    # 配置构建回归检查
└── main/
    ├── app_main.cpp             # 系统启动、服务调度
    ├── CMakeLists.txt
    ├── idf_component.yml
    ├── FONT_LICENSE.txt
    ├── board/                   # 引脚、屏幕物理参数
    ├── app/                     # 界面控制、设置、熄屏
    ├── input/                   # 编码器与按键事件
    ├── display/                 # 屏幕驱动、画布、主题
    │   ├── pages/               # 各页面绘制
    │   └── fonts/               # 字形数据
    ├── devices/                 # SHT41、RGB 灯
    ├── audio/                   # I²S 麦克风、扬声器
    ├── voice/                   # 公共录音与状态、HTTP/WS 协议
    ├── network/                 # Wi-Fi、手机配网、校时、天气
    └── diagnostics/             # 资源、耗时、设备日志
```

模块边界、任务预算、内存与故障处理见[固件运行设计](docs/architecture.md)。

本机 `config.h` 仍使用上述创建方式，不纳入 Git。

## 使用与开发文档

| 用途 | 入口 |
| --- | --- |
| Wi-Fi 配网、设备操作和状态界面 | [设备使用说明](docs/usage.md) |
| 查看串口日志和调整日志等级 | [串口诊断](docs/usage.md#串口诊断) |
| 模块、任务、内存和故障处理 | [固件运行设计](docs/architecture.md) |
| 新功能、硬件适配和验证规则 | [开发与适配规则](docs/development.md) |
| 上板复测与结果 | [整机验收](../docs/acceptance.md#固件重构后的复测) |

ESP-IDF 组件管理器在配置项目时解析 `espressif/cjson` 依赖。

[字形许可](main/FONT_LICENSE.txt)记录本项目原生 RGB565 绘制器所用 5×7 字形数据的许可说明。

`AudioOutput` 管理 MAX98357A 的 AI 语音播放、音量、静音及输出电平。

## 开发检查

构建时自动编译 `tests/test_logic.cpp` 的静态断言，检查熄屏计时回绕、录音缓存边界、对话状态重置及 WAV 格式。检查失败会中止构建，测试对象不链接进固件。

统一配置文件的新增、编辑和删除均会触发相应增量构建。

缺少配置时 AI 显示未配置；填入 HTTPS 或 WSS 地址后执行 `idf.py build` 即可。固件烧录前必须填写实际地址与令牌。

在未创建本机私有配置的测试工作区，可执行配置构建回归检查：

```sh
python tests/check_config_build.py
```

脚本使用示例域名和占位令牌，分别构建 HTTP、WS 的诊断开启及关闭状态，再构建默认模板状态。检查产物中的 endpoint、运行参数、诊断函数符号和 WS ACK 消息格式。

结束后删除临时配置并生成未配置版本。

已有本机配置时脚本直接退出，不覆盖文件。该检查不连接网关、不烧录设备。
