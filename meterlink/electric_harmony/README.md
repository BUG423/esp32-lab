# ESP32-S3-N16R8 适配工程

**2026-11-11 更新：已取得公开 PHM 开发指南、组件源码和 OpenHarmony 4.0 测试源，并以果云开发板继续预检。** 公开路线为 OpenHarmony mini 基线加电鸿组件；不再把“先申请指定 SDK”作为开展开源研发预检的前置条件。当前果云板 `28:84:85:8a:55:d8` 留在独立接口预检固件 `diagnostics/oh_api_preflight` 0.1.1，完整执行 16 个上游 UART/GPIO 调用覆盖用例和 12 个项目返回值契约检查；Windows 原生和重连后的 WSL 均采集通过。原生 S3 OpenHarmony/PHM 和全套 XTS 尚未完成，见[本轮进展](certification/progress-20261111.md)与[公开来源](vendor/sources-20261111/README.md)。下文 0.2.8 指原研发主工程基线。

**2026-11-10 已在现成开发板补做跨 EN 复位持久化实测，并通过 Windows COM8 烧录 0.2.8。** 芯片为 ESP32-S3、MAC 28:84:85:8a:55:d8，16 MiB Flash、8 MiB PSRAM。0.2.7 的五轮复位计数精确递增，但伴随六次原生 Flash 写后校验失败，均由有界恢复继续运行；串口和 MQTT 报告完全匹配。最新结果见 [2026-11-10 进展](certification/progress-20261110.md)。现成板未连接 RS485、红外和 ML307R，不能把本次结果当外设实测或电鸿认证。

**电鸿适配和存储可靠性仍未验收。** 此前同次启动内的 `COUNTERTEST` 完成 1024/1024 次精确回读；本轮 0.2.7 与 0.2.8 各完成五轮 EN 复位持久化，但仍观察到原生 NVS 写后校验失败并由重试恢复。Flash/NVS 根因尚未闭环。当前实机证据见[2026-11-10 预检](certification/preflight-result-20261110.json)。

已按官方适配指南建立[认证准备包](certification/README.md)。最新研发基线为 0.2.8：修正 Flash 诊断槽复用后输出旧复查缓存的问题，14 项验证器/日志回归测试通过。NVS 后端继续使用 0.2.7 的有界恢复逻辑，此前已有 19 组共 83 个主机故障场景通过。这些结果属于 ESP-IDF 研发证据，不能代表 PHM/XTS、物理 Flash 可靠性或正式认证通过。

本工程先在现成开发板上建立可烧录、可测量的板级移植基础：真实 ESP-IDF/FreeRTOS 后端、真实 OpenHarmony 3.2 UART/GPIO 公共接口实现、Flash/PSRAM/任务/存储/协议自检，以及串口与 EMQX 的独立对照。官方电鸿 PHM SDK 尚未集成，运行报告始终写出 `official_phm_backend=false`。本工程的构建、自检和 MQTT 测试不代表电鸿系统已运行或认证通过。

本次现成开发板身份为 `ESP32-S3-WROOM-1-N16R8`，MAC `28:84:85:8a:55:d8`。2026-11-10 通过 Windows `COM8` 访问，WSL 没有直通串口；昨日曾通过 `usbipd-win` 映射为 `/dev/ttyUSB0`，更早也曾使用 COM9。USB 附加和 esptool 操作可能触发复位，串口号可能变化，应核对 MAC 后再烧录。自焊板和 4G 实验属于另一路开发。

## 已实现的代码

| 层 | 实现与边界 |
| --- | --- |
| `components/ml_port` | 自有 C 接口，后端使用真正的 FreeRTOS 任务/互斥量、ESP 单调时钟、独立 NVS u32/诊断 blob 访问和 PSRAM；NVS 恢复是有界且不主动擦除的缓解措施 |
| `components/ml_iot_hal` | 直接包含官方 `OpenHarmony-v3.2-Release` 的 `iot_uart.h`、`iot_gpio.h`、`iot_errno.h`，实现其 UART/GPIO 接口；此组件仍运行在 ESP-IDF 上 |
| `main/selftest.c` | 九项设备运行自检；没有连接传感器的自检不会产生温湿度或电量读数 |
| `main/network.c` | 已授权的 Wi-Fi 默认配置、IP 就绪后连接 MQTT、断线重连、32 KiB 发送队列上限、60 秒待发过期时间、QoS 1 心跳 |
| `main/main.c` | 开机自检、115200 UART0 命令、10 秒状态心跳；声明外部 RS485/红外/4G 尚未在本板验证 |
| `tools/verify_port.py` | 读取本板 `INFO/SELFTEST`；可独立订阅 EMQX，对照相同 `device_id/boot_id/seq` 的完整 JSON；电脑不发布测试数据 |

