# MeterLink 云端持续订阅与运行历史

程序持续订阅设备数据和状态；对于3.x持久缓存固件，只在原文同步和SQLite提交后发布应用入库确认，不发送设备控制命令。设备自己采集和4G上传，云端独立保存接收证据。部署目录为 `/root/workspace/meterlink-cloud`，数据与日志位于其 `data/` 子目录；采集器自身不开放HTTP端口。另已部署独立的[只读设备观测页](../dashboard/README.md)，通过受保护的HTTP接口查询本数据库。

**2026-11-27部署更新：** 正式服务通过systemd drop-in改为订阅本机自建Mosquitto `127.0.0.1:1883`，使用 `meterlink-collector` 账号（读取数据，限授权主题发送入库确认）及 `--password-file`，继续使用原数据库。下面公共Broker默认值保留为命令行兼容默认；实际服务以 `systemctl cat meterlink-collector` 为准。温湿度板已升级1.1.0，通过4G直接发布到自建Broker；电表板于2026-11-30升级2.1.0，也通过4G直接发布到自建Broker。两块板的公共桥接入口均已退役。详见 [自建MQTT与迁移](../mqtt_broker/README.md)。

## 2026-11-30 持久缓存升级

电表板现为3.0.1，新增8MiB设备缓存。采集程序同时部署 `collector.py` 和 `offline.py`；新增 `spool_records`、`spool_state`、`device_status`、`meter_untimed_samples` 表，旧温湿度数据继续兼容。设备应用确认绑定卷标识、首尾存储键和原文SHA256，不以MQTT PUBACK代替数据库提交。详见 [缓存设计与验收](../offline_spool/README.md)。

未对时就再次断电的历史样本保留单调时间和未知UTC，`samples --kind meter` 可查询；`sampled_us`/`sampled_utc`为null，不能当作实时曲线数据。网页另显示未对时历史组数。

确认消息由主线程发布，网络回调只入库和排队；关闭前短暂等待已发确认，未送达的确认依靠设备重传重新产生。SIGTERM处理不获取Event锁；SIGUSR1可输出线程栈以辅助排查停止卡顿。服务仍由systemd管理。

## 部署

Python 3.10及以上，仅依赖 `paho-mqtt==2.1.0`，其余使用标准库。代码和测试兼容目标服务器Python 3.14。

```bash
cd /root/workspace/meterlink-cloud
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
mkdir -p data
chmod 700 data
.venv/bin/python -m unittest discover -s tests -v
cp systemd/meterlink-collector.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now meterlink-collector
systemctl status meterlink-collector --no-pager
```

systemd设置开机启动、故障或意外退出5秒后重启、无启动频率锁死。进程内MQTT断连以1–60秒退避持续重连；读取失败或无法可靠落盘时退出，由systemd恢复。正常SIGTERM会记录停止事件。服务器掉电、网络不可用、磁盘耗尽时不可能保证实时接收，相关观察盲区会保留证据。

默认broker为 `broker.emqx.io:1883`，主题为 `meterlink/standalone/+/telemetry`，QoS1。通配用于发现新板；**验收新板时必须按新MAC生成的device_id筛选，旧板有数据不能证明新板成功**。设备ID格式为 `ml-` 加12位MAC十六进制。

也可前台运行：

```bash
.venv/bin/python collector.py run --data-dir /root/workspace/meterlink-cloud/data
```

同一数据目录只运行一个生产采集进程。客户端ID由主机名及数据目录稳定生成，以便重启后复用MQTT持久会话；broker如果丢弃会话，`collector_connected` 的 `session_present=false` 会反映出来。公共broker的离线队列与保留能力不受本项目控制，不能保证观察器离线时一定补齐全部消息。

## 随时查看

以下用 `ml-b81f3fc62e74` 示范，验收时换成新板ID。

