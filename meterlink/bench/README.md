# 开发板台架测试：UART／RS485 → Wi-Fi → EMQX → 电脑

2026-11-12，现成开发板与独立TTL–RS485模块的GPIO19/20组合已读通：
**RX19/TX20、9600 8N1、地址1、03、起始0、读取2个寄存器**，最终确认40/40正常应答，
其中WSL直接读取5/5；[完整记录及接线前提更正](results/20261112-standalone-19-20/README.md)。
这是独立模块组合的实测，原自焊PCB的故障仍需另行对照。

2026-11-12 后续双开发板实验：自焊板当前为0.3.1旁听镜像 `profiles/passive-19-20.defaults`，
IO20输出关闭、IO19接收并继续Wi-Fi上传；现成板负责只读查询。
两种TTL软件方向和两种A/B极性的四组实验均未获得设备应答，详见
[双开发板对照及最终状态](results/20261112-external-master/README.md)。
候选 `uart485-rx20-tx19.defaults` 仅已编译，方向推断未验证为根因，尚未刷入。

2026-11-12 自焊板复测使用独立配置 `profiles/uart485-19-20.defaults`：
模块 TXD → ESP RX19、模块 RXD ← ESP TX20，CH340/UART0 保留下载及日志，
关闭可选的 UART2/4G 诊断，启用 16MB Flash 与 8MB Octal PSRAM。
Wi-Fi 凭据继续从忽略的 `sdkconfig.local` 加载；硬件 profile 最后加载，覆盖该文件中的旧引脚配置。
本轮结果及原始证据见 [2026-11-12 复测记录](results/20261112-wsl-wifi/README.md)。

```bash
source /home/zss/workspace/repo_governance_work/archive_esp32/esp/esp-idf/export.sh
cd meterlink/bench
idf.py -B build_uart485_19_20 -D SDKCONFIG=build_uart485_19_20/sdkconfig \
  -D METERLINK_BENCH_PROFILE=profiles/uart485-19-20.defaults build
```

该配置会将成功放入 MQTT outbox 的完整消息以 `BENCH_SAMPLE` 写入控制台，
用于与电脑独立订阅的数据按设备、启动编号和序号比较；放入 outbox 本身不代表服务器收到了消息。
启动时先释放 GPIO19/20 的原生 USB 所有权，再配置 UART，适用于当前 TTL 转 485 模块接线。

如果 USB-A 母口接的是 USB 转 RS485 VCP，而不是 GPIO17/18 外置 UART 收发器，请使用独立的 [USB Host + Wi‑Fi 固件](../usb485_wifi_host/README.md)。它会覆盖当前 4G 镜像，切换前先停止 COM8 监控。

最新接线及实测见[GPIO17/18温湿度与GPIO11/12的4G模块测试](../docs/bench-rs485-cell-2026-10-26.md)。

新增：[红外头自动切换与实表验证](../docs/qyira-mode-switch.md)、
[独立ESP32/4G链路复测](../docs/cellular-repower-test.md)。
两套设备独立运行：COM9为USB–RS485红外抄表头，COM10为原生USB连接的ESP32。

本项目是ESP32-S3-N16R8开发板的独立ESP-IDF+C测试固件，不使用正式固件的旧引脚及4G驱动。上电后自动连接已配置Wi-Fi、连接`broker.emqx.io:1883`，每5秒发送一次运行状态；串口收到字节时另发原始十六进制片段。

**Wi-Fi仅用于台架验证。正式野外设备采用4G接入。** 用户称为ML370R的子板，
已通过UART2 RX11/TX12的ATI和CGMM识别为ML307R；串口和SIM正常，网络结果见复测记录。
当前固件的自动MQTT发布仍走Wi-Fi；新增4G通道先做AT识别，不能据此声称4G上云已经实现。

## 1. 当前配置与测试边界

