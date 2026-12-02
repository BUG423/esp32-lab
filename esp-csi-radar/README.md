# CSI Radar — 无线感知实验

使用 ESP32 接收到的真实 Wi-Fi CSI，估计环境运动和存在。需要同一网络中的 AP 与持续流量，不能用静止网页证明感知有效。默认没有额外传感器；呼吸估计仅是相位处理实验，未经测量验证。

配置 `CSI Radar Configuration` 下的 SSID、密码、阈值与可选 MQTT。启动后使用串口打印的地址访问 `/` 或 `/api/status`。保持空房且链路稳定完成校准；换位置、天线、AP 或信道后重新校准。

重构将 Wi-Fi 回调限制为复制有限 CSI 数据并零等待入队，工作任务执行滑窗累加统计。处理无效首字节、变化的载波数量和不递增时间戳；32 帧预热期间标为 `calibrating`，超过 2 秒无样本标为 `stale` 并撤销存在状态。相位滤波与呼吸计算使用真实时间戳，未知值输出 0；单载波相位仍受硬件偏移、多径与运动干扰。

上板核对：空房校准、有人进入/移动/离开、停止网络流量、恢复流量与重新校准；查看 `calibrating` / `stale` 及原始样本数。记录误报、漏报、流量和环境，不把主机合成数据测试写成真实房间精度或呼吸测量精度。

## 配置、构建与验证

在仓库根目录执行：

```bash
./build_all.sh esp-csi-radar --menuconfig
./build_all.sh esp-csi-radar
./build_all.sh esp-csi-radar --flash /dev/ttyUSB0
```

使用 ESP-IDF v5.5.1，目标 ESP32。构建目录为 `firmware/build/esp32-default/`；其他配置需在所有命令中保持相同 `--profile`。本轮已做交叉编译，未连接实体设备；具体结果见 [重构核对记录](../docs/refactor-review-2026-10-15.md)。

许可保留原项目 [LICENSE](LICENSE)。