```bash
cd /root/workspace/meterlink-cloud
.venv/bin/python collector.py status --device ml-b81f3fc62e74
.venv/bin/python collector.py samples --device ml-b81f3fc62e74 --limit 5
.venv/bin/python collector.py events --device ml-b81f3fc62e74 --limit 30
.venv/bin/python collector.py events --kind collector_disconnected --limit 20
.venv/bin/python collector.py events --since 2026-11-21T00:00:00+08:00 --limit 100
journalctl -u meterlink-collector -n 50 --no-pager
```

每个子命令都可用 `--data-dir` 指定目录。省略device会显示所有板；`status --device`同时筛选设备、boot及每日汇总。status显示观察器心跳是否过期、是否订阅成功、接收空窗、最近采样时间、真正新鲜采样的最近接收时间、未补齐序号数量及每日汇总。后台只在连接/错误时写journal，不逐包刷journal。

项目目录也提供可执行便捷入口：`./status.sh --device ml-b81f3fc62e74`、`./events.sh --limit 30`、`./samples.sh --device ml-b81f3fc62e74 --limit 5`。脚本会先切到项目目录再调用独立venv，不受当前工作目录影响。

`events`与`samples`输出JSON，时间同时提供UTC微秒整数及ISO时间。`samples --since`筛选接收时间；迟到补传的采样时间可能更早。寄存器仍是原始 `register0/register1`，不擅自标为摄氏度或湿度百分比。

## 电表协议与查询

同时支持旧 `meterlink.batch.v1` 温湿度包和新 `meterlink.meter_batch.v1` 电表包。新板 `ml-84c7bb54b108` 的QY-IRA001直读数据来自表号 `001303000002`，协议为 `DL/T645-2007`、来源为 `direct_ir`。电表数据独立保存到 `meter_samples`，旧数据仍在 `samples`。服务首次启动时会自动新增表和 `boots.data_schema` 列；升级前可按下面备份命令保存旧库，无需重建或删除历史。

```bash
./samples.sh --device ml-84c7bb54b108 --kind meter --limit 10
./status.sh --device ml-84c7bb54b108
```

`samples`默认同时返回两类数据，可用 `--kind sensor` 或 `--kind meter` 筛选。每条记录均保留 `device_id/boot_id/seq/sampled_us/received_us/clock_error_us`；电表记录还包含 `mask/period_ms/gap_ms/cycle_us`、原始值、独立项采集时间及表号。`energy_raw × 0.01`得到 `energy_kwh`，`voltage_raw × 0.1`得到 `voltage_v`，未选项保持null。`status`及每10分钟报告显示当前协议和最近电表读数。

新包固定10字段为 `[seq,dt_us,mask,period_ms,gap_ms,energy_raw,voltage_raw,energy_age_us,voltage_age_us,cycle_us]`。`mask`为1电量、2电压或3双项；每个选中项必须在本轮成功读取。周期完成时间为 `t0_us+dt_us`（即 `sampled_us`），项采集时间为完成时间减对应age，age必须在0到cycle_us之间。允许period_ms为0到60000（0表示不限速）、gap_ms为0到2000、cycle_us为0到60000000；mono0_us及dt_us同时校验周期开始不早于启动时刻。当前新鲜度检查使用所选项中较早的采集时间，旧项不会因周期完成时间较新而被算作新鲜数据。

双项同一周期只计1条有效周期；boot、每日汇总和缺口统计共用 `(device_id,boot_id,seq)` 去重，同一boot不得混用两种schema。固件每次尝试均增加seq，失败周期没有有效行，因此seq缺口也可能来自电表读取失败。逐条电表数据遵守同样的7天保留及2GiB配额，清理事件分别记录两张表的删除量。默认30秒接收空窗及报告新鲜度阈值适用于持续快速采集；若使用超过30秒的慢速采样，应结合配置解释接收空窗，不能将其直接视为故障。

## 保存哪些数据

- `data/history.sqlite3`：SQLite WAL、FULL同步；保存原始消息索引、规范化样本、设备/boot、运行事件、序号缺口及每日汇总。
- `data/raw/YYYY-MM-DD/HH.jsonl`：按UTC小时归档每次收到的消息，包含接收时间、主题、QoS、retain、payload原文、Base64和SHA256。超过64KiB的非法消息只保存前64KiB及完整长度/摘要，避免异常输入撑爆存储。
- SQLite的 `-wal/-shm` 是运行中正常文件；不要直接复制单个主库作为在线备份。

