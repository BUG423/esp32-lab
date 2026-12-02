# Architecture and contracts

```mermaid
flowchart LR
  HW[Microphone + PTT + speaker] --> CTRL[Board + controller + state]
  CTRL --> PCM[Native PCM transport /ws]
  XZ[Existing XiaoZhi hardware] --> OPUS[Opus adapter /xiaozhi/v1/]
  PCM --> SESSION[Per-device voice session]
  OPUS --> SESSION
  SESSION --> PIPE[VoicePipeline ports]
  PIPE --> ASR[ASR provider]
  PIPE --> CHAT[Chat provider + optional scoped tools]
  PIPE --> TTS[TTS provider]
  SESSION --> PCM
  SESSION --> OPUS
```

Firmware modules are `main/board`, `main/pal_controller`, portable `main/pal_state`, and components `pal_audio`, `pal_network`, `pal_transport`. Only the controller owns application state. Capture and playback workers own I2S operations. Network callbacks enqueue bounded copies rather than keeping SDK-owned pointers. A generation discards queued old audio after interruption; the transport also ignores replies until the interruption acknowledgment. Stream-buffer backpressure and overflow cancellation bound memory.

Server modules separate composition (`main`), PCM wire rules (`protocol`), XiaoZhi translation (`xiaozhi`), session orchestration (`session`), transport typing (`ports`) and injectable providers (`pipeline`). A session owns recording, history, mood, a send lock and one cancellable turn. There is no cross-client conversation or audio broadcast. Tools use an injected session sender, not a global application import.

## Native PCM v2

JSON controls and binary mono PCM16LE use separate WebSocket messages. Server hello declares protocol 2, capabilities and sample rates. Device input: `audio_start` with `format` and `sample_rate`, binary PCM, then `audio_end`. A new `audio_start` or `interrupt` cancels the previous turn. Text, ping, mood reset and playback_done are diagnostic/control messages.

Output: user/assistant `transcript`, `status`, optional `emotion`, then `reply_start` (`turn_id`, `text`, `audio_format`, `sample_rate`, `audio_bytes`), bounded binary chunks and `reply_end`. The native device acknowledges completed playback. PCM is paced in approximately 40 ms chunks. The XiaoZhi adapter additionally frames/paces Opus and marks its transport complete without inventing a playback acknowledgment.

Recording length, control size (8192 characters), text size, clients and turn duration are bounded. Invalid starts discard the old recording. PCM16 must end on a complete sample. A cancelled provider cannot continue the old audio stream. Provider output is synthesized per utterance before transport streaming; this is not incremental token-to-audio synthesis.

Authentication uses bearer headers, or browser subprotocols `openpal` plus the token; tokens never enter URLs. TLS termination and service deployment remain deployment choices. Persistent user memory, automatic activation/OTA, wake-word detection, automatic VAD, MCP and AEC have no implementation here.
