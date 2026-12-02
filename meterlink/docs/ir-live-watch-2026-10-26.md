# USB–RS485红外抄表器持续采集与MQTT（2026-10-26）

用户后续确认本轮电表读数正确，停止追加透传切换和通信测试；保留现有采集与上传。
新电表采用[分阶段接入与诊断流程](meter-onboarding-and-diagnostics.md)，避免直接用读数超时判断故障。

最新更新：15:16:28缓存由0变为非零。按厂家默认645-2007任务表及float32大端格式，
电能候选24.42 kWh、电压候选219.4 V、频率候选49.94 Hz；6个数据点各重复2次均通过CRC。
尚未读取实际任务配置或确认缓存采集时间，不能认定已与电表屏幕核对一致；详见末节。

## 已验证的状态

本轮COM9已由温湿度传感器换回早上的QY-IRA001红外抄表器，串口参数为115200/8N1。
直接查询两次均收到`01 03 04 00 00 00 00 FA 33`，地址1、功能03、寄存器1000–1001，
CRC正确，原始值为0、0。DL/T645-2007读地址和读正向有功总电能暂未收到回复。
本轮没有修改抄表器参数，没有写电表或执行拉闸等控制操作。

新增[持续采集程序](../tools/ir_meter_watch.py)与[DL/T645解析模块](../tools/ir_meter_protocol.py)。
15秒目标时长的集成测试在完成当前查询后退出，实际约20秒，完成3轮查询：

- Windows原生Python通过COM9取得3次抄表头Modbus正常应答。
- Windows采集进程向`broker.emqx.io:1883`以QoS 1发布，收到14次PUBACK。
- 独立WSL订阅进程实际收回14条事件，其中3条为抄表头缓存，无有效电表电能读数。
- 30项主机Python测试通过，包括协议匹配、损坏/截断/回显拒绝、缓存不冒充电表读数、
  旧/新645读电能解析以及未确认上传数据跨重启保留。

之后已启动无时长限制的独立Windows实时窗口。MQTT可重连、串口出错可重试；
关闭窗口、Ctrl+C、电脑睡眠/关机或WSL不可用会影响运行，本程序未安装开机启动服务。

## 使用方法

在项目根目录执行：

```bash
# 打开独立Windows实时窗口，持续运行；不会烧录ESP32。
meterlink/.venv/bin/python meterlink/tools/ir_meter_watch.py --launch

# 请求当前实例停止，等当前查询完成后释放COM9。
meterlink/.venv/bin/python meterlink/tools/ir_meter_watch.py --stop
```

WSL环境自动转交Windows Python访问COM端口；Windows负责串口、MQTT和提示音。
单实例锁避免同一运行目录重复启动。不要同时使用串口助手/厂商配置工具占用COM9。
切换参数前先停止当前实例，等窗口显示“采集已停止”再启动。例如已知电表表号且抄表器
已配置透明透传模式时：

```bash
meterlink/.venv/bin/python meterlink/tools/ir_meter_watch.py --launch \
  --mode transparent --address 123456789012
```

上面的表号为示例，必须换成实际12位通信地址，保留前导0。
`--mode modbus`只读抄表头缓存，`--mode transparent`只发原始645读查询，
默认`auto`依次尝试两种路径，不写设备的工作模式或红外参数。

轮询目标间隔5秒，单次查询窗口2秒，各查询顺序进行，超时较多时整轮会超过5秒。
自动模式查询内容：Modbus寄存器1000–1001；未知表号时尝试645-2007读地址；
645-2007读取正向有功总电能`00010000`；未成功时尝试645-1997对应`9010`。
真实电表返回表号后，后续使用该表号。未指定/未发现表号时使用全AA通配地址，
部分电表不接受此方式，需要指定真实地址。

## 实时显示和提醒

窗口持续打印TX/RX十六进制、正常/异常应答、超时及MQTT的PUBACK状态。
收到数据会打印分隔横线和`!!!`提示，并触发Windows提示音、改变窗口标题：

| 提示 | 已证明的内容 |
|---|---|
| 收到串口数据 | 串口有返回字节，协议需进一步校验 |
| 抄表头已回复 | 抄表头Modbus通信成功，显示原始寄存器 |
| 抄表头缓存值变化 | 与本次运行上一组值不同，采集时间/数据映射仍待确认 |
| 电表有效回复，读到表号 | 645方向、地址、长度和校验等匹配，电能尚未读到 |
| 有效电表读数 | 正常645电能回复匹配请求地址、控制码、DI、完整长度、校验及BCD格式 |

有效读数提示包含表号、kWh及645版本；声音提醒间隔30秒，期间每次读数仍实时打印和上传。
Modbus缓存变化会立即提醒。蜂鸣/系统提示音是否可听取决于Windows声音设置；醒目文字一直保留。

## MQTT和本地文件

- 服务器：`broker.emqx.io:1883`。
- 话题：`meterlink/ir/qyira001-usb-bench/telemetry`。
- 消息格式：`schema=meterlink.ir.v1`，含唯一`event_id`、时间、事件类型和原始帧。
- 使用QoS 1且不保留为retained消息；云端按`event_id`去重。
- 采集持续进行，网络线程独立上传；只在实际PUBACK后删除本地待传记录。
- 网络中断/进程重启后，SQLite待传队列会继续发送；历史数据保留其原采集时间。
- 本程序不是原`meterlink.bench.v1`格式，旧`mqtt_receive.py`有意只校验旧格式；
  订阅本话题可使用MQTTX或支持此新格式的云端消费者。

默认Windows运行目录：

