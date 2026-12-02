# XiaoZhi compatibility boundary

Reference: upstream [WebSocket documentation](https://github.com/78/xiaozhi-esp32/blob/main/docs/websocket.md) and [implementation](https://github.com/78/xiaozhi-esp32/blob/main/main/protocols/websocket_protocol.cc), inspected 2026-10-15. This is protocol interoperability, not a fork or a certification statement.

| Capability | Native OpenPal device | Existing XiaoZhi device through adapter |
| --- | --- | --- |
| Physical mic/PTT/speaker | Required | Uses upstream device hardware |
| Audio on wire | PCM16LE v2 at `/ws` | Mono Opus v1/v2/v3 at `/xiaozhi/v1/` |
| ASR/chat/TTS | Shared replaceable pipeline | Same pipeline |
| Manual listening / abort | Implemented | Translated |
| Bearer authentication | Configurable | Configurable |
| Optional dashboard/personality/tools | Configurable server features | Same server, without native LED commands |
| MCP / OTA activation / wake word / automatic VAD / AEC | Not implemented | Not advertised by adapter |

The server negotiates supported sample rates and frame durations and checks binary envelope lengths. Real libopus round-trip tests cover all three framing versions. Physical microphone/speaker operation and a particular upstream board/firmware build still require device testing. Header fields such as Device-Id are not persistent identities or authorization boundaries in this server; each connection owns a fresh session.
