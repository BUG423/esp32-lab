# 电表 + 4G 自主采集固件 3.0.1

ESP32-S3 上电后验证 QY-IRA001 红外抄表头，通过 DL/T645-2007 读取电表电量和电压，经 ML307R 上传阿里云自建 MQTT。采集与上传分别运行，正常运行不依赖电脑。

3.0.1 增加 **8MiB 持久缓存**：每条 64 字节，逻辑容量 **104,832 组**，默认 3 秒双项采样的容量模型为 **87.36 小时**。工程验收目标为 72 小时；容量模拟和短测不能代替真实长测。详细格式、恢复规则、容量、云端协议和验收流程见 [断网缓存设计](../offline_spool/README.md)。2.1.0 的 RAM 缓存及旧测试记录移至 [历史说明](README-2.1.0.md)。

## 当前板与接线

- 板：`ml-84c7bb54b108`，ESP32-S3，16MiB Flash。
- UART1：ESP TX17 → TTL/485 接收；ESP RX18 ← TTL/485 发送，上行 115200 8N1。
- QY-IRA001 红外下行：1200 8E1；电表地址 `001303000002`。
- UART2：ESP TX12 → ML307R RXD；ESP RX11 ← ML307R TXD，115200 8N1。
- UART0/CH340：115200 8N1 控制台。固件没有驱动未知的 PWRKEY、电源复位或 UPS 控制脚。

启动时验证读头版本、设备类型和通信基线，只在必要时改变透明模式，并验证读回结果；不写电表参数。电量 DI `00010000`、电压 DI `02010100`；电量原始值除以 100 得 kWh，电压除以 10 得 V。

默认 `period_ms=3000`、`gap_ms=50`、`mask=3`。同一周期顺序读取两项，各自保留完成时间，整组读完后才进入缓存；任一读取失败时该组不入缓存。每项交易超时为 5 秒。秒级时间字段不代表 UTC 误差小于一秒。

## 控制台与证据

命令以换行结束：

```text
STATUS
SAMPLE_CFG 3000 50 3
NET_PAUSE 60
NET_RESUME
TEST_REBOOT
```

`SAMPLE_CFG` 参数范围为周期 0..60000ms、间隔 0..2000ms、掩码 1..3。重启恢复默认配置。`NET_PAUSE` 为 1..600 秒，只暂停 MQTT，采集继续；它不关闭蜂窝无线网络，重启后不保留暂停状态。`TEST_REBOOT` 主动重启 ESP，仅用于验证持久缓存恢复。

- `METER_SAMPLE`：读取成功的原始组数据。
- `SPOOL_STORED`：CRC、提交标记和读回检查完成，记录已落盘。
- `BATCH_ACKED application_durable=true`：匹配云端持久入库确认后，推进本地确认位置。
- `SPOOL_STATUS`：缓存使用、持久确认位置、失败/丢弃计数等，并约每 30 秒上传。
- `METERLINK_STATUS`：采集/交易失败、超时、缓存、网络和内存诊断。

从读取完成到 Flash 提交之间，最多有一个正在写入的记录和 RAM 暂存队列尚未持久保存。断电期间无法采样。缓存满后保留旧数据、丢弃新数据并报告；存储校验错误时不自动格式化。

## MQTT 与时间

Broker 为 `8.138.246.166:1883`，本板独立账号、QoS1、非 retained，凭据由私有 `main/mqtt_credentials.local.h` 提供并绑定 MAC。连接日志隐藏凭据。当前 MQTT 端口未启用 TLS。

```text
meterlink/standalone/<device_id>/telemetry
meterlink/standalone/<device_id>/status
meterlink/standalone/<device_id>/ack
```

**MQTT PUBACK 不回收缓存**。云端完成原文同步和 SQLite 提交后，回发含卷标识、首尾存储键和原文 SHA-256 的应用确认。设备按完整确认匹配后才推进已确认位置，按扇区批量持久保存回收检查点。检查点之前掉电可能重传已入库记录，云端去重；未持久确认的扇区不会被擦除。

正常电表数据仍用 `meterlink.meter_batch.v1`，新增 `app_ack`、`spool_id`、`storage_keys`、`first_key`、`last_key`。启动标识为 32 个十六进制字符，由卷标识和启动随机标识组成。云端兼容旧 8 位启动标识。

当前启动对时前的记录可由随后持久保存的同次启动锚点恢复 UTC。若一次离线冷启动始终未对时就再次断电，旧记录使用 `meterlink.meter_untimed.v1`，UTC 为 `null`，保留原始单调时间，单独保存到 `meter_untimed_samples`；不能用下次启动的时间伪造之前的 UTC。

## 分区与构建

使用本项目自己的 [分区表](partitions.csv)，新增 `ml_spool` 位于 `0x300000..0xb00000`，保留现有 2MiB factory 应用区及全部既有数据分区。不能把 3.x 当作对任意旧分区板直接写一个应用的升级：缺少缓存分区时固件停止启动并保留 Flash 内容。

```sh
meterlink/offline_spool/build.sh
meterlink/offline_spool/run_checks.sh
```

构建使用 ESP-IDF v5.5.1、ESP32-S3 工具链、16MiB/DIO/40MHz。产物在 `build_offline_spool/meterlink_meter_cellular.bin`，小于现有 2MiB 应用区。旧 `build_private_aliyun` 保留旧版本的构建配置，不作为 3.x 的构建入口。

`offline_spool/backup_board.py` 和 `flash_board.py` 用于本次 COM8 / MAC 绑定迁移：先验证整片备份、目标 MAC 和分区兼容性，再只写必要的分区表及应用；后续已匹配的分区表不重复写入。含凭据的固件和完整备份不提交 Git，不上传到演示网页。不要直接照搬 `idf.py flash` 输出去覆盖另一块板的 bootloader 和数据区。

验收记录在 [2026-11-30](../offline_spool/results/20261130/)。真实拔电与 72 小时离线长测仍需独立验收。
