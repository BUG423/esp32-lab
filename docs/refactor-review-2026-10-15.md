# 全仓库重构核对记录 · 2026-10-15

本轮覆盖 `projects.json` 中全部 **10 个子项目**，已修改实际固件、服务端、驱动、构建与使用文档。所有项目保留实体硬件用途。验证范围为本地主机回归、交叉编译和发布包完整性；当前没有连接开发板，**硬件验收尚未执行**。远端 GitHub Actions 尚未运行，不能把工作流配置当作 CI 通过记录。

机器可读结果、13 个应用镜像的字节数与 SHA-256 见 [verification-2026-10-15.json](verification-2026-10-15.json)。记录对应本轮未提交工作区，原提交号仅表示基线，不表示已提交这些修改。

## 逐项目修改与实用性

| 项目 | 已落地修改 | 实际用途与边界 |
| --- | --- | --- |
| [OpenPal](../openpal/README_zh.md) | 板级接线、音频、联网、传输与状态控制分离；单任务拥有会话状态；按键消抖、取消、队列限额、回放中断；服务端拆成协议适配、会话与可注入语音流水线；加入小智 WebSocket/Opus 手动对话适配 | 保留麦克风、扬声器、实体 PTT；LED、人格、工具、网页可选；普通 ESP32 和 S3 分别构建。现成小智设备的实际互操作仍待测试 |
| [AirChat](../airchat/README.md) | ESP-NOW 帧长校验、MAC+消息 ID 去重；历史游标持久化；持续收包时也定时落盘；共享状态加锁；网页请求严格校验 | 两块 ESP32 的单跳离网文本通信；不是多跳网状网络；超长消息明确拒绝 |
| [Bassline](../bassline/README.md) | FFT 频带限制到 Nyquist；修复频带宽度和索引；ADC1 与 Wi-Fi 约束；I2S 超时单位、采样节奏与 RMT 缓冲生命周期修复 | 麦克风驱动实体 WS2812；ADC 软件采样的准确度仍受调度影响，不能冒充精密频谱仪 |
| [BytePet](../bytepet/README.md) | 根据真实经过时间衰减；修复半速衰减、休眠漂移和复活状态；版本化持久化、错误传播；加入可选 SSD1306 实体显示与 `oled` 配置 | 按钮仍直接操作宠物；OLED 显示表情与状态条，网页用于配置和查看 |
| [DeckPad](../deckpad/README.md) | 补齐 BLE 广播、重连及安全参数；按 HID 描述符发送报告；补齐可打印 US ASCII；宏与层切换同步和存储错误检查；实体按钮消抖；可配置 AP 密码 | 实体按键触发键盘/媒体宏；不支持的字符报告错误；不同主机的 BLE 配对和布局需实测 |
| [CSI Radar](../esp-csi-radar/README.md) | Wi-Fi 回调仅拷贝入有界队列；统计计算移到任务；实际时间戳、载波变化重置、标定与迟滞、过期状态；连网失败不再阻止界面启动 | 实际 CSI 无线电实验，依赖 AP 与流量；呼吸估计仍是实验功能，不是医疗测量或可靠人体识别 |
| [GlowLink](../glowlink/README.md) | RMT 一次发完整 Manchester 帧；收发互斥、接收时钟与末位等待修复；帧边界及错误传播；默认关闭周期信标；始终提供本机配置 AP，可后台连路由器 | 两节点 LED/光接收半双工文本；光照、放大电路、速率和距离需实测；原有 XOR 配对演示不具备加密安全性 |
| [IceClock](../iceclock/README.md) | 独立 Gregorian/BCD 日历验证；DS3231 按 UTC 保存；断网启动不等待长时间 Wi-Fi；HUB75 换帧与亮度共享状态同步；外设引脚冲突检查 | S3 驱动实体 HUB75；RTC 与提示音可选；旧本地时间 RTC 升级后需成功同步一次 NTP |
| [Expansion Board](../firmware-expansion-board/README.md) | PCA9685 预分频、全开/全关与边界修复；舵机统一实现并尊重注入 I2C；区分模拟/数字土壤传感器；GPIO0 有效；超声超时显式报错；RGB 双向渐变；直接冻结 overlay | MicroPython v1.27.0 的真实外设辅助库；不再复制改写上游目录；保留兼容入口和原有第三方许可 |
| [Adapter Workbench](../openharmony-certification/README.md) | IPC 代次句柄与引用保护、显式长度拷贝队列、自删任务与定时器错误修复；KV 长键存储；同步 SAMGR 子集；HDF 初始化/总线生命周期；串口命令分帧；测试进程硬超时和真实统计 | ESP-IDF/FreeRTOS 上的本地 API 子集；不支持的行为明确失败。不是 OpenHarmony 系统，主机模型通过不构成官方认证 |

