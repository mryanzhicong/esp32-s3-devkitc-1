# 唤醒词使用说明

## 烧录唤醒模型

### 已有 `model` 分区的设备

如果设备已运行支持唤醒的固件，例如已通过 OTA 升到 1.3.0，而且分区表里已有 `model` 分区，可以只烧录模型。连接开发板的 USB-to-UART 接口，在 ESP-IDF PowerShell 的 `firmware` 目录执行以下命令，把 `COM6` 换成实际串口。

```powershell
idf.py build
python "$env:IDF_PATH/components/partition_table/parttool.py" --port COM6 write_partition --partition-name model --input build/srmodels/srmodels.bin
```

构建会生成 `build/srmodels/srmodels.bin`。已有与设备固件对应的模型镜像时，可以跳过构建。烧录工具按设备上的分区名称定位，只擦写 `model` 分区。烧录完成后重启设备。

### 新板或尚无 `model` 分区的设备

用完整烧录写入分区表、应用和唤醒模型。

```powershell
idf.py -p COM6 flash
```

`app-flash` 和 OTA 只更新应用。新板的 TFT 字体见[字体烧录流程](../../firmware/fonts/README.md#烧录字体)。

## 开启和使用

1. 更新语音网关，使用 WSS 模式和流式语音识别。千问可选 `qwen-audio-3.1-asr-flash-streaming`，也可用 SenseAudio。设备会通过 v2 协商确认网关支持自动结束。
2. 在手机管理页「设置 → AI 网关」开启「唤醒词：你好小鑫（WSS）」，按需要选择标准或高灵敏度。唤醒词默认关闭。
3. TFT 显示「监听」时，说「你好小鑫」。屏幕进入聆听状态后说出问题，说完会自动发送。录音中短按 SW2 可提前发送。也可以长按 SW2 录音、松开发送。

需要调节断句等待时间时，可修改网关配置中的 `assistant.auto_end`，字段含义和默认值见[计划的网关判定逻辑](04-auto-stop-and-wake-word.md#22-网关判定逻辑)。
