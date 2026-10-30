# 文档导航

项目由硬件、设备固件和服务器网关组成。本目录保存跨模块的系统说明、联调流程和整机验收；各模块的详细资料随模块维护。

## 按目标查阅

| 目标 | 入口 |
| --- | --- |
| 了解整个项目 | [项目介绍](../README.md)、[系统架构](architecture.md) |
| 查找硬件设计和生产文件 | [硬件说明](../hardware/README.md) |
| 接线、供电和跳线 | [接线与电源](../hardware/docs/wiring.md) |
| 装配、机械尺寸及图片 | [装配说明](../hardware/docs/assembly.md)、[机械记录](../hardware/docs/mechanical.md) |
| 配置、编译和烧录固件 | [固件说明](../firmware/README.md) |
| 操作设备、手机配网和查看状态 | [设备使用说明](../firmware/docs/usage.md) |
| 了解固件任务、内存和故障处理 | [固件运行设计](../firmware/docs/architecture.md) |
| 开发新功能或适配硬件 | [固件开发规则](../firmware/docs/development.md) |
| 部署与测试服务器网关 | [网关说明](../gateway/README.md) |
| 查阅设备与网关接口 | [HTTP 接口](../gateway/README.md#http-模式)、[WS 接口](../gateway/README.md#ws-模式) |
| 首次上电与整机联调 | [联调流程](bring-up.md) |
| 查看验收记录或执行新版复测 | [整机验收](acceptance.md) |

复刻设备时，建议按硬件资料 → 装配与接线 → 固件配置和烧录 → 网关部署 → 整机联调 → 验收的顺序阅读。

## 内容归属

| 位置 | 主要维护内容 |
| --- | --- |
| 根 `README.md` | 项目介绍、实物概览和总导航 |
| `docs/` | 系统架构、跨端联调和整机验收 |
| `hardware/README.md` | 硬件资料入口与版本概览 |
| `hardware/docs/` | 接线、装配、机械、引脚表、图片和历史资料 |
| `hardware/fabrication/版本/` | 对应版本的生产文件与工艺记录 |
| `firmware/README.md` | 固件配置、构建、烧录和检查入口 |
| `firmware/docs/usage.md` | 设备操作与用户可见行为 |
| `firmware/docs/architecture.md` | 固件实现、任务、内存、诊断和故障边界 |
| `firmware/docs/development.md` | 后续开发、适配及验证规则 |
| `gateway/README.md` | 网关配置、部署、HTTP/WS 接口与测试 |

## 维护约定

- 每段围绕一个主题。配置、操作步骤、工作原理、限制和验收分别组织，不把无关解释接在同一段中。
- 连续操作使用有序步骤，并列配置或指标使用列表、表格。通过空行分段，不仅在 Markdown 源码中换行。
- 同一项详细说明只在主要归属位置维护，其他文档使用链接引用；概览只保留理解系统所需的摘要。
- 硬件图片集中放在 `hardware/docs/images/`，按版本命名，各文档复用同一文件。
- 移动或重命名文档时，同时更新目录树、导航、相对链接、图片路径和 `AGENTS.md` 中的引用。
- 修改接口时，同步检查网关说明、固件实现和测试，不维护只有跳转内容的独立协议页。
- 验收记录区分版本、历史结果和待复测项；编译通过、在线测试和板上验证分别记录。
- 文档修改检查内容、链接与图片引用；代码或硬件行为变化再按对应模块要求验证。
