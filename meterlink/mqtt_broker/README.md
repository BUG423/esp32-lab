# 阿里云自建 MQTT Broker

2026-11-30电表持久缓存及入库确认升级见 [3.0.1设计与验收](../offline_spool/README.md)。

2026-11-27 已在 `8.138.246.166` 部署发行版 Mosquitto 2.0.22，项目目录 `/root/workspace/meterlink-mqtt`。用户开放阿里云安全组TCP1883后，公网账号认证与QoS1消息回收成功。温湿度板已烧录1.1.0，通过4G直接登录自建Broker并入库，boot `b8607cd2`。电表板于2026-11-30烧录2.1.0并验证4G直连，boot `a3d41f9e`；165组串口读数、MQTT原文和SQL记录逐项一致。两块板均已完成直连迁移，原公共桥接已退役。部署方式是系统软件包与systemd，没有使用EMQX Docker或EMQX管理控制台。现已另行部署[只读设备观测页](../dashboard/README.md)，可查看真实采样曲线、接收状态和历史缺口。

本次换的是SIM卡，换卡时模块未断电；完整断电重启后，网络注册和公共EMQX上传恢复。这证明重启后通信恢复，尚不能据此判断热插拔检测电路的具体原因。此前1883公网入口未通时的一次直连试验boot `c5440674` 共采集3143组、云端未收到；回退前RAM中2048组，另丢弃新样本1095组，回退重启后未保留这些RAM数据。当次回退后的boot为 `ebf700bc`；详细串口、烧录、云端比对记录见 [换卡重启与回退记录](../bench/results/20261127-sim-powercycle/20261127T045938Z/)。这段计划内测试空窗不能算作连续无损运行。

## 资源评估与实测

服务器有2个CPU线程、约1.57 GiB内存，检查时可用约1.08 GiB；根盘剩余约7.3 GiB，短时CPU空闲约89%–94%。目前温湿度板约19.6组/秒，但约30组打包成一条MQTT消息；电表板双项默认每3秒一组。这是少量连接、低消息吞吐的任务。

在独立 `meterlink/ops/verification/<随机值>` 主题上，200条约1 KB消息以20条/秒全部收齐。Broker进程组在这个10秒窗口增加约25.5毫秒CPU耗时；进程组内存从约1.26 MiB升至1.59 MiB。该测试证明当前负载有余量，不是服务器最大容量测试，也不是4G吞吐测试。未向测量主题发布模拟数据。

## 连接、账号与边界

| 项目 | 配置 |
| --- | --- |
| 主机/端口 | `8.138.246.166:1883`，MQTT/TCP；局域回环 `127.0.0.1:1883` |
| 温湿度板 | 用户名 `ml-b81f3fc62e74`，只可发布自己的 telemetry 主题 |
| 电表板 | 用户名 `ml-84c7bb54b108`，只可发布自己的 telemetry 主题 |
| 抓取程序 | 用户名 `meterlink-collector`，只读 telemetry |
| 运维观察 | 用户名 `meterlink-operator`，可读 telemetry，读写 `meterlink/ops/#` |
| 过渡桥接 | 用户名 `meterlink-upstream-bridge`，已通过ACL禁止所有主题 |
| 凭据 | 服务端 `credentials.json`，root 0600；不放在命令参数或日志中 |

`1883` 当前有账号认证和ACL，**没有TLS加密**。密码认证不等于传输加密；设备直连使用这一路兼容现有ML307R流程。过渡桥接到公网EMQX使用8883、校验证书的TLS；本地抓取使用回环接口。公网源仍是公共测试Broker，桥接阶段不能声称源数据已获得设备端私有认证。

本机UFW已放行1883。公网TCP连接探测曾返回成功，但从外部及本机公网地址发起的MQTT握手没有得到有效响应；不能据此宣称公网MQTT已验收。实例没有可供修改安全组的RAM角色，当时需要用户在阿里云控制台检查实例 `i-7xvit8ghn7uq8mpncm5y`（广州）的安全组入方向TCP1883。此前温湿度板真实4G直连也失败过：网络注册和校时正常，MQTT连接超时，服务端未出现设备入站连接。用户开放安全组后重测，公网验证成功，服务端记录到4G出口以独立设备账号连接，真实采样数据持续入库。

在服务器eth0观察外部三次1883探测时，共捕获0个对应入站包，说明这些探测尚未到达主机；不能仅凭本机防火墙已开放就判断阿里云外层入口已放行。

## 当前数据路径与切换

温湿度板当前路径：`设备 → 4G → 8.138.246.166:1883（设备账号） → 原collector → SQLite/原始日志`。电表板同样通过4G直接连接自建Broker；[电表验收](../bench/results/20261130-meter-4g/20261130T014937Z/)保留完整证据。最新直连证据见 [公网放行后的验收记录](../bench/results/20261127-private-ingress/20261127T054011Z/)。

