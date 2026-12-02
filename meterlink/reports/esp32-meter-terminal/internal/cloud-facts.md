# 云端与网页事实核对表

本文件供内部编辑、事实审核及复查使用，不作为对外汇报正文。核对时间为 2026 年 11 月 30 日；未执行新的服务器操作，所有结论来自已有源码及归档证据。未复制真实主机地址、账号、密码、访问密钥或 SSH 凭据。

## 版本与证据优先级

历史 README 中保留了早期方案和调试经历，不能把其中每一段都视为当前实现。出现冲突时，按“指定版本实测记录与产物 → 当前源码/ACL → 当前设计说明 → 早期经历说明”的顺序核对，并标明测试日期与设备类别。

| 核对事项 | 状态及可用表述 | 主要证据 |
| --- | --- | --- |
| MQTT 服务器实现 | 已部署自建 Eclipse Mosquitto 2.0.22；系统包/systemd，不是 EMQX Docker | [Broker 部署说明](../../../mqtt_broker/README.md) |
| 公共 EMQX | 早期使用；两块板迁移后已退役旧桥接的本地写入权限，配置禁用；不能把残留旧连接解释为当前依赖公共入口 | [Broker 部署说明](../../../mqtt_broker/README.md)、[ACL](../../../mqtt_broker/meterlink.acl) |
| 样机 A：电表终端 3.0.1 | 已实测通过 4G 直连、持久缓存及云端应用确认 | [持久缓存验收](../../../offline_spool/results/20261130/README.md) |
| 旧温湿度终端 1.1.0 | 历史直连数据已入库；其协议未带电表 3.x 的持久缓存应用确认 | [ACL](../../../mqtt_broker/meterlink.acl)、[云端接收说明](../../../cloud_collector/README.md) |
| 样机 B：普通红外头与旧 PCB | 最新只验证 RAM 诊断程序中的本地抄表；不能写成该新组合已经永久自动上传 | [新红外头实测记录](../../../bench/results/20261130-generic-ir/README.md)、[汇总](../../../bench/results/20261130-generic-ir/assessment.json) |
| 网页性质 | 独立实现的只读观测页，读取 SQLite，不是 Broker 自带 Dashboard，不承担采样 | [网页说明](../../../dashboard/README.md)、[服务源码](../../../dashboard/server.py) |
| 当前分析能力 | 已完成持续接收、存储、观测和可视化；VPP 可调容量计算、用能画像模型尚未实现 | [接收源码](../../../cloud_collector/collector.py)、[网页数据层](../../../dashboard/data.py)；代码中无相应业务分析模块 |

## 可靠接收与存储口径

| 核对事项 | 状态及限定 | 证据 |
| --- | --- | --- |
| 原文与事务提交 | 接收先写原始 JSONL 并同步，再提交 SQLite；WAL + FULL 同步 | [collector.py](../../../cloud_collector/collector.py)，`Store._raw`、`Store.ingest` |
| 应用入库确认 | 电表 3.x 在持久提交成功后才进入应用确认发送队列，由主线程发布；确认绑定存储范围和原文摘要 | [collector.py](../../../cloud_collector/collector.py)，`run`；[offline.py](../../../cloud_collector/offline.py)，`preflight`、`receipt` |
| 设备删除与 Broker PUBACK | Broker PUBACK 不是云端入库证明；Flash 回收仍受设备持久检查点约束 | [缓存设计](../../../offline_spool/README.md)、[电表固件说明](../../../meter_cellular_standalone/README.md) |
| 去重与冲突 | 按设备/启动/序号去重，另外保留未确认存储键的内容指纹；冲突不发应用确认 | [collector.py](../../../cloud_collector/collector.py)、[offline.py](../../../cloud_collector/offline.py) |
| 未对时历史 | UTC 未知，不用云端到达时刻充当采样时刻；单独保存且可查询 | [offline.py](../../../cloud_collector/offline.py)、[collector.py](../../../cloud_collector/collector.py)，`sample_records` |
| 接收空窗 | 可观测事实，不能单独归因为掉电、4G 失联、485 断线或某个器件故障 | [云端运行历史说明](../../../cloud_collector/README.md)、[health_report.py](../../../cloud_collector/health_report.py) |
| 历史明细清理 | 逐条样本和消息索引最长 7 天，原文最长 3 天；受约 2GiB 配额约束，可能提前清理 | [collector.py](../../../cloud_collector/collector.py)，`retention`；[云端保留策略](../../../cloud_collector/README.md) |
| 长期证据与报告 | 事件、日汇总、紧凑序号/缺口证据较长期保留；每 10 分钟报告，报告保留 30 天；仍受有限磁盘约束 | [云端报告说明](../../../cloud_collector/README.md)、[health_report.py](../../../cloud_collector/health_report.py) |

## 可引用的测试结果