- 目标：ESP32-S3，16MB Flash，DIO/40MHz。测试固件不依赖PSRAM。
- 默认Wi-Fi：使用用户本轮提供的配置，SSID为`G`，已在本地`sdkconfig.local`设置并编入当前产物。无需配网网页。该文件不纳入Git，密码不写进日志或MQTT。
- Wi-Fi必须可提供2.4GHz接入；手机热点也要启用兼容2.4GHz模式。
- 当前构建：UART1，RX=GPIO18、TX=GPIO17，9600/8N1；每5秒发送一次常见温湿度
  Modbus RTU 查询（从站1、功能码03、起始寄存器0、读取2个寄存器）。
- 响应必须匹配本次查询的地址、功能码、长度和 CRC，且处于1秒应答窗口内。
  校验通过后使用 `source=modbus_response` 上报原始帧及 `modbus.register0/register1`。
  未拿到传感器寄存器表前不换算温湿度，`sensor_reading_valid=false`。
- 支持功能码03/04读取及对应异常响应83/84；异常码可确认对端在通信，但不代表读数有效。
- USB串口控制台可动态调整查询参数，电脑脚本可做有限的只读参数探测，详见下文。
- RX启用内部上拉以保持未接线时的串口空闲高电平；首次实板测试发现悬空输入噪声后已补此配置。连接模块时仍须正常供电、共地，并确认输出电平。
- GPIO43/44保留给板载USB转串口下载/日志；Windows COM8为CH340。
  GPIO17/18用于RS485，GPIO11/12用于4G；这四个引脚不占用原生USB的GPIO19/20。
- 串口原始字节不代表合法电表读数；所有消息都设置`meter_reading_valid=false`。
- RAM样本队列为16条，MQTT QoS1 outbox上限32KiB。断电会丢失这份测试固件的RAM数据；正式终端的Flash缓存不属于此测试固件。

## 2. 接线：先核电压，再接收

RS485收发器通常没有可查询的地址、版本或“AT命令”；它转换的是电气信号。A/B端未连接另一个收发器/设备时，收不到字节是正常状态，不能据此判断模块损坏或通过验收。

2026-10-26曾按用户要求保留接线、在固件中交换GPIO19/20的方向。地址1的14组查询仍无
接收字节，测试后恢复RX19/TX20；这不能证明任一接法已通过验证。具体结果见本轮测试记录。

| 模块TTL侧 | 开发板连接 | 说明 |
|---|---|---|
| GND | GND | TTL侧必须共地，只有一根信号线不够 |
| VCC | 按模块手册供电 | 未确认型号前不能只凭TX/RX字样决定接3.3V还是5V |
| 模块的TTL输出，常标TX或RO | **GPIO18** | 要确认实际输出电平可接3.3V输入；5V供电的模块不一定输出3.3V |
| 模块的TTL输入，常标RX或DI | **GPIO17** | 固件发送 Modbus 查询；用户确认模块没有外露DE/RE，当前按自动方向测试 |
| DE与/RE（如有） | 按模块结构处理 | 当前DE=-1，适合自动收发模块；手动方向模块需额外连接控制脚并配置 |
| A/B | 温湿度传感器的RS485 A/B | 当前已接传感器；传感器需按其铭牌正确供电 |

模块的TX/RX命名有时按“接主控哪根线”标注，不能只靠同名或交叉规则判断；以RO输出、DI输入功能为准。

用户最初使用过开发板丝印`RX`，该点常见为GPIO44/U0RXD，已连接板载USB桥时可能
与外接输出冲突。当前RS485使用独立GPIO17/18，4G使用GPIO11/12，不接下载串口。

不要把A/B互相短接来做“回环”。要验证完整485链路，应增加一个USB-RS485适配器或第二收发器，用A对A、B对B和合适的参考连接做实际收发；仅在TTL侧短接TX/RX也不能验证485差分部分。

## 3. 已编译产物与烧录

当前工作区构建目录是`meterlink/bench/build/`，包含应用、bootloader、分区表和`flasher_args.json`。推荐使用配套脚本读取完整烧录清单，不能只把应用bin当作整片镜像从0地址烧录。