复用的实际协议组件位于 `../firmware/components/meter_protocol`，支持 Modbus RTU 编码/CRC 和 DL/T 645 编码/解析。自检使用已知向量，不等于实物电表通信测试。原有 USB Host 实验项目保留在 `../usb485_wifi_host`；当前适配镜像未启用 USB 转串口 Host 驱动。

## 构建和烧录

在仓库根目录使用 ESP-IDF 5.5.1：

```bash
source /home/zss/workspace/repo_governance_work/archive_esp32/esp/esp-idf/export.sh
cd meterlink/electric_harmony
idf.py build
```

配置为 S3、16 MiB Quad Flash/DIO/40 MHz、8 MiB Octal PSRAM/40 MHz、UART0 控制台。默认 NVS 仍在 `0x9000`，PHY 仍在 `0xf000`，2 MiB app 位于 `0x10000`，应用专用 `eh_nvs` 位于 `0xf00000`、大小 24 KiB，独立诊断分区 `eh_scratch` 位于 `0xf10000`、大小 8 KiB，其余 Flash 暂未分配。尚未设置签名 OTA、Flash 加密或安全启动 eFuse。

回到仓库根目录，先核对芯片、MAC 和存储容量，再以 115200 波特率覆盖应用，无需备份：

```bash
python3 meterlink/tools/board_tool.py list
python3 meterlink/tools/board_tool.py info --port COM8 --flash-baud 115200
# 只有身份等于上文的现成开发板，才执行下一条。
python3 meterlink/tools/board_tool.py flash --port COM8 --flash-baud 115200 \
  --build meterlink/electric_harmony/build
```

WSL 未直通串口时，工具使用此前已安装的 Windows 独立 Python 访问 COM 口。不需要把正在使用的另一个端口重新映射或断开。

## 自检和串口/MQTT 对照

```bash
python3 meterlink/electric_harmony/tools/verify_port.py \
  --port COM8 --expected-device ml-2884858a55d8 --reset --mqtt \
  --output meterlink/electric_harmony/results/runtime-verification.jsonl
```

串口命令为 `INFO`、`STATUS`、`SELFTEST`、`COUNTERTEST`、`KVTEST`、`BLOBTEST`、`FLASHTEST`、`HELP`，每行一个命令。`SELFTEST` 重跑以下九项：

1. 检查芯片实际检测到的 Flash 为 16 MiB。
2. 检查已初始化 PSRAM 为 8 MiB。
3. 在 PSRAM 分配 256 KiB，写入和逐字读取伪随机模式。
4. 使用单调时钟测量至少 25 ms 的任务延时。
5. 在专用分区 `eh_nvs` 的命名空间 `eh_port` 使用 `nvs_set_u32` 提交计数，关闭并重开，以 `nvs_get_u32` 读取核对；报告明确 `nvs_test_type=u32`。
6. 两个 FreeRTOS 工作任务在同一互斥量保护下完成共 20000 次计数。
7. 检查已知 Modbus RTU 请求向量。
8. 检查已知 DL/T 645-2007 请求向量。
9. 检查真实 IoT HAL 对非法端口、未授权引脚、USB/存储保护脚和空参数的拒绝行为；该项不发 UART 数据，也不驱动 GPIO。

`persisted_previous_run` 表示本次自检读取到了上次已提交计数，可能是同一次开机内的上次自检。证明跨复位持久性时，应比较两次复位前后的 `boot_id` 和 `persistent_runs`，不能只看该布尔值。

`--repeat 20` 会顺序执行二十次实际 `SELFTEST`，逐次验证全部项目，并保存每次报告。重复运行上面的复位命令可比较重启前后计数；验证器同时检查复位后网络就绪，最后一轮完整 JSON 必须经 MQTT 到达电脑。

