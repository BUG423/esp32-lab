# OpenHarmony 4.0 UART/GPIO 用例体实机预检

在 ESP32-S3 上执行未修改的 OpenHarmony 4.0 上游测试用例体，核对真实 IoT HAL 适配器的链接、调用与错误返回。运行系统为 ESP-IDF/FreeRTOS，使用本项目的测试注册桥接器；未集成原生 OpenHarmony HCTest、内核或系统服务。

## 范围

- 上游 `iot_uart_test.c` 5 项和 `iot_gpio_test.c` 11 项，保持字节一致，均使用 `0xffffffff` 作为编译覆盖参数，不驱动实际外设。
- 这 16 项上游用例没有 `TEST_ASSERT` 功能断言。执行完成只说明接口可链接/调用，不能作为 UART/GPIO 功能全面通过的结论。
- 另有 12 项项目自有返回值契约检查，实际断言非法参数错误、控制台/USB/内存引脚保护。这些检查不计作官方 ACTS 项目。
- 不做 NVS 写入、不输出业务 GPIO、不启用 Wi-Fi；原有分区偏移保持。

上游源码与头文件位于 `../../vendor/sources-20261111/openharmony4-api/`，来源、提交和 SHA-256 见该目录 `manifest.json`。编译直接使用生产 `components/ml_iot_hal/ml_iot_hal.c`，包含 OpenHarmony 4.0 原始 IoT 头文件。

## 构建与运行

```bash
source /home/zss/workspace/repo_governance_work/archive_esp32/esp/esp-idf/export.sh
cd meterlink/electric_harmony/diagnostics/oh_api_preflight
idf.py build
idf.py -p /dev/ttyUSB0 -b 115200 flash
```

回到仓库根目录采集。测试会通过 RTS/EN 明确复位一次，保留完整串口字节：

```bash
meterlink/.venv/bin/python \
  meterlink/electric_harmony/diagnostics/oh_api_preflight/collect_results.py \
  --port /dev/ttyUSB0 --mac 28:84:85:8a:55:d8 \
  --output meterlink/electric_harmony/results/api-preflight-new-run.json
```

JSON/日志不能覆盖已有证据。采集器检查原始用例 SHA-256、同一启动标识、实际 16+12 条逐项记录及汇总，拒绝空测试、重复项、失败被汇总掩盖、错误板卡或虚假的原生/认证标志。`INFO` 只重印汇总，不重新执行用例，不能替代完整启动证据。

必要时可通过已有 Windows Python 桥使用 `--port COM8` 对照；需先将本板从 usbipd detach，结束后再 attach。不能让 Windows 与 WSL 同时占用设备。

## 已执行结果

2026-11-11 果云板 `28:84:85:8a:55:d8` 上，0.1.1 的 Windows 原生串口与重新 attach 后的 WSL 串口均完整采集 16 个上游调用覆盖、12 个本地契约检查，未报告执行/契约失败。初轮 0.1.0 未强制链接注册对象、以及后续串口缺字的失败记录均保留，不合并跨启动日志凑齐结果。

0.1.1 以 `WHOLE_ARCHIVE` 保留上游注册对象，使用 UART 驱动输出并等待发送完成。WSL 先前两轮采集有缺字，重连后本轮正常，根因未确认，不能据一次重连宣布长期链路稳定。

[完整进展](../../certification/progress-20261111.md)与[覆盖矩阵](../../results/20261111-guoyun/compatibility-coverage.json)。

采集器的合成主机边界测试：

```bash
meterlink/.venv/bin/python -m unittest discover \
  -s meterlink/electric_harmony/diagnostics/oh_api_preflight \
  -p test_collector.py -v
```
