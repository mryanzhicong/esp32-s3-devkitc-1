# 计划 01：远程 OTA 固件升级

状态：方案，待确认后实施。日期：2026-11-20。依赖：无。被依赖：后续所有固件改动。有了远程 OTA，之后升级固件就不用再接 USB。

## 1. 目标

- 设备通过已有的网关连接下载新固件，不需要连接设备热点，也不需要碰设备。
- 发布新版本只需要一步：把编译好的 `.bin` 放进网关的固件目录。
- 新固件起不来，或者连不上网关时，设备自动回滚到旧固件，确保之后仍然可以远程修复。
- 分区一次规划到位，同时为 [04 唤醒词](04-auto-stop-and-wake-word.md) 预留 `model` 分区。

不做的事：

- 不做本地上传（热点管理页上传固件）这个过渡方案。
- 不做字体、模型等数据分区的远程更新。这两类数据只在升级字体或模型时才需要变动，届时用 USB 烧录。
- 不做安全启动和 Flash 加密。

## 2. 现状

便携版的 `partitions.csv`（32 MB Flash）只有 `nvs`、`factory`（8 MiB）、`font`（10 MiB）、`storage`（约 13.94 MiB，未挂载）四个分区，没有 `otadata`，也没有 OTA 应用分区。当前应用大小约 1.9 MB。

固件已经能用 HTTPS 访问网关：

- `config.h` 中有 `HTTP_URL`、`WS_URL`、`DEVICE_TOKEN`；
- `http_transport.cpp` 使用 `esp_crt_bundle_attach` 校验证书，请求头带 `X-Device-Token`。

Apache 把 `/` 全部转发给网关（`deploy/apache.conf.example`）。`LimitRequestBody` 只限制请求体，不限制响应，所以下载固件不受影响。

## 3. 新分区表（便携版）

| 名称 | 类型 | 偏移 | 大小 | 变化 |
| --- | --- | --- | --- | --- |
| nvs | data/nvs | 0x9000 | 0x5000 | 不变，**设置和 Wi-Fi 凭据保留** |
| otadata | data/ota | 0xE000 | 0x2000 | 新增 |
| ota_0 | app/ota_0 | 0x10000 | 0x800000（8 MiB） | 由原 `factory` 改成 |
| ota_1 | app/ota_1 | 0x810000 | 0x800000（8 MiB） | 新增 |
| font | data/0x40 | 0x1010000 | 0xA00000（10 MiB） | 偏移变了，需要重新烧录字体 |
| model | data/spiffs | 0x1A10000 | 0x300000（3 MiB） | 新增，留给 ESP-SR。名称必须是 `model`，`idf.py flash` 才会自动写入模型 |
| storage | data/fat | 0x1D10000 | 0x2F0000（约 2.94 MiB） | 缩小。目前未使用，没有数据损失 |

- 分区表末尾正好是 0x2000000（32 MiB）。
- 应用分区各 8 MiB。当前应用 1.9 MB，加上 ESP-SR 和 Opus 预计再增加 1–2 MB，余量充足。
- `model` 分区为 3 MiB：WakeNet9 约 291 KB，`wn10_nihaoxiaozhi` 约 1.64 MB，`vadnet1_medium` 约 288 KB，再加降噪模型，3 MiB 够用。
- desktop 板是 16 MB Flash，另行设计：`ota_0` 和 `ota_1` 各 4 MiB，`storage` 相应缩小。不做唤醒词的话，可以不留 `model`。

## 4. 网关：固件分发

### 4.1 目录与配置

```jsonc
"firmware": {
  "directory": "/opt/esp32-voice-gateway/firmware",   // 每块板子一个子目录
  "boards": ["portable", "desktop"]
}
```

```
firmware/
  portable/DevKitC-Portable.bin
  desktop/DevKitC-Desktop.bin
```

发布新版本时，把 `build/DevKitC-Portable.bin` 复制进去，覆盖旧文件即可，不需要手写清单，也不需要重启网关。

### 4.2 接口

