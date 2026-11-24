"""Build the engineering-config variants in a checkout without private config."""
import json
import os
from pathlib import Path
import subprocess
import sys

PROJECT = Path(__file__).resolve().parents[1]
CONFIG = PROJECT / "config.h"
NTP_PLACEHOLDER = "ntp.config-check.invalid"


def build(idf: Path) -> bytes:
    subprocess.run([sys.executable, str(idf), "build"], cwd=PROJECT, check=True)
    description = json.loads((PROJECT / "build" / "project_description.json").read_text(encoding="utf-8"))
    binary = PROJECT / "build" / description["app_bin"]
    return binary.read_bytes()


def check_common_artifact(binary: bytes, case: str) -> str:
    """Check boot diagnostics and heap-tracking safety for every image."""
    if b"Reset reason: %s (%d); raw_cpu0=0x%x raw_cpu1=0x%x" not in binary:
        raise RuntimeError(f"{case}: early reset record missing from image")
    description = json.loads((PROJECT / "build" / "project_description.json").read_text(encoding="utf-8"))
    symbols = subprocess.run(
        ["xtensa-esp32s3-elf-nm", "-C", str(PROJECT / "build" / description["app_elf"])],
        check=True, capture_output=True, text=True,
    ).stdout
    if "heap_caps_update_per_task_info_free" in symbols:
        raise RuntimeError(f"{case}: unsafe heap task tracking path is enabled")
    return symbols


def main() -> None:
    if CONFIG.exists():
        raise SystemExit("Private configuration exists; use a checkout without it. No files changed.")
    idf = Path(os.environ.get("IDF_PATH", "")) / "tools" / "idf.py"
    if not idf.is_file():
        raise SystemExit("Activate the ESP-IDF environment first. No files changed.")
    owned_content = None
    template = (PROJECT / "config.h.example").read_text(encoding="utf-8")
    sizes = {}
    try:
        for diagnostics in (1, 0):
            case = f"diagnostics_{diagnostics}"
            if owned_content is not None:
                if CONFIG.read_text(encoding="utf-8") != owned_content:
                    raise RuntimeError("Configuration changed externally; leaving it untouched.")
                CONFIG.unlink()
            owned_content = template.replace('"ntp.aliyun.com"', f'"{NTP_PLACEHOLDER}"')
            owned_content = owned_content.replace(
                "#define APP_DIAGNOSTICS_ENABLED 1", f"#define APP_DIAGNOSTICS_ENABLED {diagnostics}"
            )
            if diagnostics == 0:
                owned_content = owned_content.replace("#define APP_LOG_LEVEL 3", "#define APP_LOG_LEVEL 0")
            with CONFIG.open("x", encoding="utf-8", newline="\n") as target:
                target.write(owned_content)
            binary = build(idf)
            symbols = check_common_artifact(binary, case)
            if NTP_PLACEHOLDER.encode() not in binary:
                raise RuntimeError(f"{case}: compile-time setting was not applied")
            if diagnostics == 0 and "reportDiagnostics()" in symbols:
                raise RuntimeError(f"{case}: WS diagnostic reporter was not removed")
            if b'{"type":"ack","bytes":%lu}' not in binary:
                raise RuntimeError(f"{case}: WS ACK protocol missing from image")
            sizes[case] = len(binary)
    finally:
        if owned_content is not None and CONFIG.exists():
            if CONFIG.read_text(encoding="utf-8") == owned_content:
                CONFIG.unlink()
    binary = build(idf)
    check_common_artifact(binary, "unconfigured")
    if NTP_PLACEHOLDER.encode() in binary:
        raise RuntimeError("Unconfigured build still contains temporary settings")
    sizes["unconfigured"] = len(binary)
    print("Configuration builds passed:", sizes)


if __name__ == "__main__":
    main()
