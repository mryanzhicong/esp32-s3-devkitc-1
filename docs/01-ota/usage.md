# OTA 使用说明

[返回 OTA 文档](README.md)

以下流程在固件适配和[服务器部署](server-deployment.md)完成后使用。

## 1. 首次通过 USB 迁移

1. 打开已激活 ESP-IDF 环境的 PowerShell，进入项目的 `firmware` 目录。连接开发板，关闭正在占用串口的监视器。下面以 `COM6` 为例。
2. 编译并通过 USB 写入迁移版。使用 `flash` 保留 NVS 中的设备设置和 Wi-Fi 配置。

   ```powershell
   idf.py build
   idf.py -p COM6 flash
   ```

3. 使用同一版源码的字体工具烧录到新分区。脚本会先检查板上实际分区表，再烧录字体。

   ```powershell
   python fonts/flash_font.py --port COM6
   ```

4. 接到开发板的 USB-to-UART 接口（板上标记为 UART），打开对应串口，波特率为 115200。出现 `device>` 提示符后，用 `ota_login esp32-ota <下载密码>` 写入 OTA 下载账号（保存在 NVS，不进入源码）。重启确认字体正常、设备能连 Wi-Fi、管理页「设备 → 固件更新」显示当前版本和 `ota_0`，并能取到更新清单。`ota_logout` 清除账号，`ota_status` 查看状态，`ota_check` 立即检查，`ota_install` 安装已发现的版本。

## 2. 发布一个新版本

### 构建应用镜像

先在 [firmware/CMakeLists.txt](../../firmware/CMakeLists.txt) 中确认 `PROJECT_VER`。以发布 `1.0.1` 为例：

```cmake
set(PROJECT_VER "1.0.1")
```

两种构建方法任选一种。

- **点图标**：在 IDE 中打开便携版固件项目，点击 ESP-IDF 的构建图标，等待构建成功。
- **执行命令**：在已激活 ESP-IDF 环境的终端，从仓库根目录执行以下命令。已在 `firmware` 目录时，直接执行第二行。

  ```text
  cd firmware
  idf.py build
  ```

两种方法都读取 `CMakeLists.txt` 中的版本号，产物都是 `firmware/build/DevKitC-Portable.bin`。日常 OTA 只发布这个应用镜像。bootloader、分区表和字体按 USB 流程维护。

### 在 Linux 上上传构建产物

用现有 SSH 上传账号把构建产物交给服务器。下面从能访问该文件的 Linux 机器执行，示例以 `root` 登录服务器。如果构建产物已在服务器上，把它放到同一个上传路径 `/root/DevKitC-Portable.bin`。

```bash
scp ./DevKitC-Portable.bin root@file.example.com:/root/DevKitC-Portable.bin
```

### 在 Linux 服务器上发布

先按[部署指导](server-deployment.md#3-发布和验证)确认 OTA 目录已启用认证。确认镜像已上传到 `/root/DevKitC-Portable.bin`。服务器需要 `python3` 和 `curl`。整段复制到服务器的 Bash 终端执行，脚本直接读取镜像里的版本号。

```bash
(
  set -euo pipefail

  source_bin=/root/DevKitC-Portable.bin
  ota_dir=/var/www/html/file/ota/portable
  base_url=https://file.example.com/ota/portable

  stage=$(mktemp -d "$ota_dir/.release.XXXXXXXX")
  trap 'rm -f -- "$stage/image.bin" "$stage/download.bin" "$stage/manifest.json"; rmdir -- "$stage"' EXIT
  install -m 0644 -- "$source_bin" "$stage/image.bin"

  version=$(python3 - "$stage/image.bin" <<'PY'
import re
import struct
import sys

# ESP-IDF app descriptor: magic at 0x20, version at 0x30, project at 0x50.
with open(sys.argv[1], "rb") as image:
    header = image.read(0x120)
if len(header) != 0x120 or header[0] != 0xE9 or struct.unpack_from("<I", header, 0x20)[0] != 0xABCD5432:
    sys.exit("Invalid ESP-IDF application image")
if header[0x50:0x70].split(b"\0", 1)[0] != b"DevKitC-Portable":
    sys.exit("Expected DevKitC-Portable application image")
version = header[0x30:0x50].split(b"\0", 1)[0]
if not re.fullmatch(rb"[A-Za-z0-9._-]{1,31}", version) or b".." in version + b".bin":
    sys.exit("Invalid firmware version in the image")
print(version.decode("ascii"))
PY
  )
  image="DevKitC-Portable-${version}.bin"

  size=$(stat -c '%s' -- "$stage/image.bin")
  sha256=$(sha256sum < "$stage/image.bin")
  sha256=${sha256%% *}

  if [ -e "$ota_dir/$image" ]; then
    cmp -- "$stage/image.bin" "$ota_dir/$image"
  else
    ln -- "$stage/image.bin" "$ota_dir/$image"
  fi

  curl --fail --silent --show-error --user esp32-ota \
    --output "$stage/download.bin" "$base_url/$image"
  cmp -- "$stage/image.bin" "$stage/download.bin"

  cat > "$stage/manifest.json" <<EOF
{
  "board": "portable",
  "project": "DevKitC-Portable",
  "version": "$version",
  "image": "$image",
  "size": $size,
  "sha256": "$sha256"
}
EOF
  chmod 0644 -- "$stage/manifest.json"
  mv -fT -- "$stage/manifest.json" "$ota_dir/manifest.json"
)
```

`curl` 会提示输入 OTA **下载密码**。镜像校验通过后才原子替换清单。同名镜像只有内容相同时才能重复使用。若同版本内容不同，在构建前更新 `PROJECT_VER`，重新构建并上传。服务器上的发布命令照旧执行。

发布后，在 Linux 终端检查 HTTPS 返回的清单，确认版本、文件名与 SHA-256 一致。

```bash
curl --fail --silent --show-error --user esp32-ota \
  https://file.example.com/ota/portable/manifest.json
```

## 3. 安装与排查

- 设备开机后 Wi-Fi 连上 1 分钟内检查一次，之后每 6 小时一次。在手机管理页的「设备 → 固件更新」中检查更新并安装；开启自动更新后，设备会在空闲时自行安装。屏幕「设备与更新」页短按 SW2 也能检查或安装，安装期间显示进度。
- 设备重启后再查看版本、运行分区和最近更新结果。新固件要取到一次清单并稳定运行 60 秒才会被确认；10 分钟内未确认会自动重启回滚，回滚过的版本记入 `ota_bad_version`，版本号不变时不再下载。
- 返回 `401` 时核对设备内的 OTA 账号、密码和 Apache 当前配置；可用 `ota_login` 重新写入，`ota_status` 查看上次检查时间和结果。返回 `404` 时核对清单和镜像路径。校验失败时按实际发布文件重新发布，不要手改大小或摘要。
- 某版本自动回滚后，修正问题并发布一个新版本号。保持服务器上现用和上一版的镜像，便于复查发布内容。设备无法进入任何有效应用时，使用 USB 恢复。