各项目 README 已补充构建入口、接线、配置、功能限制和上板验收步骤。历史路径保留以降低迁移成本；`openharmony-certification/review/` 原有材料未修改。旧交付材料的证据范围另见其 [说明](../openharmony-certification/deliverables/README.md)。

## OpenPal 的可裁剪硬件架构

固件组成：`main` 负责组装，`board` 负责 GPIO 合法性/冲突检查，`pal_controller` 负责状态与事件，`pal_audio`、`pal_network`、`pal_transport` 分别承担外设与通信。传输回调复制有界事件，状态由控制任务统一推进，减少回调之间相互改状态的问题。取消时递增会话代次，丢弃已入队的旧回复；物理 DMA 尾音与真实中断延迟仍须测量。

服务端通过 `VoicePipeline` 注入 ASR、聊天、TTS 与输出采样率，设备会话依赖小型 socket 接口，不依赖 FastAPI 应用。工具只接收当前会话的发送能力，消除反向导入应用和跨会话广播依赖。设备令牌、会话与音频限额、整轮超时均有对应错误路径。

| 功能 | 裁剪方式 | 保留的硬件基础 |
| --- | --- | --- |
| 状态 LED、回放缓冲 | `--profile minimal`：关闭 LED、缓冲 32 KiB → 8 KiB、优化体积 | I2S 麦克风、I2S 扬声器、PTT 完整保留 |
| 人格、工具及允许的工具集、网页 | 服务端环境变量，见 `.env.example` 与 README | 不改变固件音频链路 |
| ASR / LLM / TTS | 流水线端口和配置分别替换 | 上板语音对话须启用真正的 ASR 与 TTS；静音/禁用配置仅用于诊断 |
| 小智设备兼容入口 | `/xiaozhi/v1/`，服务器端 Opus，手动 listen/abort，v1/v2/v3 二进制帧 | 现有小智固件需自行配置自定义服务器地址；不提供 OTA/激活引导 |

原生 OpenPal 固件使用 PCM16LE，省去端侧 Opus；小智兼容适配独立存在。当前没有承诺唤醒词、自动 VAD、AEC、MCP、BLE 配网或持久化对话记忆。默认 ESP32 应用镜像 968,544 字节，精简配置 915,856 字节，减少 52,688 字节（约 5.4%）；这是同轮配置间比较，不是与历史版本的性能比较。

## 统一构建、网页与发布流程

- `projects.json` 明确项目、芯片和硬件用途；`build_all.sh` / `tools/lab.py` 提供统一入口。每次构建先重新配置，避免新增 Kconfig 项被旧缓存漏掉。芯片与配置隔离到 `build/<target>-<profile>`；`--clean` 只清除所选目录，也会删除该目录定制配置。
- 公共 `lab_support` 提供实体按键消抖；独立 `lab_http` 处理完整有界 JSON 请求和由 HTTP 任务执行的 WebSocket 广播。OpenPal 仅依赖按键支持，不引入 HTTP 固件组件。
- NVS 初始化失败不再自动擦除整个存储分区；恢复由用户在备份后明确执行。
- 发布工具读取 `flasher_args.json` 的真实芯片、镜像和地址，拒绝空/缺失镜像、越界路径和重叠地址；生成哈希清单与可跨目录运行的烧录脚本。哈希用于完整性检查，不是发布者签名。
- GitHub Actions 已配置 12 项 IDF 构建、MicroPython 构建与主机测试；本次仅完成本地对应验证。

## 已执行的验证

| 验证 | 结果 | 说明 |
| --- | --- | --- |
| 项目清单检查 | 10 项，0 错误 | 结构检查，不是硬件验收 |
| 根目录 pytest | 53 通过 | 包含原 OpenPal 回归、协议/鉴权/取消/超时、真实 libopus 编解码、小智三种帧、外设辅助库、发布包及测试运行器异常路径 |
| 可移植 C 实现 | 通过，归入上述 53 项 | GCC + AddressSanitizer/UndefinedBehaviorSanitizer；按键、状态机、FFT、日历、CSI 合成输入与 IPC 内存/句柄回归；FreeRTOS 替身不是设备调度器 |
| 适配器主机模型 | 85/85 测试，386/386 断言 | 独立 Python 模型，`MODEL_TESTS_PASSED`；官方认证状态 `NOT_ASSESSED` |
| ESP-IDF v5.5.1 构建 | 12/12 配置 | 下表列出实际应用镜像；均通过 IDF 分区大小检查 |
| MicroPython v1.27.0 | ESP32_GENERIC 完整构建通过 | 冻结清单含 TXD 辅助模块，非仅语法检查 |
| 固件发布包 | 13/13 校验通过 | 所有包从另一工作目录完成 `flash.py --dry-run`，没有连接或烧录设备 |
| 静态基础检查 | 通过 | Python AST、Shell 语法、CI YAML 解析、`git diff --check` |

