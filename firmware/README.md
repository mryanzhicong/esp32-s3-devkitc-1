# 便携版固件

目标板为 ESP32-S3-DevKitC-1 v1.1（N32R16V），配套 2026-11-15 版载板。使用 ESP-IDF 6.1，引脚以[接线与电源](../docs/hardware/wiring.md)为准。

1. 网关地址和 Token 不再写在源码里：刷入后在手机管理页「设置 → AI 网关」填写 HTTPS/WSS 地址和 Token，保存在 NVS。设备默认选 WSS，可在同页切换协议。`config.h` 只保留 NTP、采样间隔、重试和日志等级等工程参数，需要修改时再从 `config.h.example` 复制。从旧固件升级时，如果某项从未在网页保存过，会显示为未配置，需要重新填写。
2. 从仓库根目录进入 `firmware/`，运行 `idf.py build`。首次烧录或升级 TFT 界面时，按[字体烧录流程](fonts/README.md#烧录字体)依次写入应用、分区表和字体。可以用 `idf.py -p COM端口 monitor --no-reset` 查看日志。
3. 扫描连接页二维码加入 `ESP32-Portable`，打开设备管理页，默认地址为 `http://10.10.10.10`。热点密码默认每次开机随机生成。网页「设备热点」可修改地址和设置固定密码或恢复随机密码，保存后重启生效。
4. 在网页选择上游 Wi-Fi 并连接。设备保留热点，同时通过路由器访问网关。网页可查看设备状态、调整背光超时、音量和其他设置。

开机先显示初始化结果和字体版权声明。设备已有保存的 Wi-Fi 时进入表盘，首次配网时进入连接页。两个按键均为低电平有效，启动后各自稳定松开 250 毫秒才开始响应。

- **SW1（GPIO4）**短按在表盘、环境、连接、设备四页循环，长按 450 毫秒熄屏。
- **SW2（GPIO5）**可从任一常驻页面长按录音、松开发送。短按打断上传、思考或播放，在完成页翻阅字幕，或在空闲时回看上一轮回复。在「设备与更新」页短按会检查更新；已发现新版本时短按安装。
- 空闲熄屏前 5 秒将背光降至最多 20%。变暗或熄屏后首次按任意键只恢复屏幕。开发板的 BOOT 保留用于进入下载模式。

显示按 ST7789、240 × 240、RGB565 配置，LVGL 使用两块 240 × 40 内部 DMA 缓冲做局部刷新。通过网页设置可旋转 180°。当前 40 MHz SPI 为待实板验证的参数，出现花屏或错色时可在[板级配置](main/board/board_config.h)把 `DISPLAY_SPI_HZ` 改回 `13333333` 并重新构建。字体缺失或加载失败时，TFT 会显示烧录字体的提示。

新界面启动后，串口日志会周期性输出 `Stack low watermark (bytes)`。连续显示中文、翻页并进行语音对话后，分别用 `main` 和 `LVGL` 的最低值评估主任务 20,000 字节和 LVGL 任务 28 KiB 栈的余量。

默认使用双核 240 MHz、性能优化编译，以及 32 MB 八线 Flash 和 16 MB 八线 PSRAM。Flash 和 PSRAM 均使用 80 MHz DDR。

Flash 分区为 `nvs`（20 KiB）、`otadata`（8 KiB）、`ota_0` 和 `ota_1`（各 8 MiB）、`font`（10 MiB）、`model`（3 MiB）和 `storage`（约 2.94 MiB，当前固件未挂载）。`font` 保存原版 TTF 和许可全文。`model` 保存[唤醒词](../docs/04-auto-stop-and-wake-word/usage.md#烧录唤醒模型)所需的 ESP-SR 模型，由 `idf.py flash` 写入。只更新应用时可用 `idf.py -p COM端口 app-flash`，字体继续留在原分区。若屏幕显示「TFT font unavailable」，请烧录字体后重启。

## 远程固件升级

分区表按[OTA 计划](../docs/01-ota/01-ota.md)迁移，设备通过 `https://file.example.com/ota/portable/manifest.json` 读取清单并从同一目录下载版本化镜像。

首次迁移需要整片烧录并重新烧录字体，`nvs` 不受影响：

```powershell
idf.py build
idf.py -p COM6 flash
python fonts/flash_font.py --port COM6
```

迁移后在手机管理页「设置 → 固件更新」填写 OTA 服务器地址和下载账号即可，保存在 NVS 不进入源码。USB 串口 `ota_login <用户名> <密码>` 仍可写入下载账号（前提是网页已保存 OTA 地址）；串口提示符为 `device>`，另有 `ota_logout`、`ota_status`、`ota_check`、`ota_install` 用于现场排查。

发布版本由 `CMakeLists.txt` 中的 `PROJECT_VER` 指定。可以点 IDE 构建图标，也可以运行 `idf.py build`。两种方法见 [构建应用镜像](../docs/01-ota/usage.md#构建应用镜像)。`tools/make_manifest.py` 从构建产物读取镜像头里的版本并生成清单，确保两者一致：

```powershell
python tools/make_manifest.py build/DevKitC-Portable.bin
```

清单里的 `board` 来自[板级配置](main/board/board_config.h)的 `BoardInfo::ID`（默认 `portable`），须与 `make_manifest.py --board` 一致；这是硬件属性，不在网页上修改。

发布到服务器的顺序见[OTA 使用说明](../docs/01-ota/usage.md)。`partitions.csv` 可先用 `python tools/check_partitions.py` 检查重叠、末尾容量和 `nvs` 偏移。

设备在 Wi-Fi 连上后 1 分钟内检查一次更新，之后按设置页顶部的「检查间隔」定期检查，默认 6 小时；设置里的「自动更新」默认开启，关闭后不再自动检查更新。只有在没有语音轮次、最近两分钟没有按键、不在播放时才会自动安装，安装期间屏幕切到「设备与更新」页显示进度并暂停语音。新固件要取到一次清单且稳定运行 60 秒才会被确认，10 分钟内未确认就重启回滚；待确认状态会独立拉取清单，不受「自动更新」开关影响，避免手动安装的新固件因关闭自动更新而被回滚。回滚过的版本记入 NVS 的 `ota_bad_version`，版本号不变时不再下载。检查或安装期间不接受 OTA 地址和账号的修改；更换服务器地址后会清除已发现的候选版本。

## 手机管理页

在设备热点下打开管理页后，页面分为首页、设置、网络和设备四个标签。

- 首页时间卡片显示时间、NTP，以及并列的 AI 语音状态（麦克风图标 + “AI 语音”/“WebSocket · 待机”）和 Wi-Fi 状态（52px 描边图标、SSID、下一行信号强度）；三列左/中/右分散对齐，图标和文字按三行对齐；温湿度卡片只显示温度、湿度；快捷控制区上方是 Wi-Fi、AI、静音、RGB 四个圆形快捷按钮（同一圆角底纹），下方是音量和屏幕亮度两个滑块。Wi-Fi 快捷键控制路由器连接，设备热点保持可用，重启后恢复启用。
- 设置页顶部「固件更新」卡片有「自动更新」开关和检查间隔：关闭后不再自动检查更新，手动检查不受影响；开启后按 1/6/12/24 小时间隔检查，发现新版本时自动下载安装。下方可填写 OTA 服务器地址与下载账号，点「保存地址与账号」提交，账号和密码不回显，「清除下载账号」删除已保存的凭据并保留地址。设置页还可调整音量、扬声器、AI 语音、网关协议、屏幕旋转、背光关闭时间、RGB 灯开关、颜色和亮度。滑块松手后保存，开关、分段按钮和色块点击后保存；保存中在控件旁显示转圈，失败时恢复原值并在底部提示。「AI 网关」卡片可切换协议（切换后立即尝试连接），并填写 HTTPS/WSS 地址与设备 Token；点「保存地址与 Token」后语音空闲时重建连接，「清除地址与 Token」删除保存值并回退到编译期配置。「温湿度补偿」卡片可分别调整温度和湿度的 0.1 精度偏移，保存后下一次采样生效。
- 网络页扫描并连接上游 Wi-Fi，标记已连接/已保存的网络，可点开删除已保存的凭据；设置设备热点的管理地址和密码模式。热点设置重启后生效。「DNS」卡片可开关自定义 DNS 并填写首选/备用地址，保存后立即应用；关闭后恢复路由器分配的 DNS，若没有立即恢复可重连一次 Wi-Fi。
- 设备页显示 CPU0/CPU1（并排）、RAM、PSRAM（已用/总量 / 百分比，小于 1 MiB 用 KiB）、Flash；每个指标标签/数值在上、进度条在下；Flash 显示总容量和分区明细，RTC/NTP 和运行时长单独显示，时长使用「小时」「分钟」；诊断信息默认收起。设备页「时钟与运行」下方的「固件更新」卡片显示当前版本、运行分区、启动确认状态、上次检查与结果，并可手动检查或安装新版本。

页面源文件是 [main/web/index.html](main/web/index.html)，CSS 和 JS 内联。构建时 `main/web/gzip_page.py` 在 CMake 配置阶段生成 `main/web/index.html.gz`，通过 `EMBED_FILES` 嵌入固件，`rootHandler` 返回 `Content-Encoding: gzip`。修改页面后直接 `idf.py build`；`index.html.gz` 是生成文件，不提交。用 `curl` 检查页面时加 `--compressed`。

不连接设备也能预览：直接打开 `main/web/index.html`（`file://` 自动启用模拟数据），或打开 [网页预览入口](../simulator/web-ui-preview.html)。模拟模式支持断线、下次保存失败和深浅色切换；URL 加 `?clean=1` 隐藏调试条，`?theme=light` 强制浅色，`?font=large` 模拟大字号，`?offline=1` 模拟断线。真实管理页只在设备热点内可访问。
