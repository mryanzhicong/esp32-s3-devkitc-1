# 便携版固件更新日志

```spec
%changelog
* Sat Nov 21 2026 DevKitC-Portable - 1.0.4
- OTA 先将完整固件下载到 PSRAM，等待本轮语音结束后再写入 Flash。
- 网页和 TFT 分别显示下载、等待语音、写入和校验状态，便于定位播放卡顿发生的阶段。

* Sat Nov 21 2026 DevKitC-Portable - 1.0.3
- 将 LVGL 的 28 KiB 任务栈移到 PSRAM。实板开启 AI 后，内部 RAM 已用减少约 28 KiB。

* Fri Nov 20 2026 DevKitC-Portable - 1.0.2
- 设置页新增 OTA 检查间隔，可选 1、6、12、24 小时，默认 6 小时。选择会保存，重启后继续生效。
- 修复手机网页的更新说明弹窗偏到左上角的问题，弹窗现在居中显示。

* Fri Nov 20 2026 DevKitC-Portable - 1.0.1
- 将 TLS 内存分配移到 PSRAM，减少 AI 语音与 OTA 同时连接时的内部 RAM 占用。TLS 发送缓冲区从 4 KiB 增至 16 KiB。
- 将设备页的「固件更新」卡片移到「时钟与运行」下方。
- 将「自动更新」开关移到设置页顶部。
- Flash 分区列表按设备实际分区表显示，补齐 otadata、ota_0、ota_1 和 model 分区。无法测得的用量显示为「—」。

* Fri Nov 20 2026 DevKitC-Portable - 1.0.0
- 便携版首版本。
- 支持从独立文件服务器检查和下载 OTA 固件，可在设备页手动检查、安装，也可开启自动更新。
- 使用双应用分区，启动验证失败时自动回滚。首次迁移通过 USB 写入新分区表并重新烧录字体。
```
