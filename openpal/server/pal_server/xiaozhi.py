"""XiaoZhi WebSocket adapter, manually controlled listening, Opus v1/v2/v3.

Wire reference: 78/xiaozhi-esp32/docs/websocket.md. No upstream firmware
code is vendored. Native PCM sessions and providers share the same engine.
"""
from __future__ import annotations

import asyncio
import json
import struct
from fastapi import WebSocket
from .opus import OpusCodec, opus_available
from .protocol import serve_pcm
from . import tts


def unpack_audio(packet: bytes, version: int) -> bytes:
    if version == 2:
        if len(packet) < 16:
            raise ValueError("short binary v2 header")
        ver, kind, reserved, timestamp, size = struct.unpack("!HHIII", packet[:16])
        if ver != 2 or kind or reserved or size != len(packet) - 16:
            raise ValueError("invalid binary v2 header")
        return packet[16:]
    if version == 3:
        if len(packet) < 4:
            raise ValueError("short binary v3 header")
        kind, reserved, size = struct.unpack("!BBH", packet[:4])
        if kind or reserved or size != len(packet) - 4:
            raise ValueError("invalid binary v3 header")
        return packet[4:]
    return packet


def pack_audio(packet: bytes, version: int) -> bytes:
    if version == 2:
        return struct.pack("!HHIII", 2, 0, 0, 0, len(packet)) + packet
    if version == 3:
        return struct.pack("!BBH", 0, 0, len(packet)) + packet
    return packet


class XiaozhiSocket:
    """Translate at the wire boundary; never expose Opus to the voice engine."""
    paces_audio = True
    auto_playback_done = True  # XiaoZhi has no playback_done wire event.

    def __init__(self, socket: WebSocket):
        self.socket = socket
        self.codec: OpusCodec | None = None
        self.hello: dict = {}
        self.version = 1
        self.frame_ms = 60
        self.session_id = ""
        self.pending = bytearray()

    async def close(self, **kwargs):
        await self.socket.close(**kwargs)

    async def control(self, **message):
        await self.socket.send_json({"session_id": self.session_id, **message})

    async def send_text(self, raw: str):
        message = json.loads(raw)
        kind = message.get("type")
        if kind == "hello":
            self.hello = message
            self.session_id = message["session_id"]
        elif kind == "error":
            await self.control(type="alert", status=message.get("code", "error"),
                               message=message.get("message", "server busy"), emotion="sad")
            await self.control(type="tts", state="stop")
        elif not self.codec:
            return
        elif kind == "transcript" and message["role"] == "user":
            await self.control(type="stt", text=message["text"])
        elif kind == "emotion":
            await self.control(type="llm", emotion=message.get("emotion", "neutral"))
        elif kind == "reply_start":
            self.pending.clear()
            await self.control(type="tts", state="start")
            await self.control(type="tts", state="sentence_start", text=message["text"])
        elif kind == "reply_end":
            if self.pending:
                frame_bytes = self.codec.frame_samples * 2
                await self.send_bytes(bytes(frame_bytes - len(self.pending)))
            await self.control(type="tts", state="stop")
        elif kind == "interrupted":
            self.pending.clear()
            await self.control(type="tts", state="stop")
        elif kind == "device_cmd":
            # MCP device discovery/control is a separate extension, not a fake LED ACK.
            raise ValueError("device commands require an MCP adapter")

    async def send_bytes(self, pcm: bytes):
        if not self.codec:
            raise ValueError("device hello required")
        self.pending.extend(pcm)
        frame_bytes = self.codec.frame_samples * 2
        while len(self.pending) >= frame_bytes:
            packet = self.codec.encode(bytes(self.pending[:frame_bytes]))
            del self.pending[:frame_bytes]
            await self.socket.send_bytes(pack_audio(packet, self.version))
            # Pace to the speaker; cancellation immediately stops subsequent frames.
            await asyncio.sleep(self.frame_ms / 1000)

    async def receive(self):
        while True:
            message = await asyncio.wait_for(self.socket.receive(), 10) if not self.codec else await self.socket.receive()
            if message["type"] == "websocket.disconnect":
                return message
            try:
                packet = message.get("bytes")
                if packet is not None:
                    if not self.codec:
                        raise ValueError("send hello before audio")
                    return {"bytes": self.codec.decode(unpack_audio(packet, self.version))}
                raw = message.get("text", "")
                if len(raw) > 8192:
                    raise ValueError("control message too large")
                data = json.loads(raw)
                if not isinstance(data, dict):
                    raise ValueError("expected JSON object")
                kind = data.get("type")
                if kind == "hello":
                    if self.codec:
                        raise ValueError("hello already completed")
                    version = data.get("version", 1)
                    params = data.get("audio_params", {})
                    if not isinstance(params, dict):
                        raise ValueError("invalid audio parameters")
                    rate = params.get("sample_rate", 16000)
                    duration = params.get("frame_duration", 60)
                    if type(version) is not int or version not in (1, 2, 3) or data.get("transport") != "websocket" or params.get("format") != "opus" or (type(params.get("channels", 1)) is not int or params.get("channels", 1) != 1):
                        raise ValueError("expected WebSocket Opus mono hello v1/v2/v3")
                    if type(rate) is not int or type(duration) is not int:
                        raise ValueError("invalid audio parameters")
                    self.codec = OpusCodec(rate, tts.output_sample_rate(), duration)
                    self.version, self.frame_ms = version, duration
                    await self.control(type="hello", version=version, transport="websocket",
                        features={"mcp": False, "aec": False},
                        audio_params={"format": "opus", "sample_rate": tts.output_sample_rate(),
                                      "channels": 1, "frame_duration": duration})
                elif not self.codec:
                    raise ValueError("send hello first")
                elif kind == "listen":
                    state = data.get("state")
                    if state == "start":
                        if data.get("mode", "manual") != "manual":
                            raise ValueError("use manual PTT mode; server VAD is not enabled")
                        return {"text": json.dumps({"type": "audio_start", "sample_rate": self.codec.input_rate})}
                    if state == "stop":
                        return {"text": '{"type":"audio_end"}'}
                    if state == "detect":
                        continue  # wake-word metadata is not a user transcript
                    raise ValueError("invalid listen state")
                elif kind == "abort":
                    return {"text": '{"type":"interrupt"}'}
                elif kind in ("ping", "text"):
                    return {"text": raw}
                elif kind == "mcp":
                    continue  # not advertised; no device operations are executed
                else:
                    raise ValueError("unsupported XiaoZhi message")
            except (ValueError, RuntimeError) as exc:
                await self.control(type="alert", status="protocol_error", message=str(exc), emotion="sad")


async def serve_xiaozhi(ws: WebSocket):
    if not opus_available():
        await ws.send_json({"type": "alert", "status": "opus_unavailable",
                            "message": "Install libopus0 on the server", "emotion": "sad"})
        await ws.close(code=1013)
        return
    adapter = XiaozhiSocket(ws)
    try:
        await serve_pcm(adapter)
    except asyncio.TimeoutError:
        await ws.close(code=1008, reason="hello timeout")
    finally:
        if adapter.codec:
            adapter.codec.close()
