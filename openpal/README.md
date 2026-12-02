# OpenPal

A physical, self-hosted voice terminal with replaceable providers and transports. **INMP441 microphone + PTT button + MAX98357A speaker are the hardware core.** The dashboard is an optional diagnostic client.

OpenPal reuses the [XiaoZhi WebSocket protocol](https://github.com/78/xiaozhi-esp32/blob/main/docs/websocket.md) through an Opus adapter. It does not vendor the upstream firmware or claim its complete feature set. [中文说明](README_zh.md) · [Architecture](docs/architecture.md) · [Compatibility](docs/compare-xiaozhi.md)

## Hardware first

| Signal | ESP32 default GPIO | ESP32-S3 default GPIO |
| --- | ---: | ---: |
| INMP441 BCLK / WS / SD | 14 / 15 / 32 | 14 / 15 / 16 |
| MAX98357A BCLK / LRC / DIN | 26 / 25 / 22 | 17 / 18 / 21 |
| PTT to ground | 4 | 4 |
| Optional LED | 2 | 2 |

Use 3.3 V for INMP441, L/R to GND for the left slot, a suitable speaker/amplifier supply and common ground. Verify the pin map against your actual board, especially modules with flash/PSRAM pins. Menuconfig validates basic GPIO capabilities and duplicate assignments at boot. Separate I2S controllers handle microphone RX and speaker TX.

From the repository root:

```bash
./build_all.sh openpal --menuconfig
./build_all.sh openpal --flash /dev/ttyUSB0
# Or use the same --target esp32s3 for configuration and build/flash.
./build_all.sh openpal --profile minimal --menuconfig
./build_all.sh openpal --profile minimal
```

Set Wi-Fi, `ws://<server-LAN-IP>:8080/ws`, optional device token and GPIOs. The minimal profile removes the LED, reduces the playback buffer to 8 KiB and optimizes size; it retains recording, playback and PTT. Press to record, release to submit, press again to interrupt. The recording limit defaults to 15 seconds. Wi-Fi reconnection continues in the background.

## Server

```bash
cd openpal/server
python3 -m venv .venv
. .venv/bin/activate
pip install -r requirements.txt
cp .env.example .env
# Configure real ASR and TTS in .env before using the physical voice loop.
python -m pal_server.main
```

The example starts in diagnostic mode: ASR disabled and TTS silent. Text/demo responses do not prove hardware voice operation. Configure either an OpenAI-compatible ASR endpoint or `whisper_local` with separately installed `faster-whisper`. Choose an OpenAI-compatible TTS endpoint, or install `requirements-voice.txt` plus system `ffmpeg` and select `PAL_TTS_PROVIDER=edge`. The LLM accepts a compatible Chat Completions endpoint, including local services. Empty LLM credentials enable a limited demo response engine. `/api/status` reports configured capability; network/provider availability still needs a real call.

Set `PAL_DEVICE_TOKEN` to the same URL-safe token in firmware and server. Browser diagnostics have a token field stored only in that tab's session storage. Native devices and XiaoZhi use `Authorization: Bearer ...`; browsers use WebSocket subprotocols. Use TLS (`wss`) when credentials traverse an untrusted network.

Optional features are independent: `PAL_ENABLE_DASHBOARD`, `PAL_ENABLE_PERSONALITY`, `PAL_ENABLE_TOOLS`, `PAL_ENABLED_TOOLS` (JSON list), and `PAL_ENABLE_XIAOZHI`. `PAL_TURN_TIMEOUT_SECONDS` bounds a complete turn. History is isolated per device; aggregate `/api/history` remains disabled by default.

## Existing XiaoZhi devices

Install system `libopus` on the server and configure an existing compatible XiaoZhi firmware's custom WebSocket URL to `ws://<server>:8080/xiaozhi/v1/`, with the same bearer token if enabled. Use **manual PTT listening**. The adapter negotiates Opus mono, versions 1/2/3, rates 8/12/16/24/48 kHz and 20/40/60 ms frames; STT, LLM emotion, TTS events and abort translate into the same session pipeline.

The native OpenPal firmware connects to `/ws` using PCM16LE and does not contain Opus. The XiaoZhi adapter runs Opus on the server. OTA/bootstrap discovery, automatic VAD/wake-word behavior, MCP device control, AEC, BLE provisioning and durable conversation memory are outside this implementation. Configure the custom URL through the chosen upstream firmware's own mechanism. No automatic activation service is provided.

## Structure and extension

`board` validates wiring; `pal_state` owns portable transition rules; `pal_controller` serializes physical interactions. `pal_audio`, `pal_network`, and `pal_transport` are separate IDF components. Driver callbacks enqueue owned, bounded data. Interruption cancels queued playback and suppresses old replies until the server acknowledges it.

On the server, `main.py` composes HTTP/auth, `protocol.py` implements bounded PCM sessions, and `xiaozhi.py` translates the external wire format. `session.py` depends on a small socket port and an injectable `VoicePipeline`, whose ASR/chat/TTS/sample-rate functions can be replaced independently. Tools receive a session-scoped sender and have no import cycle back into the application.

Run `python -m pytest -q` from the repository root after installing `requirements-dev.txt`. Tests include actual libopus encode/decode, all three wire formats, session isolation, authentication, malformed audio, timeout and interruption. ESP32 and S3 cross-compiles are covered separately. Physical acoustic quality, wiring, power, speaker underruns and upstream device interoperability require the [hardware acceptance checklist](../docs/refactor-review-2026-10-15.md).

License: existing [MIT](LICENSE).