| 结果 | 可引用范围 | 证据 |
| --- | --- | --- |
| 113 条源记录逐项匹配 | 两轮捕获且标记已落盘的记录，不是对全历史无丢失的承诺 | [验收总述](../../../offline_spool/results/20261130/README.md)、[首轮](../../../offline_spool/results/20261130/cloud-proof-first.json)、[最终版](../../../offline_spool/results/20261130/cloud-proof-final.json) |
| 50 项云端检查 | 相应版本回归检查通过；包括旧数据、重复、冲突、未对时历史及持久写入失败 | [最终测试日志](../../../offline_spool/results/20261130/cloud-tests-final.log) |
| 12 项页面检查 | 既有页面功能回归通过，不能替代大规模并发与安全验收 | [主机检查日志](../../../offline_spool/results/20261130/host-checks.log) |
| 电脑/手机浏览器验证 | 390px 手机宽度没有页面横向溢出、无脚本错误；状态及缓存卡可见 | [浏览器证明](../../../offline_spool/results/20261130/browser-proof.json) |
| 云端停止修复 | 首次停止曾卡顿并触发保护，随后修复；三次停止约 115、115、65ms，均再启动成功 | [异常与修复说明](../../../offline_spool/results/20261130/README.md)、[最终发布日志](../../../offline_spool/results/20261130/cloud-release-final.log) |
| 约 3 秒样本间隔 | 最终归档快照约 0.3333Hz、3000.069ms；仅说明该快照的运行状态 | [最终快照](../../../offline_spool/results/20261130/live-final.json) |
| 缓存已排空/三服务运行 | 上述快照记录缓存 0、存储失败和丢弃 0、三个服务 active；不是目前任意时刻的在线声明 | [最终快照](../../../offline_spool/results/20261130/live-final.json) |
| 服务器少量负载余量 | 隔离运维主题 200 条约 1KB 消息、20 条/秒收齐；不是最大承载、4G 上传吞吐或生产容量测试 | [Broker 资源评估](../../../mqtt_broker/README.md) |

## 容易写错的历史表述

1. `cloud_collector/README.md` 中“未来可增加应用级确认”的旧段落保留了早期背景。当前电表 3.x 已实现应用确认，应采用其“2026-11-30 持久缓存升级”段及当前源码；旧温湿度 1.1.0 则仍不具备这一端到端机制。
2. `mqtt_broker/README.md` 的早期账号表把抓取账号记为“只读 telemetry”，不能据此否认最新 ACL 中已授予指定电表确认主题的写权限。不要将该写权限泛化到所有旧设备。
3. `dashboard/README.md` 的部分旧说明停留在电表 2.1.0。最新交付版本以 3.0.1 产物、状态快照和缓存验收记录为准。
4. 短暂断网、软件重启、主机 NOR 故障模型和完整断电属于不同试验。真实拔电与 72 小时离线尚待验收，不能用几分钟的补传或容量模型替代。
5. 日常原文会按策略清理；验证期的关键原文另归档。对外展示一次核对结果时，应注明样本来源、数量和时间窗口，保留对应摘要及证据路径。

## 正式现场化前待完成的事项

| 项目 | 当前状态 | 后续处理思路 |
| --- | --- | --- |
| 传输加密 | 当前设备接入 MQTT/TCP 未启用 TLS，演示网页使用 HTTP | 配置 MQTT TLS、服务器证书验证及网页 HTTPS，再按实际 4G 模组固件验证兼容性 |
| 接入和访问管理 | 已有设备账号、主题 ACL、网页只读访问密钥 | 完成凭据轮换、设备撤销、使用者分级与访问审计 |
| 长期存储 | 现有 SQLite、JSONL 和有限目录配额适用于样机阶段 | 根据节点数量和分析周期规划长期存储、备份、恢复与容量告警 |
| 大规模部署 | 现有验证为少量终端和短时负载 | 分别测试连接数、消息率、数据库写入、网页查询、重连风暴与补传压力 |
| 新红外前端统一接入 | 已本地读通，尚未永久集成为该旧板的自动采集上云版本 | 明确前端通信参数、设备角色和授权，再完成固件、确认主题及端到端验收 |
| 画像与调节能力分析 | 尚未实现 | 扩展所需测量项，结合节点设备与工况约束，建立并验证分析模型 |

## 图片归档和脱敏规则

对外材料只使用后续补充的脱敏图片，预留编号 C01～C04，目录为 `assets/platform/`。已存在的浏览器截图可供内部参考，但不要未经检查直接复制到正式材料：它们可能包含真实设备标识、运行时间、主机信息或历史缺口。截图须注明当时设备、固件、前端型号和时间窗口，避免把已上云的旧组合与仅完成 RAM 测试的新组合混为一项结果。

不在材料中粘贴实际公网地址、SSH 登录信息、MQTT 账号或密码、网页访问 Token、SIM 卡身份信息。内部证据使用源码与日志链接，不复制私有凭据文件或包含凭据的固件镜像。
