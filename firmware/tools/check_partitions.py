#!/usr/bin/env python3
"""校验便携版分区表。

检查项：
- 偏移和大小可解析，且按偏移升序排列、互不重叠；
- 分区表末尾不超过 Flash 容量；
- nvs 保持在 0x9000（迁移时不丢设置和 Wi-Fi 凭据）；
- 存在 otadata、ota_0、ota_1，两个应用分区大小相同且不小于旧应用分区；
- 存在 font、model、storage 数据分区。

用法：python tools/check_partitions.py [firmware/partitions.csv] [--flash-size 0x2000000]
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

NVS_OFFSET = 0x9000
REQUIRED = ("nvs", "otadata", "ota_0", "ota_1", "font", "model", "storage")


class Partition:
    def __init__(self, name: str, type_: str, subtype: str, offset: int, size: int) -> None:
        self.name = name
        self.type = type_
        self.subtype = subtype
        self.offset = offset
        self.size = size

    @property
    def end(self) -> int:
        return self.offset + self.size


def load(path: Path) -> list[Partition]:
    partitions: list[Partition] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 5:
            raise ValueError(f"无法解析：{line}")
        name, type_, subtype, offset, size = fields[:5]
        partitions.append(Partition(name, type_, subtype, int(offset, 0), int(size, 0)))
    return partitions


def validate(partitions: list[Partition], flash_size: int) -> list[str]:
    problems: list[str] = []
    if not partitions:
        return ["partition table is empty"]
    for previous, current in zip(partitions, partitions[1:]):
        if current.offset < previous.offset:
            problems.append(f"{current.name} offset is before {previous.name}")
        elif current.offset < previous.end:
            problems.append(
                f"{previous.name} overlaps {current.name} ({previous.end:#x} > {current.offset:#x})"
            )
    last = partitions[-1]
    if last.end > flash_size:
        problems.append(f"table ends at {last.end:#x}, beyond flash size {flash_size:#x}")
    names = {partition.name for partition in partitions}
    for required in REQUIRED:
        if required not in names:
            problems.append(f"missing {required} partition")
    nvs = next((partition for partition in partitions if partition.name == "nvs"), None)
    if nvs and nvs.offset != NVS_OFFSET:
        problems.append(f"nvs offset is {nvs.offset:#x}; migration would lose settings and Wi-Fi credentials (expected {NVS_OFFSET:#x})")
    apps = [partition for partition in partitions if partition.name in ("ota_0", "ota_1")]
    if len(apps) == 2 and apps[0].size != apps[1].size:
        problems.append("ota_0 and ota_1 differ in size")
    if len(apps) == 2 and apps[0].size < 0x800000:
        problems.append(f"app partitions are {apps[0].size:#x}, smaller than 8 MiB")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description="校验 partitions.csv")
    parser.add_argument(
        "partition_table",
        nargs="?",
        default=str(Path(__file__).resolve().parent.parent / "partitions.csv"),
        help="分区表路径，默认 firmware/partitions.csv",
    )
    parser.add_argument("--flash-size", default="0x2000000", help="Flash 容量，默认 0x2000000（32 MiB）")
    args = parser.parse_args()

    path = Path(args.partition_table)
    if not path.is_file():
        print(f"partition table not found: {path}", file=sys.stderr)
        return 1
    try:
        partitions = load(path)
        flash_size = int(args.flash_size, 0)
    except ValueError as error:
        print(error, file=sys.stderr)
        return 1

    problems = validate(partitions, flash_size)
    for partition in partitions:
        print(
            f"{partition.name:<8} {partition.type + '/' + partition.subtype:<12} "
            f"{partition.offset:#010x} {partition.size:#010x} end {partition.end:#010x}"
        )
    if problems:
        for problem in problems:
            print(f"error: {problem}", file=sys.stderr)
        return 1
    print(f"partition table OK: ends at {partitions[-1].end:#x}, flash {flash_size:#x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
