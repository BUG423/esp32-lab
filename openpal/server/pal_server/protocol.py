"""Bounded PCM protocol v2 transport; no HTTP application dependency."""
import json
import time
import logging
from fastapi import WebSocket, WebSocketDisconnect
from . import asr, tts, tools
from .config import settings
from .session import (ClientSession, clients, run_turn, send_json, send_status,
    send_error, _json, _cancel_active, _start_task, _process_audio)
log = logging.getLogger("pal.pcm")

async def serve_pcm(ws: WebSocket) -> None:
    if len(clients) >= settings.max_clients:
        await ws.send_text(_json({"type": "error", "code": "server_busy", "recoverable": True}))
        await ws.close(code=1013, reason="server busy")
        return

    session = ClientSession(websocket=ws)
    clients[session.session_id] = session
    asr_ready, asr_detail = asr.capability()
    tts_ready, tts_detail = tts.capability()
    log.info("client %s connected (%d)", session.session_id, len(clients))
    await send_json(session, {
        "type": "hello",
        "protocol": 2,
        "session_id": session.session_id,
        "name": settings.persona_name,
        "audio_up": {"format": "pcm_s16le", "sample_rate": settings.sample_rate_in},
        "audio_down": {"format": "pcm_s16le", "sample_rate": tts.output_sample_rate()},
        "max_utterance_ms": settings.max_utterance_ms,
        "emotion": session.persona.device_payload(),
        "asr_ready": asr_ready,
        "asr_detail": asr_detail,
        "llm_ready": settings.llm_ready,
        "tts_ready": tts_ready,
        "tts_detail": tts_detail,
    })
    await send_status(session, "listening")

    try:
        while True:
            msg = await ws.receive()
            if msg.get("type") == "websocket.disconnect":
                break

            chunk = msg.get("bytes")
            if chunk is not None:
                if not session.utterance_open:
                    if session.discarding_audio:
                        continue
                    await send_error(session, "audio_not_started", "请先发送 audio_start。")
                    continue
                limit = session.sample_rate * 2 * settings.max_utterance_ms // 1000
                if len(session.pcm) + len(chunk) > limit:
                    session.pcm.clear()
                    session.utterance_open = False
                    session.discarding_audio = True
                    await send_error(session, "audio_too_long", "录音超过时长限制，已丢弃。")
                    await send_status(session, "listening")
                    continue
                session.pcm.extend(chunk)
                continue

            raw = msg.get("text")
            if not raw:
                continue
            if len(raw) > 8192:
                await send_error(session, "control_too_large", "JSON 控制消息不能超过 8192 字符。")
                continue
            try:
                data = json.loads(raw)
            except json.JSONDecodeError:
                await send_error(session, "bad_json", "控制消息必须是 JSON。")
                continue
            if not isinstance(data, dict):
                await send_error(session, "bad_json", "控制消息必须是 JSON object。")
                continue

            mtype = data.get("type")
            if mtype == "audio_start":
                await _cancel_active(session)
                session.pcm.clear()
                session.utterance_open = False
                session.discarding_audio = True
                sample_rate = data.get("sample_rate", settings.sample_rate_in)
                audio_format = data.get("format", "pcm_s16le")
                if audio_format != "pcm_s16le" or type(sample_rate) is not int or not 8000 <= sample_rate <= 48000:
                    await send_error(session, "unsupported_audio", "仅支持 8–48 kHz 单声道 PCM16LE。")
                    continue
                session.pcm.clear()
                session.sample_rate = sample_rate
                session.utterance_open = True
                session.discarding_audio = False
                await send_status(session, "listening")

            elif mtype == "audio_end":
                if session.discarding_audio:
                    session.discarding_audio = False
                    continue
                if not session.utterance_open:
                    await send_error(session, "audio_not_started", "当前没有正在录制的语音。")
                    continue
                pcm = bytes(session.pcm)
                session.pcm.clear()
                session.utterance_open = False
                if len(pcm) % 2:
                    await send_error(session, "unaligned_pcm", "PCM16 requires complete 16-bit samples")
                    continue
                duration_ms, rms = asr.pcm16_metrics(pcm, session.sample_rate)
                if not asr.capability()[0]:
                    await send_error(session, "asr_unavailable", "服务端未配置语音识别；仍可使用文字输入。")
                elif duration_ms < settings.min_utterance_ms:
                    await send_error(session, "audio_too_short", "录音太短，请按住说完再松开。")
                elif rms < settings.vad_energy_threshold:
                    await send_error(session, "audio_too_quiet", "录音音量过低，请检查麦克风接线。")
                else:
                    _start_task(session, _process_audio(session, pcm, session.sample_rate))

            elif mtype == "text" and isinstance(data.get("text"), str):
                text = data["text"].strip()
                if len(text) > 4000:
                    await send_error(session, "text_too_large", "文字输入不能超过 4000 字符。")
                elif text:
                    await _cancel_active(session)
                    session.pcm.clear()
                    session.utterance_open = False
                    session.discarding_audio = False
                    _start_task(session, run_turn(session, text))

            elif mtype == "interrupt":
                await _cancel_active(session)
                session.pcm.clear()
                session.utterance_open = False
                session.discarding_audio = False
                await send_json(session, {"type": "interrupted"})
                await send_status(session, "listening")

            elif mtype == "playback_done":
                await send_status(session, "listening")

            elif mtype == "recalibrate_mood":
                session.persona.reset()
                session.persona.set_state("listening")
                await send_json(session, {"type": "emotion", **session.persona.device_payload()})

            elif mtype == "ping":
                await send_json(session, {"type": "pong", "ts": time.time()})

            elif mtype in ("hello", "pong"):
                continue

            else:
                await send_error(session, "unknown_message", f"不支持的消息类型：{mtype!r}")

    except WebSocketDisconnect:
        pass
    finally:
        await _cancel_active(session)
        clients.pop(session.session_id, None)
        tools.drop_session(session.session_id)
        log.info("client %s disconnected (%d)", session.session_id, len(clients))


