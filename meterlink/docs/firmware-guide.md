# 固件配置与使用（2026-10-21）

## 环境与版本

基线：ESP32-S3-WROOM-1-N8、8 MB Flash、ESP-IDF 5.5.x、官方 esp_modem 1.4.0。本次编译实际使用 IDF 5.5.1。应用代码为 C；esp_modem 内部依赖官方 C++ 实现，通过 C API 调用。依赖版本在 `firmware/dependencies.lock` 固定。

硬件继续采用 ESP32-S3，ESP32-IOT-KIT 作为电路参考，接口取舍见 [设计审查](esp32-iot-kit-review.md)。可选 CAN 扩展目前只有逻辑焊盘规划，未实现收发器和固件驱动。

本机环境可这样激活：

```sh
source /home/zss/workspace/repo_governance_work/archive_esp32/esp/esp-idf/export.sh
cd /home/zss/workspace/repo_governance_work/repos/esp32-lab/meterlink/firmware
idf.py -B build -D IDF_TARGET=esp32s3 -D SDKCONFIG=build/sdkconfig reconfigure
idf.py -B build menuconfig
idf.py -B build build
idf.py -B build -p /dev/ttyACM0 flash monitor
```

可选编译配置（RTC + generic PPP + 不深睡），从同一 `firmware` 目录执行：

```sh
idf.py -B build-rtc -D IDF_TARGET=esp32s3 -D SDKCONFIG=build-rtc/sdkconfig \
  '-D SDKCONFIG_DEFAULTS=sdkconfig.defaults;profiles/sdkconfig.rtc-debug.defaults' reconfigure build
```

首次配置时下载受管组件，需要网络。始终从 `firmware` 目录执行；`build/sdkconfig` 保留自己的配置，重新构建不必反复 reconfigure。USB 端口名称以实际枚举为准。下载模式由 BOOT/EN 操作进入。GPIO43/44 的 UART0 不作为日志口，连接 4G 前还需核对 ROM 启动日志与模块输入容限；可用模组允许的 eFuse/门控方案处理，勿随意烧写 eFuse。

## 表计 profile

新电表先按[接入与分层诊断流程](meter-onboarding-and-diagnostics.md)确认主机链路、读头模式、
电表端到端通信和数据映射，再启用正式采集。该流程是设计说明，当前固件尚无自动接入向导。

实际生效文件是 `firmware/main/meter_profile.json`，编译时嵌入固件。`firmware/profiles/` 提供 1997 和 Modbus 示例，主文件提供 2007 红外示例。**所有示例地址、DI、寄存器和倍率均未在目标表验证，默认 `enabled:false`**。

1. 先确认电表接口、版本、地址和数据表。将主文件设为 `interface:ir` 或 `rs485`，填写实际串口参数；在关闭主动采集时，可查看选中串口的原始十六进制接收日志。
2. 填好数据点、地址/寄存器并在台架确认后设 `enabled:true`，重新编译烧录。固件不扫描未知地址、不自动猜协议。
3. 主动模式即使未配置网络，也会自动采集并写入本地缓存。运行时没有 Web 配置页，修改 profile 需重建固件。

| 字段 | 含义/范围 |
|---|---|
| `meter_id` / `revision` | 非空，最多 31 / 23 字节；记录随附快照，换 profile 不误解旧缓存 |
| `protocol` | `dlt645_1997`、`dlt645_2007`、`modbus_rtu` |
| `address` | 645 地址，12 位十进制字符，按铭牌显示顺序输入，编码时转换为线序 |
| `slave` | Modbus 从站 1–247；首版只允许 RS485 |
| `uart` | 波特率 300–115200，8 数据位，N/E/O 校验，1/2 停止位 |
| `timeout_ms` / `retries` | 响应超时 100–10000 ms；额外重试 0–3 次 |
| `wake_bytes` | DL/T645 前导 FE 个数 0–4；Modbus 不发送 FE |
| `points` | 每个 profile 1–8 点；名称唯一、最多 31 字节；单位最多 11 字节 |
| `di` | 1997 为 4 位十六进制（2 字节）；2007 为 8 位（4 字节）；输入顺序高位在前 |
| `function` / `register` / `quantity` | Modbus 只准 03/04；寄存器为 **PDU 零起始地址**，0–65535；数量 1–125，末地址不得溢出 |
| `encoding` | `raw`、`bcd_le`、`uint_be`、`uint_le`；不支持带符号 BCD、浮点和厂商交换字序，先保留 raw |
| `value_offset` / `value_bytes` | 从去 DI 后的响应数据或 Modbus 数据域取值；偏移 0–249，数值长度 1–8 字节；raw 可为 0 |
| `scale` | -9～9，实际值=`value_scaled × 10^scale`；数值以十进制字符串上传，避免大整数失真 |

