"""Transport-independent per-device voice sessions.

The WebSocket deliberately separates small JSON control messages from raw
PCM16 binary frames. Each connection owns its conversation, mood, recording
buffer, and active turn so one device cannot hear or interrupt another.
"""

from __future__ import annotations

import asyncio
import contextlib
import json
import logging
import time
import uuid
from collections import deque
from dataclasses import dataclass, field
from typing import Any, Coroutine

from .ports import VoiceSocket

from . import asr, llm, tools, tts
from .config import settings
from .personality import PersonalityEngine
from .pipeline import VoicePipeline

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(name)s %(levelname)s %(message)s")
log = logging.getLogger("pal.server")


# Aggregate history is optional audit data. It is never fed to another
# client's LLM context, and its API is disabled by default.
history: deque[dict[str, Any]] = deque(maxlen=200)


@dataclass(eq=False)
class ClientSession:
    websocket: VoiceSocket | None = None
    session_id: str = field(default_factory=lambda: uuid.uuid4().hex[:12])
    persona: PersonalityEngine = field(
        default_factory=lambda: PersonalityEngine(settings.persona_name, settings.persona_style)
    )
    conversation: deque[dict[str, str]] = field(
        default_factory=lambda: deque(maxlen=settings.history_turns * 2)
    )
    pipeline: VoicePipeline = field(default_factory=lambda: VoicePipeline(asr.transcribe, llm.chat, tts.synthesize, tts.output_sample_rate))
    pcm: bytearray = field(default_factory=bytearray)
    sample_rate: int = settings.sample_rate_in
    utterance_open: bool = False
    discarding_audio: bool = False
    active_task: asyncio.Task[Any] | None = None
    send_lock: asyncio.Lock = field(default_factory=asyncio.Lock)


clients: dict[str, ClientSession] = {}
http_session = ClientSession(session_id="http")
http_lock = asyncio.Lock()


def _json(obj: dict[str, Any]) -> str:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":"))


def push_history(session: ClientSession, role: str, text: str) -> None:
    item = {"role": role, "content": text}
    session.conversation.append(item)
    history.append({
        "session_id": session.session_id,
        "role": role,
        "text": text,
        "ts": time.time(),
    })


async def send_json(session: ClientSession, obj: dict[str, Any]) -> bool:
    if session.websocket is None:
        return False
    try:
        async with session.send_lock:
            await session.websocket.send_text(_json(obj))
        return True
    except Exception:
        return False


async def send_status(session: ClientSession, state: str) -> None:
    session.persona.set_state(state)
    await send_json(session, {"type": "status", "state": state, **session.persona.device_payload()})


async def send_error(
    session: ClientSession,
    code: str,
    message: str,
    *,
    recoverable: bool = True,
) -> None:
    await send_json(session, {
        "type": "error",
        "code": code,
        "message": message,
        "recoverable": recoverable,
    })


async def send_to_session(session_id: str, obj: dict[str, Any]) -> bool:
    session = clients.get(session_id)
    return await send_json(session, obj) if session else False


