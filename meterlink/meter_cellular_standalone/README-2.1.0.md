# 电表 + 4G 自主采集固件 2.1.0

ESP32-S3 上电后验证 QY-IRA001 读头、直接查询 DL/T645-2007 电表，经 ML307R 上传 MQTT。正常运行不依赖电脑。当前固定电表地址为 `001303000002`，读取正向有功总电能和 A 相/单相电压；不写电表参数。

2.1.0已于2026-11-30烧录到 `ml-84c7bb54b108`，boot `a3d41f9e`，通过4G直接登录自建MQTT。165组串口采样与实际MQTT原文、SQLite逐项一致；单项1秒目标档约0.985/0.987Hz，双项约0.493Hz，最终恢复3000ms/50ms/mask3。本轮无读取失败、交易失败或缓存丢弃，30秒MQTT断线后补传通过。详见 [本轮记录](../bench/results/20261130-meter-4g/20261130T014937Z/)。下面旧实物基准属于2.0.0和公共EMQX。当前迁移阶段及自建服务器见 [Broker说明](../mqtt_broker/README.md)。

## 接线和启动

| 链路 | ESP32-S3 发送脚 | ESP32-S3 接收脚 | 参数 |
| --- | --- | --- | --- |
| UART1 → TTL/485 → QY-IRA001 上行 | GPIO17 → 模块接收端 | GPIO18 ← 模块发送端 | 115200，8N1 |
| UART2 → ML307R | GPIO12 → ML307R RXD | GPIO11 ← ML307R TXD | 115200，8N1 |
| UART0 / CH340 控制台 | 板上既有连接 | 板上既有连接 | 115200，8N1 |

各板共地，确认模块 TTL 电平适配 ESP32-S3。QY-IRA001 到电表的**红外下行是 1200、偶校验、8 数据位、1 停止位（1200 E1）**，与上行串口参数不同。ML307R 需已正常供电和开机；固件没有驱动未知的 PWRKEY/电源引脚。

启动流程：

1. 解锁读头配置会话，读取寄存器 `40000` 起的 27 项基线及 `40997` 版本。要求 DevType=3、版本=11、上行 115200 8N1、红外 1200 E1；不符则不写配置，定期重试。
2. 如 RunMode 非透明模式 0，仅通过 `40009..40015` 七寄存器写入，把索引 10 的模式改为 0，其余字段沿用基线。读回全部 27 项，重启后再次读回，确认设置已保存且其他项未变。这里的寄存器数值直接进入协议，不减 40001。
3. 退出配置会话后直接读电表地址，验证目标地址才开始采样。`FF06` 重启响应与请求可能相同，单看回显不能证明成功；后续读回及电表响应才是验证。

读头原模式 2 为循环模式；本固件使用模式 0 逐条查询，避免把读头循环缓存当作即时读数。`HEAD_BASELINE` 是串口诊断，基线未另存到 Flash 文件。

## 采样和控制台

默认 `period_ms=3000`、`gap_ms=50`、`mask=3`。`mask` 位 1 为电能、位 2 为电压，3 为两项。双项依次读电能、等待 gap、读电压；任一失败时整组不入缓存。每项交易超时 5 秒，校验地址、方向、功能、DI、长度、校验和和 BCD，不接受请求回显作为数据。

串口命令以换行结束：

```text
STATUS
SAMPLE_CFG 3000 50 3
NET_PAUSE 60
NET_RESUME
```

`SAMPLE_CFG <period_ms> <gap_ms> <mask>` 范围分别为 0..60000、0..2000、1..3；没有独立 `MASK` 命令。设置在下个周期边界生效并输出 `SAMPLE_CONFIG_APPLIED`，重启恢复默认值。period 是相邻周期起点间隔的目标值，gap 同时约束双项间隔和周期结束至下次开始的间隔。实际交易较慢时周期会延长，`overruns` 增加；period=0 表示按交易耗时和 gap 尽快读取。

`NET_PAUSE` 支持 1..600 秒，暂时断开本固件的 MQTT，采样继续，超时自动恢复；它不关闭蜂窝无线网络。断开 USB 后用 UPS 保持设备供电，可测独立运行；让 ESP32 真正掉电则是在测重启和缓存丢失，两者应分别记录。

`STATUS` 中重点查看 `head_ready`、`time_valid`、`network_registered`、`mqtt_connected`、`queries/valid/failures`、`transactions/transaction_failures`、`overruns`、`pending/high_water/dropped_new`、`last_acked_seq`。逐笔证据在 `METER_TRANSACTION`，完整组在 `METER_SAMPLE`，发送证据在 `BATCH_PREPARED/BATCH_ACKED`。

## MQTT 和数据格式

