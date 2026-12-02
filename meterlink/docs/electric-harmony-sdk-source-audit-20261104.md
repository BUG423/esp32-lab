# 电鸿 SDK 来源核查与 ESP32-S3 移植差异（2026-11-04）

此次取得了官方适配指南、官方设备清单以及真实 OpenHarmony 公开参考源码。尚未取得数研院发放的指定电鸿 SDK，因而没有可诚实标记为“已编译运行的电鸿 ESP32-S3 固件”的产物。当前 ESP-IDF 板级验证和协议组件开发可以继续，产物身份必须分别记录。

## 官方资料与可以确认的结论

资料来自[南网数研院电鸿官网](https://nwsyy.csg.cn/product/dhwl/index.html)，本次访问返回 HTTP 200。以下页码均为 PDF 阅读器的物理页码。

| 官方文件 | 页码 | 原文或可核实的内容 | 对本项目的作用 |
| --- | --- | --- | --- |
| [适配指南（2025-04）](../electric_harmony/vendor/sources-20261104/adaptation-guide-202504.pdf) | 37 | “请从数研院获取指定电鸿物联操作系统系统SDK 软件包。” | 公开 OpenHarmony 仓库不能替代指定 SDK 的发行身份 |
| 同上 | 39 | PHM、ESP32-S3FN8、乐鑫、Wi-Fi + BLE，产品 `openvalley/iotlink` | S3 系列在官方参考范围内；实际 BSP、内存与板级外设仍需核对 |
| 同上 | 54 | “另外，电鸿SDK 已做闭源处理，请勿修改SDK 的源码。” | 适配优先放在供应商板级、HAL、应用目录；遵循指定包可修改边界 |
| 同上 | 55 | ESP 平台三个 PowerHarmony Gitee 链接；“目前电鸿暂未强制要求使用和适配hdf 驱动” | 无需为了形式强塞 HDF；按实际驱动接口与认证要求选用 |
| [适配清单（2025-10）](../electric_harmony/vendor/sources-20261104/adapted-devices-202510.pdf) | 93、101 | 第二节“应用上线阶段”；第 88 项 UMNT-01 微核集中器，广东九联开鸿，乐鑫/ESP32-S3R8 | R8 系列有应用上线参考，不能推导我们的产品已获认证 |
| 同上 | 182、199、200 | 第三节“基础适配阶段”；第 187 项 UMNT-01、第 191 项 UMNT-02，ESP32-S3R8 | 同芯片系列的基础适配案例；这两项不属于第一节测试认证清单 |

原始网页、PDF、提取文本以及 SHA256 在 [sources-20261104](../electric_harmony/vendor/sources-20261104/)；[source-manifest.json](../electric_harmony/vendor/sources-20261104/source-manifest.json) 记录来源、提交版本、HTTP 结果和逐文件校验值。官方资料的公开下载不等于授予其软件再发行许可。

## 取得的真实参考源码

指南第 55 页指向：

- <https://gitee.com/PowerHarmony/device_board_openvalley/tree/master/niobeu4>
- <https://gitee.com/PowerHarmony/vendor_openvalley>
- <https://gitee.com/PowerHarmony/device_soc_esp/tree/master/esp32>

本次对上述入口、raw 文件、Gitee API 分别核查：返回 404、405 或 Git 未授权；未成功下载指定 PowerHarmony 仓库。这只能证明本次匿名访问不可用，不能证明仓库已经删除或所有持有账号均无权访问。一次等待交互认证的 Git 进程已结束，没有持续挂起下载。

随后从 OpenHarmony 官方 GitHub 取得同名上游参考源码：

| 仓库 | 精确提交 SHA | 本地快照 |
| --- | --- | --- |
| [device_board_openvalley](https://github.com/openharmony/device_board_openvalley) | `dd99cf0daa79c195d3a06e344aa29cd69b60cfbd` | [板级与 HAL](../electric_harmony/vendor/sources-20261104/openharmony-reference/device_board_openvalley/) |
| [vendor_openvalley](https://github.com/openharmony/vendor_openvalley) | `fb105e6c10906c2ef15a7444cc642c9433a17e40` | [产品与应用](../electric_harmony/vendor/sources-20261104/openharmony-reference/vendor_openvalley/) |
| [device_soc_esp](https://github.com/openharmony/device_soc_esp) | `909541150cd4f03f564c244b565a9dba813c3fab` | [SoC 构建、配置、OSAL 与链接脚本摘录](../electric_harmony/vendor/sources-20261104/openharmony-reference/device_soc_esp/) |
| [iothardware_peripheral](https://github.com/openharmony/iothardware_peripheral/tree/OpenHarmony-v3.2-Release) | `8377f3d107e1d247b48be5e494253a6a5d0ed26d`，tag `OpenHarmony-v3.2-Release` | [未修改的官方 IoT HAL 接口头](../electric_harmony/vendor/sources-20261104/openharmony-reference/iothardware_peripheral/interfaces/inner_api/) |

板级、vendor 快照省略了 `figures` 图片；SoC 快照是选定文件，不含全部驱动和静态库。因此快照适合审查和移植参考，本身不是可独立构建的完整发行包。根目录 LICENSE、EULA、NOTICE 及各文件版权头均保留。多数源文件为 Apache-2.0，部分内核或 OSAL 文件有自己的许可证；上游 README 标注的无线二进制库另受 EULA 约束，不能将整个 SDK 一概描述为 Apache-2.0。

## 为什么公开 iotlink 参考不能直接烧入 S3

实际文件给出的配置与官方指南中 S3 发行版不同：

| 项目 | 公开参考的实际值 | 我们的 ESP32-S3-WROOM-1-N16R8 适配动作 |
| --- | --- | --- |
| 产品和板名 | `vendor_openvalley/niobeu4/config.json`：`product_name=iotlink`、`board=niobeu4`、`OpenHarmony 3.2`、`liteos_m` | 产品名相同不代表 BSP 相同；核对指定 SDK 对应产品的 SoC 与板级来源 |
| CPU 与工具链 | `config.gni`：`board=esp32u4`、`xtensa-esp32-elf-gcc`、`-DESP32` | 使用适配发行版指定的 S3 工具链和 Xtensa LX7 上下文；不能沿用经典 ESP32 LX6 目标 |
| 驱动目标 | `components/sdkconfig.gni`：`CONFIG_IDF_TARGET="esp32"` | 必须切换完整的 S3 SoC、HAL、ROM、eFuse、引导目标，不能只改宏 |
| 底层基线 | README：从 ESP-IDF release/v4.3 组件删减、修改、适配；NOTICE 标注 4.3.1 | 审查所发电鸿包的真实 IDF/芯片驱动版本，不把当前 IDF 5.x 文件直接混入旧基线 |
| Flash | `CONFIG_ESPTOOLPY_FLASHSIZE="4MB"`、DIO、single-app | 验证 16 MB Flash 探测与引导配置，重新生成应用、OTA、NVS、本地缓存分区 |
| PSRAM | 经典 ESP32 配置未启用 SPIRAM | N16R8 需要相符的 8 MB PSRAM 总线配置；先完成存取与压力验证，再把缓存放入 PSRAM |
| 链接与 ROM | `target/BUILD.gn` 指向 `esp32_out.ld`、`esp32.project.ld`、`esp32.peripherals.ld`、经典 ESP32 ROM 脚本 | 换成指定 SDK 对应 S3 内存布局与 ROM 符号，检查 IRAM/DRAM、启动与中断入口 |
| OS 适配 | `osal/liteos_m.c`、Xtensa 汇编、`LOS_Start()` | 保留真实 LiteOS-M 启动和调度路径，验证中断、tick、锁、队列、超时；IDF FreeRTOS 包装层不能冒充替代品 |
| 无线库 | 文档描述经典 ESP32 `.a` 库 | 获取并核对 S3 对应的合法分发库、ABI 与 OS 适配接口 |
| UART | `hal_iot_uart.c` 固定 `TXD_PIN=GPIO4`、`RXD_PIN=GPIO5` | 按板级配置分配各 UART；4G 的 ESP TX=12、RX=11；下载控制台独立 |
| USB | 公开经典 ESP32 板级不代表 S3 USB Host 实现 | 本项目 GPIO19=D−、GPIO20=D+ 分配给 USB Host 时，控制台采用独立 UART 下载桥；USB 转 485 需要 Host 与对应 USB 串口驱动 |

S3 与经典 ESP32 都使用 Xtensa 并不等于可共享所有二进制、寄存器、ROM 地址、外设驱动和板级引导文件。相同 S3-N16R8 模组的现成板和自焊板可以共享多数 SoC 与应用代码，但供电、引脚、USB 模式、复位与外设使能仍必须由独立板级配置描述。

## 可以复用的接口与需要避免的直接复制

可参考 `niobeu4/liteos_m/target/src/target_startup.c` 的 `OHOS_SystemInit()`、LiteOS 任务启动和弱应用入口；参考 `hals/iot_hardware/wifiiot_lite` 的 UART/GPIO/I2C HAL 结构，以及 `vendor/niobeu4/hals/utils/sys_param` 的设备参数接口。

UART 参考源存在可见问题，不能原样用于长期运行：

- `id > UART_NUM_MAX` 没有拒绝等于数组长度的索引。
- 所有 UART 都被 `uart_set_pin()` 指定到同一对 GPIO4/5。
- `IoTUartRead()` 用累计接收数更新本轮剩余长度，零字节非阻塞读取可能空转；错误返回与“读取字节数”的契约也需统一。
- 初始化多项返回值用相加判断，失败后的驱动清理和状态恢复不完整；Deinit 未将状态恢复为未打开。

这些是公开参考的代码审查发现，不是对我们设备产生故障原因的实测结论。实际工作代码应使用已验证的有界读写、逐步错误处理和板级引脚表。

`iothardware_peripheral` 的原始接口位于 `interfaces/inner_api`。`iot_uart.h` 明确要求 Read/Write 成功返回实际字节数、失败返回 `-1`；`IoTUartInit`、Deinit 和流控配置返回成功/失败状态。适配实现直接包含这些原始头文件，不能重新声明相似但不同的函数签名，也不能照抄参考 HAL 的状态返回错误。该公开接口版本仍须与指定电鸿包携带的头文件最终比对。

## 当前可继续完成的交付与真实运行验收

当前可以独立推进 N16R8 板级描述、Flash/PSRAM/NVS 验证、Modbus/DLT645 无 OS 协议核心、串口/USB 传输边界、MQTT 消息结构，以及真实接口错误处理。构建记录明确标为 ESP-IDF 验证固件。

指定电鸿包可用后，第一步不是直接覆盖在线自焊板，而是在单独开发板验证以下链路：

1. 识别 SDK 发行身份、产品配置、S3 BSP、工具链和允许修改目录；保留包的校验值。
2. 在对应完整源码根目录执行 `hb set`，选择官方提供的 `openvalley/iotlink` 或经核实的后继产品，然后 `hb build -f`；记录真实编译日志和镜像哈希。当前参考快照不满足这一构建条件。
3. 验证 S3 原生启动、真实系统初始化、设备参数、NVS、内存、并发调度、看门狗和异常重启。
4. 通过板级 HAL 接入 UART 4G、USB Host RS485 和红外；重用协议组件，逐层验证真实数据与云端订阅一致。
5. 根据适配中心指定版本跑相应兼容性测试并保留报告；“编译成功”“能发 MQTT”分别只是功能证据，不能代替官方基础适配、应用上线或测试认证。

本次未访问、占用或重置任一串口，也未烧录开发板；不会干扰并行的 4G 重测。

## 本地指定 SDK 查找补查

按文件名及目录名只读检索了 `/mnt/c/Users/12646/Downloads` 和 workspace 已有相关目录。关键词包括 `PHM`、`PowerHarmony`、`电鸿`、`电力鸿蒙`、`iotlink`、`ESP32S3`/`ESP32-S3`、`SDK`、`OpenHarmony`、`HarmonyOS`；没有打开无关个人文件，也没有执行任何下载程序。

| 范围或候选 | 核查结果 |
| --- | --- |
| Windows Downloads | 目录存在，顶层 58 项，遍历 8 个目录；相关文件名、目录名关键词均无匹配 |
| `workspace/repo_governance_work` 相关目录 | 匹配主要来自已有 ESP-IDF S3 文件、仓库板级资料、本次参考快照和旧本地兼容实验；未找到指定电鸿 SDK 包 |
| `archive_esp32/esp/esp-idf` | `tools/cmake/version.cmake` 明确为 ESP-IDF 5.5.1，不能因含 S3 驱动而称为电鸿 SDK |
| `openharmony-certification/deliverables/openharmony_esp32_firmware_v1.0.0.zip` 及 `.tar.gz` | 仅查看归档目录，均为 7 项本地固件/烧录文件；没有 SDK 源码目录。仓库 README 明确该历史目录运行 ESP-IDF/FreeRTOS 本地 API 子集 |

搜索范围内未找到可核验发行身份的指定电鸿 SDK；这不是对电脑所有位置、云盘或未解压且无关键词归档的穷尽性结论。可复核记录见 [local-sdk-search-20261104.json](../electric_harmony/vendor/sources-20261104/local-sdk-search-20261104.json)。

## 新 IoT HAL 边界独立审查

静态审查对象为 `electric_harmony/components/ml_iot_hal/ml_iot_hal.c` 与其公开头。新实现直接引用原始 OpenHarmony 接口头，检查 `id >= UART_NUM_MAX`，拒绝 UART0 和保留内存/USB/下载引脚，拒绝 UART 与 GPIO 交叉占用，分别处理配置失败与清理，Read/Write 返回实际字节数，未映射 RTS/CTS 时明确失败。当前无接线的契约自检只检查拒绝无效调用，不能代表 UART 外部通信或 GPIO 中断硬件已验证。

已向实现智能体反馈一个使用边界：生命周期仅靠调用方串行管理，没有在途 I/O 引用保护；另一任务仍在阻塞 Read/Write 时不得 Deinit 同一 UART。`valid_port()` 检查不能阻止检查之后驱动被并发删除。GPIO 中断回调参数也必须保持有效至注销完成。此次为独立静态审查，没有执行外设 I/O 测试。

## NVS 启动计数异常的独立主机复现

实机观察到已有 `runs` blob 在重启后的更新失败，不能把同一启动周期内的 KVTEST 通过当成持久化已可靠。为减少反复烧录，新增 [nvs_host_repro](../tools/nvs_host_repro/)：使用未修改的 ESP-IDF **v5.5.1 / fcae32885b0296b32044cb99ecbdc50d98dddb83** NVS 源码，以及 SDK 官方 Linux partition mmap 仿真层，未连接任一串口。

每轮严格执行三个独立句柄：`READONLY → get_blob → close`、`READWRITE → set_blob → commit → close`、`READONLY → get_blob → close`。namespace 为 `eh_port`，key 为 `runs`，分区为 24 KiB，数据为递增的 4 字节计数。

| 主机试验 | 结果 | 证据 |
| --- | --- | --- |
| 同进程 100 次 NVS deinit/reinit，每次 21 轮 | 2,100 次更新、23,299 条断言通过 | [nvs-host-reinit-551.log](../electric_harmony/results/20261104/nvs-host-reinit-551.log) |
| 100 个独立进程共享同一初始全 FF 模拟 Flash，每进程 21 轮 | 计数从 0 到 2,100，跨进程连续性通过 | [nvs-host-process-551-fresh.json](../electric_harmony/results/20261104/nvs-host-process-551-fresh.json) |
| 将实机原 24 KiB NVS dump **复制**至模拟 Flash，再跑 100 个进程 | 另 2,100 次更新通过 | [nvs-host-process-551-original-dump.json](../electric_harmony/results/20261104/nvs-host-process-551-original-dump.json) |

dump 中 `runs` 初始已不存在，镜像回放不能还原失效前的瞬间。主机通过也不能证明 ESP32-S3 实机 Flash 驱动可靠，当前未复现普适 NVS 算法错误。

完整源码 SHA-256、编译版本、依赖和重现命令见 [nvs-host-repro-source-build-manifest.json](../electric_harmony/results/20261104/nvs-host-repro-source-build-manifest.json)。标准 Linux 构建需要 Ruby、libbsd 开发头文件和 Catch2；本机缺少的包仅下载并解包至 `/tmp`，没有安装到系统或修改全局 SDK。可在具备这些依赖的环境中进入测试目录后执行：

```sh
source "$IDF_PATH/export.sh"
idf.py --preview set-target linux
idf.py --preview build
./build/nvs_host_test.elf '[runs]' --reporter compact
python3 run_repro.py --binary ./build/nvs_host_test.elf --boots 100 --output fresh.json
```

5.5.1 的 `Page::findItem` 没有 `mFindItemIndex` 成员缓存；其 `cachedIndex` 是局部变量，`HashList::find` 只读。旧 blob 更新时 `eraseMultiPageBlob` 会扫描数据条目，扫描中的 `findItem` 若发现 header CRC 或 span 不一致，会调用 `eraseEntryAndSpan` 清理该条目。因此“新 BLOB_DATA 在 set 返回后未处于 Written 集合”仍需结合全状态位及新条目原始 header 定位；仅打印 Written 条目不足以区分错误清理、状态位异常或初写失败。

后续只读分析完整全状态 dump（SHA-256 `8a6717a347daf65256b9b9e6a1c253a04bcfe44fa8ff167fd5a79b9eab20ce68`）发现了更具体的异常。`0xf010a0` 的新 DATA chunk 为版本 128，实际子数据为 `02 00 00 00`，正确 data CRC 应为 `0x55f63774`，存储值却是 `0xffff0004`，恰好重复前一 word。该条目存储 header CRC `0x367dfa71`，与当前原始 header 重算值 `0x9ba75847` 不符；**只将 data CRC 改回正确值，header CRC 就恰好重新匹配 `0x367dfa71`**。旧 DATA 和前后两个 IDX 的 header CRC 均正确，旧 DATA 的 data CRC 也正确。

这说明新 header 的 CRC 与“data CRC 尚正确”的内容一致，之后尾部 word 才发生变化，更符合 CRC 计算后内存或写入路径改坏的线索；不能据此直接判定硬件故障。错误 header 被 `findItem` 清理可解释新 chunk 在 set 结束前消失。结果见 [nvs-allstates-crc-analysis.json](../electric_harmony/results/20261104/nvs-allstates-crc-analysis.json)，可用 [analyze_nvs_dump.py](../tools/nvs_host_repro/analyze_nvs_dump.py) 对原镜像的副本独立重算。

随后开发板的 typed u32 启动自检也失败，运行期 1,024 次计数更新通过不能证明替代方案稳定。独立只读核查确认写入链路同步执行，没有异步保留应用 buffer：NVS → partition → `esp_flash_write` → generic chip 的 64 字节内部栈临时 buffer → SPI FIFO。官方 API 明确 buffer、Flash 地址和长度没有对齐限制；4 字节对齐只是性能建议。普通 `xTaskCreate` 的栈由内部 RAM 分配，允许外部栈的配置并不自动将 main 栈放到 PSRAM，仍以实际指针证据为准。

适配智能体后续开启 `CONFIG_SPI_FLASH_VERIFY_WRITE` 和失败日志，并保存写前 buffer 独立副本、写后 buffer 与立即 readback，区分源内存改变和低层写入错误。SDK 自带 verify 使用同一源指针，不能单独排除源 buffer 在写入期间同时被改坏。详情和当前边界见 [nvs-lowlevel-source-audit.json](../electric_harmony/results/20261104/nvs-lowlevel-source-audit.json)。

`0.2.1` 的完整失败启动 `e6b53ef6` 已捕获：源地址 `0x3fcabac0` 位于内部 RAM，4 字节对齐，写前与写后源 32 字节完全一致，源 header CRC 正确。但 `esp_partition_write` 返回 `ESP_FAIL`，原生 Flash verify 与立即回读均发现第 7 个 word 从预期 `ffffffff` 变成 `06000000`，重复前一 word。此时 NVS set 尚未成功返回，不能再仅以之后的 NVS 清理解释该次差异。

适配智能体通过独立 esptool bootloader/stub 通路读取整 32 字节和单独尾部 4 字节，两个结果都与错误回读一致，且已由本智能体只读复核二进制文件。它们使用上传的 stub，并非 `--no-stub` 的纯 ROM 通路。详见 [nvs-u32-native-verify-failure-analysis.json](../electric_harmony/results/20261104/nvs-u32-native-verify-failure-analysis.json)。目标写前内容尚未捕获，下一步应增加目标 preimage，区分原先已有残留与此次写入造成异常。原生错误日志把 word 索引直接加到字节地址，打印 `0xf05567`；实际错误 word 地址为 `0xf0557c`。

`0.2.2` 的 [com9-preimage-before-clean.log](../electric_harmony/results/20261104/com9-preimage-before-clean.log) 已补齐缺口：目标 `0xf055a0` 写前 32 字节全 FF，源 `0x3fcacbc0` 内部、对齐且写前后不变；写后尾 word 从预期 FF 变成 `07000000`，整段及尾部单独读取一致，原生 verify 返回失败。因此该次异常不能归因于分配到了原有脏条目。适配智能体将在独立 scratch 分区验证固定 DRAM 源的唯一 word 模式，先比较 partition API 与直接 Flash API；运行期测试通过仍不能代替启动阶段测试。

如需进一步分层，只在项目内复制 driver 函数表到 DRAM，先用 IRAM `chip_drv->program_page` wrapper 保存 generic write 的临时 buffer，记录地址、长度和调用前后字节，退出 Flash 临界区后再打印。该层源正确时，再包装原 host 的 `program_page`，在原回调返回后、后续 `wait_idle` 状态读取覆盖 FIFO 之前捕获 SPI FIFO。保持原 host 实例与私有 context，只替换函数表；回调内不分配、不打印、不访问 Flash 常量。S3 context 的 `spi` 虽声明为 `spi_dev_t *`，实际 MSPI FIFO 必须按 `spi_mem_dev_t *` 访问：MSPI W0 为 `+0x58`，普通 SPI W0 为 `+0x98`，使用错误结构会制造错误诊断。

该两层可选探针已提供并通过实际 Xtensa 编译、IRAM 重定位审计，记录见 [chip-host-fifo-probe-review.json](../electric_harmony/results/20261104/chip-host-fifo-probe-review.json)。回调只读取正确 MSPI FIFO 和寄存器到 DRAM，完整打印发生在 Flash 临界区之外。专用 `flash_pp` 路径的长度编码在地址寄存器高 8 位，`mosi_dlen` 可能是前一次 USER 交易残留，不能单独据此判断本次长度错误。

主控后来取得官方 [S3 errata PDF](../electric_harmony/vendor/sources-20261104/esp32s3-official-errata.pdf)，已完成文本解析。v1.3 的 CACHE-126（PDF 第 8 页，正文第 6 页）影响 v0.2，描述 cache writeback 时同一 cache line 并发访问可造成错误或丢写；但官方同页明确 ESP-IDF v4.4.6+、v5.0.4+、v5.1.1+、v5.2 及以后已自动绕过。当前 5.5.1 属于带绕过的版本，且观察到的源与临时 buffer 都在内部 RAM，不能仅凭版本匹配认定该 erratum 就是根因。该文件没有单列解释此次 page program 异常的 SPI erratum，详见 [s3-official-errata-review.json](../electric_harmony/results/20261104/s3-official-errata-review.json)。

后续可选的单变量对照是保留 chip 层与所有校验，只将项目内 host 函数表的 `program_page` 指向 SDK 现有 `memspi_host_program_page`，改走显式 CMD02/24 位地址/长度的 USER 交易。此函数已核实位于 IRAM，上层仍负责 WREN 与前后 wait_idle；当前关闭自动挂起、非 OPI、地址低于 16 MiB 时适合作诊断候选。它也会重新配置 USER 交易寄存器，故通过不能唯一证明专用 PP engine 的硬件故障。只读适用性审计见 [user-page-program-candidate-audit.json](../electric_harmony/results/20261104/user-page-program-candidate-audit.json)，本智能体尚未安装该替换。

随后两项实机对照仍失败，均保留原生 verify 和全 FF preimage 证据：

| 对照 | 实测结果 | 证据 |
| --- | --- | --- |
| Flash 20 MHz、Octal PSRAM 40 MHz | 内部源与 FIFO 正确，尾 word 从 FF 变成重复计数 `0b000000`；NVS 启动自检失败 | [com9-host-fifo-0.2.5-20m.jsonl](../electric_harmony/results/20261104/com9-host-fifo-0.2.5-20m.jsonl) |
| Flash 40 MHz、PSRAM 完全关闭 | 内部源与 FIFO 正确，尾 word 从 FF 变成重复计数 `0c000000`；NVS 启动自检失败 | [com9-host-fifo-0.2.5-no-psram.log](../electric_harmony/results/20261104/com9-host-fifo-0.2.5-no-psram.log) |

禁用 PSRAM 这一诊断镜像同时报告两个预期的 PSRAM 需求自检失败，不能称为满足 N16R8 需求；它也没有消除第三个 NVS 失败。降低频率和停用 PSRAM 均未解决已观察到的异常，不能将根因直接归于 PSRAM 的存在。

已按统筹授权实现项目内 USER 候选，仅改 `flash_chip_trace.c/.h`，共享 SDK 不变。`EH_USE_USER_PAGE_PROGRAM` 默认 0，OFF 仍调用原 host program callback；ON 在既有 host wrapper 构造与官方通用 helper 相同的 CMD02、24 位地址和明确字节数交易，使用原 host `common_command`。上层 generic 的 WREN、前后 wait_idle 和原生写后校验全部保留。为避免遗漏 4 字节 bitmap/state 更新及默认 Wi-Fi NVS，该选择作用于同一默认 Flash 的全部合法普通 host 写入，记录快照仍只捕获 `eh_nvs` 的 32..64 字节写入。

安装限制为 SPIMEM1、Flash 容量不超过 16 MiB、普通单线控制命令、无 OPI/DTR/自动挂起或恢复/加密配置，并验证 `common_command` 为 IRAM 函数。运行期超范围请求不会截断地址或长度，会退回原路径并增加 `rejected_fallbacks`；因此实机解释结果前必须确认安装成功且此计数为 0。`ML_USER_PP` 额外报告累计调用次数、命令错误数与最后错误。host 接口本身返回 void，不能靠 CMD02 返回值代替原生 verify 与回读。

默认 OFF 与 ON 均已用现有构建的真实 Xtensa 编译参数单独编译。对象 IRAM 重定位仅引用 IRAM/DRAM，不引用缓存常量、`memset` 或 `memcpy`；交易清零使用显式 volatile byte loop，避免编译器生成临界区库函数调用。报告见 [user-page-program-implementation-review.json](../electric_harmony/results/20261104/user-page-program-implementation-review.json)。源码智能体没有打开串口或烧录；实烧与后续结果由开发板智能体负责。即使候选通过，仍只可称为当前工程的绕过候选，不能直接推断硬件根因已解决或官方电鸿已适配完成。
