# AirChat — 单跳离网文本通信

两块 ESP32 通过真实 ESP-NOW 无线帧交换文本；手机连接各自设备的 SoftAP 操作。无需互联网或路由器。当前没有多跳路由、语音或端到端加密，距离取决于天线、遮挡和现场无线环境。

每节点默认在 GPIO2 显示收发活动，可用板载 LED。两端的 `AIRCHAT_CHANNEL` 必须相同。菜单可配置昵称与 AP 密码；默认 AP 名称 `airchat-XXXX`、地址 `192.168.4.1`。昵称和消息限制按 UTF-8 **字节**计算，正文最多 199 字节。

重构将收包队列、状态快照、MAC+消息 ID 去重和持久化分开；固定帧长度校验避免解析截断帧。历史环形游标一并保存，每 30 秒合并写入 NVS，断电可能丢失最近 30 秒；旧版已写满且没有游标的历史不能可靠恢复顺序。WebSocket 广播由 HTTP 任务枚举当前连接，重连不会耗尽旧连接表。

上板核对：两个节点设不同昵称、相同信道；分别连接其 AP，双向发送中文、重复帧及接近长度上限的消息；多次重连仪表盘，等待超过 30 秒再重启检查历史顺序。单节点页面发消息不能证明无线链路。

## 配置、构建与验证

在仓库根目录执行：

```bash
./build_all.sh airchat --menuconfig
./build_all.sh airchat
./build_all.sh airchat --flash /dev/ttyUSB0
```

使用 ESP-IDF v5.5.1，目标 ESP32。构建目录为 `firmware/build/esp32-default/`；其他配置需在所有命令中保持相同 `--profile`。本轮已做交叉编译，未连接实体设备；具体结果见 [重构核对记录](../docs/refactor-review-2026-10-15.md)。

许可保留原项目 [LICENSE](LICENSE)。
