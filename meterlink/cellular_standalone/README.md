# 自主4G采集与EMQX批量上传固件

`meterlink_cellular_standalone 1.1.0`，ESP32-S3，ESP-IDF 5.5.1。上电自动运行，不需要电脑发送采集、AT或上传命令。使用已验证的ML307R-DL-MBRH0S01 AT接口，无Wi-Fi、NVS或PSRAM初始化，也不操作未知电源控制GPIO。1.1.0新增自建MQTT地址、设备独立账号、MAC绑定和连接日志脱敏；2026-11-27已烧录到 `ml-b81f3fc62e74`，用户放行1883后已验证通过4G直接连接自建Broker；云端持续入库并完成逐项载荷比对。当前boot为 `b8607cd2`，详见 [迁移说明](../mqtt_broker/README.md)。

| 接口 | ESP引脚及参数 |
| --- | --- |
| 485 TTL | TX17 / RX18，9600、8N1；从站1、03、起始0、读取2个寄存器 |
| ML307R | TX12 / RX11，115200、8N1 |
| 诊断控制台 | UART0，经CH340，115200；运行不依赖USB |
| 采集 | 51 ms周期，约19.6次/秒；响应完整到达时打单调微秒时间戳 |

## 联网与上传

独立UART2任务循环查询AT、模块型号、SIM、CFUN、CEREG及CGATT。正常注册或漫游注册后，使用模块已有的默认PDP，必要时执行 `AT+MIPCALL=1,1`，不猜测或重写APN、频段、SIM配置。未就绪时保留缓存并重试。模块须已正常供电和开机；本固件不猜测PWRKEY接线。

通过 `AT+MNTP` 使用厂商默认NTP服务器对时，校正为UTC后再发送数据。已实测该模块有UTC数字附带旧`+32`时区的情形；固件关闭自动时区更新，在需要时将RTC时区归零，并要求第二次NTP结果为`+00`，避免时间偏8小时。数据时间戳来自完整Modbus响应到达的ESP时钟，经网络时钟映射为UTC；绝对时间准确度受NTP、模块秒级输出及往返延迟影响，`clock_error_us`记录估计值。不是传感器内部测量时刻。

1.1.0 MQTT目标为 `8.138.246.166:1883`，需设备独立账号；QoS1、非retained、持久连接，主题：

```text
meterlink/standalone/ml-b81f3fc62e74/telemetry
```

主题中的设备ID由ESP MAC生成。凭据来自生成后被Git忽略的 `main/mqtt_credentials.local.h`，且绑定目标MAC；账号或密码不打印到串口。1883为MQTT/TCP，未启用TLS。客户端ID为 `ml-standalone-v1-<device_id>`。**模块MQTT会话5保留给此自主固件**；每次连接前断开其旧连接，避免ESP复位而4G模块仍有电时，旧会话自动重连与新会话互相踢线。UART2由单一固件任务独占。

每批按1024字节上限自适应打包，约30余条。上传采用 `meterlink.batch.v1`，记录数组字段为 `[seq, dt_us, r0, r1]`，逐条时间为 `t0_us + dt_us`，ESP原始时间为 `mono0_us + dt_us`。原始寄存器单位及倍率未确认。可用 [decode_sensor_batch.py](../tools/decode_sensor_batch.py) 展开为独立UTC时间戳记录。

发送失败保留同一批次、序号、内容和时间；只有本次提交包号与模块PUBACK匹配才从FIFO删除。断线后自动查询网络、重新连接并补传。QoS1可能重复，消费端按 `(device_id, boot_id, seq)` 去重。设备不依赖电脑订阅确认；测试电脑独立接收校验。

## 断线测试

控制台可选命令（换行结束）：

```text
STATUS
NET_PAUSE 30
NET_RESUME
```

`NET_PAUSE 30` 主动断开本应用的MQTT连接30秒，485采集继续，计时结束后由固件自动重新联网补传。它是MQTT连接中断测试，不等于切断运营商无线链路。`NET_RESUME` 可提前恢复。正常工作无需控制台命令。

RAM FIFO为2048条，在51 ms周期下约可缓存104秒。满时保留旧的未确认数据，丢新记录并明确增加 `dropped_new`；长期上行能力低于采集速度仍会耗尽缓存。没有掉电持久化功能。

USB断开但板子有正常独立供电时，采集和4G上传继续运行。若USB是唯一电源，拔USB是整板断电，RAM缓存会丢失；恢复供电后按新boot标识自动重新联网。串口打开时，开发板自动下载电路也可能触发复位。

日志包含 `AUTONOMOUS_READY`、`METERLINK_STATUS`、`TIME_SYNC`、`MQTT_CONNECTED`、`BATCH_PREPARED` 和 `BATCH_ACKED`。状态报告采集成功/失败、水位、丢新记录、上传重试及最后确认序号。无响应、异常帧或坏CRC不会生成占位测量。

## 构建与应用更新

在ESP-IDF 5.5.1环境中：

先按 [凭据生成步骤](../mqtt_broker/README.md) 生成本板的私有头文件。头文件和生成的应用均含凭据，不得提交到Git或公开发布。1.1.0在 `build_private_aliyun` 构建，旧 `build` 的1.0.1产物保留用于回退。

```bash
idf.py -B build_private_aliyun -D SDKCONFIG="$PWD/build_private_aliyun/sdkconfig" build
```

应用更新保留已有引导程序和分区表，只更新 `build/meterlink_cellular_standalone.bin` 到 `0x10000`。2026-11-26 老板 `b8:1f:3f:c6:2e:74` 的实际 factory 分区读回为 **1 MiB**，本应用为259696字节，可以容纳；其他板必须以各自读回的分区表为准。先备份原镜像并核对MAC，再烧录及校验哈希。常规全工程 `idf.py flash` 会同时更新bootloader/分区表，不能当作仅更新应用的命令。

主机核心测试：

```bash
gcc -std=c11 -Wall -Wextra -Werror -I main main/batch_core.c tests/test_batch_core.c -o /tmp/test_batch_core
/tmp/test_batch_core
```

核心测试覆盖FIFO满时保留历史、错误提交拒绝、环形回绕、注册状态、PUBACK包号与会话、时区/闰日、无效时钟和消息字节上限。主机Python解码器还核对逐条51 ms测试时间戳。
