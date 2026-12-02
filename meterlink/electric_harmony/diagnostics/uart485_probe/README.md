# GPIO17/18 UART–RS485 读取诊断

当前源码版本0.5.0。0.2.0起启动时及每批查询结束后将配置的两脚恢复输入，并打印 `UART485_RELEASED` 输出使能读回结果；支持 `RELEASE` 控制台命令。历史0.1.0二进制不具备这项功能，不能用新源码的行为解释旧镜像状态。

0.3.0增加可选 `UART485_ENABLE_CELL_BRIDGE`。独立配置 `profiles/uart17-18-cell.defaults` 保持UART1 RX18/TX17，并启用UART2 RX11/TX12、115200/8N1的USB控制台AT桥。该桥执行电脑发出的 `CELL AT...` 命令，不自动建立PDP或MQTT；Wi-Fi和NVS不初始化。蜂窝桥配置允许网络/MQTT测试命令，不能当作只读AT白名单固件。

0.5.0增加独立采集任务和2048条RAM FIFO。`STREAM_START 51` 按51毫秒周期采集并在完整CRC正确响应到达时分配单调微秒时间戳和序号；4G等待或USB控制台操作不会暂停该任务。`STREAM_STATUS` 报告采样成功/失败、缓存水位、溢出丢新样本及最后确认序号。缓存满时保留旧的未确认数据，记录 `dropped_new`，不能保证无限期断网不丢数据；51毫秒周期约能容纳104秒。RAM缓存断电或重启会丢失。

`STREAM_GET 40` 只查看最旧数据，`STREAM_ACK <boot_hex> <last_seq>` 才删除已查看的前缀；错误boot、超过已查看范围或不存在的序号均拒绝。重复确认最后ACK是幂等的。`STREAM_STOP` 停止采集并释放GPIO，但保留缓存。采集运行期间拒绝旧PROBE/BENCH/RELEASE操作，避免两个任务同时控制UART1。`STREAM_CLOCK` 提供当前boot及单调时间供电脑对时。

工具 `meterlink/tools/buffered_cellular_test.py --port COM8 --expected-device ml-b81f3fc62e74 --out <Windows本机目录>` 保持一次MQTT连接，按1024字节上限自适应分包；当前约每批30余条。先把待发批次及原始帧保存到电脑outbox，然后由ML307R发布。只在本条PUBACK包号匹配且电脑独立订阅收到完全相同的非retained消息后，才ACK掉ESP缓存；重试复用相同batch_id、内容和采集时间。`--drain-only --pause-seconds 0` 可在采集已停止时补传缓存，不恢复采集。

每条上传记录的UTC微秒时间为 `t0_us + dt_us`。原始时间来自ESP完整响应接收时刻，并非上传时刻；PC通过7次控制台往返取最小RTT来映射UTC，约每分钟更新一次。`clock_error_us` 仅估计往返映射误差，不包含电脑自身时钟偏差。消费者可用 `meterlink/tools/decode_sensor_batch.py` 将每条批量JSON展开为独立时间戳数据，并按 `(device_id, boot_id, seq)` 去重。QoS1重试可能重复，独立订阅接收也不代表外部数据库提交完成。

该流程仍由电脑协调MQTT，采集任务则独立运行在ESP。创建输出目录的 `stop.request` 会停采集并退出；`pause.request` 仅暂停上传。Windows状态文件替换冲突会重试，显示状态写入失败也不会终止上传；WSL镜像应读取追加日志中的状态快照，避免持续打开Windows正在替换的JSON文件。

0.4.0增加有界速率测试 `BENCH <period_ms> <attempts>`，仅在配置为RX18/TX17时接受。周期为0–2000毫秒，次数为1–1000；周期0表示在保留帧间静默的条件下尽快读取。查询固定为9600/8N1、地址1、功能03、起始0、读取2个寄存器，不修改传感器波特率或配置。每次最多等待500毫秒，前次读取结束后至少静默5000微秒。周期按请求开始到下次请求开始计算；响应比目标周期慢时不会重叠发送。

速率测试采集时把每帧原始数据和ESP单调时钟时间戳存入RAM，结束后释放两脚再输出，避免逐帧打印限制采样率。`UART485_RATE` 字段依次为：序号、请求开始微秒、响应耗时微秒、发送完成、完整接收字节数、CRC有效、异常码、回显、UART错误、原始十六进制数据（最多32字节，完整接收长度另列）。`UART485_RATE_SUMMARY` 包含批次计数和第一/最后请求时间。原有 `PROBE` 接口及300毫秒等待保持兼容。

Windows本机Python工具 `meterlink/tools/uart485_rate_test.py --port COM8 --expected-device ml-b81f3fc62e74 --out <本机目录> --cellular` 会确认板卡身份，逐档测试读取频率，留出25%周期余量进行两分钟稳定性观察，再持续循环读取。每批结束后独立重算全部原始帧CRC；启用 `--cellular` 时，每批后再新读一帧，通过4G上传并独立订阅核对。`live.state.json`、`records.jsonl`、`batches.jsonl` 和 `cellular.jsonl` 分别保存状态、逐帧数据、速率统计和上传证据。创建输出目录的 `stop.request` 后，当前批次完成即停止。

