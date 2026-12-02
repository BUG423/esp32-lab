# Flash/NVS 恢复方案（2026-11-04）

## 已确认的现象

ESP32-S3-N16R8（Flash JEDEC `0b:4018`，16 MiB，DIO 40 MHz，Octal PSRAM 8 MiB/40 MHz）曾在空白 NVS 区首次启动时出现 ESP-IDF 原生写后校验失败；乐鑫原样 `nvs_rw_value` 示例也复现过一次。随后一次显式复位执行同一固定值流程成功。这个结果说明故障具有偶发性，尚不能归因于 MeterLink 的 NVS 包装代码，也不能宣布硬件或 SDK 根因。

## 当前实现的第一阶段修复

存储后端现位于 `components/ml_port/ml_port_nvs_idf.c`（0.2.7），实现不主动擦除分区的有限恢复：

1. 默认 NVS 或 `eh_nvs` 初始化失败时，对 `ESP_FAIL`、`ESP_ERR_NVS_INVALID_STATE`、`ESP_ERR_NVS_REMOVE_FAILED` 执行 `deinit → 75 ms → init`，单个初始化阶段最多 3 次。
2. namespace 打开、读写和 commit 共用最多 3 轮操作预算；不再叠加独立的 namespace 重试。每轮最多一次 open、一次 get/set、一次 commit，读操作不 commit。
3. `u32` 和诊断 blob 的操作出现上述可重试错误时，先关闭成功打开的句柄，再重新初始化分区。重初始化失败立即返回，不论是不可重试错误还是已用尽初始化预算；deinit 只有成功或 `NOT_INITIALIZED` 才允许继续。
4. 不自动调用 `nvs_flash_erase()`，不处理 `NO_FREE_PAGES` 或 `NEW_VERSION_FOUND`，避免误删现场数据或把版本不兼容伪装成 Flash 故障。
5. `nvs_recovery_count` 记录本次启动内实际准备执行的重新初始化次数；deinit 失败时不计入、不延时、不继续 init。日志保留每次错误和 deinit 异常。
6. 每个公开读写 API 最多触发两轮重开，每轮内部最多三次 init，因此最多六次 init、六次 75 ms 延时；这不是 API 墙钟耗时上限，还须加 SDK 自身的 Flash/锁等待时间。
7. blob 读取每次重试恢复最初的输入容量，成功或长度不足时仍输出 SDK 返回的长度；`out=NULL` 可查询长度。失败时不得使用输出 buffer。

当前所有存储操作由主任务串行执行。恢复会使同分区的其他 NVS 句柄失效，因此不支持外部任务并发操作 `eh_nvs`；扩展为多任务时必须先建立统一存储所有权/串行化机制。

这套逻辑只能缓解一次性 Flash/MSPI 状态异常；它不能修复持续的供电、焊接、Flash 芯片、时序或控制器硬件问题，也不保证保留所有现场数据。写入完成仍以 ESP-IDF 原生 verify 和回读为准。

## 验证边界

0.2.7 已在 ESP-IDF v5.5.1 编译成功，主机故障注入 19 组共 83 个场景通过，见 [2026-11-08 原始日志](../results/20261108/nvs-host-fault-tests.log)。这些测试直接编译生产存储后端，通过替身注入 init/open/get/set/commit/deinit 故障，检查有界失败、句柄释放、不调用擦除 API、显式值写入重试和长度语义；不验证真实 Flash、SDK 内部恢复或断电一致性。

下一次实机先核对芯片/MAC，保留完整上电日志并确认：

- 首次 NVS 初始化是否通过；
- 是否发生恢复，以及恢复次数；
- 原生 `Bad write` 是否仍出现；
- 9 项自检、串口 INFO 与独立 MQTT 状态是否一致。

如果恢复后通过，只能说明该启动窗口的有限恢复有效，不能证明长期可靠性。若仍失败，应转向 Flash CS/CLK/IO 和电源波形、同规格良品板交叉测试，以及向 Espressif/板卡厂家提交最小复现；不要继续无界切换频率、PSRAM 或 NVS 类型。
