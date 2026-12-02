# ESP32 与 ML307R 独立链路复测

本轮用户重新检查供电及接线，Net 灯开始闪烁。两套设备分别开发：

| 端口 | 设备 | 当前工作 |
|---|---|---|
| COM9，CH340 | USB–RS485 → QY-IRA001 → 电表 | 红外读表/模式切换；持续采集由电脑网络上传 MQTT |
| COM10，Espressif 303A:1001 | 原生 USB → ESP32-S3 → 4G 子板 | AT、SIM、驻网和蜂窝 MQTT 测试 |

最终整合为 ESP32 经 RS485 读表、经 4G 上传。当前两套独立测试不能表述为已整合。

## 当前硬件与固件

- 4G 子板 TXD → ESP32 GPIO11（UART2 RX）。
- 4G 子板 RXD ← ESP32 GPIO12（UART2 TX）。
- 模块按其 Mini 核心板资料使用 VIN 供电，EN → VIN，与 ESP32 共地。
- UART2：115200、8N1、AT 命令 CR 结束。
- 用户当前插入的是开发板原生 USB。旧固件控制台为 UART0/CH340，故 COM10
  最初不能响应 `CELL_PINS`，这时尚未真正发送 AT 给模块。
- 已构建 `bench/build-usb` 原生 USB Serial/JTAG 控制台版本，以 115200 请求速率覆盖烧录 COM10，
  esptool 确认 S3、16MB Flash、MAC 28:84:85:8A:55:D8，烧录 Hash 校验通过。
  应用 861008 字节；未备份原镜像，未对 COM9 烧录。
- GPIO17/18 的独立 UART1 功能保留；当前没有将 COM9 当作其外设。

原生 USB 配置文件为 `bench/sdkconfig.usb-console`。当前现场构建复制原有生成配置中的本地
Wi-Fi等设置，再将控制台改为原生 USB；没有改变现有 `bench/build` 的 CH340 产物。
新建工作区可用：

```sh
cd meterlink/bench
idf.py -B build-usb -D SDKCONFIG=build-usb/sdkconfig \
  '-D SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.usb-console' build
```

已有生成配置优先于 defaults；更换控制台时必须统一已有 SDKCONFIG，不能只添加 defaults
就假定旧配置已改变。原生 USB 占用 GPIO19/20，本次外设引脚为11/12、17/18，没有冲突。

## 已取得的真实 AT 回复

| 指令 | 本轮回复 | 结论 |
|---|---|---|
| `AT` | `+MATREADY`、`OK` | 已取得真实应答，不再仅有回显 |
| `ATI` | `CMCC / ML307R / ML307R-DC-MBRH0S01 / OK` | 实际模块为 ML307R |
| `AT+CGMM` | `ML307R / OK` | 型号再次确认 |
| `AT+CPIN?` | `+CPIN: READY / OK` | SIM 已初始化，不能由此判断套餐/余额 |
| `AT+CFUN?` | `+CFUN: 1 / OK` | 正常功能模式 |
| `AT+CSQ` | `+CSQ: 99,99 / OK` | 未取得有效信号测量，不是 99% 信号 |
| `AT+CESQ` | `99,99,255,255,255,255 / OK` | 扩展信号测量未知 |
| `AT+CEREG?` | `+CEREG: 0,0 / OK` | 本轮未注册，不能视为已联网 |
| `AT+CGATT?` | `+CGATT: 0 / OK` | 分组服务未附着 |
| `AT+COPS?` | `+CME ERROR: 30` | 手册定义为 no network service |
| `AT+MIPCALL?` | 仅 `OK`，无 IP 信息 | 尚无可验证的数据连接 |

LED 闪烁本身不能替代上述驻网和数据连接检查。当前尚不能宣称 4G 已上传 EMQX。
用户随后明确确认**尚未连接蜂窝天线**。先补齐匹配的蜂窝天线，再进行驻网与MQTT复测。
该缺项不能单凭软件弥补，也不能在未复测前保证接上即一定成功。
已做90秒、19次注册查询，始终返回0,0；之后按官方流程做一次CFUN=0/1重新启用射频，
两条均返回OK，最终保持正常功能模式1。获知未接天线后停止追加联网探测。

## 已准备的蜂窝 EMQX 测试程序

工具：[ml307_mqtt_test.py](../tools/ml307_mqtt_test.py)。
它通过 ESP32 C 固件的 UART2 控制台发送 AT，MQTT 连接和发布在 ML307R 内部完成。
电脑仅做独立订阅，不发布测试消息，也不将 ESP32 的 Wi-Fi 发布当作蜂窝测试成功。
该阶段仍由电脑编排 AT，并非 ESP32 上电自动执行的完整蜂窝业务状态机。

```sh
meterlink/.venv/bin/python meterlink/tools/ml307_mqtt_test.py \
  --port COM10 --network-wait 90 \
  --output meterlink/bench/results/cell-repower-mqtt.jsonl
```

流程：AT → 型号 → SIM → 正常射频功能 → 限时等 CEREG=1/5 → CGATT=1
→ 查询默认 PDP，必要时 MIPCALL=1,1 → 电脑订阅 → 模块 MQTTCONN
→ 模块 MQTTPUB（QoS1）→ 等模块 PUBACK → 电脑收到完全相同随机标记。
网络未注册时报告未完成，不盲写 APN，也不发送后续 MQTT 连接命令。

