# ESP32-S3 开发板适配前置证据（2026-11-03）

本文记录现成开发板作为电鸿适配参考平台的工程事实。它不是电鸿认证报告，也不替代适配中心提供的 SDK、XTS 和检测机构测试。

## 设备识别

| 项目 | 结果 |
|---|---|
| 串口 | COM9 |
| 芯片 | ESP32-S3 QFN56 rev0.2 |
| Flash | 16 MB |
| PSRAM | 8 MB embedded |
| 晶振 | 40 MHz |
| MAC | `28:84:85:8a:55:d8` |

识别依据是 `esptool chip_id`、`flash_id` 和启动日志，原始启动日志见 [devboard-wifi-baseline-20261103.log](../bench/results/devboard-wifi-baseline-20261103.log)。

## 已完成基线

已将独立的 `usb485_wifi_host` ESP-IDF 5.5.1 固件烧录到 COM9，并观测到：

- Wi‑Fi 连接 SSID `G`，获得地址 `10.199.176.232`；
- MQTT 连接 `broker.emqx.io:1883`，主题为 `meterlink/usb485/wifi`；
- ESP32-S3 原生 USB Host 启动，使用 GPIO19/GPIO20；
- 未插入可识别的 USB-RS485 VCP，因此尚未完成传感器数据验证。

固件 SHA256：

```text
1989a506ced59b2babd0a2136500b414119ba5a176f0ad431299255fd0a6642d
```

## 适配边界

开发板可用于验证启动、网络、USB Host、协议层和数据存储。后续拿到官方电鸿 SDK 后，需在独立适配分支补充 PHM 启动接口、系统服务、签名 OTA、安全策略、XTS 和开源合规材料。当前 ESP-IDF 镜像不应标记为已通过电鸿认证。

开发板与自焊板虽然都识别为 ESP32-S3-N16R8 级别资源，但自焊板仍需单独验证电源、引脚、隔离 RS485、4G 和红外电气条件；本证据不能替代自焊板验收。