```text
C:\Users\12646\AppData\Local\MeterLinkBench\ir-live\
  live.log          实时可读日志
  events.jsonl      历史事件与原始帧
  status.json       当前状态、进程PID、MQTT确认数、待传数及最近电表读数
  outbox.sqlite3    尚未被MQTT确认的事件
```

WSL对应`/mnt/c/Users/12646/AppData/Local/MeterLinkBench/ir-live/`。
运行数据使用Windows本地磁盘，因为实测WSL UNC共享目录不支持所需Windows字节范围锁，
不适合作为本程序的锁文件和SQLite WAL运行目录。源码仍在本项目中。

## 电表尚无回复时

[厂商文档](https://doc.qiyiot.com/product/porthub/QY-IRA001.html)说明：
RS485默认115200/8N1，红外默认1200/8E1，两侧参数独立。
程序只配置电脑RS485侧，不会擅自改变红外侧参数。

转换模式需要正确的电表通信地址、协议、红外参数及抄表任务。纯透传模式才适合直接发送
原始DL/T645帧；本程序的`auto`探测不会把转换模式自动切成透明模式。
把红外头贴上电表后仍无变化时，应先用厂商工具核对这些配置，位置应对准通信红外窗口。

厂商还明确说明红外超时或错误不会覆盖上一次有效数据。因此任何Modbus缓存值，包括0
和非0，都标记`freshness=unknown`、`meter_reading_valid=false`，不凭它确认本次光学链路成功。
真实645电能回复仅表示协议验证和解析通过，电表测量准确度未在本台架校准。

集成测试记录保存在本机忽略目录：
`meterlink/bench/results/ir-live/integration-summary.json`、`mqtt-received.jsonl`；
首次直接探测为`meterlink/bench/results/ir-live-initial-probe.jsonl`。

## Err-04及645-2007专项测试更新

用户补充屏幕实际显示`Err-04`，认为电表使用DL/T645-2007。
当前缺少该准确型号的故障代码说明，未把它认定为时钟电池欠压、市电欠压或其他具体故障，
也未将该字符串当作电量。用户尚未确认是否正常接入交流供电。

回溯日志发现，15:16:28曾触发`head_cache_changed`，1000–1001由`00000000`变为
`41C35C29`，即原始寄存器16835、23593。按float32高字在前解析为24.420000076，
以两位小数显示为24.42；这不是645原始BCD数据，不应再按BCD或再除以100。

在释放COM9后执行了两组有限645-2007专项查询，均保持PC侧115200/8N1：

| 对照组 | FE前导数 | 单条等待 | 查询内容 | 原始645应答 |
|---|---:|---:|---|---|
| 标准前导 | 4 | 5秒 | 读地址、正向总电能00010000、组合总电能00000000、电压02010100 | 4条均超时，0字节 |
| 延长前导对照 | 16 | 5秒 | 同上 | 4条均超时，0字节 |

4个FE为正常请求前导；16个FE仅为本轮对照选择，不代表规约要求。
未将电脑侧串口改成红外侧1200/8E1，也未写抄表器或电表配置。
由于尚未确认抄表器透明透传模式，以上无应答不能证明红外端实际发出过这些原始请求。

随后直接读Modbus寄存器6项，每项2次，12/12次正常回复且CRC正确：

| 起始寄存器 | 厂家默认645-2007任务项（实际任务表未确认） | 数据字节 | float候选值 |
|---|---|---|---:|
| 1000 | 组合有功总电能 | 41 C3 5C 29 | 24.42 kWh |
| 1010 | 正向有功总电能 | 41 C3 5C 29 | 24.42 kWh |
| 1100 | A相/单相电压 | 43 5B 66 66 | 219.4 V |
| 1106 | A相/单相电流 | 00 00 00 00 | 0 A |
| 1112 | 瞬时总有功功率 | 00 00 00 00 | 0 kW |
| 1144 | 电网频率 | 42 47 C2 8F | 49.94 Hz |

这些结果与默认浮点任务表相符，是当前可用的抄表头转换读取路径；但实际任务类型、表号、
倍率和数据更新时间仍需配置核对。电流/功率为0和电压/频率合理也不能单独证明采集时间，
尤其设备可能保留旧值。电表屏幕仍为Err-04，尚无累计电量页面读数可供准确度对照。

持续程序已增加`float32_be_candidate`字段，实时打印并上传浮点候选值，保留
`mapping=unconfirmed`、`freshness=unknown`、`meter_reading_valid=false`。
新的解析测试覆盖电能/电压不同DI、BCD倍率、扩展前导及非零缓存也不能直接标为验证读数；
包含全部旧测试的32项主机Python校验通过。

当前常驻实例改为每5秒读取已通的Modbus缓存路径：

```bash
meterlink/.venv/bin/python meterlink/tools/ir_meter_watch.py --launch \
  --mode modbus --protocol 2007
```

此处`--protocol 2007`只选择本程序的645查询类型，不会写入或确认抄表器内部协议配置；
在`--mode modbus`下不发原始645请求。若需重做原始645专项查询，先停止当前实例，再使用：

```bash
meterlink/.venv/bin/python meterlink/tools/ir_meter_watch.py \
  --protocol 2007 --diagnostic --timeout 5 --wake-bytes 4 --duration 1
```

时长限制在完成当前整轮后检查，因此`--duration 1`会执行一整轮而非1秒硬中断。
原始记录：`dlt645-2007-comparison.json`、`dlt645-2007-wake-4.log`、
`dlt645-2007-wake-16.log`、`gateway-register-confirm.jsonl`及`gateway-candidate-summary.json`，
均在`meterlink/bench/results/ir-live/`中。
