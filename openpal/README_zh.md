# OpenPal：以硬件为核心的轻量语音终端

实体麦克风、PTT 按键和扬声器是核心能力。服务端、仪表盘、情绪和工具是可替换或可关闭的模块；浏览器仅用于诊断，不能作为硬件项目验收。

重构采用小智公开 WebSocket 协议作为兼容边界：已有小智固件可通过 `/xiaozhi/v1/` 接入，服务器处理 Opus；原生 OpenPal 固件通过 `/ws` 传 PCM16LE，让 ESP32 保持轻量。两种设备共享会话、ASR、LLM、TTS 和取消流程，不依赖小智的整套云服务。没有导入上游固件代码，也不宣称完整兼容其 OTA、MCP、唤醒或自动 VAD。

接线、依赖、环境变量、ESP32/S3 构建命令及能力边界集中在 [主说明](README.md)。从仓库根目录开始：

```bash
./build_all.sh openpal --menuconfig
./build_all.sh openpal --flash /dev/ttyUSB0
# 最小配置仍保留麦克风、扬声器和实体按键
./build_all.sh openpal --profile minimal --menuconfig
./build_all.sh openpal --profile minimal
```

服务端按 `server/.env.example` 配置真实 ASR/TTS。示例默认关闭 ASR、静音 TTS，适合先核对部署和诊断，尚不能完成硬件语音闭环。开启 `PAL_DEVICE_TOKEN` 时，设备菜单及浏览器令牌栏需填入相同值。`PAL_ENABLE_DASHBOARD`、`PAL_ENABLE_PERSONALITY`、`PAL_ENABLE_TOOLS`、`PAL_ENABLE_XIAOZHI` 可独立关闭，提供者通过 `VoicePipeline` 注入。

板级 GPIO、音频驱动、网络、传输、控制状态机分别组织；设备回调复制数据后入队，单一控制任务拥有交互状态。重新按下 PTT 会停止旧播放、丢弃旧事件并取消服务端任务；断网后继续重连。

本轮已完成交叉编译及主机回归，未连接实际开发板。实物必须验收按下录音、松开识别、扬声器播放、播放中打断、掉线恢复和小智设备互通；详见 [核对记录](../docs/refactor-review-2026-10-15.md)。