从仓库根目录执行：

```sh
python3 -m venv meterlink/.venv
meterlink/.venv/bin/python -m pip install -r meterlink/tools/requirements-bench.txt
meterlink/.venv/bin/python meterlink/tools/board_tool.py list
```

找到真实端口后，例如Linux的`/dev/ttyACM0`或`/dev/ttyUSB0`：

```sh
meterlink/.venv/bin/python meterlink/tools/board_tool.py info --port /dev/ttyACM0
meterlink/.venv/bin/python meterlink/tools/board_tool.py flash --port /dev/ttyACM0
meterlink/.venv/bin/python meterlink/tools/board_tool.py monitor --port /dev/ttyACM0
```

按用户本轮要求，`flash`默认以115200波特率直接覆盖bootloader、分区表和应用，不读取整片备份；写入后校验。需要备份时才显式加`--backup`。不会执行整片擦除或写eFuse。重新插USB后串口可能改名，必要时再次`list`。若自动下载未成功，可按板子的BOOT/RESET进入下载模式；此时检查原先接下载RX的外设是否正在驱动该网络。

如果需要在另一台电脑烧录，可使用`build/flash_bundle/`：它包含三份bin及清单，命令加`--build 路径/flash_bundle`；Python脚本和requirements文件一起复制。Windows使用该电脑的`python`及`--port COMx`，不使用Linux虚拟环境路径。

**本次环境是WSL，Windows实际串口为COM8。** Linux侧没有ttyUSB/ttyACM不代表Windows没有开发板。已在Windows用户目录的`AppData/Local/MeterLinkBench/python312`准备独立Python及esptool，不修改系统PATH；`board_tool.py`在WSL没有USB串口且找到这份环境时，会自动通过Windows Python访问COM口：

```sh
meterlink/.venv/bin/python meterlink/tools/board_tool.py list
meterlink/.venv/bin/python meterlink/tools/board_tool.py info --port COM8
meterlink/.venv/bin/python meterlink/tools/board_tool.py flash --port COM8
meterlink/.venv/bin/python meterlink/tools/board_tool.py monitor --port COM8 --reset --duration 60 \
  --log meterlink/bench/results/com8-monitor.log
```

可通过环境变量`METERLINK_WINDOWS_PYTHON`指定这类Windows解释器在WSL中的路径。其他机器如果没有这份独立环境，可在Windows Python直接运行脚本，或将USB转接到WSL。本次921600备份读取出现损坏，改460800后可继续读取；随后用户要求停止备份、直接覆盖，已将默认烧录速率改为115200。

固件对NVS初始化错误会报错停止，不会自动清空用户的旧NVS。若遇到该错误，应检查旧分区布局，再处理测试分区初始化。

## 4. 电脑订阅数据

可以先启动接收程序，再给开发板上电：

```sh
meterlink/.venv/bin/python meterlink/tools/mqtt_receive.py \
  --output meterlink/bench/results/esp32-telemetry.jsonl
```

默认订阅`meterlink/bench/+/telemetry`。固件按MAC生成自己的设备ID，例如`ml-aabbccddeeff`，日志会打印精确topic；确认设备ID后收窄订阅：

```sh
meterlink/.venv/bin/python meterlink/tools/mqtt_receive.py \
  --device ml-aabbccddeeff \
  --output meterlink/bench/results/esp32-telemetry.jsonl
```

运行状态消息示意如下；校验通过的寄存器响应 `source` 为 `modbus_response`：

```json
{
  "schema": "meterlink.bench.v1",
  "device_id": "ml-aabbccddeeff",
  "boot_id": "1234abcd",
  "seq": 1,
  "source": "runtime_status",
  "uptime_ms": 5000,
  "meter_reading_valid": false,
  "free_heap_bytes": 200000,
  "wifi_rssi_dbm": -55,
  "uart": {
    "port": 1,
    "rx_gpio": 18,
    "tx_gpio": 17,
    "baud": 9600,
    "format": "8N1",
    "tx_enabled": true,
    "rx_bytes_total": 0,
    "status": "no_rx_yet"
  }
}
```

