# 设备电鸿代码适配说明书（草案）

本文件对应指南附件 3，当前用于让适配中心评估技术路线。官方 PHM SDK 尚未取得，
因此所有“官方 SDK 新增目录”和 XTS 结果均标记为待补，不能写成已经适配。

## 一、产品和处理器平台

产品是低压侧电能数据采集终端。硬件由 ESP32-S3-WROOM-1-N16R8 主控、16 MiB Flash、
8 MiB Octal PSRAM（现成开发板实测）、ML307R 4G 子板、隔离/保护后的 RS485、USB 转 RS485
或红外收发头组成。最终送样板的 SoC、模组、Flash/PSRAM、晶振、PCB 和外壳必须冻结后重新填写。

指南清单列出 `ESP32-S3FN8`，当前样机标识为 `ESP32-S3-WROOM-1-N16R8`；是否属于支持平台由适配中心确认。

## 二、拟定技术路线

### 官方 SDK 到位前的研发基线

- ESP-IDF v5.5.1/FreeRTOS 负责启动、任务、UART/GPIO、Wi-Fi、Flash 和网络。
- `components/ml_iot_hal` 实现公开 OpenHarmony 3.2 IoT UART/GPIO 头文件对应的 IDF 后端。
- `components/ml_port` 提供板级时钟、任务、PSRAM 和 NVS 访问。
- 0.2.7 将 NVS 后端单列为 `ml_port_nvs_idf.c`，由同一份源码参与 IDF 构建和主机故障注入；83 个模拟场景通过，仍不构成物理存储可靠性或 XTS 结论。
- `main/selftest.c` 提供 Flash/PSRAM/任务/协议/HAL 合同自检。
- 业务侧保留 Modbus RTU、DL/T 645、RS485、红外和 MQTT 组件边界。

这套代码是移植前的工程基线，不是 PHM 运行时。报告必须标记 `official_phm_backend=false`。

### 取得 PHM SDK 后的适配工作

1. 按适配中心指定的 PHM 版本和 SDK 构建系统建立真实 `device/soc`、`device/board`、`vendor` 配置。
2. 将芯片启动、时钟、内存、Flash/PSRAM、UART/GPIO、网络和看门狗接口接入官方 OS 抽象层。
3. 将业务采集任务、协议解析、4G/Wi-Fi 上报和本地缓存移植为官方允许的应用组件。
4. 按 SDK 的安全加签、指纹、组件哈希和版本管理要求生成受控构建物。
5. 运行官方 XTS/PHM 自测，保留原始日志、失败项和整改记录。

## 三、预期代码目录（取得 SDK 后填写真实路径）

| 目录 | 当前状态 |
| --- | --- |
| `device/soc/<official-esp32-s3-target>` | 待官方 SDK 和中心确认；当前没有此目录 |
| `device/board/<final-board>` | 待冻结最终 PCB 和 SDK 构建规则 |
| `vendor/<manufacturer>/<product>` | 待适配中心确认命名和接入方式 |
| `applications/sample/<meterlink>` | 当前业务代码在 `meterlink/electric_harmony/main`，尚未移植到官方目录 |

## 四、当前已验证和未验证项目

已验证：ESP-IDF 构建、实际 ESP32-S3 启动、UART/GPIO HAL 边界、RS485/Modbus 台架读取、
ML307R 4G 到 MQTT 的研发链路。

未验证：官方 PHM 启动、官方 XTS、官方安全签名、软总线/特色功能、组件指纹、开源合规、
断电存储可靠性和认证机构测试。

## 五、修改说明和指纹

取得 SDK 后必须增加：源码版本、SDK 版本、修改文件列表、每个修改原因、第三方许可证、
组件一/二次哈希、完整固件哈希和构建环境。当前不得生成“适配完成”或“PASS”字样的官方报告。

