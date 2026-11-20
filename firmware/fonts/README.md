# 屏幕字体

TFT 界面改版使用的字体，用法见 [TFT 界面改版方案](../../docs/00-ui/tft-ui-redesign.md)。原始字体和协议全文单独烧录到 `font` 分区。

## 烧录字体

### 1. 连接设备并加载 ESP-IDF

用 USB 数据线连接开发板，确认串口号。如果串口监视器正在运行，先用 `Ctrl+]` 退出。以下步骤都在同一个 PowerShell 窗口执行，以 `COM6` 为例。

```powershell
Set-Location 'C:/Users/YM201/Desktop/codex/esp32-s3-devkitc-1/firmware'
. 'C:/Espressif/tools/Microsoft.v6.1.PowerShell_profile.ps1'
$port = 'COM6'
idf.py --version
```

将工程路径、ESP-IDF 环境脚本路径和串口号替换成本机实际值。已打开 ESP-IDF PowerShell 时可以跳过加载环境脚本这一行。

### 2. 首次升级时先烧录应用和分区表

新板首次烧录，或旧固件的分区表没有 `font` 分区时，依次执行以下命令。编译成功后再执行第二条。

```powershell
idf.py build
idf.py -p $port flash
```

板上已经运行带 `font` 分区的新版固件、TFT 只提示缺少字体时，直接进入第 3 步。

### 3. 生成并烧录字体

```powershell
$env:ESPTOOL_BAUD = '460800'
python fonts/flash_font.py --port $port
```

脚本会校验原版字体的 SHA-256，生成 `build/tft-font.bin`，核对板上的字体分区地址和大小，再写入 `partitions.csv` 指定的地址。当前 OTA 分区表的字体地址为 `0x1010000`。这个命令会自动生成镜像。只想生成文件时，运行不带 `--port` 的 `python fonts/flash_font.py`。

波特率设置对当前 PowerShell 会话生效。镜像约 8.26 MB，压缩后仍需传输约 5.59 MB。默认 `115200` 的一次实测耗时约 8 分 19 秒。若 `460800` 写入不稳定，可改回 `115200` 再执行。

### 4. 确认烧录完成

1. 等待 esptool 显示 `Hash of data verified`。随后设备会自动重启。
2. 确认 TFT 能进入新版界面。需要查看启动日志时，运行 `idf.py -p $port monitor`，新版界面初始化成功后会记录 `LVGL RGB565`。

如果报 `--port requires an active ESP-IDF environment`，回到第 1 步加载环境。如果脚本提示板上的字体分区地址或大小不同，先执行第 2 步，再烧录字体。

### 日常更新 TFT 界面

板上已烧好字体，且分区表和字体文件都没改时，只更新应用：

```powershell
idf.py build
idf.py -p $port app-flash
```

`app-flash` 会保留板上的字体。

## HarmonyOS_Sans_SC_Medium.ttf

| 项目 | 值 |
| --- | --- |
| 字体 | HarmonyOS Sans SC Medium，Version 1.0 |
| 来源 | 华为官方 HarmonyOS Sans 字体包中的 `HarmonyOS_Sans_SC/HarmonyOS_Sans_SC_Medium.ttf` |
| 版权 | Copyright 2021 Huawei Device Co., Ltd. |
| 格式 | TrueType（`glyf` 轮廓），未压缩 |
| 文件大小 | 8,227,312 字节 |
| 字形数 | 29,221 |
| SHA-256 | `6ed1553edccddc48eb27ff25d134a4a715cf54211238d4840b3038576cba1944` |

文件与官方字体包中的文件逐字节一致，没有转换格式，也没有裁剪子集。

## 许可

许可协议全文见 [HarmonyOS_Sans_LICENSE.txt](HarmonyOS_Sans_LICENSE.txt)，复制自官方字体包，未作改动。协议允许在软件中使用、复制、嵌入、捆绑和分发未经修改的字体，可以商用，条件如下：

1. 在软件中显著说明使用了 HarmonyOS Sans 字体。
2. 不得修改字体或其任何组成部分。
3. 不得单独分发或销售字体；用字体制作的作品不受此限制。
4. 字体的所有副本都要保留版权声明和协议。

对本项目的要求：

- 固件只读取原始 TTF 文件，不做子集裁剪、格式转换或字形修改。
- 设备开机页和手机管理页的设备页显示"字体：HarmonyOS Sans"及版权声明。
- 烧录到设备的 `font` 分区中，字体之后同时写入协议全文。
- 字体文件与本目录的协议文件放在一起，不单独拷出分发。本仓库目前是私有仓库，公开之前要再确认第 3 条。
