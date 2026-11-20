# 01 远程 OTA 固件升级

便携版通过独立的 HTTPS 文件服务器下载应用固件。发布地址为 `https://file.example.com/ota/portable/`，设备使用单独的 OTA 下载账号。

1. [适配计划](01-ota.md)说明分区、凭据、下载校验和回滚。
2. [服务器部署指导](server-deployment.md)说明 Apache 配置、目录权限与下载验证。
3. [使用说明](usage.md)说明首次 USB 迁移、发布固件与设备升级流程。

固件侧已实施（2026-11-20）：分区表、回滚开关、版本号、`main/network/ota.*`、串口配置入口、屏幕与管理页的状态显示，以及 `firmware/tools/make_manifest.py` 和 `firmware/tools/check_partitions.py`。具体入口见[固件说明](../../firmware/README.md#远程固件升级)。

服务器配置与实板验证尚未进行：在完成[服务器部署](server-deployment.md)并在实板跑完[计划第 7 节](01-ota.md#7-测试)的用例之前，现有便携版仍按[固件说明](../../firmware/README.md)通过 USB 烧录。