| 接口 | 鉴权 | 返回 |
| --- | --- | --- |
| `GET /v1/firmware/{board}/manifest` | `X-Device-Token` | `{"board", "project", "version", "size", "sha256", "built"}` |
| `GET /v1/firmware/{board}/image` | `X-Device-Token` | 固件文件，`application/octet-stream`，带 `Content-Length` 和 `ETag`（取 sha256） |

- **清单从固件文件里读取**：ESP-IDF 应用镜像的开头有 `esp_app_desc_t`（魔数 `0xABCD5432`），里面有 `project_name`、`version`、编译日期。网关直接解析，用文件修改时间做缓存，同一个文件不会重复解析和计算 sha256。
- `board` 只能取配置中列出的值，防止路径穿越；文件不存在时返回 404。
- 设备请求时带上 `X-Firmware-Version` 和 `X-Firmware-Project`。网关把它们记入日志（设备、当前版本、目标版本、结果），不记令牌。
- 这些接口不受 `server.mode` 影响，`http`、`ws`、`both` 三种模式下都注册。
- 网关端不做 Range 断点续传。下载失败时设备从头重试，2 MB 左右的文件可以接受。

## 5. 设备：检查与安装

### 5.1 网关地址

- 用 `HTTP_URL` 的协议和主机名拼出 `https://<host>/v1/firmware/portable/…`；只配置了 `WS_URL` 时，把 `wss://` 换成 `https://`。
- `config.h` 新增可选项 `FIRMWARE_URL`，用来覆盖上面的推导结果。证书校验和令牌与语音请求相同。

### 5.2 什么时候检查

| 时机 | 说明 |
| --- | --- |
| 开机后 Wi-Fi 连上 1 分钟内 | 第一次检查。这次检查同时作为新固件的"连通性确认"，见 5.4 |
| 之后每 6 小时 | 定期检查 |
| 手动 | 屏幕的设备页增加"检查更新"；接入 [03](03-tools.md) 后，可以加一个 `firmware.check` 工具，说"检查一下有没有新固件"即可 |

### 5.3 是否安装

- 只有当清单里的 `project` 与本机相同，并且 `version` 与正在运行的版本不同时，才算有更新。不比较版本号大小，所以网关上放旧版本文件，就相当于一次远程降级。
- 安装时机：设备空闲时自动安装。空闲的条件是：没有进行中的语音轮次、最近 2 分钟没有按键、不在响铃。
- 安装前在屏幕上提示"正在更新固件"并显示进度；语音功能在更新期间暂停。
- 如果某个版本安装后回滚了，就把它记入 NVS 的 `ota_bad_version`，之后跳过这个版本，直到网关上的版本号变化，避免反复下载、反复回滚。
- 设置项"自动更新"默认开启。关闭后只在屏幕上提示有新版本，由手动"检查更新"触发安装。

### 5.4 下载与校验

新增 `main/network/ota.{h,cpp}`，在独立任务中执行（栈约 8 KB，优先级低于语音任务）：

1. `esp_https_ota_begin()`：请求 `/image`，带上令牌，用 `esp_crt_bundle_attach` 校验证书。
2. `esp_https_ota_get_img_desc()`：读到镜像头后，再核对一次 `project_name` 和 `version`，不一致就中止。
3. 循环调用 `esp_https_ota_perform()`，根据 `esp_https_ota_get_image_len_read()` 计算进度。
4. `esp_https_ota_is_complete_data_received()` 和 `esp_https_ota_finish()`：ESP-IDF 会校验镜像自带的 SHA-256，然后切换启动分区。
5. 重启。

任何一步失败都不会改动启动分区。设备记录失败原因，下次定期检查时再试。

### 5.5 回滚