`COUNTERTEST` 对单独的 `stress_u32` 进行 1024 次写入、commit、关闭、重开、读回及精确数值核对，用于跨越 NVS 页面和回收边界。`KVTEST` 和 `BLOBTEST` 是手动诊断，默认不执行，不计入九项验收；它们现在也使用有界重试，但不能据此宣称存储可靠性已通过。

正常 commit 后的跨 EN 复位验证使用新工具（先核对板卡，测试会复位并更新专用自检计数）：

```bash
meterlink/.venv/bin/python meterlink/electric_harmony/tools/verify_persistence.py \
  --port COM8 --expected-device ml-2884858a55d8 --cycles 5 \
  --output meterlink/electric_harmony/results/reset-persistence-new-run.json
```

工具保存新的 JSON 和相邻 `.serial.log`，拒绝覆盖旧证据；每轮检查新启动标识、精确递增的 u32 及九项自检。原生错误和恢复次数保留，`passed_with_recovery` 只表示本轮计数验证成功。EN 复位不等于写入中断电测试。0.2.7 的成功写入后可能附带旧 `ML_FLASH_RECHECK` 数据，0.2.8 已清空复用记录；旧日志应按[本轮说明](certification/progress-20261110.md)解释。

验证器与生产 Flash 诊断代码的主机回归命令：

```bash
meterlink/.venv/bin/python -m unittest discover \
  -s meterlink/electric_harmony/tests -p 'test_*.py' -v
```

状态主题：`meterlink/eh-port/ml-2884858a55d8/status`，服务器 `broker.emqx.io:1883`。验证器等待自己的订阅成功后才发送自检命令，忽略 retained 消息，并要求经 MQTT 收到的自检 JSON 与串口完全相同。报告中 `meter_reading_valid=false`、`sensor_reading_valid=false`，不会把状态心跳当作采集数据。

NVS 初始化错误时输出错误，不主动擦除分区；SDK 内部恢复可能丢弃损坏条目，因此不保证所有数据保留。存储 API 由单一任务顺序调用，恢复可能使外部持有的同分区句柄失效，不支持与裸 NVS 访问并发使用。PSRAM 初始化或内存校验失败时不能将自检标为通过。公开 MQTT 链路用于当前台架测试。

本地故障注入直接编译同一份存储后端源码，运行命令为 `bash meterlink/electric_harmony/tests/run_nvs_host_tests.sh`（仓库根目录）。它使用 IDF API 替身和 ASan/UBSan，检查错误返回、重试次数、句柄释放、commit 重试和 blob 长度语义，不模拟真实 Flash 电气故障或掉电恢复。

通用 blob 曾有真实的未解决问题：在默认分区和事先全为 `0xff` 的独立分区都出现过 `nvs_set_blob/commit` 返回成功、重开后 `nvs_get_blob=ESP_FAIL`。当前读写已经纳入与 u32 相同的有界重试，但这只是缓解措施；5.5.2 完整 NVS 组件的本地 A/B 仍复现，不能归类成旧分区、空间不足或已确认的 SDK 普遍缺陷。原始快照显示：首次更新后，`get_blob` 调用之前已有新版本索引，却没有处于 Written 状态的对应数据条目；随后触发 `nvs_storage.cpp:692` 的长度检查。详细日志为 `results/20261104/com9-nvs-raw-before-read.log`，原诊断镜像保存在 `results/20261104/artifacts/nvs-raw-0.1.0`。

0.2.0 为计数提供独立的 `ml_port_counter_read/write`，直接调用 u32 API；没有在 blob 接口里按长度偷偷改存储类型。**u32 也在启动自检中失败，当前不能把它作为可靠替代方案。** 同一启动内 1024 次提交/关闭/重开/读回通过，不能证明启动和跨复位可靠。`boot_selftest_failures` 保留启动结果，后续手动自检通过也不能覆盖它；严格验证器拒绝启动有失败的报告。

0.2.1 启用真实 Flash 写后校验，并保存独立的写前源数据、写后源数据及立即 Flash 回读。`com9-full-boot-strict.jsonl` 记录了启动 `e6b53ef6` 的失败：源数据位于内部 RAM、4 字节对齐、写前后相同，但实际 Flash 的最后一字重复前一个字，`nvs_set_u32` 返回 `ESP_FAIL`。随后独立 esptool 分别读取同一原始地址的 32 字节和尾部 4 字节，均得到该错误内容（`com9-failed-u32-rom-read32.log`、`com9-failed-u32-rom-read4.log`）。这次尚未记录写前目标 Flash 内容，仍需排除复用已有脏条目；不能据此宣布新的 program 操作写坏、硬件损坏或 SDK 普遍缺陷。0.2.2 加入写前 Flash 镜像与失败时重复独立读取，作为下一步控制。