2.1.0 Broker 为 `8.138.246.166:1883`，QoS 1，非 retained，使用本板独立账号和ACL；1883未启用TLS。凭据由本地生成的 `main/mqtt_credentials.local.h` 提供并绑定MAC；连接命令和应答日志会隐藏凭据。主题仍为 `meterlink/standalone/<device_id>/telemetry`，`device_id` 为 `ml-` 加本机 Wi-Fi STA MAC 的十二位小写十六进制字符。每次启动生成独立八位 `boot_id`。

新 schema 为 **`meterlink.meter_batch.v1`**，不使用原温湿度的 `meterlink.batch.v1`。云端须按 schema 分流并保留原温湿度记录。

| 顶层字段 | 含义 |
| --- | --- |
| `schema`, `device_id`, `boot_id` | 协议版本、设备和本次启动标识 |
| `batch_id` | `<boot_id>-<首条seq>`，重试保持不变 |
| `t0_us`, `mono0_us` | 首条完整组完成时的 UTC Unix 微秒和启动后单调微秒 |
| `clock`, `clock_error_us` | `4g_ntp` 及时间误差估计，单位微秒 |
| `sample_time` | `cycle_complete`，组时间是本组读取完成时刻 |
| `meter_address`, `protocol`, `source` | `001303000002`、`DL/T645-2007`、`direct_ir` |
| `fields`, `samples` | 下表列名及按相同顺序排列的数据行 |

| 每行字段，按实际顺序 | 含义/单位 |
| --- | --- |
| `seq` | 本启动内尝试采样的序号，从 1 开始 |
| `dt_us` | 相对首组完成时刻的微秒差 |
| `mask`, `period_ms`, `gap_ms` | 本组使用的采样配置 |
| `energy_raw` | DI `00010000`，整数 × 0.01 kWh，例如 2442 = 24.42 kWh |
| `voltage_raw` | DI `02010100`，整数 × 0.1 V，例如 2170 = 217.0 V |
| `energy_age_us`, `voltage_age_us` | 各项响应被解析完成至整组完成的时间差，微秒 |
| `cycle_us` | 整组采集耗时，微秒 |

未启用项的值及 age 均为 `null`。还原时间：组 UTC=`t0_us+dt_us`，组单调时间=`mono0_us+dt_us`；某项 UTC=组 UTC−该项 age。两项顺序读取，各自有独立完成时间，不能当作同时测得。时间戳是软件解析完成时刻，并不代表电表内部测量瞬间。

UTC 由 ML307R NTP 和本机单调时钟建立映射。`clock_error_us` 当前为一秒量化加同步交易耗时的估计，**微秒字段不等于微秒精度**；目前没有周期性重同步，长期漂移需结合云端接收 UTC 检查。首次校时失败会继续缓存，但暂不发布无有效 UTC 的数据。

## 缓存、重连与断电边界

采集与上传分离。RAM FIFO 可存 **2048 组**，按实际组速率决定可覆盖的断网时长；恰好每 3 秒一组时约 102.4 分钟。缓存满后保留旧记录、丢弃新组并增加 `dropped_new`。重试沿用同一批内容；每批最多预览 20 组，按 1024 字节载荷上限缩减实际条数。常规触发条件是至少 8 组或上传间隔达到约 2 秒。

seq 在读取前分配，读取失败和缓存满都会留下缺口。云端 seq 缺口不能单独证明 4G 丢包，应对照失败计数、缓存水位和逐笔交易。重连沿用本次启动的 seq；重启换 boot_id 并从头计数。云端按 `(device_id, boot_id, seq)` 去重。

只有匹配当前 MQTT 会话与 packet ID 的 PUBACK 才会移除本批 RAM 记录。**PUBACK 证明 broker 确认 QoS 1 消息，不证明云端应用已接收或数据库已提交**；当前没有云端应用级 ACK，需要另外核对云端原始消息和入库记录。

缓存不持久化：ESP32 断电或重启会丢失未上传 RAM 记录。UPS 只有在持续维持 ESP32 供电时才能保留它们。

## 构建与验证

在仓库根目录，使用 ESP-IDF **v5.5.1**、ESP32-S3 工具链：

先按 [凭据生成步骤](../mqtt_broker/README.md) 生成本板私有头文件。2.1.0产物在 `build_private_aliyun`；旧 `build` 的2.0.0产物保留。头文件和应用含凭据，不得提交Git或公开发布。

```bash
. /home/zss/.cache/esp-idf-v5.5.1/export.sh
idf.py -C meterlink/meter_cellular_standalone -B meterlink/meter_cellular_standalone/build_private_aliyun -D SDKCONFIG="$PWD/meterlink/meter_cellular_standalone/build_private_aliyun/sdkconfig" build
```

产物为 `build/meterlink_meter_cellular.bin`；完整烧录清单见 `build/flash_args`。项目配置是 **16 MB Flash、DIO、40 MHz**，共用 [分区表](../electric_harmony/partitions.csv)：factory 在 `0x10000`、容量 `0x200000`，高地址还保留既有数据分区。2026-11-23记录中的旧factory为1MiB；2026-11-30本次实物读回factory为 **2MiB**，完整应用备份也是2097152字节，267056字节的2.1.0应用可容纳。实际备份/烧录工具按读回布局执行，仅更新 `0x10000` 的应用，未改分区表；各块板仍须单独核对布局。

