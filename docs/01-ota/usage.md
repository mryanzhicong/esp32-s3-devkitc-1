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

4. 接到开发板的 USB-to-UART 接口（板上标记为 UART），打开对应串口，波特率为 115200。重启确认字体正常、设备能连 Wi-Fi，在管理页「设置 → 固件更新」填写 OTA 服务器地址和下载账号（保存在 NVS，不进入源码），管理页应显示当前版本和 `ota_0`，并能取到更新清单。串口提示符 `device>` 下仍可用 `ota_login <用户名> <密码>` 写入账号（需先保存 OTA 地址）；`ota_logout` 清除账号，`ota_status` 查看状态，`ota_check` 立即检查，`ota_install` 安装已发现的版本。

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

两种方法都读取 `CMakeLists.txt` 中的版本号，产物都是 `firmware/build/DevKitC-Portable.bin`。构建会自动从 `CHANGELOG.md` 找到同版本的更新说明，并将其编入镜像。只修改日志后再点构建，说明也会更新。缺少对应条目时，构建会提示，设备显示「暂无更新说明」。日常 OTA 只发布这个应用镜像。bootloader、分区表和字体按 USB 流程维护。

### 在 Linux 上上传构建产物

先在 [CHANGELOG.md](../../firmware/CHANGELOG.md) 中记录本版改动，RPM 条目末尾使用相同版本号，每行写一条 `- ` 开头的说明。用现有 SSH 上传账号把镜像和日志放在服务器的 `/root/`，文件名分别为 `DevKitC-Portable.bin` 和 `CHANGELOG.md`。

```bash
scp ./DevKitC-Portable.bin ./CHANGELOG.md root@file.example.com:/root/
```

### 在 Linux 服务器上发布

