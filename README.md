# ESP32-S3 设备与语音网关

仓库保存 ESP32-S3 设备的硬件设计、固件和实测资料，以及共用的服务器语音网关。

- [桌面版载板](esp32-s3-devkitc-1-desktop/README.md)提供硬件工程、生产资料、构建和验收入口。
- [便携版载板](esp32-s3-devkitc-1-portable/README.md)是便携版的资料入口。
- [语音网关](voice-gateway/README.md)提供服务端配置、部署、HTTP/WS 接口和测试。

## 成品实拍

![桌面版装配运行实拍](esp32-s3-devkitc-1-desktop/docs/images/assembly_v1.0_front.jpg)

## PCB 预览

| 板型 | 顶面 | 底面 |
| --- | --- | --- |
| 桌面版 | ![桌面版 PCB 顶面](esp32-s3-devkitc-1-desktop/docs/images/pcb_v1.0_top.png) | ![桌面版 PCB 底面](esp32-s3-devkitc-1-desktop/docs/images/pcb_v1.0_bottom.png) |
| 便携版 | ![便携版 PCB 顶面](esp32-s3-devkitc-1-portable/docs/images/top.png) | ![便携版 PCB 底面](esp32-s3-devkitc-1-portable/docs/images/bottom.png) |

## 目录结构

```text
.
├── esp32-s3-devkitc-1-desktop/
│   ├── README.md      # 桌面版说明
│   ├── hardware/      # EDA 工程与生产资料
│   ├── firmware/      # ESP-IDF 工程
│   └── docs/          # 接线、装配、联调、验收和图片
├── esp32-s3-devkitc-1-portable/
│   ├── README.md      # 便携版说明
│   ├── hardware/      # EDA 工程与生产资料
│   ├── firmware/      # ESP-IDF 工程
│   └── docs/          # 接线、装配、联调、验收和图片
└── voice-gateway/     # 共用语音网关
```

## 文档维护

- 每段围绕一个主题。配置、操作步骤、工作原理、限制和验收分别组织，不把无关解释接在同一段中。
- 连续操作使用有序步骤，并列配置或指标使用列表、表格。通过空行分段，不仅在 Markdown 源码中换行。
- 同一项详细说明只在主要归属位置维护，其他文档使用链接引用；概览只保留理解系统所需的摘要。
- 硬件图片集中放在所属板的 `docs/images/`，各文档复用同一文件。
- 生产资料直接存入所属板的 `hardware/fabrication/`，过往投板资料通过 Git 提交追溯。
- 移动或重命名文档时，同时更新目录树、导航、相对链接、图片路径和 `AGENTS.md` 中的引用。
- 修改接口时，同步检查网关说明、固件实现和测试，不维护只有跳转内容的独立协议页。
- 验收记录区分版本、历史结果和待复测项；编译通过、在线测试和板上验证分别记录。
- 文档修改检查内容、链接与图片引用；代码或硬件行为变化再按对应模块要求验证。
