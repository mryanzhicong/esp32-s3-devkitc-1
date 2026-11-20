# 便携版固件

目标板为 ESP32-S3-DevKitC-1 v1.1（N32R16V），配套 2026-11-15 版载板。使用 ESP-IDF 6.1，引脚以[接线与电源](../docs/wiring.md)为准。

1. 复制 `config.h.example` 为 `config.h`，填写 `HTTP_URL`（HTTPS）、`WS_URL`（WSS）和共用的 `DEVICE_TOKEN`。旧配置请把 `URL` 按协议移到对应字段。默认选 WSS，刷入后可在「设备设置 → 声音与语音 → AI 网关协议」切换，成功后立即生效并保存。只配置 HTTPS 时，在管理页选择 HTTP。
2. 从仓库根目录进入 `esp32-s3-devkitc-1-portable/firmware`，运行 `idf.py build`。如果迁移时一同移动了旧的 `build/`，先清理该生成目录。首次升级 TFT 界面时，用 `idf.py -p COM端口 flash` 烧录分区表和应用，再用 `python fonts/flash_font.py --port COM端口` 单独烧录字体。可以用 `idf.py -p COM端口 monitor --no-reset` 查看日志。
3. 扫描连接页二维码加入 `ESP32-Portable`，打开设备管理页，默认地址为 `http://10.10.10.10`。热点密码默认每次开机随机生成。网页「设备热点」可修改地址和设置固定密码或恢复随机密码，保存后重启生效。
4. 在网页选择上游 Wi-Fi 并连接。设备保留热点，同时通过路由器访问网关。网页可查看设备状态、调整背光超时、音量和其他设置。

开机先显示初始化结果和字体版权声明。设备已有保存的 Wi-Fi 时进入表盘，首次配网时进入连接页。两个按键均为低电平有效，启动后各自稳定松开 250 毫秒才开始响应。

- **SW1（GPIO4）**短按在表盘、环境、连接三页循环，长按 450 毫秒熄屏。
- **SW2（GPIO5）**可从任一常驻页面长按录音、松开发送。短按打断上传、思考或播放，在完成页翻阅字幕，或在空闲时回看上一轮回复。
- 空闲熄屏前 5 秒将背光降至最多 20%。变暗或熄屏后首次按任意键只恢复屏幕。开发板的 BOOT 保留用于进入下载模式。

显示按 ST7789、240 × 240、RGB565 配置，LVGL 使用两块 240 × 40 内部 DMA 缓冲做局部刷新。通过网页设置可旋转 180°。当前 40 MHz SPI 为待实板验证的参数，出现花屏或错色时可在[板级配置](main/board/board_config.h)把 `DISPLAY_SPI_HZ` 改回 `13333333` 并重新构建。字体缺失或加载失败时自动使用原 ASCII 界面。

新界面启动后，串口日志会周期性输出 `Stack low watermark (bytes)`。连续显示中文、翻页并进行语音对话后，用 `main` 和 `LVGL` 两个最低值评估 20,000 字节栈的余量。

默认使用双核 240 MHz、性能优化编译，以及 32 MB 八线 Flash 和 16 MB 八线 PSRAM。Flash 和 PSRAM 均使用 80 MHz DDR。

Flash 的 `font` 分区为 10 MiB，保存原版 TTF 和许可全文。剩余 `storage` FAT 分区约 13.94 MiB，当前固件未挂载。只更新应用时可用 `idf.py -p COM端口 app-flash`，字体继续留在原分区。

## 手机管理页

在设备热点下打开管理页后，页面分为首页、设置、网络和设备四个标签。

- 首页时间卡片显示时间、NTP，以及并列的 AI 语音状态（麦克风图标 + “AI 语音”/“WebSocket · 待机”）和 Wi-Fi 状态（52px 描边图标、SSID、下一行信号强度）；三列左/中/右分散对齐，图标和文字按三行对齐；温湿度卡片只显示温度、湿度；快捷控制区上方是 Wi-Fi、AI、静音、RGB 四个圆形快捷按钮（同一圆角底纹），下方是音量和屏幕亮度两个滑块。Wi-Fi 快捷键控制路由器连接，设备热点保持可用，重启后恢复启用。
- 设置页调整音量、扬声器、AI 语音、网关协议、屏幕旋转、背光关闭时间、RGB 灯开关、颜色和亮度。滑块松手后保存，开关、分段按钮和色块点击后保存；保存中在控件旁显示转圈，失败时恢复原值并在底部提示。
- 网络页扫描并连接上游 Wi-Fi，标记已连接/已保存的网络，可点开删除已保存的凭据；设置设备热点的管理地址和密码模式。热点设置重启后生效。
- 设备页显示 CPU0/CPU1（并排）、RAM、PSRAM（已用/总量 / 百分比，小于 1 MiB 用 KiB）、Flash；每个指标标签/数值在上、进度条在下；Flash 显示总容量和分区明细，RTC/NTP 和运行时长单独显示，时长使用「小时」「分钟」；诊断信息默认收起。

页面源文件是 [main/web/index.html](main/web/index.html)，CSS 和 JS 内联。构建时 `main/web/gzip_page.py` 在 CMake 配置阶段生成 `main/web/index.html.gz`，通过 `EMBED_FILES` 嵌入固件，`rootHandler` 返回 `Content-Encoding: gzip`。修改页面后直接 `idf.py build`；`index.html.gz` 是生成文件，不提交。用 `curl` 检查页面时加 `--compressed`。

不连接设备也能预览：直接打开 `main/web/index.html`（`file://` 自动启用模拟数据），或打开 [docs 预览入口](../docs/web-ui-preview.html)。模拟模式支持断线、下次保存失败和深浅色切换；URL 加 `?clean=1` 隐藏调试条，`?theme=light` 强制浅色，`?font=large` 模拟大字号，`?offline=1` 模拟断线。真实管理页只在设备热点内可访问。
