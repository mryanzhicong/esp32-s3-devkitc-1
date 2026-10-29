"""Application factory and resource lifecycle."""

import logging
from contextlib import asynccontextmanager

import httpx
from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse

from .config import validate
from .errors import GatewayError, failure_details, public_error
from .runtime import Runtime

logger = logging.getLogger("uvicorn.error")


def create_app(settings: dict) -> FastAPI:
    config = validate(settings)
    runtime = Runtime(config)
    mode = config["server"]["mode"]

    @asynccontextmanager
    async def lifespan(app):
        if mode == "http":
            from .providers.http import HttpProviders

            async with httpx.AsyncClient(follow_redirects=False, trust_env=False) as client:
                app.state.providers = HttpProviders(config, client)
                yield
        else:
            yield

    app = FastAPI(lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
    app.state.runtime = runtime

    @app.exception_handler(GatewayError)
    async def known_error(_request: Request, exc: GatewayError):
        if exc.status >= 500:
            logger.warning("Voice request failed: %s", failure_details(exc, config))
        return JSONResponse({"detail": str(exc)}, status_code=exc.status)

    @app.exception_handler(Exception)
    async def unexpected_error(_request: Request, exc: Exception):
        error = public_error(exc)
        logger.warning("Voice request failed: %s", failure_details(exc, config))
        return JSONResponse({"detail": str(error)}, status_code=error.status)

    @app.get("/health")
    async def health():
        if mode == "ws":
            return {"status": "ready", "transport": "websocket", "protocol": 1}
        return {"status": "ready"}

    if mode == "http":
        from .http import register
    else:
        from .streaming import register
    register(app, runtime)
    return app
