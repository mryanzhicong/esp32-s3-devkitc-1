"""Per-recording endpoint detector driven by streaming STT events."""
import asyncio


class EndOfTurn:
    def __init__(self, config, max_seconds, send):
        self.grace = config["grace_ms"] / 1000
        self.no_speech = config["no_speech_ms"] / 1000
        self.silence_ms = config["silence_ms"]
        self.max_seconds = max_seconds
        self.send = send
        self.changed = asyncio.Event()
        self.heard_speech = False
        self.sentence_deadline = None
        self.reason = None
        self.task = None

    def start(self):
        self.task = asyncio.create_task(self.watch(asyncio.get_running_loop().time()))

    async def stop(self):
        if self.task:
            self.task.cancel()
            await asyncio.gather(self.task, return_exceptions=True)
            self.task = None

    async def __call__(self, event="vad"):
        self.heard_speech = True
        self.sentence_deadline = (
            asyncio.get_running_loop().time() + self.grace if event == "vad" else None
        )
        self.changed.set()

    async def watch(self, started):
        loop = asyncio.get_running_loop()
        while True:
            candidates = [(started + self.max_seconds, "max_duration")]
            if not self.heard_speech:
                candidates.append((started + self.no_speech, "no_speech"))
            if self.sentence_deadline is not None:
                candidates.append((self.sentence_deadline, "vad"))
            deadline, reason = min(candidates)
            if deadline <= loop.time():
                self.reason = reason
                await self.send(reason)
                return
            self.changed.clear()
            try:
                async with asyncio.timeout_at(deadline):
                    await self.changed.wait()
            except TimeoutError:
                pass
