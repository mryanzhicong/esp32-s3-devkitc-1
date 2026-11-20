"""Public errors, device authentication and redacted diagnostics."""

import json
import re
import secrets
from collections.abc import Iterable
from contextlib import contextmanager

SESSION_ID = re.compile(r"^[A-Za-z0-9_-]{1,64}$")


class GatewayError(Exception):
    def __init__(self, code: str, message: str, status: int = 502, *, diagnostics: dict | None = None):
        super().__init__(message)
        self.code, self.status = code, status
        # Private metadata is rendered only in the server's redacted log.
        self.diagnostics = dict(diagnostics or {})


def identity(headers, token: str) -> str:
    if not secrets.compare_digest(headers.get("x-device-token", "").encode(), token.encode()):
        raise GatewayError("UNAUTHORIZED", "Invalid device token", 401)
    identifier = headers.get("x-session-id", "default")
    if not SESSION_ID.fullmatch(identifier):
        raise GatewayError("SESSION_ID", "Invalid session ID", 400)
    return identifier


GENERIC_FAILURE = "Voice service unavailable"


def public_error(exc: BaseException) -> GatewayError:
    """The one error a device sees: the most specific one inside exc."""
    if isinstance(exc, GatewayError):
        return exc
    if isinstance(exc, BaseExceptionGroup):
        found = [public_error(child) for child in exc.exceptions]
        for result in found:
            if result.code != "UPSTREAM_FAILED":
                return result
        for result in found:
            if str(result) != GENERIC_FAILURE:  # e.g. "TTS is unavailable"
                return result
    if isinstance(exc, TimeoutError):
        return GatewayError("TIMEOUT", "Voice turn timed out", 504)
    return GatewayError("UPSTREAM_FAILED", GENERIC_FAILURE)


def leaves(exc: BaseException):
    if isinstance(exc, BaseExceptionGroup):
        for child in exc.exceptions:
            yield from leaves(child)
    else:
        yield exc


@contextmanager
def single_error():
    """Turn a TaskGroup failure into the one public error it represents, so
    transports never see exception groups. The group stays the log cause."""
    try:
        yield
    except BaseExceptionGroup as group:
        error = public_error(group)
        if any(error is leaf for leaf in leaves(group)):
            raise error from error.__cause__
        raise error from group


def annotate(exc: BaseException, details: dict):
    """Attach private diagnostics to every gateway error inside exc."""
    if isinstance(exc, BaseExceptionGroup):
        for child in exc.exceptions:
            annotate(child, details)
    elif isinstance(exc, GatewayError):
        exc.diagnostics.update(details)


def failure_details(exc: BaseException, credentials: Iterable[str]) -> str:
    parts, seen = [], set()

    def visit(error):
        if id(error) in seen or len(parts) >= 8:
            return
        seen.add(id(error))
        if isinstance(error, BaseExceptionGroup):
            for child in error.exceptions:
                visit(child)
            return
        detail = f"{type(error).__name__}: {error}"
        if isinstance(error, GatewayError) and error.diagnostics:
            detail += " diagnostics=" + json.dumps(error.diagnostics, ensure_ascii=True, sort_keys=True)
        parts.append(detail)
        if error.__cause__ is not None:
            visit(error.__cause__)

    visit(exc)
    result = " | ".join(parts)
    for value in sorted({value for value in credentials if value}, key=len, reverse=True):
        result = result.replace(value, "[REDACTED]")
    return re.sub(r"(?i)Bearer\s+\S+", "Bearer [REDACTED]", result)[:1500]
