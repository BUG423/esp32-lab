# RS485 红外透传诊断

通过 ESP32-S3 GPIO17 发送、GPIO18 接收，外部 CH340/UART0 115200 控制台。程序没有自动轮询、网络发布、NVS 写入或电表参数写入；只按主机命令改变本地 UART 参数、发送原始字节和记录接收。

## RAM 模式

```sh
meterlink/rs485_ir_diag/build_ram.sh
```

使用 ESP-IDF 5.5.1 的 `CONFIG_APP_BUILD_TYPE_RAM` 和 `CONFIG_APP_BUILD_TYPE_PURE_RAM_APP`。保持 `CONFIG_LIBC_NEWLIB_NANO_FORMAT` 关闭，以支持 JSON 内的 64 位时间与计数格式。`build_ram/meterlink_rs485_ir_diag.bin` 全部段位于内部 RAM 或 RTC RAM。

**RAM 镜像使用 `load_ram`，不要按构建系统打印的默认 `flash` 提示烧写。** `tools/load_ir_diag_ram.py` 在串口所属主机执行，先验证镜像 SHA、所有段的 RAM 地址范围及设备 MAC，再通过 ROM 下载到 RAM。它没有 Flash 擦写命令。断电或重启后恢复原 Flash 固件。

程序仍可按原默认配置构建 Flash 版本，两种模式的状态字段 `runtime` 分别为 `ram` / `flash`。

## 命令

```text
STATUS
CFG 1200 E 18 17 1
TX FEFEFEFE68AAAAAAAAAAAA681300DF16
CFG 2400 E 18 17 1
```

`CFG <baud> <N/E/O> <RX GPIO> <TX GPIO> <1/2 stop bits>` 只允许 GPIO17/18 互换，不改变外接模块或电表的配置。更改参数时清空旧 UART 数据/事件，重新计接收脚边沿。普通 `TX` 不主动丢弃接收数据。

状态新增 `rx_level`、`rx_edges`，计数来自接收引脚 GPIO 中断。它们辅助区分没有输入跳变和有波形但未解码；不代替合法帧校验。`tx` 事件只表示 UART 写入完成，不能单独证明 RS485 电气链路或红外光路正常。

主机探测脚本 `tools/rs485_ir_probe.py` 使用只读 DL/T645 地址、电量和电压查询，校验校验和、方向、表号、数据项及 BCD；请求回显不作为电表应答。

## 本次测试边界

2026-11-30 接入的是 `ml-b81f3fc62e74`，原 Flash 为 1.1.0 温湿度固件，本次未修改。用户明确表示红外头尚未对准电表，所以没有电表回包不能用于判定新模块好坏。当前仅进行 UART 发请求和未对准状态下的接收基线检查，见 [记录](../bench/results/20261130-generic-ir/)。