0.2.2 的 `com9-preimage-before-clean.log` 已取得关键对照：启动 `3c9a8220` 的新目标 `0xf055a0` 写前 32 字节全部为 `0xff`，源前后正确且不变，写后最后一字仍错误重复前一字。连续三次整体 32 字节和独立尾部 4 字节读取结果一致，因此该次可排除复用既有脏条目。镜像和 ELF 归档于 `artifacts/preimage-0.2.2`。最终根因仍未确认。

0.2.3 的手动 `FLASHTEST` 使用独立 `eh_scratch`，以 16 字节对齐的静态内部 DRAM 源、每个 word 不同的 32 字节模式，分别调用 `esp_partition_write` 和 `esp_flash_write`，核对完整回读与单独尾部 4 字节。每次只选已确认全为 `0xff` 的新目标，不自动擦除或复用。添加分区前已实际读取该区域并核验全为 `0xff`（`scratch-original-region.json`）。运行期直接写入通过也不能排除启动阶段的底层异常；它与真实 NVS 和跨复位测试分别记录。

0.2.4 保持 NVS 首次写入顺序，只增加芯片 `program_page` 层的 IRAM/DRAM 源快照；缓存关闭期间不分配、不打印、不调用库 copy，保留原回调参数与返回值。实际失败记录在 `com9-chip-source-0.2.4.jsonl`：目标写前全 `0xff`，上层源和芯片临时源前后都正确且相同，芯片原回调返回 `ESP_OK`，但实际 Flash 仅前 12 字节写出，剩余内容仍为 `0xff`；底层写后校验返回 `ESP_FAIL`。这一次已排除进入 `program_page` 前的临时 copy 损坏，仍需定位其内部主机/FIFO/实际 program 路径（结构化证据 `nvs-chip-layer-evidence-0.2.4.json`）。

0.2.5 的 host 观测进一步显示：上层源、芯片临时源、host 源以及回调刚返回时的 MSPI FIFO 都正确，但实际 Flash 仍错误。实烧 Flash 20 MHz（PSRAM 保持 40 MHz）和禁用 PSRAM（Flash 保持 40 MHz）分别复现，不能将降速或禁用 PSRAM 当作修复。频率对照为 `flash-frequency-ab-controls.json`；完整日志保留在 `com9-host-fifo-0.2.5-40m.jsonl`、`com9-host-fifo-0.2.5-20m.jsonl`、`com9-host-fifo-0.2.5-no-psram.log`。

0.2.6 增加默认关闭的 `-DEH_USE_USER_PAGE_PROGRAM=ON` 诊断候选，使用 host USER CMD02 发送明确的 24 位地址和长度，原 generic WREN、前后 wait-idle 和真正的写后校验不变；不改共享 SDK、不自动重试。候选覆盖默认 Flash 的合法 1～64 字节 page-program，包括 NVS 4 字节状态更新；禁用捕获日志不会停用已安装的候选路径。安装拒绝不支持的 OPI/DTR、加密、自动 suspend/resume 和超过 16 MiB 配置。运行报告区分请求与实际安装状态，`ML_USER_PP` 另输出真正调用次数、错误及回退次数；仅编译选项为 ON 不能证明候选实际运行。

0.2.6 的首次实测候选也失败：`install=ESP_OK`，真实 USER 调用 1 次、命令返回错误 0、回退 0，但全为 `0xff` 的新目标只有前 16 字节写出，后 16 字节仍为 `0xff`，原生写后校验返回 `ESP_FAIL`。源及 FIFO 快照保持正确（`com9-user-pp-0.2.6-initial.jsonl`）。因此不能把 USER 候选作为已确认的修复，没有继续重复同类压力或把旧 1024 次成功算作当前镜像通过。根因仍未确定，没有证实硬件故障或 SDK 普遍缺陷。

