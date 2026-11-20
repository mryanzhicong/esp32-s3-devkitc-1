"""Build the portable TFT font partition image and optionally write it to a board."""

import argparse
import csv
import hashlib
import os
from pathlib import Path
import subprocess
import sys


FONT_DIR = Path(__file__).resolve().parent
PROJECT = FONT_DIR.parent
FONT_SHA256 = "6ed1553edccddc48eb27ff25d134a4a715cf54211238d4840b3038576cba1944"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=PROJECT / "build" / "tft-font.bin")
    parser.add_argument("--port", help="Write the image using esptool after flashing the app and partition table")
    args = parser.parse_args()

    with (PROJECT / "partitions.csv").open(encoding="utf-8", newline="") as rows:
        partitions = csv.reader(row for row in rows if not row.lstrip().startswith("#"))
        entry = next((row for row in partitions if row and row[0].strip() == "font"), None)
    if not entry:
        parser.error("partitions.csv does not contain a font partition")
    address, capacity = (int(value.strip(), 0) for value in entry[3:5])

    font = (FONT_DIR / "HarmonyOS_Sans_SC_Medium.ttf").read_bytes()
    if hashlib.sha256(font).hexdigest() != FONT_SHA256:
        parser.error("the TTF does not match the original HarmonyOS Sans SC Medium font")
    license_text = (FONT_DIR / "HarmonyOS_Sans_LICENSE.txt").read_bytes()
    if len(font) + len(license_text) > capacity:
        parser.error("the TTF and license exceed the font partition size")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(font + license_text)
    print(f"{args.output} ({len(font) + len(license_text)} bytes at {address:#x})", flush=True)
    if args.port:
        idf = os.environ.get("IDF_PATH")
        if not idf:
            parser.error("--port requires an active ESP-IDF environment")
        parttool = Path(idf) / "components" / "partition_table" / "parttool.py"
        actual = subprocess.check_output(
            [sys.executable, str(parttool), "--quiet", "--port", args.port,
             "get_partition_info", "--partition-name", "font", "--info", "offset", "size"],
            text=True,
        ).split()
        expected = [f"{address:#x}", f"{capacity:#x}"]
        if actual != expected:
            parser.error("the device has a different partition table; run idf.py flash first")
        subprocess.run(
            [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", args.port,
             "write-flash", hex(address), str(args.output)],
            check=True,
        )


if __name__ == "__main__":
    main()
