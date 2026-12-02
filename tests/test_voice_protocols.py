import asyncio
import json
import math
import struct
import pytest
from fastapi.testclient import TestClient
from starlette.websockets import WebSocketDisconnect
from pal_server import main, asr, llm, tts, tools
from pal_server.config import settings, Settings
from pal_server.pipeline import VoicePipeline
from pal_server.session import ClientSession, run_turn, _start_task
from pal_server.opus import OpusCodec, opus_available
from pal_server.xiaozhi import pack_audio, unpack_audio


def until(ws, kind):
    for _ in range(32):
        item = ws.receive_json()
        if item.get('type') == kind:
            return item
    raise AssertionError(f'{kind} not received')


def test_auth_rejects_before_session_allocation(monkeypatch):
    monkeypatch.setattr(settings, 'device_token', 'test-token')
    client = TestClient(main.app)
    assert client.post('/api/text', json={'text':'hi'}).status_code == 401
    with pytest.raises(WebSocketDisconnect) as exc:
        with client.websocket_connect('/ws'):
            pass
    assert exc.value.code == 1008
    with client.websocket_connect('/ws', subprotocols=['openpal', 'test-token']) as ws:
        assert ws.receive_json()['protocol'] == 2
    assert not main.clients


def test_bad_start_cannot_reuse_previous_recording(monkeypatch):
    monkeypatch.setattr(asr, 'capability', lambda: (True, 'test'))
    with TestClient(main.app).websocket_connect('/ws') as ws:
        until(ws, 'status')
        ws.send_json({'type':'audio_start', 'sample_rate':16000})
        until(ws, 'status')
        ws.send_bytes(b'\x01\x00' * 5000)
        ws.send_json({'type':'audio_start', 'sample_rate':True})
        assert until(ws, 'error')['code'] == 'unsupported_audio'
        ws.send_json({'type':'audio_end'})
        ws.send_json({'type':'ping'})
        assert until(ws, 'pong')


def test_unaligned_pcm_rejected(monkeypatch):
    with TestClient(main.app).websocket_connect('/ws') as ws:
        until(ws, 'status')
        ws.send_json({'type':'audio_start'})
        until(ws, 'status')
        ws.send_bytes(b'\x01')
        ws.send_json({'type':'audio_end'})
        assert until(ws, 'error')['code'] == 'unaligned_pcm'


def test_injected_pipeline_and_disabled_tools(monkeypatch):
    monkeypatch.setattr(settings, 'enable_tools', False)
    assert tools.openai_tool_schemas() == []
    assert 'error' in asyncio.run(tools.call_tool('get_time', {}))
    async def chat(messages, system): return 'replacement provider'
    async def transcribe(pcm, rate): return 'heard'
    async def synthesize(text, **kwargs): return b''
    session = ClientSession(pipeline=VoicePipeline(transcribe, chat, synthesize))
    result = asyncio.run(run_turn(session, 'hi'))
    assert result['text'] == 'replacement provider'
    assert list(session.conversation)[0]['content'] == 'hi'


def test_turn_timeout_cancels_provider(monkeypatch):
    monkeypatch.setattr(settings, 'turn_timeout_seconds', 0.02)
    async def exercise():
        cancelled = asyncio.Event()
        async def blocked():
            try: await asyncio.sleep(30)
            finally: cancelled.set()
        session = ClientSession()
        _start_task(session, blocked())
        task = session.active_task
        with pytest.raises(TimeoutError): await task
        await asyncio.sleep(0)
        assert cancelled.is_set()
        assert session.active_task is None
    asyncio.run(exercise())


@pytest.mark.parametrize('field,value', [('device_token','bad\r\nheader'), ('audio_chunk_bytes',513), ('min_utterance_ms',5000)])
def test_configuration_rejects_invalid_contract(field, value):
    values = {'max_utterance_ms':1000, field:value}
    with pytest.raises(ValueError): Settings(_env_file=None, **values)


@pytest.mark.parametrize('version', [1,2,3])
def test_xiaozhi_real_opus_bidirectional_loop(monkeypatch, version):
    if not opus_available(): pytest.skip('libopus system library unavailable')
    monkeypatch.setattr(asr, 'capability', lambda: (True, 'test'))
    monkeypatch.setattr(tts, 'output_sample_rate', lambda: 16000)
    heard = []
    async def recognize(pcm, rate):
        heard.append((len(pcm), rate))
        return 'physical microphone test'
    async def chat(messages, system): return 'speaker test'
    async def synthesize(text, **kwargs): return b'\x00\x00' * 1200  # partial final Opus frame
    monkeypatch.setattr(asr, 'transcribe', recognize)
    monkeypatch.setattr(llm, 'chat', chat)
    monkeypatch.setattr(tts, 'synthesize', synthesize)
    source = struct.pack('<960h', *(int(16000 * math.sin(2*math.pi*i/40)) for i in range(960)))
    codec = OpusCodec(16000, 16000)
    try:
        encoded = pack_audio(codec.encode(source), version)
        with TestClient(main.app).websocket_connect('/xiaozhi/v1/') as ws:
            ws.send_json({'type':'hello', 'version':version, 'transport':'websocket',
                          'audio_params':{'format':'opus','sample_rate':16000,'channels':1,'frame_duration':60}})
            hello = ws.receive_json()
            assert hello['type'] == 'hello' and hello['version'] == version
            assert hello['features']['mcp'] is False
            ws.send_json({'type':'listen','state':'start','mode':'manual'})
            for _ in range(5): ws.send_bytes(encoded)
            ws.send_json({'type':'listen','state':'stop'})
            audio, controls = bytearray(), []
            for _ in range(32):
                message = ws.receive()
                if message.get('bytes'):
                    audio.extend(codec.decode(unpack_audio(message['bytes'], version)))
                elif message.get('text'):
                    data = json.loads(message['text']); controls.append(data)
                    if data.get('type') == 'tts' and data.get('state') == 'stop': break
            assert any(x.get('type') == 'stt' and x['text'] == 'physical microphone test' for x in controls)
            assert len(audio) == 1920 * 2  # 75 ms audio padded to two 60 ms frames
            assert heard == [(960 * 2 * 5, 16000)]
    finally: codec.close()


@pytest.mark.parametrize('version,packet', [(2,b'\0'*15),(3,b'\0'*3),(2,struct.pack('!HHIII',2,0,0,0,3)+b'x'),(3,b'\0\0\0\x04x')])
def test_xiaozhi_rejects_invalid_binary_envelope(version, packet):
    with pytest.raises(ValueError): unpack_audio(packet, version)


def test_interrupt_cancels_synthesis_and_session_recovers(monkeypatch):
    import threading
    cancelled=threading.Event()
    async def chat(messages, system): return 'incomplete speech'
    async def blocked_tts(text, **kwargs):
        try: await asyncio.sleep(30)
        finally: cancelled.set()
    monkeypatch.setattr(llm,'chat',chat)
    monkeypatch.setattr(tts,'synthesize',blocked_tts)
    with TestClient(main.app).websocket_connect('/ws') as ws:
        until(ws,'status')
        ws.send_json({'type':'text','text':'speak'})
        until(ws,'transcript')
        until(ws,'transcript')
        ws.send_json({'type':'interrupt'})
        until(ws,'interrupted')
        assert cancelled.wait(1)
        ws.send_json({'type':'ping'})
        until(ws,'pong')