使用会话 5；若已占用则退出。测试配置仅用于该临时会话，保留并恢复编码设置，
结束时释放建立的 MQTT 会话。消息为无电表读数和个人信息的短测试字符串。
服务器 `broker.emqx.io:1883`，话题每轮随机生成，例如
`meterlink/cellular/ml307r-<随机标记>/test`，避免其他设备或旧 retained 消息冒充成功。
真正通过时必须记录 `cellular_mqtt_verified`，同时含模块 PUBACK 和独立电脑接收证据。

## 官方资料依据

均来自用户提供的[ML307R资料子页](https://rcnz2dw2xfpt.feishu.cn/wiki/WA6ewzjgVi2oE1kQKlOcaW2Fnif)
中的《ML307R_AT版本资料》附件，已读取正文，本地缓存位于忽略目录
`bench/results/mini-core-docs/AT-documents/`：

- 《AT Commands Reference Guide 4G Series V1.8.1》：CR 结束、ATV/ATQ结果格式、
  CGMM、CPIN、CFUN、CSQ/CESQ、CEREG、CGATT、COPS 及错误码 30。
- 《ML307R 通信流程示例 V1.0.1》第11–12页：正常功能模式、驻网检查、默认承载、
  MIPCALL 查询与激活；不把示例 cmnet 当作用户 SIM 的已确认 APN。
- 《MQTT 用户手册 V6.7.0》第11–20、24–28页：MQTTCFG、MQTTCONN、MQTTPUB、
  MQTTSTATE、MQTTDISC，异步 conn/puback，输入 Hex 编码及 payload 实际字节长度。

原始日志：`cell-repower-20261026.jsonl`、`cell-repower-network.jsonl`、
`cell-repower-mqtt.jsonl`、`native-usb-build.log`、`native-usb-flash.log`。

## 用户要求未接天线继续测试

随后按用户明确要求，在未接蜂窝天线的现状下又做了一轮有限实验：

1. COM10 上 AT、型号、SIM、正常功能模式检查通过；等网络60秒、查询13次，
   始终 `+CEREG: 0,0`、`+CSQ: 99,99`。
2. 依据 AT 手册 V1.8.1 第5.2节发送 `AT+COPS=0`，主动选择自动选网。
   模块返回 `OK`，只能证明指令被接受，仍需检查注册结果。
3. 再次限时等网络30秒，仍未注册、信号未知，未进入 PDP/MQTT 发布阶段。

结果：本轮无天线条件下没有建立蜂窝网络，不能完成4G到EMQX上传；
这不是串口或SIM初始化失败，也不能单凭本轮实验认定未联网只有一个原因。
COM9红外持续采集与电脑网络MQTT上传保持运行，两条链路分别记录。
未重新烧录固件、未猜写APN或锁定频段，选网保持自动模式。

完整结果见忽略目录 `bench/results/cell-no-antenna-summary-20261026.json`，
原始帧见同目录 `cell-no-antenna-retest-20261026.jsonl`、
`cell-no-antenna-autoreg-20261026.jsonl`、
`cell-no-antenna-after-autoreg-20261026.jsonl`。

## 接上天线并补充供电后的成功验证（2026-11-01）

用户接上蜂窝天线后重新测试；期间还发现一次“模块未供电”，补电后才进行有效复测。
ESP32 重新烧录 CH340 控制台台架固件到 COM8，未操作 COM9。

有效回复如下：

| 查询 | 回复 | 结论 |
|---|---|---|
| `ATI` / `AT+CGMM` | `ML307R-DC-MBRH0S01` / `ML307R` | 实际模块确认 |
| `AT+CPIN?` | `+CPIN: READY` | SIM 就绪 |
| `AT+CSQ` | `+CSQ: 18,99` | 已取得有效信号 |
| `AT+CEREG?` | `+CEREG: 0,1` | 已注册本地网络 |
| `AT+CGATT?` | `+CGATT: 1` | 分组网络已附着 |
| `AT+MIPCALL?` | `+MIPCALL: 1,1,"10.132.210.240"` | PDP 已有 IPv4 |

随后按官方 MQTT 手册在会话 5 完成闭环：

1. 电脑先订阅随机主题 `meterlink/cellular/ml307r-98eb9fc59b374832/test`。
2. 模块通过 `AT+MQTTCONN=5,"broker.emqx.io",1883,...` 收到
   `+MQTTURC: "conn",5,0`。
3. 模块使用 ASCII 输入模式发布 `meterlink-cellular-98eb9fc59b374832`，
   收到 `+MQTTPUB`、`OK` 和 QoS1 `+MQTTURC: "puback",5,...`。
4. 电脑订阅端收到完全相同的随机消息，记录为
   `cellular_mqtt_verified`；电脑端没有代发该消息。
5. 发送 `AT+MQTTDISC=5` 后，清理核对 `AT+MQTTSTATE=5` 返回状态 3，AT 仍返回 `OK`。

十六进制输入模式在首次尝试时没有返回发布结果码；根据 ML307R MQTT 手册的输入编码和
长度规则，测试工具改为 ASCII 输入模式，避免把测试失败误判为网络失败。工具仍保存并恢复
测试前的编码设置。成功原始记录：`cell-powered-mqtt-ascii-20261101.jsonl`；清理记录：
`cell-powered-cleanup-check-20261101.jsonl`；固件覆盖记录：`cell-antenna-com8-flash-20261101.log`。

因此，当前已验证：**天线＋供电＋ESP32 UART＋ML307R＋蜂窝网络＋EMQX＋电脑订阅**完整打通。
这仍是台架测试消息，尚未把红外电表读数接入同一条 ESP32 4G 发布任务。
