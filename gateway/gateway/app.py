"""Application factory and resource lifecycle."""

import logging
from contextlib import asynccontextmanager

import httpx
from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse

from .config import validate
from .errors import GatewayError, failure_details, public_error
from .pipeline import Pipeline
from .runtime import Runtime
from .transports import http, ws

logger = logging.getLogger("uvicorn.error")


def create_app(config: dict) -> FastAPI:
    settings = validate(config)
    runtime = Runtime(settings.server)
    transports = settings.transports

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        async with httpx.AsyncClient(follow_redirects=False, trust_env=False) as client:
            app.state.pipelines = {transport: Pipeline(stages, settings.assistant, client)
                                   for transport, stages in settings.pipelines.items()}
            yield

    app = FastAPI(lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
    app.state.runtime, app.state.settings = runtime, settings

    @app.exception_handler(GatewayError)
    async def known_error(_request: Request, exc: GatewayError):
        if exc.status >= 500:
            logger.warning("Voice request failed: %s", failure_details(exc, settings.secrets))
        return JSONResponse({"detail": str(exc)}, status_code=exc.status)

    @app.exception_handler(Exception)
    async def unexpected_error(_request: Request, exc: Exception):
        error = public_error(exc)
        logger.warning("Voice request failed: %s", failure_details(exc, settings.secrets))
        return JSONResponse({"detail": str(error)}, status_code=error.status)

    @app.get("/health")
    async def health():
        if transports == ("http",):
            return {"status": "ready"}
        if transports == ("ws",):
            return {"status": "ready", "transport": "websocket", "protocol": 1}
        return {"status": "ready", "transports": ["http", "websocket"], "protocol": 1}

    if "http" in transports:
        http.register(app, runtime, settings)
    if "ws" in transports:
        ws.register(app, runtime, settings)
    return app