有串口字节时`source=uart_rx`，增加`raw_hex`和`raw_length`。校验通过的响应使用
`source=modbus_response`，增加 `modbus_frame_valid=true` 和 `modbus` 对象。
`uart_rx` 是驱动片段，`modbus_response` 是已提取的完整应答；两者都不自动声明
温湿度或电表读数有效。`uart` 中另有查询、应答、异常和超时计数。

接收程序输出接收时间、topic和完整数据，追加保存JSONL。QoS1可能重复，未来云端可按`device_id + boot_id + seq`去重。PUBACK只代表broker收到，不代表正式云端数据库落库。EMQX公共服务器用于非敏感台架数据，话题隔离不能充当身份认证；本版本TCP1883没有加密或访问控制。

## 5. 单独检查电脑与EMQX

```sh
meterlink/.venv/bin/python meterlink/tools/mqtt_receive.py \
  --self-test --timeout 20 \
  --output meterlink/bench/results/pc-broker-probe.jsonl
```

此模式先等订阅确认，再向本次随机topic发一条明确标为`source=pc_broker_probe`的消息并接收。成功只证明**电脑↔EMQX**通路，不证明ESP32已烧录、联网或RS485正常。

## 6. QY-IRA001 红外抄表器（Windows COM9）

已查看厂商文档：<https://doc.qiyiot.com/product/porthub/QY-IRA001.html>。
该设备本身已经完成 38 kHz 红外收发和 RS485/红外协议转换，支持
DL/T645-1997、DL/T645-2007、DL/T698.45、CJ/T188 和 Modbus RTU。文档给出的
RS485 默认参数是 **115200 8N1**，红外侧常用 **1200 8E1**；两侧参数不是同一组，
不要把红外的 1200 8E1 用在 USB-RS485 线上。设备 RS485 线缆为黄线 A、蓝线 B，
红线 VCC 支持 3.3--24 V，黑线 GND；RS485 端有 TVS 和过流保护。

当前 Windows 枚举到 `COM8`（ESP32 开发板）和 `COM9`（另一只 CH340，推定为
USB-RS485）。在 WSL 中运行只读探测：

```sh
/mnt/c/Users/12646/AppData/Local/MeterLinkBench/python312/python.exe \
  "$(wslpath -w meterlink/tools/qyira_probe.py)" --port COM9
```

探测在 115200 8N1 下发送两次 Modbus 功能码03只读请求（保持寄存器1000–1001），
以及带FE唤醒字节的DL/T645-2007读地址、读当前正向有功总电能请求，不执行写寄存器或参数修改。没有真实电表
时，DL/T645 超时是预期结果；只有 QY-IRA001 已配置为 Modbus 转换模式时，前一个
请求才应有响应。文档还说明同一 RS485 总线同一时刻只能有一个主站，因此探测时应
关闭其他串口工具。

## 7. 修改构建与可选发送测试

使用ESP-IDF 5.5.x：

```sh
cd meterlink/bench
idf.py -B build menuconfig
idf.py -B build build
```

菜单`MeterLink USB / Wi-Fi bench`可改串口GPIO、波特率、broker和间隔。本地凭据位于忽略的`sdkconfig.local`；新工作区需自行提供此文件，现有`sdkconfig`优先级高于defaults，改已有配置应通过menuconfig或相应修改生成配置。固件bin本身包含本次Wi-Fi配置，构建及备份产物不纳入源码。

当前构建已开启 `METERLINK_BENCH_TX_ENABLE`，GPIO17 每5秒发送 Modbus 查询。
自动方向模块将 `METERLINK_BENCH_DE_GPIO` 保持为 -1；手动模块需将 DE 与 /RE 按
模块说明接到同一控制脚（例如 GPIO4），再配置该选项。该查询只用于已知的常见
温湿度传感器，不是电表 DL/T645 查询。