未支持的 645 后续帧返回明确错误，不把第一帧当完整读数。采集失败也入队，数值为 null。一次只运行一个表计 profile；两种物理口均已预留，首版不并发轮询多个表。

## 4G 与 MQTT

`menuconfig → MeterLink terminal`：配置 modem UART/电源使能/PWRKEY、SIM APN、MQTT URI/用户名/密码、周期与时间窗。APN 或 broker 为空时不拨号；profile 关闭时只监听。

参考适配器 SIM7600 需 SIM 卡已就绪、支持 UART PPP、频段与运营商匹配。固件不自动输入 SIM PIN。裸模块电平、PWRKEY 脉宽和供电与开发板并不相同；PWRKEY GPIO 驱动三极管，不能直接接模块低压引脚。若开发板自动开机，PWRKEY 配 -1，避免再次按键关机。其他模块先证明 AT、入网、PPP 和关机流程，再修改适配器；不能凭“4G”二字直接互换。

默认 `mqtts://你的域名:8883`，校验服务器证书与主机名。公共 CA 使用 IDF 证书包；私有 CA 将 PEM 填入 `main/mqtt_ca.pem` 后重编译，默认空文件使用证书包。客户端证书认证尚未配置，当前使用 TLS + 用户名/密码。凭据存在本地 sdkconfig/构建镜像，生产需增加安全烧录、Flash 加密及凭据生命周期管理。

必须提供正确 UTC 才能校验证书。每次联网先尝试 SNTP；没有有效系统时钟且校时失败则保留缓存、下次重试。外置 DS3231 在 menuconfig 可启用，接 GPIO8/9 和外部上拉；检查 OSF 和日期、保存 UTC。主电池断开后无外置有效 RTC 时，先前采样上传为 `sampled_at:null`。普通 SNTP 不认证，生产可信时间引导需另行完善。

实验室明文 MQTT 需要显式启用 `Allow mqtt:// for bench tests only`，不得通过关闭 TLS 证书校验解决配置问题。云端按 [实际 MQTT 契约](software-and-cloud.md) 实现应用 ACK；仅有 MQTT Explorer 或 Broker 无法使队列回收。

## 调度与故障行为

默认采样周期 300 秒、上传间隔 3600 秒；首次主动启动立即尝试上报。每次拨号预算 90 秒、MQTT 窗口 90 秒，最多上传 128 条，逐条等待落库 ACK。失败后重试间隔为采样周期的 2、4、8…倍，封顶正常上传间隔；深睡保持倒计时。没有重试抖动，批量部署前需增加，以避免同批设备同步拨号。

采用顺序控制器，采集与上传不并行。连接、SNTP、MQTT 和关机开销会占采样周期；单条 AT 调用和驱动停止可能略超预算，实际过长时延后下个采样并记录 overrun，至少休眠 1 秒。因此默认周期应大于最坏网络窗口与轮询耗时；高频采样需后续拆分任务。

生产休眠打开 `Deep sleep between sampling cycles`；台架连续日志可关闭，但功耗会显著增加。门控引脚上电/睡眠均关闭并保持，外部仍须有下拉和断电防反灌。队列满会停止该轮剩余新增并报错；网络按既定周期重试，恢复后继续追加。NVS、Flash 初始化/完整性或写入异常停在诊断状态，不擦除、不反复重启。

数据分区不是 SPIFFS：`storage` 为 subtype 0x40 的专用 NOR 队列，禁止以文件系统挂载/格式化。更新程序通常保留数据；迁移旧分区/记录格式前先导出，不能用 `erase-flash` 作为日常恢复方式。没有 OTA、远程拉闸、脉冲计数、电量计、网页和运行期换 profile，相关接口是后续预留。
