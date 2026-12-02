# 自焊 ESP32-S3 最小启动与控制测试

独立 ESP-IDF 5.5.1 工程，用于确认一块新板能否下载、启动、接收电脑命令、进行内存/存储检查和软件复位。USB 数据连接方式与芯片身份应先由 Windows 枚举和 ROM 查询确认。

**0.3.0 网络传感器诊断**：新增 `profiles/wifi-sensor-19-20.defaults`，UART0 继续使用 CH340，
UART1 按 RX19/TX20、9600/8N1，每两秒发送一条地址 1、功能 03、寄存器 0–1 的只读查询。
此模式不初始化 4G，不与旧的灯光突发发送模式同时启用。
Modbus 必须匹配站号、功能、长度和 CRC；请求回显不会当成传感器数据。
公开 MQTT 消息只含随机运行标识、序号、原始帧、寄存器及有效性，不包含 Wi-Fi 凭据或设备 MAC。
当前尚未取得传感器寄存器表，`mapping_confirmed=false`，不擅自换算温湿度。

网络模式的串口命令：

- `NETCFG <JSON>`：JSON 字段为 `ssid`、`password`、`broker`、`topic`；配置应从本机私密文件发送。
  本诊断只接受 `mqtt://test.mosquitto.org:1883`，topic 不允许通配符；凭据只在 RAM 保存，回包不回显参数。
- `NETSTATUS`：查看 Wi-Fi、MQTT、QoS 1 确认数、有效传感器应答数和断连原因。
- `SENSOR <rx> <tx> <baud> <slave> <function> <start>`：只允许 GPIO19/20、单播地址与功能 03/04，固定读两个寄存器。

网络测试消息使用 QoS 1、不 retain。只在 CRC 正确时加入 `registers`；超时、回显和异常仍明确报告无有效读数。
配置不会写入 NVS，断电或重启后需重新发送私密配置。构建方式如下：

```bash
idf.py -B build_wifi_sensor -D SDKCONFIG=build_wifi_sensor/sdkconfig \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;profiles/n16r8.defaults;profiles/wifi-sensor-19-20.defaults' build
```

**GPIO19/20 模块测试现为 0.2.0**：用户指定模块 TXD 接 GPIO19、RXD 接 GPIO20，固件按 ESP RX19/TX20、9600 8N1 自动发送。用户确认两灯交替亮；运行样本 TX/RX 各 640 字节、无 UART 错误，收到发送帧的回显，485 侧仍未接设备。[本轮接线与结果](results/20261110-uart19-20/README.md)。

**2026-11-10 已完成新焊接板实测**：MAC `b8:1f:3f:c6:2d:f4`，Windows COM8 映射到 WSL `/dev/ttyUSB0`，最终 16 MiB Flash / 8 MiB PSRAM 配置通过随机命令、RAM/PSRAM、NVS 和软件/EN 复位验证。[完整记录与原始证据](results/20261110-wsl-bringup/README.md)。

初始镜像按至少 4 MiB Flash、DIO 40 MHz 配置，不依赖外部 PSRAM，也不驱动业务 GPIO。实际是 N16R8 且基础启动通过后，可增加 `profiles/n16r8.defaults` 验证 8 MiB Octal PSRAM。Flash 标称大小不等于本轮实际芯片检测结果。

## 固件命令

每行一个 ASCII 命令，115200 波特率，返回 `BOARD_REPORT` 开头的 JSON：

| 命令 | 实际动作 |
| --- | --- |
| `INFO` | 输出 MAC、启动标识、版本、实际 Flash 容量、内存与复位原因 |
| `PING token` | 原样返回随机 token，验证本次双向命令通信 |
| `SELFTEST` | 写读 32 KiB 内部 RAM，检查单调计时/任务调度；已启用 PSRAM 时另测 256 KiB |
| `NVSTEST` | 在独立 `bringup_nvs` 的 counter 写入下一值、commit、关闭、重开、精确回读 |
| `RESTART` | 先应答，再调用 `esp_restart()`；下一次启动标识应改变 |

NVS 初始化/写入失败保留原错误，不做自动擦除或重试。`bringup_nvs` 占用 `0x310000..0x315fff`，只有执行 `NVSTEST` 才访问它。烧录本测试会更新 bootloader、分区表和应用；这是独立测试布局，不是产品正式分区。

## 构建

```bash
source /home/zss/workspace/repo_governance_work/archive_esp32/esp/esp-idf/export.sh
cd meterlink/board_bringup

# CH340/CP210x -> UART0 GPIO43/44
idf.py -B build_uart -D SDKCONFIG=build_uart/sdkconfig build

# 原生 USB D-/D+ -> GPIO19/20；不要用于这两脚接其他外设的装配
idf.py -B build_native_usb -D SDKCONFIG=build_native_usb/sdkconfig \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;profiles/native-usb.defaults' build

# 已确认 N16R8 后，通过 CH340/CP210x 使用 UART0 的完整存储配置
idf.py -B build_n16r8_uart -D SDKCONFIG=build_n16r8_uart/sdkconfig \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;profiles/n16r8.defaults' build

# 用户已确认的 GPIO19/20 -> UART/485 模块灯光测试
idf.py -B build_uart485_19_20 -D SDKCONFIG=build_uart485_19_20/sdkconfig \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;profiles/n16r8.defaults;profiles/uart485-19-20.defaults' build
```

不要将某个旧 COM 号当作新板身份，也不要在未确认芯片型号时直接烧录 ESP32-S3 镜像。

## Windows 到 WSL

先在 Windows `usbipd.exe list` 中找出本板当前 BUSID；若尚未 Shared，`usbipd.exe bind --busid <BUSID>` 需要 Windows 管理员权限。已 Shared 的设备可直接：

```bash
usbipd.exe attach --wsl --busid <BUSID>
ls -l /dev/serial/by-id/
```

映射后使用实际 `/dev/ttyUSB*`（串口桥）或 `/dev/ttyACM*`（原生 USB），先查询：

```bash
python -m esptool --chip esp32s3 --port <实际串口> --baud 115200 chip_id
python -m esptool --chip esp32s3 --port <实际串口> --baud 115200 flash_id
```

确认 MAC 和至少 4 MiB Flash 后，再从对应构建目录执行 `idf.py -B build_uart -p <实际串口> -b 115200 flash`，原生 USB 则选择 `build_native_usb`。

## 控制验证

在仓库根目录运行，MAC 必须使用本板 ROM 查询值：

```bash
meterlink/.venv/bin/python meterlink/board_bringup/verify.py \
  --port /dev/ttyUSB0 --mac <实际MAC> \
  --output meterlink/board_bringup/results/control-new-run.json
```

工具验证 20 个随机应答、内存自检、8 次 NVS 提交/重开，以及软件重启后的精确持久化。只有 INFO 可在不确定的重连时重发；写入和重启命令不自动重放。原生 USB 重启若换了设备路径，工具可能超时，须根据新枚举记录继续，不能将主机断连算作控制通过。原始字节和失败报告一起保存，不覆盖旧证据。

可用 Windows COM 路径通过已有独立 Python 桥访问，但这不能替代本次要求的 WSL USB 映射。完整外设控制还需确认实际 PCB 引脚与接线，逐路测 GPIO、UART、RS485/红外/4G；本最小测试通过只证明列出的基础功能。

主机边界测试（使用合成报告，不作为实机证据）：

```bash
meterlink/.venv/bin/python -m unittest discover -s meterlink/board_bringup/tests -v
```
