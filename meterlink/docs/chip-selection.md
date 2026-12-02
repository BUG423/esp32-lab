# MeterLink 乐鑫主控芯片调研与选型

版本：R1，2026-10-21。本文用于在冻结原理图前选择 SoC/模组。当前仓库已有的固件和逐脚原理图指南仍按 ESP32-S3-WROOM-1 编写；如果改用 S31，必须重新建立引脚表和构建目标，不能把两者的 GPIO 表混用。

## 1. 选型约束

本终端至少需要三条独立串口：4G PPP、隔离 RS485、可拆红外头；同时需要 USB 调试/下载、电源控制、ADC、电池采样、RTC、CAN 预留和本地 Flash 队列。还要为后续协议、OTA、诊断和更多电表点位保留余量。

4G 的发射峰值和电池决定整机功耗，主控的 CPU 峰值不是两周续航的主要矛盾。持久缓存只能使用 Flash；PSRAM 适合 TLS、JSON 和临时缓冲，断电后不能保存记录。

## 2. 乐鑫候选对比

| 候选 | 可用资源 | 与本项目的关系 | 结论 |
|---|---|---|---|
| **ESP32-S31-WROOM-1** | 模组标称 54 GPIO；4 个 UART 加 LP UART；USB 2.0 High-Speed OTG、USB Serial/JTAG；双核 RISC-V 最高 320 MHz；512 KB 共享 SRAM 加 32 KB LP SRAM；模组有 8/16/32 MB Flash 和 16/32 MB PSRAM 组合 | 三路串口后仍可留 UART3 和大量 GPIO，USB、CAN FD、以太网和 802.15.4 也有余量 | **资源余量最佳**；但模块和数据手册目前是 Pre-release v0.5，需使用 ESP-IDF v6.1 或更新版本并做供应链确认 |
| **ESP32-S3-WROOM-1** | 芯片 45 GPIO；双核 Xtensa LX7 最高 240 MHz；512 KB SRAM；3 个 UART；USB OTG 和 USB Serial/JTAG；N4/N8/N16 及带 PSRAM 的模组版本 | 当前固件已经使用 UART0/1/2、USB GPIO19/20 和 41 焊盘基线，资料和社区成熟 | **当前样机最稳妥**；余量足够，但没有第四个独立 UART |
| ESP32-WROOM-32E | 经典双核 ESP32，3 个 UART，生态成熟 | 没有原生 USB，GPIO43/44 不存在；UART0 给 4G 后还要另加 USB-UART 或重新规划下载/日志 | 不作为本板直接替换，除非另开一版硬件 |
| ESP32-C6 | 30 GPIO（QFN40）或 22 GPIO（QFN32）；2 个 UART 加 LP UART；USB Serial/JTAG；单个 160 MHz HP RISC-V 加 LP 核；512 KB HP SRAM | GPIO 和高速接口余量小于 S3，三条业务 UART 需要占用 LP UART 或额外桥接 | 低成本/低功耗节点可用，本项目不选 |
| ESP32-C5 | 最多 29 GPIO；2 个 UART 加 LP UART；单核 240 MHz；USB Serial/JTAG；2.4/5 GHz Wi-Fi 6 | 没有三条普通 UART 的宽裕分配；5 GHz Wi-Fi 对本设备没有必要 | 不选 |
| ESP32-P4 | 55 GPIO、强大的双核 RISC-V 和 USB/Ethernet 等接口，但不集成 Wi-Fi/BLE | 还要增加无线协处理器；对只有 4G、485、红外的终端明显过度 | 不选 |

这里的 GPIO 数量是芯片/模组资料中的可编程 GPIO 口径，不能直接当成 PCB 排针数量。启动绑带、USB、Flash/PSRAM、天线和电源专用脚仍需从业务 GPIO 中扣除。

## 3. 推荐结果

### 资源余量优先的目标型号

若目标是“尽可能留下冗余”，推荐把 **ESP32-S31-WROOM-1-N16R16V** 作为下一版目标：16 MB Quad SPI Flash、16 MB Octal PSRAM，54 个模组 GPIO，三条业务 UART 之外还可保留 UART3。它为后续第二种电表、更多采样点、诊断通道、OTA 和协议栈留下空间。

如果确认 8 个数据点需要完整离线保存 14 天，并且还要双 OTA 分区，应评估 **ESP32-S31-WROOM-1-N32R16V**（32 MB Flash、16 MB PSRAM）。N32R16V 的样品和批量供货要单独向供应商确认；不能因为产品选择器列出料号就假定现货。