pytest 留有 1 条上游 Starlette TestClient/httpx 弃用提示，当前测试通过。模型报告的内存数值只对应主机模型自身，不作为 ESP32 实测内存。

| 项目 / 配置 | 芯片 | 应用字节数 | 应用偏移 |
| --- | --- | ---: | --- |
| CSI Radar / default | ESP32 | 886,176 | `0x10000` |
| OpenPal / default | ESP32 | 968,544 | `0x10000` |
| OpenPal / default | ESP32-S3 | 965,472 | `0x10000` |
| OpenPal / minimal | ESP32 | 915,856 | `0x10000` |
| GlowLink / default | ESP32 | 869,104 | `0x10000` |
| AirChat / default | ESP32 | 860,096 | `0x10000` |
| Bassline / default | ESP32 | 889,040 | `0x10000` |
| BytePet / default | ESP32 | 875,024 | `0x10000` |
| BytePet / oled | ESP32 | 894,288 | `0x10000` |
| DeckPad / default | ESP32 | 1,255,808 | `0x10000` |
| IceClock / default | ESP32-S3 | 288,384 | `0x10000` |
| Adapter Workbench / default | ESP32 | 238,176 | `0x20000` |
| Expansion Board / ESP32_GENERIC | ESP32 | 1,719,264 | `0x10000` |

本地已生成 `releases/refactor-20261015/<项目>/<芯片>-<配置>/`，扩展板目录使用 `esp32-default`。这些构建产物被 Git 忽略，不会随源码自动提交。包中保留引导器、分区表及所需数据镜像，不能只用上表的应用文件覆盖整板。

复验入口：

```bash
./build_all.sh --check
.venv/bin/python -m pytest -q
.venv/bin/python openharmony-certification/xts_suite/runner/xts_runner.py --quiet
./build_all.sh
./build_all.sh openpal --target esp32s3
./build_all.sh openpal --profile minimal
./build_all.sh bytepet --profile oled
MICROPYTHON_DIR=/path/to/micropython-v1.27.0 ./build_all.sh firmware-expansion-board
python3 releases/refactor-20261015/openpal/esp32-default/flash.py --port /dev/ttyUSB0 --dry-run
```

## 必须上板完成的验收

下列项目均为**待执行**，不得由网页截图、编译结果或模型输出代替。

| 项目 | 最低硬件验收场景 |
| --- | --- |
| OpenPal | ESP32 与 S3 分别核对 I2S 引脚/电源；真实收音与回放；按住/松开/连按中断；长录音限额、服务端超时、断网重连；两设备会话隔离；现成小智设备的手动语音往返；精简缓冲下的回放稳定性 |
| AirChat | 两板同信道收发、断电历史恢复、重复帧、连续接收时保存、最大长度 UTF-8 消息 |
| Bassline | 已知音调下频带与 LED 对应；麦克风幅度与噪声；LED 长条供电/RMT 连续刷新；Wi-Fi 并发 |
| BytePet | 按键抖动/长按、跨分钟衰减、休眠与复活、断电重启；OLED 实物显示与断开外设时的行为 |
| DeckPad | 不同电脑的配对/重连、层切换、大小写与符号宏、媒体键、持久化、AP 配置 |
| CSI Radar | 实际 CSI 数据流、空房标定、人员运动、AP 断连后 stale、恢复流量后重新稳定；记录误报和环境依赖 |
| GlowLink | 两节点光电链路、不同环境光/距离/速率、ACK 与超时、配对/解绑；路由器缺席时本机 AP 可配置 |
| IceClock | HUB75 扫描/亮度/换帧、DS3231 断电保持、闰日/跨年、NTP→离线切换、旧 RTC 一次迁移 |
| Expansion Board | 实际 PCA9685/舵机脉宽与电源、共享 I2C、土壤干湿标定、超声无回波、RGB 双向渐变 |
| Adapter Workbench | UART 外部回环和命令分片、GPIO 电平、真实 I2C repeated START、SPI 字节回环、并发 IPC/删除竞争；逐项记录失败，不能输出模拟认证结果 |

真实板型、原理图、外设批次和串口尚未提供；README 默认引脚只是可配置起点。需要这些硬件执行记录后，才能把对应项标记为实机验收通过。