动态探测示例（仓库根目录、下载/监视程序须先释放COM8）：

```sh
meterlink/.venv/bin/python meterlink/tools/sensor_probe.py --port COM8 \
  --bauds 9600,14400,19200,38400,115200 --slaves 1,2,3,4,5 \
  --functions 3,4 --register 0 --parity N \
  --output meterlink/bench/results/sensor-profile-probe.jsonl
```

每个组合发一次查询；发现正常或异常Modbus回复后停止扫描，并持续查询该组合。
若遍历后无回复，最后一个组合会停止发送、保留接收；重启恢复默认9600/8N1/地址1。
此脚本只改ESP32本身串口配置，不改传感器参数。它不能涵盖所有地址/寄存器/校验组合。
控制台命令为 `MB 波特率 从站地址 起始寄存器 功能码 校验 次数`，如
`MB 9600 1 0 3 N 1`；次数0表示持续查询，1–20表示有限次数。

固件还支持运行时交换这两个UART引脚，无需再次烧录或挪线：

```text
PINS 17 18
MB 9600 1 0 3 N 1
```

`PINS 接收GPIO 发送GPIO`只允许使用编译配置中的那一对引脚（当前17/18），
先等待发送完成、释放旧引脚，再配置新方向并暂停查询；收到
`UART_PINS rx_gpio=17 tx_gpio=18 polling=paused`后再发送`MB`命令。
恢复原方向使用`PINS 18 17`，随后按需发送`MB ...`恢复查询。
引脚切换不写NVS，重启恢复默认RX18/TX17；MQTT消息中的`uart.rx_gpio/tx_gpio`
会反映运行时实际配置。`MB`命令保留当前方向。

主机脚本可先确认方向再开始探测，例如：

```sh
meterlink/.venv/bin/python meterlink/tools/sensor_probe.py --port COM8 \
  --rx-gpio 17 --tx-gpio 18 --bauds 9600 --slaves 1 --functions 3,4 \
  --register 0 --parity N \
  --output meterlink/bench/results/swapped-probe.jsonl
```

脚本未收到引脚配置确认时会停止；记录包含收发引脚及确认日志。以上命令仅改变ESP32
自身的引脚和查询配置，不改变传感器参数。模块实际输入/输出与电平仍需按硬件资料确认。

## 4G串口诊断

当前4G接线：子板IN按其手册接5V、GND接ESP32 GND、子板TX接GPIO11、RX接GPIO12。
5V输入仅指子板电源接口，不代表其TTL信号允许5V；电平转换以子板资料为准。
UART2由独立C任务管理，命令与RS485任务分开，不提供PPP网络接口。

```sh
meterlink/.venv/bin/python meterlink/tools/cell_probe.py --port COM8 \
  --output meterlink/bench/results/cell-diagnostics.jsonl
```

默认查询AT、ATI、CGMM、GMR、CPIN、CSQ、CEREG、CGATT。`--command`可重复指定AT指令，
`--baud`默认115200，`--rx-gpio 12 --tx-gpio 11`可以检查反方向。
`cell_probe.py`只收集原始结果，不自动激活PDP、配置APN或建立MQTT；
独立的`ml307_mqtt_test.py`支持注册检查、默认PDP连接及模块发布/电脑订阅验证。
只有回显时返回2，无数据返回1，有AT终止结果（包括ERROR）返回0；
`command_ok`只在收到独立的OK或数字0结果时为true，不把回显当作模块成功。
ML307R的AT手册列出的默认ATV0使用数字结果：0表示OK、4表示ERROR，工具同时支持这两种格式。
电脑工具使用同一个COM8，不能同时打开；两路UART任务在ESP32上持续独立运行。
控制台命令为`CELL AT...`、`CELL_BAUD 波特率`、`CELL_PINS 接收GPIO 发送GPIO`，
后者只允许11/12这一对引脚；原始回复用`CELL_RX_HEX`记录，便于保留分片。

