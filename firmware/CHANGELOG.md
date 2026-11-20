# 便携版固件更新日志

```spec
%changelog
* Fri Nov 20 2026 DevKitC-Portable - 1.0.1
- 将 TLS 内存分配移到 PSRAM，减少 AI 语音与 OTA 同时连接时的内部 RAM 占用。TLS 发送缓冲区从 4 KiB 增至 16 KiB。
- 将设备页的「固件更新」卡片移到「时钟与运行」下方。
- 将「自动更新」开关移到设置页顶部。
- Flash 分区列表按设备实际分区表显示，补齐 otadata、ota_0、ota_1 和 model 分区。无法测得的用量显示为「—」。
```