### 现在就要稳定画板和验证固件

如果优先保证当前 ESP-IDF 5.5.1 固件立即可编译、资料成熟和供应链稳定，继续使用 **ESP32-S3-WROOM-1-N16R8**。它比当前 N8 样机多出 Flash 和 PSRAM，保留现有 41 焊盘表以及 4G/485/红外/USB 分配，迁移成本最低。

这两个方案不是同一 PCB 的替换料：S31-WROOM-1 有 61 个模组焊盘，S3-WROOM-1 是另一套焊盘和 GPIO 定义。必须在原理图开始前冻结其中一个。

## 4. S31 迁移的硬性条件

选择 S31 后需要完成以下工作，不能只修改 `CONFIG_IDF_TARGET`：

1. 固件从当前 ESP-IDF 5.5.1 升级到包含 `esp32s31` target 的 ESP-IDF 6.1 或更新版本；同时验证 `esp_modem`、TLS、MQTT、分区工具和所有第三方组件。
2. 以 `ESP32-S31-WROOM-1/WROOM-1U Datasheet Pre-release v0.5` 的 61 脚定义重新画 U1；不能沿用 S3 的 U1.1～U1.41 表。
3. 重新分配四个 UART：建议 UART0=4G，UART1=RS485，UART2=红外，UART3=扩展/维护；USB Serial/JTAG 和 USB OTG 的固定脚单独保留。
4. 重新检查 GPIO0/1/4/5/6/7 等低功耗和启动相关脚、GPIO20～25 的存储/扩展复用、GPIO58/59 的 UART0 固定映射，以及 USB、Flash、PSRAM 和天线禁布区。
5. 用实物样片测量 3.3V 电流、PSRAM 初始化、USB 下载、4G 断电反灌和深睡唤醒；S31 的功耗不能按 S3 数据手册推算。
6. 在冻结 PCB 前取得正式版数据手册、硬件设计指南、勘误和 PCN；当前两份 S31 文档仍标为 Pre-release v0.5（芯片/模组）。

## 5. 本项目的最终建议

本项目可以按下面的决策执行：

- **若要今天继续使用当前固件和 S3 原理图**：选 `ESP32-S3-WROOM-1-N16R8`，把外置 NOR 位置保留为 DNP；这是近期样机基线。
- **若在原理图冻结前愿意迁移到 ESP-IDF 6.1，并把 S31 作为正式目标**：选 `ESP32-S31-WROOM-1-N16R16V`，重新制作 61 焊盘/54 GPIO 规划；这是资源余量基线。
- **不选择经典 WROOM-32E、C6 或 C5 作为本板直接替代**，因为它们不能在当前接口约束下同时提供足够的串口、USB 和 GPIO 冗余。

在用户明确“资源余量优先”的前提下，本文将 **S31-WROOM-1-N16R16V** 标为技术主选；现有 S3 文档保留为成熟样机和回退方案。两周续航仍须以 4G 发射占空比、电池、温度和整机实测为准。

## 6. 官方资料

- [ESP32-S31 SoC 官方页面](https://www.espressif.com/en/products/socs/esp32-s31)
- [ESP32-S31 产品选择器（芯片）](https://www.espressif.com/en/products/socs?id=ESP32-S31)
- [ESP32-S31-WROOM-1/WROOM-1U 官方页面与产品选择器](https://www.espressif.com/en/products/modules?id=ESP32-S31)
- [ESP32-S31-WROOM-1/WROOM-1U 数据手册 v0.5（Pre-release）](https://documentation.espressif.com/esp32-s31-wroom-1_wroom-1u_datasheet_en.html)
- [ESP32-S31 芯片数据手册 v0.5（Pre-release）](https://documentation.espressif.com/esp32-s31_datasheet_en.html)
- [ESP-IDF ESP32-S31 编程指南](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s31/index.html)
- [ESP32-S3 官方页面](https://www.espressif.com/en/products/socs/esp32-s3)
- [ESP32-S3-WROOM-1/WROOM-1U 数据手册](https://www.espressif.com/sites/default/files/documentation/esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf)
- [ESP32-C6 官方页面](https://www.espressif.com/en/products/socs/esp32-c6)
- [ESP32-C5 官方页面](https://www.espressif.com/en/products/socs/esp32-c5)
- [ESP32-P4 官方页面](https://www.espressif.com/en/products/socs/esp32-p4)
- [ESP32-WROOM-32E 数据手册](https://www.espressif.com/sites/default/files/documentation/esp32-wroom-32e_datasheet_en.pdf)