当前固件默认使用CR结束AT命令；`--line-ending CRLF`可对照旧格式。
电脑记录的`tx_hex`保留请求字节，ESP32日志确认发送字节数和结束格式。
控制台`CELL_ENDING CR`或`CELL_ENDING CRLF`只改变ESP32的发送格式。
`--escape`会先让ESP32发送独立的`+++`，不附加AT或结束符，发送前后各留1500ms间隔；
这是依据TCP/IP手册3.13节所做的透传退出探测，不代表已经确认设备处于透传模式。
对应控制台命令为`CELL_ESCAPE`，保护间隔期间不发送其他UART2命令。

```sh
meterlink/.venv/bin/python meterlink/tools/cell_probe.py --port COM8 \
  --line-ending CR --escape --command AT --command ATI --duration 4 \
  --output meterlink/bench/results/cell-escape-test.jsonl
```

## 电脑USB–RS485直接读取传感器

### 焊接固定时：USB–RS485旁路监听

保留ESP32和TTL模块的焊接，将另一只USB–RS485适配器并接到同一条A/B总线上，
电脑仅接收，ESP32保持为唯一发送查询的主站。使用 `board_tool.py list` 识别新增适配器的端口，
不要把ESP32下载串口当成总线适配器。下面仅以实际枚举为COM9的适配器为例：

```sh
meterlink/.venv/bin/python meterlink/tools/rs485_passive_monitor.py \
  --port COM9 --baud 9600 --duration 30 \
  --output meterlink/bench/results/passive-bus.jsonl
```

此工具不发送串口数据，按地址1、功能03、读取两个寄存器的历史成功配置检查查询及CRC正确的应答。
`query_observed=true` 表示在A/B线上看到了ESP32的查询，`valid_response=true` 才表示看到了匹配应答，
且应检查 `response.status` 区分寄存器应答与Modbus异常。两项结果分别帮助定位发送路径和设备回复。
退出码0仅表示观察到匹配查询或应答，不能单凭退出码认定变送器读数成功；1为没有匹配帧，2为工具错误。
输出来源明确为 `pc_usb_rs485_passive`，不会当作ESP32上传的测量数据。

下面的直接查询工具会主动发送，仅适用于已暂停ESP32轮询或分开连接的测试。

`rs485_sensor_probe.py`绕过ESP32，通过电脑USB–RS485适配器直接发送Modbus RTU读查询。
在WSL中指定Windows的COM端口时，自动调用已安装的Windows Python桥接。
只支持单播功能03/04，不写传感器参数；有效应答返回0、无应答返回1、工具错误返回2。
Modbus异常应答也表示链路有回复，应检查JSON中的`response.status`，不能当作读数成功。

```sh
meterlink/.venv/bin/python meterlink/tools/rs485_sensor_probe.py \
  --port COM9 --bauds 9600 --slaves 1 --functions 3 --registers 0 \
  --count 2 --timeout 1 --repeat 5 \
  --output meterlink/bench/results/sensor-direct-usb-confirm.jsonl
```

本轮该参数获得6/6次CRC正确的正常应答，证明当前传感器与USB–RS485直连可用。
寄存器映射尚未取得，只记录原始值；详见[USB直连结果及ESP32/4G记录](../docs/bench-rs485-cell-2026-10-26.md)。
端口号应以实际接入设备为准，COM9先前连接过其他设备，不代表设备身份固定。

## 8. 本轮结果

USB–RS485接QY-IRA001的持续采集、Windows醒目提醒及MQTT上传程序见
[红外实时采集说明与实测](../docs/ir-live-watch-2026-10-26.md)。启动命令：

```sh
meterlink/.venv/bin/python meterlink/tools/ir_meter_watch.py --launch
```

2026-10-25的Wi-Fi/MQTT验证见[原测试记录](../docs/bench-test-2026-10-25.md)。
2026-10-26同时接入两条独立链路的结果见[本轮记录](../docs/qy-ira001-review-2026-10-26.md)。
旧记录中的MQTT成功不表示本轮也已成功；以本轮真实接收日志为准。
