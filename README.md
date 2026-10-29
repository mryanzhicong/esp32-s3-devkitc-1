# ESP32-S3 桌面语音设备

本仓库管理硬件设计、ESP32 固件和服务器语音网关。

## 目录结构

```text
esp32-s3-devkitc-1/
├── hardware/
│   ├── README.md
│   ├── design/                 # 原理图、PCB 布局布线原生工程
│   ├── libraries/              # 工程专用符号、封装、3D 模型
│   ├── fabrication/
│   │   └── v1.0/               # 预留投板版本
│   │       └── README.md        # 在此保存实际投板交付文件及说明
│   └── mechanical/             # 外壳、支架设计
├── firmware/                   # 待加入实际固件工程
├── gateway/                    # 服务器网关，已有实现
├── docs/
│   ├── architecture.md         # 系统组成
│   ├── wiring.md               # 接线、引脚和电源
│   ├── protocol.md             # 设备与网关通信
│   ├── bring-up.md             # 首次上电和整机联调
│   ├── acceptance.md           # 验收流程与记录
│   └── images/                 # 实物照片、接线图
└── .gitignore
```

空目录使用 `.gitkeep` 纳入版本管理，加入实际文件后可移除。

## 使用导航

- 硬件设计与生产资料：[hardware/README.md](hardware/README.md)
- 固件工程：[firmware/](firmware/)，待补充。
- 网关配置、部署和测试：[gateway/README.md](gateway/README.md)
- 整机联调：[docs/bring-up.md](docs/bring-up.md)
- 整机验收：[docs/acceptance.md](docs/acceptance.md)

硬件与固件目录目前为待填充结构。`v1.0` 为预留投板目录，实际版本和生产状态以该目录的记录为准。
