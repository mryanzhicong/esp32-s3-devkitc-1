"""Public errors, authentication and private diagnostic redaction."""

import json
import os
import re
import secrets

SESSION_ID = re.compile(r"^[A-Za-z0-9_-]{1,64}$")


class GatewayError(Exception):
    def __init__(self, code: str, message: str, status: int = 502, *, diagnostics: dict | None = None):
        super().__init__(message)
        self.code, self.status = code, status
        # Private metadata is rendered only in the server's redacted log.
        self.diagnostics = dict(diagnostics or {})


def api_key(config: dict) -> str:
    return os.getenv(config.get("api_key_env", ""), "") or config.get("api_key", "")


def identity(headers, token: str) -> str:
    if not secrets.compare_digest(headers.get("x-device-token", "").encode(), token.encode()):
        raise GatewayError("UNAUTHORIZED", "Invalid device token", 401)
    identifier = headers.get("x-session-id", "default")
    if not SESSION_ID.fullmatch(identifier):
        raise GatewayError("SESSION_ID", "Invalid session ID", 400)
    return identifier


def public_error(exc: BaseException) -> GatewayError:
    if isinstance(exc, GatewayError):
        return exc
    if isinstance(exc, BaseExceptionGroup):
        for child in exc.exceptions:
            result = public_error(child)
            if result.code != "UPSTREAM_FAILED":
                return result
    if isinstance(exc, TimeoutError):
        return GatewayError("TIMEOUT", "Voice turn timed out", 504)
    return GatewayError("UPSTREAM_FAILED", "Voice service unavailable")


def failure_details(exc: BaseException, config: dict) -> str:
    parts, seen = [], set()

    def visit(error):
        if id(error) in seen or len(parts) >= 8:
            return
        seen.add(id(error))
        if isinstance(error, BaseExceptionGroup):
            for child in error.exceptions:
                visit(child)
        else:
            detail = f"{type(error).__name__}: {error}"
            if isinstance(error, GatewayError) and error.diagnostics:
                detail += " diagnostics=" + json.dumps(error.diagnostics, ensure_ascii=True, sort_keys=True)
            parts.append(detail)
            if error.__cause__ is not None:
                visit(error.__cause__)

    visit(exc)
    result = " | ".join(parts)
    credentials = [config["server"].get("device_token", "")]
    for name in ("stt", "llm", "tts"):
        credentials.extend((api_key(config[name]), config[name].get("api_key", "")))
    for value in sorted(set(credentials), key=len, reverse=True):
        if value:
            result = result.replace(value, "[REDACTED]")
    return re.sub(r"(?i)Bearer\s+\S+", "Bearer [REDACTED]", result)[:1500]
