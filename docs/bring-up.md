# 便携版首次上电与调试

先按[装配说明](assembly.md)和[接线与电源](wiring.md)核对模块位置、连接器和电源脚。

## 空载检查

1. 断电并拔出开发板和外设，用万用表检查 5V、3V3 和 GND 之间有无短路。
2. 确认 F1/F2 的方向后插入开发板，用开发板 USB 单路供电。
3. 以 GND 为参考，确认 TFT、RTC、SHT41 和麦克风接口的 3V3，以及功放 VIN 的 5V。断电后装入外设。

## 固件和外设

1. 按[固件说明](../firmware/README.md)构建并烧录，核对新版[GPIO 分配](wiring.md#gpio-分配)与实际装配一致。
2. 分别在 RTC（SCL 8、SDA 18）和 SHT41（SCL 7、SDA 6）总线上探测 0x68 和 0x44。
3. 核对 TFT 画面方向和背光。点按 SW1 测试亮灭屏，点按 SW2 进入 AI 页，再长按 SW2 测试录音和松开发送。等待回复或播放时点按 SW2 验证停止，长按 SW1 验证返回首页。从较低音量开始播放，再同时刷屏观察错色、闪屏或复位。
4. 按[共用网关](https://github.com/mryanzhicong/esp32-s3-devkitc-1/blob/913ce9d59432a196deeb07ab2ca2c8eb962f0be6/voice-gateway/README.md)完成部署。检查 Wi-Fi 配网、NTP 校时及设备录音到网关回复播放的完整链路。
5. 记录板卡、固件与网关版本及[验收结果](acceptance.md)。
