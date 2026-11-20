# 便携版生产记录

本目录保存 **2026-11-15** 版载板的生产交付文件及 **2026-11-16** 补充的原理图和 DFM 报告。硬件概览见[便携版载板](../../README.md)，实物验证见[整机验收](../../docs/testing/acceptance.md)。

## 文件清单

| 文件 | 用途 |
| --- | --- |
| [Gerber ZIP](esp32-s3-devkitc-1-portable_Gerber_2026-11-15.zip) | EDA 直接导出的制板包，含上下铜层、阻焊、丝印、钻孔和板框 |
| [BOM 工作簿](esp32-s3-devkitc-1-portable_BOM.xlsx) | 空工作表，采购料号和数量待补录 |
| [原理图 PDF](esp32-s3-devkitc-1-portable_Schematic1_2026-11-16.pdf) | 含原理图和 EDA 元件清单，装配用料见[模块和连接件](../../docs/hardware/assembly.md#模块和连接件) |
| [嘉立创 DFM 报告](嘉立创DFM分析检测报告_MP20261116_190255.pdf) | PCB 可制造性检查记录 |

## 版本信息

| 项目 | 当前记录 |
| --- | --- |
| 原生设计工程 | [esp32-s3-devkitc-1-portable.eprj3](../design/esp32-s3-devkitc-1-portable/esp32-s3-devkitc-1-portable.eprj3) |
| 设计工具 | 嘉立创 EDA 专业版，Gerber 导出版本 `4.1.78` |
| 生产包 | 2026-11-15 22:16 从 EDA 导出，归档时统一加 `-portable`，ZIP 内容与此前归档一致 |
| 原理图与 DFM | 原理图 PDF 和 DFM 报告均为 2026-11-16 归档 |
| 生产状态 | 制板完成日期、装配和上电结果待记录 |

Gerber ZIP 通过完整性检查。51 个过孔与两层铜盘同心，8 个机械孔均在 `Drill_NPTH_Through.DRL` 中。制板采用上表的原始 Gerber ZIP。旧版资料保留在 Git 历史中。

## DFM 检查记录

2026-11-16 的归档报告记录了 0 项危险、12 条丝印线宽警告和 16 条 `Pth无Pad` 警告，检查范围为 PCB。丝印线宽项显示 0.15 mm。钻孔项定位到非金属化钻孔文件，8 个机械孔在两层各被计入一次。此前在 DFM 中把这两组刀具设为「非金属」后，该孔属性警告消失。

## PCB 工艺记录

| 项目 | 参数或依据 |
| --- | --- |
| 板框与层数 | 43 × 70 mm，2 层 |
| 载板安装孔 | 6 × Ø3.2 mm，非金属化 |
| TFT 排针侧安装孔 | 2 × Ø2.0 mm，非金属化 |
| 地过孔 | 51 × Ø0.30 mm，铜盘外径 Ø0.60 mm |
| DFM 报告配置 | 有铅喷锡、绿色阻焊、白色字符 |
| 实际下单工艺 | 板材、板厚、铜厚、颜色、表面处理及数量待按订单确认 |

[机械尺寸](../../docs/hardware/mechanical.md) · [整机验收](../../docs/testing/acceptance.md)
