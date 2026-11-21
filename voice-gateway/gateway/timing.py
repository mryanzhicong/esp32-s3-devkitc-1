"""Content-free latency measurements for a single admitted turn."""

import asyncio
import logging
from contextlib import contextmanager
from contextvars import ContextVar
from time import monotonic

from .errors import public_error

logger = logging.getLogger("uvicorn.error")
MARKS = (
    "stt_ready", "record_end", "stt_done", "llm_first", "text_first", "tts_ready",
    "tts_first_audio", "device_first_audio", "llm_done", "tts_done", "audio_end", "end",
)


class Timeline:
    def __init__(self, transport: str, routes: dict[str, str], *, voice: bool = False,
                 protocol: int = 1, trigger: str | None = None):
        self.transport, self.routes, self.voice = transport, routes, voice
        self.protocol, self.trigger = protocol, trigger
        self.started = monotonic()
        self.points: dict[str, int] = {}
        self.status = "ok"

    def mark(self, name: str):
        if name not in self.points:
            self.points[name] = round((monotonic() - self.started) * 1000)

    def summary(self, status: str) -> str:
        first = self.points.get("device_first_audio")
        input_end = self.points.get("record_end") if self.transport == "ws" and self.voice else 0
        wait = first - input_end if first is not None and input_end is not None else "-"
        routes = " ".join(f"{name}={self.routes[name]}" for name in ("stt", "llm", "tts"))
        points = " ".join(f"{name}={self.points.get(name, '-')}" for name in MARKS)
        return (f"transport={self.transport} protocol={self.protocol} "
                f"trigger={self.trigger or '-'} status={status} {routes} "
                f"{points} first_audio_after_input={wait}")


current: ContextVar[Timeline | None] = ContextVar("voice_timeline", default=None)


def mark(name: str):
    if (timeline := current.get()) is not None:
        timeline.mark(name)


@contextmanager
def turn(timeline: Timeline):
    token = current.set(timeline)
    try:
        yield timeline
    except asyncio.CancelledError:
        if timeline.status == "ok":
            timeline.status = "cancelled"
        raise
    except Exception as exc:
        if timeline.status == "ok":
            timeline.status = public_error(exc).code
        raise
    finally:
        current.reset(token)
        timeline.mark("end")
        logger.info("Voice turn timing: %s", timeline.summary(timeline.status))