async def _send_reply_audio(
    session: ClientSession,
    reply: str,
    pcm: bytes,
    turn_id: str,
) -> None:
    """Send one uninterrupted reply envelope followed by binary PCM chunks."""
    if session.websocket is None:
        return
    start = {
        "type": "reply_start",
        "turn_id": turn_id,
        "text": reply,
        "audio_format": "pcm_s16le",
        "sample_rate": session.pipeline.output_sample_rate(),
        "audio_bytes": len(pcm),
        "emotion": session.persona.device_payload(),
    }
    try:
        async with session.send_lock:
            await session.websocket.send_text(_json(start))
            # Bound native device buffering to ~40 ms per message. XiaoZhi
            # performs its own Opus frame pacing in its transport adapter.
            rate = session.pipeline.output_sample_rate()
            chunk_size = min(settings.audio_chunk_bytes, max(2, rate * 2 // 25)) & ~1
            for offset in range(0, len(pcm), chunk_size):
                chunk = pcm[offset:offset + chunk_size]
                await session.websocket.send_bytes(chunk)
                await asyncio.sleep(0 if getattr(session.websocket, "paces_audio", False) else len(chunk) / (rate * 2))
            await session.websocket.send_text(_json({
                "type": "reply_end",
                "turn_id": turn_id,
                "audio_bytes": len(pcm),
            }))
    except asyncio.CancelledError:
        raise
    except Exception as exc:
        log.info("reply stream failed for %s: %s", session.session_id, exc)


async def run_turn(
    session: ClientSession,
    user_text: str,
    *,
    synthesize_audio: bool = True,
) -> dict[str, Any]:
    """Run a turn for exactly one client session."""
    user_text = user_text.strip()
    if not user_text:
        return {}

    push_history(session, "user", user_text)
    if settings.enable_personality:
        session.persona.observe_user(user_text)
    await send_json(session, {"type": "transcript", "role": "user", "text": user_text})
    await send_json(session, {"type": "emotion", **session.persona.device_payload()})
    await send_status(session, "thinking")

    with tools.session_scope(session.session_id, lambda obj: send_json(session, obj)):
        reply = await session.pipeline.chat(list(session.conversation), session.persona.system_prompt() if settings.enable_personality else settings.persona_style)
    if not reply:
        reply = "我刚才没组织好语言，可以再说一次吗？"

    reply = reply[:2000]  # Bound device control JSON and synthesized reply size.
    push_history(session, "assistant", reply)
    if settings.enable_personality:
        session.persona.observe_assistant(reply)
    hints = session.persona.tts_hints()
    await send_status(session, "speaking")
    await send_json(session, {"type": "transcript", "role": "assistant", "text": reply})

    pcm = await session.pipeline.synthesize(reply, rate=hints.get("rate")) if synthesize_audio else b""
    turn_id = uuid.uuid4().hex[:12]
    if session.websocket is not None:
        await _send_reply_audio(session, reply, pcm, turn_id)
        # With audio, the client reports playback_done. With no audio there is
        # nothing to wait for, so immediately return to listening.
        if not pcm or getattr(session.websocket, "auto_playback_done", False):
            await send_status(session, "listening")
    else:
        session.persona.set_state("listening")

    return {
        "text": reply,
        "emotion": session.persona.device_payload(),
        "audio_bytes": len(pcm),
        "sample_rate": session.pipeline.output_sample_rate(),
        "turn_id": turn_id,
    }


async def _cancel_active(session: ClientSession) -> None:
    task = session.active_task
    if task is None or task.done() or task is asyncio.current_task():
        return
    task.cancel()
    with contextlib.suppress(asyncio.CancelledError):
        await task
    session.active_task = None


def _start_task(session: ClientSession, coro: Coroutine[Any, Any, Any]) -> None:
    async def bounded():
        return await asyncio.wait_for(coro, timeout=settings.turn_timeout_seconds)
    task = asyncio.create_task(bounded())
    session.active_task = task

    def done(completed: asyncio.Task[Any]) -> None:
        if session.active_task is completed:
            session.active_task = None
        if completed.cancelled():
            return
        exc = completed.exception()
        if exc:
            asyncio.create_task(send_error(session, "turn_timeout" if isinstance(exc, TimeoutError) else "provider_error",
                "Voice turn timed out" if isinstance(exc, TimeoutError) else str(exc)))
            asyncio.create_task(send_status(session, "listening"))
            log.error(
                "session %s task failed",
                session.session_id,
                exc_info=(type(exc), exc, exc.__traceback__),
            )

    task.add_done_callback(done)


async def _process_audio(session: ClientSession, pcm: bytes, sample_rate: int) -> None:
    await send_status(session, "transcribing")
    text = await session.pipeline.transcribe(pcm, sample_rate)
    if not text:
        await send_error(session, "asr_empty", "没有识别到有效语音，请靠近麦克风再试一次。")
        await send_status(session, "listening")
        return
    await run_turn(session, text)


