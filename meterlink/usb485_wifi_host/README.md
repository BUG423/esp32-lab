# ESP32-S3 USB-RS485 → Wi‑Fi → EMQX 台架固件

这是一个与 4G 固件分开的测试镜像。它使用 ESP32-S3 原生 USB Host（GPIO19=D−、GPIO20=D+）枚举 CH340/CP210x/FTDI USB 转 RS485 设备，按 9600 8N1 向 Modbus RTU 从站 1 发送 `01 03 00 00 00 02 C4 0B`，校验到合法响应后发布到：

```text
broker.emqx.io:1883
meterlink/usb485/wifi
```

Wi‑Fi 台架凭据固定为 SSID `G`、密码 `goodlife`。USB 转换器需要真实的 5 V VBUS、GND、D−/D+；没有 VBUS 或 D+/D−接反时，日志会持续显示未枚举。

## 构建

工作区已经包含 ESP-IDF 组件管理器下载的 USB Host 依赖。若已安装 ESP-IDF 5.5.x，可执行：

```sh
cd meterlink/usb485_wifi_host
idf.py -B build_wifi set-target esp32s3
idf.py -B build_wifi build
```

当前已验证产物：

```text
build_wifi/usb485_wifi_host.bin
build_wifi/bootloader/bootloader.bin
build_wifi/partition_table/partition-table.bin
```

## 烧录前提

该镜像会覆盖当前 4G 测试镜像。只有确认要切换到 Wi‑Fi 台架测试时再烧录；烧录前先停止 COM8 监控和 MQTT 接收进程，并确认 USB 转 RS485 插在 ESP32-S3 的 USB-A 主机口。烧录完成后以 115200 监视日志。

电脑端接收消息：

```sh
meterlink/.venv/bin/python meterlink/tools/mqtt_receive.py \
  --host broker.emqx.io --port 1883 \
  --topic meterlink/usb485/wifi --timeout 0
```

该公共 MQTT 服务只用于台架数据，不包含认证和加密，不应承载真实用户数据。