独立的官方最小例控制保留了 ESP-IDF v5.5.1 原样 main 和两层 CMake，没有本工程 wrap/probe/HAL，开启原生 VERIFY，固定 Flash 40 MHz、实际 8 MiB PSRAM/40 MHz。新 NVS 区 `0xf20000/24 KiB` 在烧录前逐字读取确认全为 `0xff`。首次启动在 `nvs_open("storage", NVS_READWRITE)` 就返回 `ESP_FAIL`，原生 VERIFY 输出 expected `0xb9ba2d84`、readback `0xffffffff`；仅一次后续显式复位则完成固定 42、字符串、删除、commit、close 的全部步骤。它不在重写前读取旧值，也不在 commit 后重开，因此后一次成功不能证明跨启动持久性。SDK 错误日志使用 `verify_address + r` 打印 word 索引，不能当成已独立读取的错误字节地址。完整双向结果在 `official-nvs-control-results.json`；复现包为 `official-nvs-repro.tar.gz`，SHA256 `e9cc6f937fe8fc10d717eacdfa2cdb36fd3a5c97d45148dfab110afa924df4f7`，边界说明见 `official-nvs-repro-notes.md`。

0.2.6 当时的诊断 app 大小 973856 字节，SHA256 为 `cc37c09bb65ddec1b989281dbfe5391d469e507cad3c27fea3a99a89f3bd66b6`，确切镜像、ELF、分区及 manifest 在 `results/20261104/artifacts/user-pp-0.2.6`。官方例测试结束后，逐一检查原始 SHA256，并对恢复后的 bootloader、分区表、app 全部执行 esptool 完整 digest verify（`com9-restore-exact-0.2.6-hashes.json`）。恢复的完整启动在 `com9-restored-0.2.6-full-boot.log`，本次九项通过及独立 MQTT 完整对照在 `com9-restored-status-serial-mqtt.json`；`firmware_acceptance_passed` 仍为 false。此前 `com9-final-failed-status-serial-mqtt.json` 保留当时真实失败的传输证据。默认工程候选开关仍为 OFF，留板来自显式启用的 `build_user_pp`。后台 Windows MQTT 订阅 PID 9820 保留，日志为 `com9-mqtt-monitor.log` 和 `com9-mqtt-live.jsonl`；没有长期占用 COM9。

报告始终保留 `generic_blob_storage_verified=false` 和 `generic_blob_status=known_failure_under_investigation`。默认使用原安装的 IDF 5.5.1 NVS；`-DEH_USE_IDF_552_NVS=ON` 仅用于重现已记录的 A/B。`com9-u32-runtime.jsonl`、`com9-verified-u32-runtime.jsonl` 和新的完整启动日志保留成功与失败，整体存储验收尚未通过。

专用 `eh_nvs` 使用 `nvs_flash_init_partition/nvs_open_from_partition`。其位置在修改前已实际读出并确认连续 24 KiB 全为 `0xff`，没有清除默认 NVS 或其他旧数据。

## 真实 IoT HAL 的使用方式

本工程编译使用的原始头文件位于 `vendor/sources-20261104/openharmony-reference/iothardware_peripheral/interfaces/inner_api`，固定官方提交 `8377f3d107e1d247b48be5e494253a6a5d0ed26d`。头文件保持原样，来源、许可和每文件 SHA256 见 `vendor/sources-20261104/source-manifest.json`。

板级扩展 `ml_iot_hal_configure_uart()` 和 `ml_iot_hal_allow_gpio()` 是本项目接口，用于显式确认连接后再使用公共 IoT API。例如拟迁移用户的 ML307R UART 引脚时：

```c
#include "ml_iot_hal.h"
#include "iot_errno.h"

/* ESP TX GPIO12 -> 模块 RX；ESP RX GPIO11 <- 模块 TX。 */
bool mapped = ml_iot_hal_configure_uart(1, 12, 11);
IotUartAttribute attr = {
    .baudRate = 115200,
    .dataBits = IOT_UART_DATA_BIT_8,
    .stopBits = IOT_UART_STOP_BIT_1,
    .parity = IOT_UART_PARITY_NONE,
    .rxBlock = IOT_UART_BLOCK_STATE_NONE_BLOCK,
    .txBlock = IOT_UART_BLOCK_STATE_BLOCK,
};
if (mapped && IoTUartInit(1, &attr) == IOT_SUCCESS) {
    /* Read/Write 成功返回实际字节数，失败返回 -1。 */
    static const unsigned char at[] = "AT\r\n";
    int sent = IoTUartWrite(1, at, sizeof(at) - 1);
    (void)sent;
}
```

