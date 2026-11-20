# 屏幕字体

TFT 界面改版使用的字体，用法见 [TFT 界面改版方案](../../docs/tft-ui-redesign.md)。原始字体和协议全文单独烧录到 `font` 分区。

在固件目录运行 `python fonts/flash_font.py` 生成字体镜像。用 ESP-IDF 环境执行 `idf.py -p COMx flash` 写入新分区表和应用后，再运行 `python fonts/flash_font.py --port COMx` 烧录字体。脚本从分区表读取起始地址，当前为 `0x810000`，并核对原版字体的 SHA-256。之后仅更新应用时可以使用 `idf.py -p COMx app-flash`。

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