每次接收先追加原文并fsync，再提交SQLite事务，**之后才向broker发送本次接收的MQTT ACK**。重复投递继续保存接收证据，样本按 `(device_id, boot_id, seq)` 去重。紧凑的已见序号区间长期保留，逐条记录清理后重放旧数据不会重复计入每日唯一数量。保留窗内同一身份但值不同会记 `sample_conflict`，保留首个值及冲突原文。

这保证云端ACK不会早于本机落盘；不等同于设备到云端数据库的应用级确认。固件先收到broker的PUBACK就可能删除自身缓存，而公共broker与云端之间仍可能发生故障。设备协议未来若需要严格端到端提交，可再增加应用级确认。

## 如何解释中断

- `collector_started/connected/subscribed/disconnected/connect_failed/stopped`：云端观察器自身状态。非正常退出后，启动记录保存此前最后心跳和连接状态，并记录候选 `observer_blind_interval`。
- `device_receive_gap`：观察器已订阅时，某设备超过默认30秒没有有效非retained消息。**这是接收空窗，不直接判定断电、4G故障或485故障**。观察器自身断连期间不创建这类设备事件；重订阅后重新给予30秒观察窗口。
- `device_receive_resumed`：该设备恢复到达数据，可能先是旧缓存补传。
- `device_boot_seen/device_boot_current`：出现新启动标识或旧缓存赶上当前时间后认定当前boot，不能从boot变化判断供电故障原因。已知旧boot迟到不会反复覆盖当前boot。
- `sequence_gap_observed/sequence_gap_filled`：先观察到序号缺口，后来可能补齐。固件无效读请求也可能使序号跳跃，因此不武断称为网络丢包。部分补齐证据跨样本清理保留。
- `device_sampling_stale/device_sampling_current`：消息仍到达，但长期没有推进到当前UTC的采样，或已恢复。未对时、过旧补传、retained及重复消息不刷新新鲜采样心跳；旧数据仍完整入库。

客户端上电后先断电/断网再恢复时，可对照云端接收空窗、boot、seq、采样与接收UTC判断发生了什么。只有这些可观测事实，不会凭“没有消息”猜测硬件电压。

## 存储保留与配额

默认策略明确如下，可通过service的ExecStart参数修改：

- **逐条样本和消息索引最长7天，并受整个项目数据2GiB配额约束；配额压力可能更早清理。**
- **原始JSONL最长3天，同样受2GiB配额约束。**
- **连接/设备中断/boot/清理事件、日汇总及紧凑去重/缺口覆盖证据长期保留**，仍计入整体物理占用。
- 保持文件系统至少512MiB空闲。每5分钟维护；按接收时间保留，历史补传不会因采样日期旧而立即被删。
- `retention_pruned`记录清理条数、接收时间截点及原文路径；`quota_pruned/quota_pruned_raw`记录额外配额清理范围。不会静默伪装成零数据丢失。

SQLite在建表前启用增量回收。清理后消费incremental_vacuum结果并截断WAL，配额计算包含SQLite、WAL、SHM和原文的实际文件字节，不只数数据库逻辑行。磁盘压力到只剩当前小时或无法安全清理时，记录 `storage_pressure`并失败退出，等待磁盘问题解决，不删除服务器其他项目的数据。长期事件本身最终也可能耗尽有限磁盘，需运维监控和定期备份。

## 备份与验收

```bash
.venv/bin/python collector.py backup --output /root/workspace/meterlink-cloud/backup-20261121.sqlite3
```

backup使用SQLite在线备份API，目标不得已存在。原始JSONL另行复制已关闭的小时文件；备份文件若放在data目录内也计入配额，建议放到其他目录或下载到其他存储。

部署验收建议：新板出现后按device查最新样本与当前boot；确认采样时间随seq推进，再做断网/断电/UPS供电测试。重启采集服务后检查 `collector_started/subscribed`，确认重复样本不增计数。再次等待新数据，避免用历史已有记录冒充本次链路成功。

