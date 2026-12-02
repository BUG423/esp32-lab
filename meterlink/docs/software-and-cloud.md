# 固件实现与云端 MQTT 契约

更新：2026-10-21。设备端集成已完成并交叉编译，云端服务未部署。以下字段对应实际代码，不包含尚未实现的曲线或管理页面。

## 组件与状态机

| 组件 | 实现 |
|---|---|
| `main.c` | 单写入者控制器：校验引脚/配置 → 采样 → 持久化 → 有界网络窗口 → 关外设 → 深睡 |
| `ml_profile.c` | 编译期嵌入 JSON；严格检查地址、版本、UART、DI/寄存器和字段范围 |
| `ml_bus.c` / `meter_ir.c` | 选择红外 UART2 或隔离 RS485 UART1，前导 FE、RTS 半双工、超时/有限重试 |
| `meter_protocol` / `meter_read` | 645-1997/2007 只读与 Modbus03/04；地址、方向、DI、CRC、数量、异常检查 |
| `meter_queue` / `ml_store.c` | 独立 NOR 分区、CRC、最后提交、扫描恢复、逐条 ACK、整扇区回收 |
| `ml_network.c` | 官方 esp_modem C API，SIM7600 或需验证的 generic PPP；关机/断电 |
| `ml_mqtt.c` | TLS、订阅 ACK 后再发布、QoS1、一次一条、匹配云端落库 ACK 后回收 |
| `ml_time.c` | UTC、时间质量、可选 DS3231 检查 OSF、联网 SNTP |

固件只发 645 读请求、Modbus 03/04，不写表、不改费率、不拉合闸；不包含自动地址扫描。原始数据除 DI 后保留，按 profile 解码无符号 BCD 或整数；有符号/浮点/交换字序暂用 raw。645 后续帧明确报不支持。一个 profile 最多8点，不并发轮询多个表。

当前顺序控制器避免并发修改 Flash。MQTT 回调仅把已校验 ACK 投递到队列，由控制器写 Flash。采集/上传时间过长会延后下一轮并日志告警，高频持续采样需后续拆任务。

## 本地记录与恢复

Flash `storage` 从 0x210000 起，大小 0x5F0000（5.9375MiB），subtype0x40，非文件系统。每槽512B：32B头+最多480B载荷，当前 `ml_record_t` 使用编译器 ABI 的二进制布局，版本1。CRC 覆盖身份/长度/载荷，先写头与载荷，最后写提交标志；ACK 是单独可单向写入的字。只有扇区内无待确认记录时才能擦除。

重启扫描：未提交半写槽隔离；已提交待确认记录 CRC 错误则停机诊断，不格式化。ACK 半写重启允许重发；MQTT/Flash异常不抹掉证据。主机 NOR 仿真已测试逐字节写/擦中断，物理 Flash 的真实掉电特性仍需实测。

NVS 保存设备代际 stream_id 和64序号的预留租约；重启烧掉未用租约，seq 允许空洞，不复用。设备标识来自 MAC，stream_id 为首次初始化生成的32位十六进制字符标识。NVS与队列必须一致，不能仅擦 NVS 后把原队列重新命名。即使深睡唤醒也重新预留，NVS 写入量需纳入长期寿命试验。

队列 12,160 槽，按每5分钟一个点：

| 每轮数据点数 | 每天记录 | 理论满容量天数 |
|---:|---:|---:|
| 1 | 288 | 42.22 |
| 2 | 576 | 21.11 |
| 3 | 864 | 14.07，几乎无余量，不作为14天保证 |
| 8 | 2304 | 5.28 |

失败采集也占槽。三点以上若需14天离线，建议扩容至16MB并重新分区/验证，或使用外置 Flash、降低频率；外置 Flash 尚未实现。分区没有 OTA 槽。缓存满时拒绝新增，保留未确认旧记录，日志提示新样本丢失；不保证容量外持续断网的数据完整性。

## MQTT 主题与消息

设备只发布 `meterlink/v1/devices/{device_id}/telemetry`，订阅同设备 `.../ack`。建议每设备独立 TLS 凭据/主题 ACL：设备不可发布 ACK，云端消费者才有 ACK 发布权。MQTT QoS1 的 PUBACK 不能触发 Flash 回收；消息不 retain。

