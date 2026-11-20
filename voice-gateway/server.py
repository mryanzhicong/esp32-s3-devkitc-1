"""One voice gateway process, running either HTTP or WebSocket mode."""

from __future__ import annotations

import argparse
import json
from pathlib import Path

import uvicorn
from gateway.app import create_app

CONFIG_PATH = Path(__file__).with_name("config.json")


def main() -> None:
    parser = argparse.ArgumentParser(description="ESP32-S3 voice gateway")
    parser.add_argument("--config", type=Path, default=CONFIG_PATH)
    args = parser.parse_args()
    config = json.loads(args.config.read_text(encoding="utf-8"))
    app = create_app(config)
    server = config["server"]
    uvicorn.run(
        app,
        host=server.get("host", "127.0.0.1"),
        port=int(server.get("port", 8766)),
        ws="websockets",
        ws_max_size=65536,
        ws_max_queue=8,
        ws_ping_interval=20,
        ws_ping_timeout=20,
        ws_per_message_deflate=False,
    )


if __name__ == "__main__":
    main()