测试不访问MQTT、不发任何消息，覆盖持久提交、重复、晚到补齐、跨保留窗口覆盖、boot变化、新boot先补旧后赶上、retained、旧/未对时心跳、观察器断连归因、异常输入、保留策略，以及真实SQLite物理文件回收和配额。

## 每10分钟运行报告

`health_report.py`只读查询已有数据库，独立于采集进程运行。报告统计新增唯一样本、当前启动、接收与采样新鲜度，以及本窗口的重启、断联和序号事件。当前启动缺口和历史缺口分别列出；首次运行只建立基线，不把过去的全部样本算成本窗口新增。云端观察器不可用时，不将其直接归为设备掉电。

已部署的 `meterlink-health-report.timer` 在每小时00、10、20、30、40、50分运行，并设置开机启用、补执行错过的定时任务。后台采集仍持续运行。报告保留30天，位于 `data/reports/YYYY-MM-DD.jsonl`（文件日期为UTC）；`latest.json`和`latest.txt`提供最新结果，均计入数据目录配额。报告中标明的时间含北京时间。

```bash
cd /root/workspace/meterlink-cloud
cat data/reports/latest.txt
systemctl list-timers meterlink-health-report.timer --all
journalctl -u meterlink-health-report.service -n 30 --no-pager
```

新机器部署时先创建 `data/reports`，将 `systemd/meterlink-health-report.service` 和 `.timer` 复制到 `/etc/systemd/system/`，执行daemon-reload、手动start一次service建立基线，再enable --now timer。报告不会主动发送到聊天、邮箱或第三方平台。

## 老温湿度 PCB 的独立归档

2026-11-26 接入的老板为 `ml-b81f3fc62e74`，主题为 `meterlink/standalone/ml-b81f3fc62e74/telemetry`。现有采集程序持续订阅通配主题，收到该板的 `meterlink.batch.v1` 后自动保存到 `samples`；不需要另起一个重复消费并写同一数据库的进程。板上 GPIO17 TX、GPIO18 RX，以 9600/8N1、Modbus 从站1、03功能、起始寄存器0读2项；当前原始寄存器单位及倍率尚未确认。

独立报告通过模板 timer 运行，和电表报告分别保留自己的基线与文件：

```bash
systemctl enable --now meterlink-health-report@ml-b81f3fc62e74.timer
systemctl start meterlink-health-report@ml-b81f3fc62e74.service
cat /root/workspace/meterlink-cloud/data/reports/ml-b81f3fc62e74/latest.txt
./status.sh --device ml-b81f3fc62e74
./samples.sh --device ml-b81f3fc62e74 --kind sensor --limit 10
./events.sh --device ml-b81f3fc62e74 --limit 100
```

模板 service/timer 位于 `systemd/meterlink-health-report@.service` 和 `.timer`，部署时复制到 `/etc/systemd/system` 并执行 `systemctl daemon-reload`。报告仍每10分钟生成一次；手动调用也可使用 `health_report.py --device <设备ID> --report-dir <独立目录>`。不要让两块设备共用同一个报告目录，否则最新文件及窗口基线会交替覆盖。

查已收到的数据看 `samples` 中的设备、boot、seq、采样UTC、接收UTC和两个原始寄存器。查未收到的序号看报告 `missing_sequence_ranges`：它从长期保留的 `seen_ranges` 中扣除已补齐的部分，列出真正未收到的连续区间、条数及前后相邻已收样本时间。明细被保留策略清理后，不会被重新算作“从未收到”；此时相邻样本时间可能为null，不捏造缺失记录的精确时刻。

`device_receive_gap/resumed` 记录接收空窗及恢复，`device_boot_seen` 记录新启动，`sequence_gap_observed/filled` 记录序号缺口及补齐；应结合云端自身连接事件解释。序号未收到既可能是485采集失败，也可能是本地缓存丢弃或传输问题。只靠云端不能判定故障电路位置，或证明设备曾读到但从未上传的数值。原始消息、逐条记录和长期事件的保留政策与前文相同。
