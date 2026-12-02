# MeterLink：ESP32-S3 电表采集终端

ESP-IDF + C 固件：**红外/隔离 RS485 → DL/T645-1997/2007 或 Modbus RTU → Flash 队列 → 4G PPP → TLS MQTT → 云端落库 ACK**。外壳磁吸安装，红外头单独可拆；以无外部补能运行 14 天为硬件目标。

**最新硬件审查见 [R3 六张模块图审查与修改接法](docs/schematic-review-r3.md)**：按 `pic/` 的 S3-N16R8、12 针 ML307R 子板、双路 485、红外及 3S 电池设计核对。现图尚有电平、电源硬并、Type-C CC、串口资源和红外调制问题，尚不建议打板；R3 给出了修改接法、I2C 扩展 UART 方案和两周能量预算。R1/R2 为历史规划，不能混用引脚。

红外部分已另收敛为[光头R1绘图参考](docs/ir-head-reference-r1.md)：GPIO8直接输出RMT调制波形，整机优先采用扩展UART接收；它细化并更新R3的红外实现，原理图按所选装配统一网络和器件。

当前固件仍是旧 GPIO 分配及 SIM7600/PPP 参考实现，**不能直接按默认配置用于本次图纸**：例如 GPIO7、15 在旧配置中会作为电源输出，在新图中却接外设发送输出。需先完成 R3 板级适配、双路485与 ML307R AT MQTT/TLS 驱动。

已完成固件集成、ESP32-S3 编译和协议/存储主机测试。尚未接入真实电表、4G 模块或云端，不能宣称目标型号兼容或续航达标。`DDS13699`、`DDSI 3659` 和厂商线索未对应到可信手册；默认 profile 关闭主动采集，上电只监听，不拨号。

## 交付内容

- [QY-IRA001 自动切换指令与实物验证](docs/qyira-mode-switch.md)：商家软件配置协议、PC自动切换/恢复工具，透传实测表地址、24.42 kWh及电压。
- [已接开发板的Wi-Fi／EMQX台架测试](bench/README.md)：独立ESP-IDF+C固件、UART监听、Python订阅接收、Windows COM8／WSL访问及可选备份烧录工具；正式4G固件另行适配。
- [红外光头R1绘图参考](docs/ir-head-reference-r1.md)：IR333C-A＋AO3400A逐线接法、可替换接收小板、主板接收路线选择、测试点与[BOM](hardware/ir-head-r1-bom.csv)。
- [IR333-C电表光头专项调研](docs/ir333-meter-head-research.md)：S3 RMT简化发射电路、具体器件与四线光头接法、接收器选型限制与实表验证步骤。
- [IR333＋IRM-3638T模块截图审查](docs/irm3638-module-review.md)：核实收发器件、接收器连续码限制、3.3V改法、滤波及原图四针接口顺序。
- [R3 六张模块原理图审查](docs/schematic-review-r3.md)：逐模块问题、现图引脚方向、推荐修改、三硬UART与第四路扩展、3S续航/充电路径及官方资料。
- [R2 外设逐脚连接与协议说明](docs/peripheral-connections-r2.md)：历史单路485规划，保留协议分层、隔离及参考资料，具体引脚以R3为准。
- [原理图逐脚连接指南](docs/schematic-wiring-guide.md)：WROOM-1 全部 41 个焊盘、上拉下拉、供电/USB/红外/隔离485/4G/RTC/存储接线，供绘制原理图与 PCB。
- [N16R8 外围原理图截图核查](docs/mcu-peripheral-review.md)：GPIO 电压域、PSRAM 占用、EN 电容和启动配置脚的具体修改意见。
- [固件配置、烧录与调试](docs/firmware-guide.md)：启用真实 profile、APN、MQTT、证书和自动运行。
- [完整硬件规划与 GPIO 表](docs/hardware-software-plan.md)：三路 UART、红外接口、隔离 RS485、4G、电源域、PCB 分区和磁吸。
- [乐鑫芯片调研与选型](docs/chip-selection.md)：比较 S31、S3、C6、C5、P4 和经典 ESP32，并说明资源余量方案与迁移条件。
- [ESP32-IOT-KIT 电路参考审查](docs/esp32-iot-kit-review.md)：核对供电、红外、485/CAN 思路，映射到本项目 S3 接口与 4G 电源设计。
- [固件实现与 MQTT 对接契约](docs/software-and-cloud.md)：消息格式、数据库幂等键、应用 ACK、容量和实现边界。
- [两周供电预算](docs/hardware-and-power.md)、[立创开源参考链接](docs/reference-review.md)。
- [已执行测试](docs/test-results.md)、[实物验收清单](docs/acceptance-checklist.md)、[需求台账](docs/requirements-and-plan.md)。

`firmware/main/` 实现只读轮询、RTC/SNTP、存储、蜂窝和上传调度；`components/meter_protocol` 与 `meter_core` 可独立用于其他 C 工程。参考 4G 适配器是官方 `esp_modem 1.4.0` 的 SIM7600 UART PPP，ML307R/Air700E 需要相应驱动适配与验证。

## 验证与构建

从仓库根目录运行主机测试（需 C 编译器，启用 ASan/UBSan）：

```sh
meterlink/tests/run_host_tests.sh
```

激活 ESP-IDF 5.5.x 后：

```sh
cd meterlink/firmware
idf.py -B build -D IDF_TARGET=esp32s3 -D SDKCONFIG=build/sdkconfig reconfigure
idf.py -B build menuconfig
idf.py -B build build
idf.py -B build -p /dev/ttyACM0 flash monitor
```

上述构建命令针对现有参考固件：其默认使用原生 USB（GPIO19/20）烧录/日志，UART0 给 4G。**这不表示已经适配 R3 的 CH340C、ML307R 和双路485电路。** 完成对应板级适配后，再把 `main/meter_profile.json` 改成已确认的表地址、DI/寄存器和串口参数并启用，配置网络和 `mqtts://` 服务器，实现上电自动采集、缓存和定时上传。固件不包含 Python 运行时。

默认每 5 分钟采样、每小时尝试上传，上传后关闭外设并深睡。8 MB Flash 的原始队列为 12,160 条；一数据点约 42 天容量，多个点按条数分摊。缓存满时保留旧记录、拒绝新增，不覆盖未确认数据。


序号	器件名称	数量	单价	小计
1	ESP32-S3 N16R8 开发板	1 块	45 元	45 元
2	MAX485 TTL 转 RS485 模块	2 块	6 元	12 元
3	DLT645 红外抄表模块（TTL 串口）	1 块	115 元	115 元
4	ML307R Cat.1 4G 模块	1 块	26 元	26 元
5	面包板 + 杜邦线 + 电源模块套件	1 套	16 元	16 元
6	物联网卡	1 块	25 元/月	25 元

购买现成模块进行样机测试需 239元
测试成功后绘制PCB电路并大量生产，暂无报价