上述代码展示映射和接口契约，不是当前启动时自动运行的 4G 测试。RS485 可另映射 UART2 TX17/RX18；方向控制由具体收发器硬件另行处理。`RX/TX` 始终以 ESP32 方向命名。

保护策略：UART0 留给日志和下载桥；GPIO19/20 留给 USB；GPIO26～37 不用于 N16R8 外设；GPIO0/3 和 GPIO39～46 在本工程保留，避免启动、调试和控制台冲突。该策略是本工程保守配置，不表示被保留 GPIO 都是芯片上不可使用的脚。所有新配置默认未授权，互相重叠的 GPIO/UART 映射会被拒绝。没有配置 RTS/CTS，因此请求硬件流控返回失败。

每个 UART 的配置、初始化、读写和关闭由同一拥有者任务顺序完成，关闭前先结束在途 I/O。GPIO 配置也由一个拥有者任务负责。中断回调在 ISR 中执行，只调用允许的 ISR 操作；参数在注销完成前保持有效。此版本没有提供并发销毁驱动的引用保护。

## 从公开 BSP 到本板的迁移对照

| 核查点 | 公开参考源码的事实 | 当前 S3-N16R8 工程处理 |
| --- | --- | --- |
| 产品配置 | vendor `niobeu4/config.json` 的 `product_name=iotlink`，board 是 `niobeu4`，OpenHarmony 3.2/LiteOS-M | 独立 IDF 基线，不把 `iotlink` 名称当作 S3 硬件匹配证据 |
| CPU/工具链 | 板配置为 `esp32u4`、`xtensa-esp32-elf-gcc`、`-DESP32`，目标 ESP32U4WDH | 实际构建目标 `esp32s3`，使用匹配 S3 的启动、ROM、链接和驱动；不复用经典 ESP32 的二进制库 |
| UART 引脚 | 参考 `hal_iot_uart.c` 所有 UART 都硬编码 TX4/RX5 | 每路独立映射并检测复用冲突，UART0 保留控制台 |
| UART 契约 | 原头规定 Read/Write 返回字节数；旧 BSP 返回 0，部分读取循环还存在累计值处理问题 | 实际返回字节数；非阻塞读可以返回 0，非阻塞发送显式返回 FIFO 容纳的部分长度 |
| GPIO 中断 | 原实现注销时卸载共享 ISR service，mask 处理不完整 | 只移除本引脚 handler；保存 mask 状态，支持 mask/unmask，保留共享 ISR service |
| 内存 | 公开经典 ESP32 BSP 的配置不能直接证明 N16R8 兼容 | 16 MiB Flash、8 MiB Octal PSRAM 单独配置并由目标自检 |
| OS/时间/存储 | 官方 PHM SDK 的具体版本和接口尚未取得 | 通过自有 `ml_port` 使用真实 IDF API；待实际 SDK 接口明确后替换后端，不重定义官方时间/内核接口 |
| 安全与测试 | 公开 OpenHarmony 源码不等于电鸿下发 SDK 或 XTS 包 | 来源与结果分开记录，保留官方 SDK、PHM 运行和认证验证任务 |

详细资料核查见 `../docs/electric-harmony-sdk-source-audit-20261104.md`。公开源码快照只作溯源和接口依据，没有把 ESP32U4WDH 启动镜像烧到 S3 上。

## 验证记录

`results/20261104` 保存实际构建日志、镜像 SHA256、串口芯片身份、烧录和运行结果。`verifier-negative-checks.json` 使用明确标记的模拟主机数据，验证错误板卡、虚假 PHM 标志、虚假读数、错误容量和失败自检会被拒绝；不是实物测试日志。

独立运行真实 HAL 源码的主机边界测试：

```bash
bash meterlink/electric_harmony/tests/run_iot_hal_host_tests.sh
```

该测试通过 IDF doubles 检查部分收发、非阻塞返回、错误清理、管脚所有权和 GPIO IRQ mask/unmask，启用 AddressSanitizer/UndefinedBehaviorSanitizer。它不能替代实物 UART/GPIO 收发。协议、Flash 队列掉电恢复和 4G 响应解析的现有主机测试继续使用 `meterlink/tests/run_host_tests.sh`。