仅更新应用前必须确认目标 MAC、实装 Flash 容量、现有 bootloader 和分区表与此布局兼容，并备份现有内容；确认后应用写入偏移才是 `0x10000`。空板或不同布局不能照搬应用更新。`idf.py flash` 会按完整清单写 bootloader/分区表/应用，不能当作仅更新应用的命令。

主机协议测试不访问串口：

```bash
python -m unittest discover -s meterlink/meter_cellular_standalone/tests -p test_meter_core.py -v
cc -std=c11 -Wall -Wextra -Werror -I meterlink/meter_cellular_standalone/main meterlink/meter_cellular_standalone/main/meter_core.c meterlink/meter_cellular_standalone/tests/test_meter_core.c -o /tmp/test_meter_core
/tmp/test_meter_core
cc -std=c11 -Wall -Wextra -Werror -I meterlink/meter_cellular_standalone/main meterlink/meter_cellular_standalone/main/batch_core.c meterlink/meter_cellular_standalone/tests/test_meter_batch.c -o /tmp/test_meter_batch
/tmp/test_meter_batch
```

## 本轮实物基准

[原始记录目录](../bench/results/20261123-meter-cellular-rate/20261123T033015Z/) 含固件 [SHA/清单](../bench/results/20261123-meter-cellular-rate/20261123T033015Z/firmware-manifest.json)、[逐阶段结果](../bench/results/20261123-meter-cellular-rate/20261123T033015Z/phase-results.json)、[分析报告](../bench/results/20261123-meter-cellular-rate/20261123T033015Z/rate-report.json)、本地原始串口记录和云端 SQL 导出。2026-11-23 实物固件 2.0.0、boot `75901e1c`，全过程同时通过 ML307R 4G 上传，电脑没有代发 MQTT。

| 读取内容 | 最快档实测平均速率 | 留出余量的已验证档位 | 稳档验证数量/时间 |
| --- | --- | --- | --- |
| 电压一项 | 约 0.99 次/秒，约 1.01 秒/次 | 1.5 秒/次，实测 0.667 次/秒 | 60 次，约 90 秒 |
| 电能一项 | 约 1.00 次/秒，约 1 秒/次 | 1.75 秒/次，实测 0.573 次/秒 | 61 次，约 105 秒 |
| 电能 + 电压一组 | 约 0.493 组/秒，约 2.027 秒/组 | **3 秒/组，实测 0.33333 组/秒** | **300 组，约 15 分钟** |

速率公式是 `(完成组数−1)/(最后完成时间−首次完成时间)`，以 ESP 单调时钟计算，不拿配置值、主机到达间隔或 MQTT 批次数代替采样速率。最快双项档保留了 101 组、202.73 秒的完成时间跨度。阶段切换前多完成的一组也计入离线分析，因此个别阶段比控制器目标数量多一组。

整轮已核实云端 **seq 1..769 共 769 组连续入库**；本地主机从 seq 19 才开始观察，其 751 组全部获得匹配 PUBACK，并与云端逐条比较配置、读数、字段 age 和周期耗时，**缺失和内容差异均为 0**。累计 769 次采样尝试、1271 笔字段交易，读取失败、交易失败、调度 overrun、发布失败和缓存丢弃均为 0；FIFO 高水位为 3 组，最后为 0。首尾可用堆均为 226528 字节，本轮没有 ESP 重启。

双项稳档单组采集耗时均值 1.979 秒、最大 2.333 秒，留有响应波动余量。组完成间隔均值 3.000034 秒、P95 3.040036 秒、范围 2.530004..3.080005 秒；请求定时与响应完成时刻不同，不能把每次完成时间当作严格等间隔。两字段顺序采集，独立时间戳应保留。

本地 594 批发布交易至 PUBACK 的中位耗时约 0.390 秒，P95 0.430 秒、最大 1.650 秒，当前 4G 发送能跟上约 1 Hz 的生产速度；这不等于测出了 4G 的最大容量。单项电能测试期间少量数据到云端延后，最大接收时间减设备时间为 27.85 秒，随后完整补齐；设备 UTC 误差估计为 2.83 秒，不能把这个差值直接当作精确网络延迟。

默认保留 `SAMPLE_CFG 3000 50 3`，重启也恢复这个档位。上述“稳档”是当前板卡、抄表头、1200 E1 红外参数和网络条件下留余量并通过观察窗口的配置；最快档本轮同样没有失败，尚不能据此断言更快一定不稳定，也不能用约 15 分钟的验证替代长时间断网、掉电及长期运行测试。这些数值是直接查询电表响应的吞吐率，不是抄表头缓存读取速率，也不是电表内部测量或电能值变化频率。