先按[部署指导](server-deployment.md#3-发布和验证)确认 OTA 目录已启用认证。服务器需要 `python3` 和 `curl`。整段复制到服务器的 Bash 终端执行，脚本从镜像读取版本，并从同版本的 changelog 条目提取日期和说明。为兼容旧固件，发布脚本将清单限制为 767 字节。

```bash
(
  set -euo pipefail

  source_bin=/root/DevKitC-Portable.bin
  ota_dir=/var/www/html/file/ota/portable
  base_url=https://file.example.com/ota/portable

  stage=$(mktemp -d "$ota_dir/.release.XXXXXXXX")
  trap 'rm -f -- "$stage/image.bin" "$stage/download.bin" "$stage/manifest.json" "$stage/archive.json"; rmdir -- "$stage"' EXIT
  install -m 0644 -- "$source_bin" "$stage/image.bin"

  version=$(python3 - "$stage/image.bin" /root/CHANGELOG.md "$stage/manifest.json" <<'PY'
import hashlib
import json
import re
import struct
import sys
from datetime import date
from pathlib import Path

image_path, changelog_path, manifest_path = map(Path, sys.argv[1:])
image = image_path.read_bytes()
if not 0x120 <= len(image) <= 0x800000 or image[0] != 0xE9 or struct.unpack_from("<I", image, 0x20)[0] != 0xABCD5432:
    sys.exit("Invalid ESP-IDF application image or image exceeds the OTA slot")
if image[0x50:0x70].split(b"\0", 1)[0] != b"DevKitC-Portable":
    sys.exit("Expected DevKitC-Portable application image")
raw_version = image[0x30:0x50].split(b"\0", 1)[0]
if not re.fullmatch(rb"[A-Za-z0-9._-]{1,31}", raw_version) or b".." in raw_version + b".bin":
    sys.exit("Invalid firmware version in the image")
version = raw_version.decode("ascii")

changelog = changelog_path.read_text(encoding="utf-8-sig")
entry = re.search(
    r"^\* [A-Za-z]{3} ([A-Za-z]{3}) (\d{1,2}) (\d{4}) .* - "
    + re.escape(version) + r"[ \t]*\n([\s\S]*?)(?=^\* |^\x60{3}|\Z)",
    changelog, re.MULTILINE,
)
if not entry:
    sys.exit("No changelog entry for firmware version " + version)
month, day, year, description = entry.groups()
months = "Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec".split()
released_at = date(int(year), months.index(month) + 1, int(day)).isoformat()
notes = [line[2:].strip() for line in description.splitlines() if line.startswith("- ") and line[2:].strip()]
if not notes:
    sys.exit("No release notes in the changelog entry for " + version)

manifest = {
    "board": "portable",
    "project": "DevKitC-Portable",
    "version": version,
    "image": f"DevKitC-Portable-{version}.bin",
    "size": len(image),
    "sha256": hashlib.sha256(image).hexdigest(),
    "released_at": released_at,
    "notes": notes,
}
content = (json.dumps(manifest, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
if len(content) >= 768:
    sys.exit("OTA manifest exceeds 767 bytes for older firmware; shorten the release notes")
manifest_path.write_bytes(content)
print(version)
PY
  )
  image="DevKitC-Portable-${version}.bin"

  if [ -e "$ota_dir/$image" ]; then
    cmp -- "$stage/image.bin" "$ota_dir/$image"
  else
    ln -- "$stage/image.bin" "$ota_dir/$image"
  fi

  curl --fail --silent --show-error --user esp32-ota \
    --output "$stage/download.bin" "$base_url/$image"
  cmp -- "$stage/image.bin" "$stage/download.bin"

  chmod 0644 -- "$stage/manifest.json"
  cp -p -- "$stage/manifest.json" "$stage/archive.json"
  mv -fT -- "$stage/archive.json" "$ota_dir/manifest-$version.json"
  mv -fT -- "$stage/manifest.json" "$ota_dir/manifest.json"
)
```

`curl` 会提示输入 OTA **下载密码**。镜像校验通过后，脚本先发布同版本的 `manifest-<版本>.json`，再原子替换用于检查更新的 `manifest.json`。同名镜像只有内容相同时才能重复使用。若同版本内容不同，在构建前更新 `PROJECT_VER`，重新构建并上传。服务器上的发布命令照旧执行。

发布后，在 Linux 终端检查 HTTPS 返回的清单，确认版本、文件名与 SHA-256 一致。

```bash
curl --fail --silent --show-error --user esp32-ota \
  https://file.example.com/ota/portable/manifest.json
```

## 3. 安装与排查

- 设备开机后 Wi-Fi 连上 1 分钟内检查一次，之后按设置页的「检查间隔」定期检查，默认 6 小时。在手机管理页的「设备 → 固件更新」中检查更新并安装。发现新版本时，更新说明显示在安装按钮上方。点当前版本可读取固件内嵌的更新说明，手机连着设备管理热点即可查看。候选版本的说明来自 OTA 服务器清单。开启设置页顶部的「自动更新」后，设备可在空闲时安装由定时检查发现的新版本。手动「检查更新」发现的版本需要点「安装新版本」。本次开机期间，定时检查重复发现同一版本时，仍等待手动确认。屏幕「设备与更新」页短按 SW2 也能检查或安装，安装期间显示进度。
- 设备重启后再查看版本、运行分区和最近更新结果。新固件要取到一次清单并稳定运行 60 秒才会被确认；10 分钟内未确认会自动重启回滚，回滚过的版本记入 `ota_bad_version`，版本号不变时不再下载。
- 返回 `401` 时核对设备内的 OTA 账号、密码和 Apache 当前配置；可在网页「固件更新」或串口 `ota_login` 重新写入，`ota_status` 查看上次检查时间和结果。返回 `404` 时核对清单和镜像路径。校验失败时按实际发布文件重新发布，不要手改大小或摘要。
- 某版本自动回滚后，修正问题并发布一个新版本号。保持服务器上现用和上一版的镜像，便于复查发布内容。设备无法进入任何有效应用时，使用 USB 恢复。

## 4. 验证 OTA 下载时的语音播放

1. 先让设备运行 1.0.4，再准备一个比它更新的测试镜像。OTA 流程由设备当前正在运行的固件执行。
2. 关闭自动更新，先在手机的「设备 → 固件更新」发现测试版本。让 AI 播放一段较长的回复，趁播放还在进行时点「安装新版本」。
3. 记录「正在下载固件」阶段有无卡顿。若下载先结束，页面会显示「等待语音结束」。语音结束后应依次进入「正在写入固件」和「正在校验固件」，随后重启。也可用串口的 `Downloading ... to PSRAM` 和 `Writing ...` 日志确定各阶段的开始时间。

若下载时仍会卡顿，优先排查 Wi-Fi 或网络处理的资源争用。若 1.0.3 下载写入时卡顿、1.0.4 单独下载时流畅，则 Flash 擦写是主要嫌疑。
