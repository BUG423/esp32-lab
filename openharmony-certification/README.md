# ESP32 硬件适配验证台

历史目录名 `openharmony-certification` 保留以免破坏路径。**这里运行的是 ESP-IDF/FreeRTOS 和本地 API 子集，不是 OpenHarmony 系统，也没有官方认证结论。** 主机模型、设备自检和官方 ACTS/XTS 是不同的验证范围。

## 硬件与启动

ESP32-WROOM-32 / NodeMCU-32S，4 MB Flash。串口 UART0 115200；GPIO2 自检会切换 LED 输出。UART1 默认 TX17/RX16，UART2 TX25/RX26；I2C0 SDA21/SCL22，I2C1 SDA18/SCL19；SPI2 使用 MISO19/MOSI23/SCLK18，SPI3 使用 MISO25/MOSI26/SCLK27，CS 由调用者指定。部分总线引脚重叠，须按实际外设选择使用，不能将重叠总线同时接入。

```bash
./build_all.sh openharmony-certification
./build_all.sh openharmony-certification --flash /dev/ttyUSB0
```

串口命令以 CR 或 LF 结束，支持分片到达和一次多条命令：

```text
AT+XTS=PING
AT+XTS=VERSION
AT+XTS=STATUS
AT+XTS=RUN,kernel_lite
AT+XTS=RUN,hdf_drivers
AT+XTS=RUN,ALL
```

命令名为兼容历史工具保留。输出使用 `ADAPTER_RESULT` / `ADAPTER_SUITE_COMPLETE`，聚合实际失败值；没有外设的 I2C/SPI 不会因为“打开成功”便算传输验收。GPIO 输出与 UART 初始化自检也不能代替外部回环、波形或电平测量。固件不再挂载并隐式格式化所谓 LittleFS；KV 后端实际是 NVS。

## 支持边界与迁移

- 内核适配只调用已有 FreeRTOS 调度器。逻辑优先级 0..31 映射到 IDF 实际级数，存在量化，不宣称 32 个不同调度级别。任务自行删除不再返回继续运行。
- 队列改用显式 `LOS_QueueWriteCopy` / `LOS_QueueReadCopy`；读取的 `UINT32 *size` 传容量并接收实际长度，容量至少为创建时的最大消息大小。移除与官方地址队列同名却语义不同的旧 Read/Write；迁移调用者时不要只替换函数名。
- IPC 注册表带代次和使用引用；有等待者或持有者时删除失败，避免释放仍使用的对象。所有这些 API 仅支持任务上下文，拒绝 ISR 调用。
- 软件计时器支持周期和显式删除的一次模式；自动删除 `MODE_ONCE` 返回不支持，命令队列满会报告失败。私有内存池同样显式不支持，只允许 `NULL` 指定全局 IDF heap。
- SAMGR 是**同步单向**本地注册与分派子集，区分默认 API 和 feature API，按 featureId 分派，拒绝虚假响应回调；异步消息、请求响应传输与官方 ABI 不在本实现中。
- HDF 为本地接口：检查初始化失败，保留设备对象生命周期，修复 GPIO 方向、UART RX 安装、I2C repeated START/消息计数与 SPI 总线清理。外设 Open/Close/Transfer 的生命周期由应用串行管理，不支持另一任务在传输中关闭句柄。
- KV 支持 1..31 字节键、最多 127 字节值、32 个记录；完整键存入 blob，避开 NVS 的短键限制。Get 成功返回字符串长度，参数错误为 -9。保留可读取的旧短键字符串；不自动擦除整个 NVS。
- HiLog 对显式 `{public}` 参数格式化；出现 private 或未标注参数时整条参数化消息脱敏。这是保守的子集，不是原生 HiLog 的逐参数隐私实现。

## 主机模型与回归

```bash
python3 -m venv .venv
.venv/bin/pip install -r requirements-dev.txt
.venv/bin/python -m pytest -q
.venv/bin/python openharmony-certification/xts_suite/runner/xts_runner.py --quiet
.venv/bin/python openharmony-certification/xts_suite/runner/xts_runner.py --module kernel --module hdf --format json
```

每个模型测试在独立进程中运行，超时会终止；空测试、吞掉的断言、清理失败、缺失模块均不能输出通过。报告区分 PASS/FAIL/ERROR/SKIP/TIMEOUT，记录所选模块，声明 `host-model`、`target_device_verified=false`、`official_certification=NOT_ASSESSED`。POSIX、Wi-Fi、HUKS 等模型没有对应的完整设备实现。SPI 模型现在明确回环并核对每个字节。

## 打包

```bash
openharmony-certification/scripts/build_and_package.sh
# 或指定尚不存在的目录：
python3 tools/package_firmware.py openharmony-certification/firmware/build/esp32-default releases/adapter-local
python3 releases/adapter-local/flash.py --port /dev/ttyUSB0 --dry-run
```

应用实际地址由当前分区构建元数据决定（当前为 `0x20000`），不能套用普通项目的 `0x10000`。缺镜像直接失败，不创建占位文件。包内所有镜像、配置和烧录脚本都有完整性哈希；哈希不是发布者签名。

`deliverables/` 中历史报告、申请材料与旧文档不构成验证证据，见 [历史材料说明](deliverables/README.md)。本轮原有 `review/` 材料未修改；最新结果与硬件待验项见 [仓库核对记录](../docs/refactor-review-2026-10-15.md)。原有文件许可与版权声明保留。