过渡桥接最初订阅两块板的确切主题，方向为 `in`，不把私有Broker消息送回公共Broker。温湿度板确认直连后，已热加载ACL，移除桥接账号对其主题的写入权限，并从持久配置删除该订阅；当前进程可能在下次服务重启前仍保留旧上游订阅，但已不能向本地写入温湿度主题。本次没有为此重启Broker，2026-11-30电表板验收后，桥接账号已改为deny全部主题，最后一个桥接配置也已禁用。

切换前先在私有Broker上建立与正式collector相同client ID的持久订阅，再启动桥接，使切换期间消息可排队。之后以systemd drop-in把collector改为连接127.0.0.1、使用独立只读账号，继续写 `/root/workspace/meterlink-cloud/data/history.sqlite3`，原始消息和序号去重历史均保留。首次切换检查 boot `63122ed1` 的 seq `29806..29937`，没有缺口。

桥接文件为 `/etc/mosquitto/conf.d/20-meterlink-legacy-bridge.conf`。每块板验证直连成功后才移除该板的桥接topic；两块都迁完后可删除整个桥接文件并重启Mosquitto。两块板的旧入口均已退役。活动配置已改名为 `20-meterlink-legacy-bridge.conf.disabled-20261130T014937Z`，不会在下次启动时加载；运行中的旧桥接连接可能保留到下次重启，但ACL已拒绝本地写入。本次仅reload ACL，未重启Broker。

切换后在北京时间09:23:42–09:26:42继续观察3分钟，新增3523组，实测19.5928组/秒，seq31623..35146连续，启动标识不变，没有接收空窗或采样停滞。Broker进程VmRSS为6108 KiB，约6 MiB。这里的采样组速率与批量MQTT消息速率不同。

## 固件

温湿度工程为1.1.0，电表工程当前为3.0.1；2.1.0迁移记录保留为历史。采样引脚、协议、周期和数据schema保持原有设置；新增私有地址、按设备隔离的账号、连接日志脱敏和MAC绑定。凭据与本机MAC不匹配时，不启动传感器或4G，避免把另一块板写进错误主题。

生成本地头文件：

```bash
python3 meterlink/mqtt_broker/provision_firmware.py \
  --credentials meterlink/.local/private-mqtt-credentials.json
```

凭据JSON须通过SSH安全取得；`.local/` 和 `mqtt_credentials.local.h` 均被Git忽略，权限为0600。生成的应用镜像也含设备凭据，应按敏感文件保存。记录、SHA及镜像见 [本轮产物](../bench/results/20261127-private-mqtt/20261127T010913Z/)。两个应用分别约260/267 KB，可容纳于已知1 MiB factory分区；实物仍须核对MAC、读回分区并备份，再只写应用到 `0x10000`，保留原bootloader、分区表和NVS。不要使用生成的完整flash命令覆盖这些内容。

[flash_private_mqtt.py](flash_private_mqtt.py) 可用 `--verify-only` 在不打开串口时核对清单与镜像；实际烧录还要求明确设备ID、串口和新的备份目录，执行MAC/容量核对、布局与应用备份后，只更新应用并检查写入哈希。需要在能访问目标串口、已安装esptool的Python中运行；主机路径不同可用 `--image` 指向复制到该主机的同SHA镜像。

## 持续运行、日志和查询

```bash
systemctl status mosquitto meterlink-collector --no-pager
tail -n 40 /var/log/mosquitto/mosquitto.log
cd /root/workspace/meterlink-cloud
./status.sh --device ml-b81f3fc62e74
./samples.sh --device ml-b81f3fc62e74 --kind sensor --limit 10
./events.sh --device ml-b81f3fc62e74 --limit 30
cat data/reports/ml-b81f3fc62e74/latest.txt
```

两块板每10分钟的报告、接收空窗、序号缺口及补齐机制继续运行。明细最长7天、原始JSONL最长3天，同时受2 GiB数据配额约束，可能提前清理；事件、日汇总和已见序号证据长期保留。报告保留30天。具体政策见 [collector说明](../cloud_collector/README.md)。

Broker配置为 `/etc/mosquitto/conf.d/10-meterlink.conf`，持久状态为 `/var/lib/mosquitto/mosquitto.db`，日志由发行版logrotate管理。服务开机启动、退出后自动重启，设128 MiB进程组内存上限、64 MiB Broker内存额度、最多50连接；离线队列每客户端上限10000条/16 MiB，以先达到者为准。持久快照每30秒保存，并在正常退出时保存；已验证正常服务重启后离线消息可恢复，未宣称突然掉电可保证零丢失。

collector只在原文fsync和SQLite提交之后确认接收。电表3.0.1已启用端到端应用确认和8MiB持久缓存，确认主题为设备专属的 `/ack`，设备另写 `/status`；温湿度1.1.0保持原接收方式。Broker PUBACK仍不代表云端应用提交。详见 [缓存设计](../offline_spool/README.md)。断联和缺失需结合设备失败/丢弃计数解释。

配置依据：[Mosquitto配置手册](https://mosquitto.org/man/mosquitto-conf-5.html)、[认证说明](https://mosquitto.org/documentation/authentication-methods/)。
