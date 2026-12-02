# USB-RS485 → ESP32-S3 → ML307R → MQTT 实测固件

此工程用于自焊板的独立蜂窝链路测试。ESP32 作为 USB Host 控制插入 USB-A 母口的 USB 转 RS485 转换器，读取目前已验证能回应 Modbus RTU 的温湿度变送器。ML307R 在模块内完成蜂窝联网与 MQTT；电脑只订阅，不替设备发送采集数据。

## 已用连接

| ESP32-S3 引脚 / 接口 | 连接 |
| --- | --- |
| GPIO19 | USB-A D− |
| GPIO20 | USB-A D+ |
| USB-A VBUS | 独立、可靠的 5 V 供电 |
| USB-A GND | 系统共地 |
| GPIO12 / UART2 TX | ML307R RX |
| GPIO11 / UART2 RX | ML307R TX |
| UART0 下载桥 | 烧录、日志与诊断控制台，115200 |

GPIO19/20 当前用于 USB Host，不能同时用于电脑原生 USB 控制台。4G 子板按其 VIN/EN 规格供电并共地，不能把子板 VIN 与裸 ML307R 的 VBAT 规格混用。转换器的 RS485 端接传感器；RS485 电气接口与 Modbus 报文协议是两层不同的东西。

当前请求固定为 `9600 8N1`、从站 1、功能码 03、起始寄存器 0、数量 2。完整请求为 `01 03 00 00 00 02 C4 0B`。只有匹配地址、功能码、长度且 CRC 正确的响应才进入上传队列；缺少厂商寄存器表时保留原始寄存器，不猜测物理单位。此台架程序不自动枚举新设备的波特率、从站地址或寄存器表。

## 运行与恢复

- 采集任务约每 5 秒读取一次，USB 等待上限 1.2 秒。4G 联网任务独立运行，45 秒 MQTT 超时不阻塞采集。
- 只有一个任务访问模块 UART；串口诊断通过消息队列交给该任务执行。
- 联网先检查 AT、SIM、射频模式和 CEREG 注册，再检查附着、PDP 和 MQTT。未注册时不盲目尝试 MQTT，不猜写 APN。
- 0.4.0 起未注册时持续等待，不再定期重启射频或重新选网。LTE 退避计时器可能超过十分钟，也可能跨重启保留；不把固定 600 秒当成覆盖所有网络退避的保证。射频查询失败时先返回，不因未知状态直接写 `CFUN=1`。
- MQTT 连接等待异步 `conn`，QoS 1 发布等待与本次 `MQTTPUB` 会话和包号一致的完整 `puback`，不能仅凭 `OK` 算上传成功。
- MQTT 客户端 ID 使用设备 MAC 派生值；消息包含设备、启动标识、采集序号、采集时的运行时间和两项原始寄存器。
- RAM 队列保存 128 条待确认样本，PUBACK 后移除。以现场 5.020 秒采样间隔约覆盖 10 分 43 秒。队满保留旧样本、丢弃新样本并明确打印序号；掉电会丢失待传数据。此镜像尚未实现 Flash 离线持久化。

## 编译、烧录与独立订阅

在 ESP-IDF 5.5.1 环境构建：

```bash
cd meterlink/usb485_host_test
idf.py build
```

从仓库根目录，先核对端口身份，再操作自焊板；本次现场自焊板为 COM8，现成开发板为 COM9，重新插拔后可能变化。

```bash
meterlink/.venv/bin/python meterlink/tools/board_tool.py list
meterlink/.venv/bin/python meterlink/tools/board_tool.py flash \
  --port COM8 --build meterlink/usb485_host_test/build --flash-baud 115200
meterlink/.venv/bin/python meterlink/tools/board_tool.py monitor \
  --port COM8 --baud 115200 --reconnect --log meterlink/bench/results/cellular-live.log
```

工具在 WSL 看不到转接串口时通过已有 Windows Python 桥访问 COM 口。烧录默认直接覆盖，不备份。一个端口同时只能由一个进程持有；已经有监控进程时应先释放它。

`--reconnect` 在串口异常后每秒重试打开，记录 UTC 时间及主机观察缺口；不会在重连时自动复位或重放命令。只有显式传入 `--reset` 时才在首次成功打开后尝试一次 RTS 复位。主机缺口内设备是否重启可能未知，日志汇总按观察窗口分段，不把缺口前后的采集计为连续运行。

电脑独立订阅：

```bash
meterlink/.venv/bin/python meterlink/tools/usb485_mqtt_receive.py \
  --expected-device ml-b81f3fc62e74 \
  --output meterlink/bench/results/cellular-mqtt.jsonl
```

测试 broker 为 `broker.emqx.io:1883`，主题为 `meterlink/usb485/test`。接收端验证消息结构和数值范围，拒绝 retained 历史消息，按设备与启动标识分别核对序号；可以用 `--expected-boot` 再限定一次启动。公开主题和 MAC 标识适用于现场联调，不构成设备身份认证。

## 在线只读诊断

在同一串口控制台输入 `MODEM ATI` 或 `MODEM AT+CEREG?` 等命令。允许的完整列表：

```text
MODEM AT
MODEM ATI
MODEM AT+CGSN=1
MODEM AT+MCCID
MODEM AT+CPIN?
MODEM AT+CFUN?
MODEM AT+CSQ
MODEM AT+CEREG?
MODEM AT+CGATT?
MODEM AT+COPS?
MODEM AT+MIPCALL?
MODEM AT+CEER
MODEM AT+CESQ
MODEM AT+MUESTATS="radio"
MODEM AT+MUESTATS="cell"
MODEM AT+MUESTATS="sband"
MODEM AT+MLOCKFREQ?
MODEM AT+MBAND?
MODEM AT+MBAND=?
MODEM AT+MUECONFIG="autoconn"
MODEM AT+CEER=?
MODEM AT+CRSM=?
```

也可在打开监控时发送，不复位板卡或打断现有注册等待：

```bash
meterlink/.venv/bin/python meterlink/tools/board_tool.py monitor \
  --port COM8 --command 'MODEM ATI' --command 'MODEM AT+CEREG?' \
  --log meterlink/bench/results/cellular-live.log
```

日志应包含 `DIAGNOSTIC QUEUED`、对应 BEGIN/END 和模块的真实回复。白名单之外的输入会被固件拒绝；诊断与联网共用 UART 所有者，网络命令执行期间可能稍后才处理。

扩展网络查询依据与 ML307R 型号限制见[官方只读诊断指令核对](../docs/ml307r-readonly-network-diagnostics-20261104.md)。`AT+CEER` 不带问号是查询扩展错误；`MUESTATS` 带手册规定的类型参数；频段操作只接受查询式，不能发送用于恢复配置的裸 `AT+MBAND`。

## 本轮证据与后续工程

[2026-11-04 实测复核](../docs/usb485-cellular-retest-20261104.md)记录实际采集、注册、PUBACK、独立订阅与缓存限制。[日志复核工具](../tools/usb485_log_summary.py)按设备、启动和完整 payload 对照串口发布与电脑订阅证据。

电鸿板级预适配位于独立的 [electric_harmony](../electric_harmony/README.md) 工程，使用另一块开发板验证，不占用本板的传感器与 4G 链路。
