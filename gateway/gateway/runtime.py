"""Admission, sessions and history, owned by the application's event loop."""

import asyncio
import time
from collections import deque
from dataclasses import dataclass, field

from .errors import GatewayError


@dataclass
class Session:
    history: list = field(default_factory=list)
    touched: float = field(default_factory=time.monotonic)
    users: int = 0
    lock: asyncio.Lock = field(default_factory=asyncio.Lock)

    def commit(self, text: str, reply: str, turns: int):
        history = self.history + [{"role": "user", "content": text},
                                  {"role": "assistant", "content": reply}]
        self.history = history[-2 * turns:] if turns else []
        self.touched = time.monotonic()


class Turn:
    """One admitted turn. Releasing it frees the concurrency slot exactly once."""

    def __init__(self, runtime, session):
        self.runtime, self.session = runtime, session
        self.released = self.locked = False

    async def __aenter__(self):
        try:
            await self.session.lock.acquire()
            self.locked = True
            return self.session
        except BaseException:
            self.release()
            raise

    async def __aexit__(self, *_):
        self.release()

    def release(self):
        if self.released:
            return
        self.released = True
        if self.locked:
            self.session.lock.release()
        self.session.users -= 1
        self.session.touched = time.monotonic()
        self.runtime.active -= 1


class Runtime:
    def __init__(self, server: dict):
        self.server = server
        self.sessions: dict[str, Session] = {}
        self.recent = deque()
        self.active = self.connections = 0

    def reserve(self, identifier: str, *, wait_for_session: bool = False) -> Turn:
        now = time.monotonic()
        limits = self.server
        while self.recent and now - self.recent[0] >= 60:
            self.recent.popleft()
        if len(self.recent) >= limits["max_turns_per_minute"]:
            raise GatewayError("RATE_LIMIT", "Gateway rate limit reached", 429)
        if self.active >= limits["max_concurrent_turns"]:
            raise GatewayError("BUSY", "Gateway is busy", 503)
        for key, session in list(self.sessions.items()):
            if not session.users and now - session.touched >= limits["session_idle_seconds"]:
                del self.sessions[key]
        session = self.sessions.get(identifier)
        if session is None:
            if len(self.sessions) >= limits["max_sessions"]:
                raise GatewayError("SESSION_LIMIT", "Too many active sessions", 429)
            session = self.sessions[identifier] = Session()
        if session.users and not wait_for_session:
            raise GatewayError("BUSY", "This session is already active", 503)
        self.recent.append(now)
        self.active += 1
        session.users += 1
        session.touched = now
        return Turn(self, session)
