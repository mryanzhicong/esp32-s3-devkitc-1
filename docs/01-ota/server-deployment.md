# OTA 文件服务器部署指导

[返回 OTA 文档](README.md)

复用 `file.example.com` 现有的文件目录 `/var/www/html/file`，在其中创建 `ota/portable` 子目录。只为这个子目录配置 OTA 下载认证。本机 Apache 配置目录为 `/etc/httpd`，服务名为 `httpd`。以下命令以 `root` 身份运行。

## 1. 建目录和只读下载账号

```bash
mkdir -p /var/www/html/file/ota/portable
htpasswd -cB /etc/httpd/esp32-ota.htpasswd esp32-ota
```

首次创建密码文件才使用 `-c`。命令会提示输入两次密码。以后修改密码或添加账号时去掉 `-c`。

用 `httpd -t -D DUMP_RUN_CFG` 确认 Apache 运行组。若输出为 `Group: name="apache"`，执行以下命令。若组名不同，把 `apache` 换成实际组名。

```bash
chown root:apache /etc/httpd/esp32-ota.htpasswd
chmod 640 /etc/httpd/esp32-ota.htpasswd
```

密码文件放在网站公开目录之外，由 root 管理，Apache 运行组可读。固件目录由发布账号写入，Apache 只读。检查现有的文件管理页面和其他站点映射，确认它们无法匿名访问该目录。

## 2. 配置 HTTPS 虚拟主机

把以下配置加入 `file.example.com` 的 HTTPS 虚拟主机。如果现有 `DocumentRoot` 已是 `/var/www/html/file`，该 URL 会直接映射到 OTA 子目录，可以省略 `Alias` 行。

```apache
Alias "/ota/portable/" "/var/www/html/file/ota/portable/"

<Directory "/var/www/html/file/ota/portable">
    Options -Indexes
    AllowOverride None
    AuthType Basic
    AuthName "ESP32 OTA"
    AuthBasicProvider file
    AuthUserFile "/etc/httpd/esp32-ota.htpasswd"
    Require user esp32-ota
</Directory>
```

确认当前站点的反代或重写规则允许 Apache 处理这个路径。HTTP 端口只做 HTTPS 跳转，固件里的入口直接使用 HTTPS。配置完成后运行 `httpd -t`。看到 `Syntax OK` 再执行 `systemctl reload httpd`。 [Apache 认证配置](https://httpd.apache.org/docs/2.4/howto/auth.html) · [Apache Alias 指令](https://httpd.apache.org/docs/2.4/mod/mod_alias.html#alias)

## 3. 发布和验证

1. 将版本化应用镜像上传到服务器，先放在同一文件系统的暂存路径，再重命名到正式位置，例如 `/var/www/html/file/ota/portable/DevKitC-Portable-1.2.0.bin`。
2. 从 HTTPS 入口实际下载镜像，核对文件大小和 SHA-256。按[Linux 发布步骤](usage.md#在-linux-服务器上发布)生成新清单，先发布同版本的 `manifest-<版本>.json`，再通过同一文件系统内的重命名替换 `manifest.json`，避免设备读到写了一半的清单。版本化镜像一经发布就固定内容。若站点前有缓存，清单每次重新验证，受保护的响应不走公共缓存。
3. 分别检查清单和镜像。匿名请求预期返回 `401`，认证成功预期返回 `200`。以下检查在 Linux 终端执行。由于 OTA 子目录位于现有文件目录下，也要从原有文件列表、其他站点映射和任何下载接口测试匿名访问。若这些入口仍能下载清单或镜像，先对相应入口加认证或禁止访问，再上传真实固件。

```bash
curl -I https://file.example.com/ota/portable/manifest.json
curl -I -u esp32-ota https://file.example.com/ota/portable/manifest.json
curl -I https://file.example.com/ota/portable/DevKitC-Portable-1.2.0.bin
curl -fS -u esp32-ota -o ota-check.bin https://file.example.com/ota/portable/DevKitC-Portable-1.2.0.bin
sha256sum ota-check.bin
```

`-u esp32-ota` 会提示输入密码。普通轮换时可创建一个新账号，在 `Require user` 中临时允许两个账号。更新设备 NVS 并验证后，再移除旧账号及放行配置。语音网关令牌和发布账号均可继续独立管理。
