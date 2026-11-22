# 便携版机械尺寸

尺寸依据[PCB 原生文件](../../hardware/design/esp32-s3-devkitc-1-portable/pcb/PCB1.epcb2)和 [Gerber 制板包](../../hardware/fabrication/esp32-s3-devkitc-1-portable_Gerber_2026-11-15.zip)。

## 板框与孔位

| 项目 | 设计值 |
| --- | --- |
| PCB 板框 | 43 × 70 mm |
| 载板安装孔 | 6 个 Ø3.2 mm 非金属化孔 |
| TFT 排针侧安装孔 | 2 个 Ø2.0 mm 非金属化孔，孔距 27 mm |
| 开发板排母 F1/F2 | 每排 22 针，针距 2.54 mm，排距 22.86 mm |
| 外侧扩展排针 M1/M2 | 每排 22 针，针距 2.54 mm，排距 27.94 mm |

以 Gerber 板框左下角为原点，X 向右、Y 向上，单位为 mm。六个载板安装孔的中心为 (3, 3)、(40, 3)、(3, 41.72)、(40, 41.72)、(3, 67)、(40, 67)。TFT 机械孔中心为 (8, 3) 和 (35, 3)，屏幕另一端的孔在载板上保留为外形标记。

## 外壳图纸

便携版外壳的 CAD 源图和加工尺寸图归档在 `hardware/enclosure/`。

- [DWG 源图](../../hardware/enclosure/esp32-s3-devkitc-1-portable.dwg)
- [PDF 尺寸图](../../hardware/enclosure/esp32-s3-portable-enclosure.pdf)

## 模块和外壳净空

TFT 模块 PCB 的参考外形为 32 × 43.72 mm。按实物确认模块安装孔和排母高度后再确定外壳窗口与固定件。麦克风放在底面，核对收音通道。外壳开孔时一并核对 SHT41 通风、按键行程和扬声器出声位置。

开发板按天线超出载板边缘摆放。按实际排母高度、USB 插头和底面模块核对外壳净空。[装配步骤](assembly.md)
