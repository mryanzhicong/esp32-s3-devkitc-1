# 便携板 TFT 模拟器

用 LVGL 在 SDL 窗口中预览 240 × 240 的便携板屏幕。页面代码位于 [固件显示目录](../firmware/main/display/tft_ui.cpp)，使用仓库中的原版 HarmonyOS Sans SC Medium。温湿度、热点凭证、字幕、音量电平和播放进度都使用模拟数据。

## 构建

在本目录运行以下命令。需要 CMake 3.24 或以上、C/C++ 编译器和网络连接。CMake 会下载指定版本的 LVGL、SDL2 和 FreeType。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
```

运行 `build/tft_sim`。在 Windows 上运行 `tft_sim.exe`，Visual Studio 等多配置生成器将它放在 `build/Release/`。构建会把字体和许可文件复制到可执行文件旁。

## 操作

| 按键 | 操作 |
| --- | --- |
| `1`（SW1） | 短按切换表盘、环境、连接、设备与更新四页，长按熄屏 |
| `2`（SW2） | 长按录音、松开发送。短按打断思考或播放，在完成页翻页，或在空闲时查看上一轮字幕 |
| `E` | 模拟网关连接失败 |
| `B` | 在常驻页面显示亮度提示 |
| `T` | 切换黑橙和暖白绿主题 |

长按阈值与固件一致，为 450 ms。空闲 55 秒后亮度降到 20%，60 秒后熄屏。变暗或熄屏后按 `1` 或 `2` 恢复显示，当次按键只恢复显示。

用 `tft_sim --unconfigured` 模拟未保存 Wi-Fi 的设备，开机检查后自动显示连接页。

默认以黑橙主题启动，加 `--light` 直接启动暖白绿主题。用 `tft_sim --screenshots build/theme-dark` 和 `tft_sim --light --screenshots build/theme-light` 分别导出两套原始 240 × 240 BMP 截图，无需打开窗口。

## 手机管理页预览

[web-ui-preview.html](web-ui-preview.html) 会用模拟数据打开[固件管理页](../firmware/main/web/index.html?mock=1)，不需要连接设备；直接打开该文件即可自动跳转。断线、保存失败、深浅色、大字号等参数可在页面底部工具栏或 URL 参数里切换，完整清单见预览页。