ESP批次内采样频率、含日志下载的电脑有效吞吐、包含4G上传等待的整体吞吐需要分别统计。Modbus读取频率也不等于传感器内部测量刷新率；值未变化不能据此认定读取失败。

工具 `meterlink/tools/ml307_mqtt_test.py` 默认发送明确标注的通信测试nonce；增加 `--sensor --expected-device ml-b81f3fc62e74 --sensor-rx 18 --sensor-tx 17` 时，必须重新查询到CRC正确的真实Modbus响应才生成上传数据。无回复、异常响应或请求回显会中止数据上传，不使用旧值或占位0。`--sensor-wait` 可等待采集恢复。电脑仅订阅公共broker，实际MQTT发布通过ML307R；本工具是电脑协调的链路验收，不代表固件已脱离电脑自主上传。

2026-11-15新板17/18复测已读通：**ESP TX17 / RX18、9600/8N1、地址1、03、起始0、读2个寄存器，累计65/65正常应答**；相反方向TX18/RX17为0/5。完整原始日志、三次启动确认与备份见[本轮记录](../../../bench/results/20261115-new-pcb-uart17-18/20261115T095546Z/README.md)。本轮使用无PSRAM初始化的独立配置，构建命令为：

```bash
idf.py -B build_uart17_18_isolated \
  -D SDKCONFIG=build_uart17_18_isolated/sdkconfig \
  -D SDKCONFIG_DEFAULTS=profiles/uart17-18-isolated.defaults build
```

2026-11-12，现成开发板接独立TTL–RS485模块，GPIO19/20配置已实际读通：
**ESP RX19 / TX20，9600 8N1，地址1，03，起始0，读取2个寄存器**。
最终确认三组合计40/40正常应答（Windows 35次、WSL 5次），无回显、异常或UART错误。
此前该轮48次无应答的A/B连接前提已由用户更正为未接线，不能当作模块故障证据。
本结果仅对应当前独立模块组合，详见[测试及有效配置](../../../bench/results/20261112-standalone-19-20/README.md)。

自焊板 GPIO19/20 对照配置：保留默认 GPIO17/18 配置，通过单独的构建目录加载
`profiles/uart19-20.defaults`；测试命令为 `PROBE 19 20 9600 1 3 0 10`。
这会临时替换网络镜像，用来比较无 Wi-Fi、无 NVS 的同步接收方式；测试后恢复原上传镜像。
使用 19/20 时，在 RCC 临界区内按需启用并复位 USB Serial/JTAG 寄存器模块，
再关闭其 PHY pads，确保关闭状态可读回；原生 USB 控制台不可用于此接线。
`UART485_IO` 记录内部回环、USB 模块先前状态和 pad 读值是否有效，随后打印 GPIO 路由。
USB 时钟关闭时读取到的 pad 位不能用来判断引脚是否仍被 USB 占用；
GPIO dump 的 `RESERVED` 也可能来自 UART 驱动对 TX 引脚的正常预留。

```bash
idf.py -B build_uart19_20 -D SDKCONFIG=build_uart19_20/sdkconfig \
  -D 'COMPONENTS=main;esp_psram' \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;profiles/uart19-20.defaults' build
```

ESP-IDF 5.5.1 C 固件，目标为 ESP32-S3-WROOM-1-N16R8。复用项目已有的
`bench_modbus.c` 校验器，仅允许 Modbus RTU 功能 03/04，读取两个寄存器。
应用不初始化 NVS、Wi-Fi 或 4G；分区布局沿用上级工程。

实测有效配置：ESP32 TX=GPIO17、RX=GPIO18，9600/8N1，地址 1，功能 03，
起始地址 0。模块 TX/RX 的标注可能使用连接端视角，以实测方向为准。

构建：

```bash
source /home/zss/workspace/repo_governance_work/archive_esp32/esp/esp-idf/export.sh
cd meterlink/electric_harmony/diagnostics/uart485_probe
idf.py -D 'COMPONENTS=main;esp_psram' build
```

开机等待 UART0 115200 控制台命令，不自动轮询。命令参数依次为 ESP32 接收引脚、
发送引脚、波特率、从站、功能码、起始寄存器、尝试次数（1–30）：

```text
PROBE 18 17 9600 1 3 0 10
```

每次请求打印 `UART485_RESULT` 原始数据、CRC 结果、两个原始寄存器、
发送状态、回显与 UART 错误计数，结束打印 `UART485_SUMMARY`。
接收超时 1.2 秒，请求间隔至少 300 毫秒。原始寄存器的单位、顺序、符号和倍率
需厂家寄存器表确认。一次有效响应证明链路能够处理读请求，不代表长期稳定性或测量精度已验证。
