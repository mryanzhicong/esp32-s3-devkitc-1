#!/usr/bin/env python3
"""根据构建产物生成 OTA 清单。

清单字段必须与镜像头一致：版本取自镜像内的 esp_app_desc，大小和 SHA-256 取自
实际文件。发布流程见 docs/01-ota/usage.md。

用法示例：
    python tools/make_manifest.py build/DevKitC-Portable.bin
    python tools/make_manifest.py build/DevKitC-Portable.bin \
        --name DevKitC-Portable-1.2.0.bin --output manifest.json
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

# esp_app_desc_t 位于镜像 0x20 处，version 在结构体偏移 0x10，project_name 在 0x30。
APP_DESC_OFFSET = 0x20
APP_DESC_MAGIC = 0xABCD5432
VERSION_OFFSET = APP_DESC_OFFSET + 0x10
PROJECT_OFFSET = APP_DESC_OFFSET + 0x30
FIELD_SIZE = 32
NAME_CHARACTERS = set("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")


def read_field(image: bytes, offset: int) -> str:
    raw = image[offset : offset + FIELD_SIZE]
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


def valid_image_name(name: str) -> bool:
    return (
        bool(name)
        and name.endswith(".bin")
        and not name.startswith(".")
        and ".." not in name
        and all(character in NAME_CHARACTERS for character in name)
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="从构建产物生成 OTA manifest.json")
    parser.add_argument("image", type=Path, help="构建产物，例如 build/DevKitC-Portable.bin")
    parser.add_argument("--name", help="版本化镜像文件名，默认 <project>-<version>.bin")
    parser.add_argument("--board", default="portable",
                        help="设备型号，须与 board_config.h 的 BoardInfo::ID 一致，默认 portable")
    parser.add_argument("--project", default="DevKitC-Portable", help="工程名，默认 DevKitC-Portable")
    parser.add_argument("--max-size", type=int, default=0x800000, help="镜像大小上限，默认 8 MiB")
    parser.add_argument("--output", type=Path, help="写入文件；省略时打印到标准输出")
    args = parser.parse_args()

    if not args.image.is_file():
        print(f"image not found: {args.image}", file=sys.stderr)
        return 1
    image = args.image.read_bytes()
    if len(image) < APP_DESC_OFFSET + 256:
        print("image is too small to be an ESP app image", file=sys.stderr)
        return 1
    (magic,) = struct.unpack_from("<I", image, APP_DESC_OFFSET)
    if magic != APP_DESC_MAGIC:
        print("esp_app_desc magic not found; pass build/DevKitC-Portable.bin", file=sys.stderr)
        return 1
    version = read_field(image, VERSION_OFFSET)
    project = read_field(image, PROJECT_OFFSET)
    if not version:
        print("image header has no version; check PROJECT_VER", file=sys.stderr)
        return 1
    if project != args.project:
        print(f"project name is {project}, expected {args.project}", file=sys.stderr)
        return 1
    if len(image) > args.max_size:
        print(f"image size {len(image)} exceeds the limit {args.max_size}", file=sys.stderr)
        return 1

    name = args.name or f"{project}-{version}.bin"
    if not valid_image_name(name):
        print(
            "image name must use letters, digits, dot, underscore or dash and end with .bin",
            file=sys.stderr,
        )
        return 1

    manifest = {
        "board": args.board,
        "project": project,
        "version": version,
        "image": name,
        "size": len(image),
        "sha256": hashlib.sha256(image).hexdigest(),
    }
    text = json.dumps(manifest, indent=2, ensure_ascii=False) + "\n"
    if args.output:
        args.output.write_text(text, encoding="utf-8")
        print(f"wrote {args.output} (version {version}, {len(image)} bytes)")
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
