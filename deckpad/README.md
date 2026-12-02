# DeckPad — BLE 实体宏键盘

一到四个实体按钮控制三层、每层四个宏槽；按钮 0 长按 600 ms 切层。默认 GPIO0、4、16、17，按钮另一端接 GND。状态 LED 默认 GPIO2。仅支持经典 ESP32 的当前 BLE HID 配置。

手机/电脑通过 BLE 连接 `DeckPad`。网页配置使用独立 `DeckPad-XXXX` SoftAP，地址 `192.168.4.1`，默认密码 `deckpad123`，可在 `DECKPAD_AP_PASSWORD` 修改。删除了原先无效的 STA 网络配置项；该项目当前只提供配置 AP。

重构补齐广播与断线重新广播，修正 HID 六键报告长度；新增常用 ASCII 标点映射，文本按 US 键盘布局发送，中文/其他输入法布局不属于该映射。宏执行使用互斥和配置快照，HTTP 校验索引、层、字段类型、键码与长度；缺失索引不会误触宏 0。按键防抖后再区分短按/长按。

上板核对：先在空白文本编辑器测试四个按钮、三层、组合键及 `Hello!` 和标点；断开 BLE 再连接，确认设备仍可发现。测试修改宏时正在执行另一个宏，报告不应交错。一次宏执行期间按钮扫描可能受执行时间影响；目前不提供宏并行执行、Unicode 输入或消费级配对管理界面。

## 配置、构建与验证

在仓库根目录执行：

```bash
./build_all.sh deckpad --menuconfig
./build_all.sh deckpad
./build_all.sh deckpad --flash /dev/ttyUSB0
```

使用 ESP-IDF v5.5.1，目标 ESP32。构建目录为 `firmware/build/esp32-default/`；其他配置需在所有命令中保持相同 `--profile`。本轮已做交叉编译，未连接实体设备；具体结果见 [重构核对记录](../docs/refactor-review-2026-10-15.md)。

许可保留原项目 [LICENSE](LICENSE)。
