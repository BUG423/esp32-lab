# 电鸿认证准备包（研发草案）

本目录对应《电鸿适配开发及测试指南》中的对接评估、基础适配和测试认证材料准备。
它是研发草案，不是适配中心发放的正式表格，也不是认证证书或检测报告。

当前结论：

- 已取得社区公开 PHM SDK 开发指南、组件源码及 OpenHarmony 4.0 测试源；当前实机仍运行 ESP-IDF/FreeRTOS，S3 原生 OpenHarmony/PHM 底座尚未集成。以[2026-11-11 进展](progress-20261111.md)更新此前“无公开下载入口”的过宽结论。
- 指南的 PHM 芯片表列出 `ESP32-S3FN8`；现成开发板识别为 `ESP32-S3-WROOM-1-N16R8`，具体 SoC、Flash/PSRAM 组合和适配资格必须由适配中心确认。
- 当前产品建议申报方向为端侧低压电能数据采集终端，拟申请 PHM、主控级适配；这只是待确认建议。
- 物资类别代码、企业信息、正式产品型号、SDK 版本、序列号和送检日期尚未确定，禁止把占位符直接提交。

## 文件

- [对接评估申请表草案](application-form-draft.md)
- [基础适配测试申请表草案](test-application-draft.md)
- [设备电鸿代码适配说明书草案](code-adaptation-manual-draft.md)
- [证据清单与缺口](evidence-manifest.md)
- [2026-11-08 进展与验证](progress-20261108.md)：NVS 故障注入和 0.2.7 研发镜像，未烧录
- [最新本地预检记录](preflight-result-20261111.json)
- [2026-11-11 果云板接口预检与公开 PHM 来源](progress-20261111.md)
- [公开 SDK/源码/测试材料的实际内容](../vendor/sources-20261111/README.md)
- [尚未执行的原生测试组与部分接口覆盖](../results/20261111-guoyun/compatibility-coverage.json)
- [2026-11-10 跨复位持久化与诊断日志修正](progress-20261110.md)
- [2026-11-10 跨复位原始结果（0.2.7）](../results/20261110-reset-persistence.json)
- [2026-11-10 跨复位原始结果（0.2.8）](../results/20261110-reset-persistence-0.2.8.json)
- [SDK 获取路径与缺口（2026-11-09）](sdk-acquisition-and-gaps-20261109.md)
- [实机烧录与运行预检（2026-11-09）](preflight-result-20261109.json)
- [2026-11-09 实机补测进展](progress-20261109.md)
- [2026-11-09 COUNTERTEST 原始结果](../results/20261109-countertest.json)
- [2026-11-09 运行观察汇总](../results/20261109-monitor-summary.json)
- [2026-11-09 WSL/usbipd 映射汇总](../results/20261109-usbipd-summary.json)
- [标准物资类别候选分析](material-category-analysis-20261109.md)
- [适配中心对接资料包](adapter-center-intake-package-20261109.md)
- [适配中心咨询/申请邮件草案](adapter-center-request-template.md)

## 官方流程对应关系

1. 联系适配中心，提交对接评估申请表、产品手册、说明书、外观/铭牌图和型式资料。
2. 等待确认具体芯片和适配分支，取得官方 SDK、测试工具和模板。
3. 在官方 SDK 上完成 PHM 基础适配、启动/驱动/系统接口、XTS 自测、代码审查和安全加签准备。
4. 提交基础适配测试申请，携带两台一致样机、烧录器、电源、串口线、源码和日志。
5. 基础适配通过并完成业务应用移植后，再申请入网检测和正式认证。

## 当前阻断项

- 公开组件/测试源码已取得，但尚无可在本 S3 板原生运行的完整 PHM 底座和全量官方测试日志。
- 没有适配中心对 `ESP32-S3-WROOM-1-N16R8` 的书面支持确认。
- Flash/NVS 写入可靠性问题尚未闭环，不能提交“存储可靠性通过”的自测结论。
- Modbus/RS485/4G 台架数据属于研发证据；寄存器映射、长期稳定性和正式安全/EMC 报告仍未完成。
- 历史 `openharmony-certification` 目录中的模型/主机结果不能替代实机 PHM/XTS 证据。

