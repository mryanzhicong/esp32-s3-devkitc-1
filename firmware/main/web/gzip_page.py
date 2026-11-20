"""Compress the embedded management page for the firmware HTTP server.

The gzip stream must not contain a timestamp or the source file name so that
repeated builds produce identical bytes. CMake runs this at configure time and
main/CMakeLists.txt embeds web/index.html.gz with EMBED_FILES.
"""
import gzip
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: gzip_page.py <source.html> <output.html.gz>", file=sys.stderr)
        return 2
    source = Path(sys.argv[1])
    destination = Path(sys.argv[2])
    data = source.read_bytes()
    with destination.open("wb") as output:
        with gzip.GzipFile(
            fileobj=output,
            mode="wb",
            compresslevel=9,
            mtime=0,
            filename="",
        ) as stream:
            stream.write(data)
    print(f"{source.name}: {len(data)} -> {destination.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