以下为格式示例，不是真实测量：

```json
{
  "schema_version": 1,
  "device_id": "ml-001122334455",
  "stream_id": "0123456789abcdef0123456789abcdef",
  "seq": "65",
  "meter_id": "meter-A",
  "profile_version": "site-A-1",
  "point": "import_active_energy",
  "unit": "kWh",
  "scale": -2,
  "status": 0,
  "exception": 0,
  "protocol": 1,
  "interface": "ir",
  "raw_hex": "78563412",
  "time_quality": "holdover",
  "sampled_at": 1792500000,
  "value_scaled": "12345678"
}
```

`protocol`: 0=645-1997，1=645-2007，2=Modbus。`status` 是 ESP-IDF 错误码，0成功；`exception` 是表计异常码。实际值=十进制字符串 `value_scaled` × 10^scale，例中为123456.78kWh；云端使用 Decimal，seq 用 BIGINT/NUMERIC 或字符串，勿转浮点。

没有有效 UTC 时 `sampled_at:null`、`time_quality:invalid`；失败或仅 raw 时 `value_scaled:null`。时间质量另有 sntp / holdover，深睡/RTC恢复视为 holdover。SNTP/RTC不会回写历史样本，事件顺序按 seq。当前未实现 time_epoch、漂移估计和校时事件，云端不应假设 sampled_at 严格递增。

## 云端落库 ACK

数据库事务提交后，向该设备 ACK 主题发送如下**非 retain**消息：

```json
{"device_id":"ml-001122334455","stream_id":"0123456789abcdef0123456789abcdef","seq":"65","status":"stored"}
```

三个身份字段必须精确匹配当前在途记录；seq 必须为十进制字符串。错误设备/代际/未来序号、未发布记录和 retained ACK 被忽略。ACK 消息应小于512B，固件支持分片接收；一次仅有一条记录在途，默认等待10秒，未确认就保留记录退出窗口，下次重发。

服务端流程：

1. Broker 验证凭据和 ACL，消费者再验证消息设备与获准主题一致、schema和字段有效。
2. 数据库以 `(device_id, stream_id, seq)` 为唯一键。在事务中插入采样记录和原始载荷；重复键需检查内容一致，不一致时隔离报警。
3. 提交成功后发送对应 stored ACK；若先提交后崩溃，设备重传，消费者识别相同内容并再次 ACK。数据库失败或身份冲突时不发 stored。
4. 查询服务从数据库取能量累计值/功率等生成曲线。累计电量差分须处理换表、清零、回滚和时间无效，不能把跨表或错误样本直接连成曲线。

PostgreSQL 表结构起点（非已部署服务）：

```sql
CREATE TABLE meter_samples (
    device_id TEXT NOT NULL,
    stream_id TEXT NOT NULL,
    seq NUMERIC(20,0) NOT NULL CHECK (seq > 0),
    sampled_at BIGINT,
    received_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    payload JSONB NOT NULL,
    PRIMARY KEY (device_id, stream_id, seq)
);
```

`ON CONFLICT DO NOTHING` 本身不足以检查内容冲突，需要事务里读取原载荷对比。消费者重启、数据库ACK窗口、Broker重启、重复/乱序ACK等必须做集成测试；仅打开 MQTT Explorer 看见消息不能算落库闭环通过。

## 网络、安全与扩展边界

使用 esp_modem 1.4.0 PPP，TLS/MQTT 在 ESP32 上运行；官方 C 示例：[pppos_client](https://github.com/espressif/esp-protocols/tree/modem-v1.4.0/components/esp_modem/examples/pppos_client)。每次窗口后主动关机并断电，避免 4G 常驻耗电。失败退避有上限，暂未加入跨设备随机抖动或依据电量的动态预算。

默认校验 TLS 主机名、CA和有效期；私有CA可嵌入，默认使用IDF证书包。不支持跳过证书校验。普通SNTP不认证，生产需可信时间引导；凭据安全存储/轮换、Flash加密、安全启动和签名OTA未实现。完整配置见 [固件指南](firmware-guide.md)。

云端建议先复用已有 MQTT；没有则 Mosquitto/EMQX + 消费者 + PostgreSQL。云端部署、设备注册、告警、曲线及运维页面不在本次已实现固件中。
