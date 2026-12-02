# 开发板台架测试执行记录：2026-10-25

对应[测试固件与操作说明](../bench/README.md)。**已通过Windows COM8烧录实板，并验证ESP32→Wi-Fi→EMQX→Python接收。** 首次只检查WSL串口，漏查了Windows侧，已更正访问方法。用户拔掉外接下载RX信号后握手恢复；随后按用户要求停止整片备份，以115200波特率直接覆盖原应用。

## 已完成

| 项目 | 执行结果 |
|---|---|
| ESP-IDF+C测试固件 | ESP-IDF5.5.1、Xtensa GCC14.2.0，ESP32-S3目标编译及链接通过 |
| 默认配置 | RX GPIO15并启用内部上拉、9600/8N1、TX关闭；UART0下载口与业务UART1分开；临时Wi-Fi默认配置已进入产物 |
| 可选TX分支 | 独立`build-tx/`构建，TX GPIO16、方向GPIO4，编译/链接通过；未用于默认烧录包，未做物理收发 |
| 默认应用镜像 | 856944字节，1MiB app分区剩余18%；最终实板写入后Hash校验通过 |
| 电脑↔EMQX | `broker.emqx.io:1883` TCP连接成功；Python先订阅确认，再发布QoS1 probe并收回消息，退出码0 |
| PC消息校验 | 有效原始UART片段可接收；拒绝“有效电表读数”声明、十六进制错误、长度不符、未知来源及布尔类型序号 |
| 接收超时 | 向不可用本机端口测试，1秒超时且要求1条消息时退出码1，接收数量0 |
| 烧录工具 | Python语法检查通过；新增WSL→Windows Python桥接，实际访问COM8并成功识别芯片及Flash |
| 本地凭据 | 存在忽略的`bench/sdkconfig.local`，权限0600；已检查编译配置包含其defaults，未打印密码 |
| 实板烧录 | COM8、115200，bootloader/分区表/应用首轮均校验成功；补RX上拉后覆盖最终应用，再次Hash校验成功；应用写入49.5秒 |
| 实板Wi-Fi | 自动连接用户指定的G热点，获得IP `192.168.13.232`；实测发生初次认证重试后成功连接 |
| ESP32→EMQX→PC | 最终版本分两次接收8条消息：7条运行状态、1条未验证的启动UART字节；同一boot_id `ec1a2365` |
| RX空闲稳定性 | 启动收到单字节`FF`，其后至190325ms总计数保持1，UART错误计数0，样本丢弃计数0；未据此宣称模块通信通过 |

EMQX probe的本次设备ID为`pc-1601a90d73e44ebd88efc82367ae0231`，接收记录的UTC时间为`2026-10-25T13:05:03.746608+00:00`。消息明确标记`source=pc_broker_probe`和`meter_reading_valid=false`；**这条消息由PC发布，不是ESP32发出的数据**。记录位于本地`bench/results/pc-broker-probe.jsonl`，此生成文件不纳入源码。

默认应用bin的SHA256：

```text
c0322059ccdfe0693f62da43278a216098d7a6fc6bbbb90a1613720aee228f4c
```

本地烧录包位于`bench/build/meterlink-bench-esp32s3.zip`，包含bootloader、分区表、默认只接收固件、烧录清单、SHA256清单和Python工具。生成产物在忽略目录下，不随源码提交。

## 实板数据证据

最终固件的topic为`meterlink/bench/ml-2884858a55d8/telemetry`，已收到的最后一条状态由PC记录于`2026-10-25T13:42:06.762021+00:00`：序号40、运行时间190325ms、空闲堆231472字节、RSSI -28dBm、UART RX总计1字节、错误0、丢弃样本0。序号间隔来自两次有限时订阅，不代表设备丢失这些中间样本。

本地证据文件均位于忽略的`bench/results/`：`esp32-telemetry-stable.jsonl`、`com8-bench-final.log`、`com8-flash-final.log`和`build-and-connectivity.json`。

首轮实板测试发现未接线GPIO15会持续产生零字节与UART BREAK，之后补内部上拉并重新烧录。最终版本启动时仍记录了单字节`FF`，未验证来源，后续接收计数稳定；所有消息均为`meter_reading_valid=false`，没有把该字节当成电表数据。

## 本轮装配及未验证范围

- **备份已按用户要求停止**：921600读取曾损坏，460800可继续读取；用户明确要求无需备份，随即终止读取并改为115200直接覆盖。没有完成原镜像的整片备份。
- **RS485电气收发**：用户已拔掉模块TX到开发板下载RX的线；当前没有把模块TTL输出接到GPIO15进行实测，A/B端也没有另一设备。模块电源/地/型号/电平及方向控制仍需核实，不能把下载成功或MQTT上传成功当成485总线通过。
- **电表报文及4G链路**：未接电表和ML3702，未执行645/Modbus读取、4G拨号或模块AT指令。Wi-Fi只是台架网络，正式4G方案继续保留。

## 实板识别与下载接线定位

- Windows设备：CH340，COM8，USB VID:PID=`1A86:7523`。
- 芯片：ESP32-S3 QFN56，revision v0.2，晶振40MHz。
- PSRAM：8MB AP_3v3；Flash识别16MB，manufacturer `0b` / device `4018`。
- 实板MAC：`28:84:85:8a:55:d8`，测试topic为`meterlink/bench/ml-2884858a55d8/telemetry`。
- 原固件串口启动日志识别为`xiaozhi` v1.9.2，已保存本地`bench/results/com8-before-flash.log`。
- 原接线时可以读到启动日志，但下载握手提示`Download mode successfully detected ... serial TX path seems to be down`。用户拔掉“RS485模块TX→板RX”后，同一COM8、同一下载工具成功握手，支持该外接输出干扰下载RX路径的判断。未量电气波形，不能仅凭这次操作推断具体电压或器件损伤。
- Windows工具环境独立放在当前用户`AppData/Local/MeterLinkBench/python312`，使用Python3.12.10及esptool4.12.0；未更改全局PATH或USB设备绑定。

## 参考

- [EMQX公共MQTT服务器](https://www.emqx.com/en/mqtt/public-mqtt5-broker)：本次页面读取成功，确认TCP1883和TLS8883；本轮使用1883进行非敏感测试。
- [台架源代码](../bench/main/bench_main.c)、[Python订阅程序](../tools/mqtt_receive.py)、[备份烧录工具](../tools/board_tool.py)。
