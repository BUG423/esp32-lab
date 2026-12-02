# ESP32 Lab

重装恢复与 AI 接手请先读[2026 年 12 月 2 日交接记录](docs/handoff-2026-12-02.md)，其中包含 MeterLink 的当前工作、最新中断观察及独立备份范围。

十个以实体硬件为基础的实验项目。统一使用 ESP-IDF **v5.5.1**；传感器扩展板基于 MicroPython **v1.27.0**。浏览器用于配置、诊断与展示，实际功能由 ESP32 的无线电、音频、按键、光学收发或显示硬件完成。

| 项目 | 用途 | 目标与实体硬件 |
| --- | --- | --- |
| [OpenPal](openpal/) | 模块化语音终端、小智协议接入 | ESP32 / ESP32-S3；INMP441、MAX98357A、PTT |
| [AirChat](airchat/) | 单跳离网文本通信 | 两块 ESP32，ESP-NOW |
| [Bassline](bassline/) | 音频频谱灯 | ESP32、I2S/ADC 麦克风、WS2812 |
| [BytePet](bytepet/) | 持久化桌面宠物 | ESP32、实体按钮；可选 SSD1306 |
| [DeckPad](deckpad/) | BLE 宏键盘 | ESP32、实体按键 |
| [CSI Radar](esp-csi-radar/) | 环境运动与存在感知实验 | ESP32 Wi-Fi CSI 无线电、产生流量的 AP |
| [GlowLink](glowlink/) | 半双工可见光文本通信 | 两块 ESP32、LED 发射端、ADC 光接收端 |
| [IceClock](iceclock/) | 断网可用的像素时钟 | ESP32-S3、HUB75；可选 DS3231 |
| [Expansion Board](firmware-expansion-board/) | MicroPython 传感器与舵机辅助库 | ESP32、TXD 扩展板及相应外设 |
| [Adapter Workbench](openharmony-certification/) | 本地兼容 API 的硬件验证台 | ESP32、UART、GPIO/I2C/SPI；非官方认证系统 |

## 构建与配置

在仓库根目录执行。脚本会尝试已安装的 IDF，也可先手动 `source /path/to/esp-idf/export.sh`。

```bash
./build_all.sh --list
./build_all.sh --check
./build_all.sh                         # 九个 IDF 项目；自动为 IceClock 选择 S3
./build_all.sh openpal --menuconfig    # Wi-Fi、服务器、令牌、接线
./build_all.sh openpal --flash /dev/ttyUSB0
./build_all.sh openpal --target esp32s3 --menuconfig
./build_all.sh openpal --target esp32s3
./build_all.sh openpal --profile minimal
./build_all.sh bytepet --profile oled
```

构建与配置保存在 `<项目>/firmware/build/<芯片>-<配置>/`，不同芯片和配置互不覆盖。配置、编译与烧录必须使用相同的 `--target` / `--profile`。`--clean` 会删除所选构建目录及其中的定制配置。旧的 `firmware/sdkconfig` 不会自动迁入新目录。

每次构建会先重新配置，确保新增 Kconfig 选项生效；原有用户配置仍从对应构建目录读取。

MicroPython 需要独立上游源码：按 [扩展板说明](firmware-expansion-board/README.md) 设置 `MICROPYTHON_DIR` 后执行 `./build_all.sh firmware-expansion-board`。

## 验证与发布包

```bash
python3 -m venv .venv
.venv/bin/pip install -r requirements-dev.txt
.venv/bin/python -m pytest -q
.venv/bin/python openharmony-certification/xts_suite/runner/xts_runner.py --quiet
python3 tools/package_firmware.py openpal/firmware/build/esp32-default releases/openpal-local
python3 releases/openpal-local/flash.py --port /dev/ttyUSB0 --dry-run
```

主机测试需要 GCC；小智音频测试需要系统 `libopus`（Debian/Ubuntu 包名 `libopus0`）。发布包从 IDF 元数据读取芯片、地址、频率和所有镜像，包含 SHA-256 清单；拒绝缺失、空镜像和地址重叠。包内 `flash.py` 可从任意目录执行，省略 `--dry-run` 才会烧录。

本轮已在本机生成 13 个通过完整性校验的包，位于 `releases/refactor-20261015/`；构建产物被 Git 忽略。各包对应的配置、大小与哈希见 [验证清单](docs/verification-2026-10-15.json)。

固件不会在 NVS 初始化失败后自动擦除用户数据。遇到布局或版本不兼容时先备份并明确选择恢复方式。构建通过和主机模型通过均不能代替上板测试；本轮验证结果、接线验收和剩余边界见 [重构核对记录](docs/refactor-review-2026-10-15.md)。原有 `openharmony-certification/review/` 复核材料保持原样。

## 许可

保留仓库 [LICENSE](LICENSE) 及各子项目、第三方文件原有许可和版权声明；本轮未变更授权。
