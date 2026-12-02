"""HTTP composition root. Voice sessions and device protocols are independent."""
from __future__ import annotations
import asyncio
import hmac
import logging
from fastapi import FastAPI, WebSocket, WebSocketDisconnect, Header, HTTPException
from fastapi.responses import FileResponse, JSONResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field
from . import asr, llm, tools, tts
from .config import settings
from .session import (ClientSession, clients, http_session, http_lock, history,
                      run_turn, send_json, send_status, send_error,
                      _json, _cancel_active, _start_task, _process_audio)
from .protocol import serve_pcm
from .xiaozhi import serve_xiaozhi, opus_available
log = logging.getLogger("pal.server")
app = FastAPI(title="OpenPal", version="0.3.0")


def require_token(authorization: str | None) -> None:
    if settings.device_token and not hmac.compare_digest(
        authorization or "", "Bearer " + settings.device_token
    ):
        raise HTTPException(status_code=401, detail="invalid device token")


async def authorize_device(ws: WebSocket) -> bool:
    # Browsers supply the token as a WebSocket subprotocol (never in a URL).
    token = ws.headers.get("authorization")
    protocols = ws.scope.get("subprotocols", [])
    if not token and len(protocols) == 2 and protocols[0] == "openpal":
        token = "Bearer " + protocols[1]
    try:
        require_token(token)
    except HTTPException:
        await ws.close(code=1008, reason="invalid device token")
        return False
    await ws.accept(subprotocol="openpal" if "openpal" in protocols else None)
    return True

# ---------------------------------------------------------------------------
# HTTP routes
# ---------------------------------------------------------------------------

@app.get("/api/status")
async def api_status() -> JSONResponse:
    asr_ready, asr_detail = asr.capability()
    tts_ready, tts_detail = tts.capability()
    return JSONResponse({
        "name": settings.persona_name,
        "protocol": 2,
        "xiaozhi": {"enabled": settings.enable_xiaozhi, "opus_ready": opus_available()},
        "features": {"personality": settings.enable_personality, "tools": settings.enable_tools},
        "auth_required": bool(settings.device_token),
        "llm_ready": settings.llm_ready,
        "llm_model": settings.llm_model if settings.llm_ready else "toy-brain (demo)",
        "asr_provider": settings.asr_provider,
        "asr_ready": asr_ready,
        "asr_detail": asr_detail,
        "tts_provider": settings.tts_provider,
        "tts_ready": tts_ready,
        "tts_detail": tts_detail,
        "emotion": http_session.persona.device_payload(),
        "clients": len(clients),
        "history_len": len(history),
    })


@app.get("/api/history")
async def api_history(authorization: str | None = Header(default=None)) -> JSONResponse:
    require_token(authorization)
    if not settings.expose_history:
        return JSONResponse(
            {"error": "history API is disabled; set PAL_EXPOSE_HISTORY=true to enable it"},
            status_code=403,
        )
    return JSONResponse({"items": list(history)})


class TextIn(BaseModel):
    text: str = Field(min_length=1, max_length=4000)


@app.post("/api/text")
async def api_text(body: TextIn, authorization: str | None = Header(default=None)) -> JSONResponse:
    require_token(authorization)
    # Keep the shared HTTP demo coherent and avoid overlapping mutations.
    async with http_lock:
        result = await run_turn(http_session, body.text, synthesize_audio=False)
    return JSONResponse({"ok": True, "reply": result.get("text", ""), **result})


@app.get("/")
async def index() -> FileResponse:
    if not settings.enable_dashboard:
        raise HTTPException(status_code=404)
    return FileResponse(settings.static_dir / "index.html")


@app.websocket("/ws")
async def ws_endpoint(ws: WebSocket) -> None:
    if await authorize_device(ws):
        await serve_pcm(ws)


@app.websocket("/xiaozhi/v1/")
async def xiaozhi_endpoint(ws: WebSocket) -> None:
    if not settings.enable_xiaozhi:
        await ws.close(code=1008, reason="XiaoZhi adapter disabled")
        return
    if await authorize_device(ws):
        await serve_xiaozhi(ws)


if settings.enable_dashboard and settings.static_dir.exists():
    app.mount("/static", StaticFiles(directory=settings.static_dir), name="static")


def main() -> None:
    import uvicorn

    log.info("OpenPal server starting on http://%s:%d", settings.host, settings.port)
    log.info(
        "LLM: %s | ASR: %s | TTS: %s",
        "ready" if settings.llm_ready else "toy-brain demo",
        settings.asr_provider,
        settings.tts_provider,
    )
    uvicorn.run(app, host=settings.host, port=settings.port, log_level="info")


if __name__ == "__main__":
    main()