- `sdkconfig.defaults` 增加 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`。这需要重新烧录 bootloader，正好和分区表迁移一起做。
- 新固件启动后处于"待确认"状态。同时满足以下两个条件时，调用 `esp_ota_mark_app_valid_cancel_rollback()`：
  1. 显示和 LVGL 初始化成功，并且已经稳定运行 60 秒；
  2. **成功从网关获取了一次清单**。这能证明 Wi-Fi、TLS、令牌和网关地址都正常，也就是"以后还能远程升级"。
- 如果启动 10 分钟后仍未确认（并且设备保存了 Wi-Fi），就主动重启，由 bootloader 回滚到旧固件。没有保存 Wi-Fi 的设备不会走到这一步，因为远程升级本身就要求设备能联网。
- 回滚发生后，在 NVS 中记录 `ota_bad_version` 和原因。下次成功检查更新时，设备把这条记录放进请求头上报给网关，网关写入日志。

### 5.6 版本号

- `CMakeLists.txt` 设置 `PROJECT_VER`，取 `git describe --tags --always --dirty` 的结果，失败时用编译日期。
- 管理页的"设备"标签和屏幕的设备页显示：当前版本、运行分区、是否待确认、上次检查时间和结果。

## 6. 迁移（一次性，需要 USB）

改分区表必须整片烧录，这一步无法远程完成：

1. 用新分区表构建：`idf.py build`。
2. `idf.py -p COMx flash`：写入 bootloader、分区表、`ota_0` 应用、`otadata`；接入 ESP-SR 后还会写入 `model` 分区。这一步不会擦除 NVS，设置和 Wi-Fi 凭据会保留。
3. `python fonts/flash_font.py --port COMx`：按新的偏移重新烧录字体。脚本从 `partitions.csv` 读取偏移，不需要修改。
4. 确认：启动正常、字体显示正常、设备页显示版本号和"运行分区 ota_0"、开机后第一次检查更新成功。

此后所有应用更新都通过网关完成。README 中的烧录说明相应调整：首次迁移按上面四步；日常发布改为"复制到网关固件目录"。

## 7. 测试

**网关**（`tests/test_firmware.py`）

- 解析 `esp_app_desc_t`：用一个按真实格式构造的测试镜像，能得到正确的 `project`、`version`、`size`、`sha256`；文件更新后缓存失效。
- 鉴权：没有令牌返回 401；`board` 不在配置中或包含路径字符时返回 404；文件不存在时返回 404。
- `/image` 返回的 `Content-Length` 和内容与文件一致；`ETag` 等于 sha256。
- 三种 `server.mode` 下都能访问这两个接口。

**主机端**：分区表检查——分区之间不重叠、末尾不超过 32 MiB、`nvs` 偏移不变；`flash_font.py` 能按新偏移生成镜像。

**实板**（需要你操作）：

1. 迁移后，设置和 Wi-Fi 都还在。
2. 往网关放一个新版本，设备在空闲时自动下载、切换、重启，确认生效，设备页显示新版本。
3. 再发布一次，固件写入另一个分区，同样成功。
4. 放 desktop 工程的固件：设备因工程名不匹配而拒绝。
5. 下载到一半断网：启动分区不变，下次检查时重试成功。
6. 放一个故意连不上网关的测试固件（比如令牌写错）：10 分钟后自动回滚，并且之后不再下载这个版本。
7. 语音轮次进行中、正在响铃、刚按过键时，都不会开始安装。

## 8. 工作量

| 步骤 | 预计 |
| --- | --- |
| 分区表、sdkconfig、版本号 | 2 小时 |
| 网关：固件目录、清单解析、两个接口、测试 | 半天 |
| 固件：检查调度、下载安装、回滚确认、失败记录、屏幕和管理页的状态显示 | 1.5 天 |
| 实板迁移和测试（需要你操作） | 半天 |

## 9. 风险

| 项目 | 处理 |
| --- | --- |
| 新固件网络有问题，导致无法再远程修复 | 只有"能从网关取到清单"才确认新固件；否则 10 分钟后重启回滚 |
| 迁移时漏刷字体，界面退回 ASCII | 迁移步骤放在 README 最前面；检测到字体缺失时，屏幕提示"请重新烧录字体" |
| 自动更新打断使用 | 只在空闲时安装；可以在设置里关闭自动更新 |
| 反复回滚、反复下载 | 记录 `ota_bad_version`，版本号不变就不再尝试 |
| 令牌泄露后被下发恶意固件 | 固件只能从配置的网关地址下载，并经过 TLS 证书校验；镜像校验项目名和自带的 SHA-256。如需更强的保障，以后再评估安全启动（需要烧录 eFuse，不可逆） |
| 下载期间内存紧张 | `esp_https_ota` 的缓冲区约 4–8 KB；更新期间暂停语音功能 |
