# BytePet — 实体按钮桌面宠物

ESP32 上维护宠物状态，实体短按喂食、长按（800 ms）玩耍；网页提供其他操作。默认使用 GPIO0 到 GND 的按钮，也可用开发板 BOOT 按钮。GPIO0 在启动时有引导功能，配置与启动操作应结合实际板卡。

新增可选 **SSD1306 128×64 I2C** 显示：SDA GPIO21、SCL GPIO22、地址 0x3c，可改为 0x3d；3.3 V 供电并共地。显示表情和 H（饥饿）、P（快乐）、E（精力）、C（清洁）四条状态。独立 `oled` 配置启用显示，未接显示器时按钮和宠物任务仍可运行。

```bash
./build_all.sh bytepet --profile oled --menuconfig
./build_all.sh bytepet --profile oled --flash /dev/ttyUSB0
```

默认空 SSID 启动 `bytepet-setup` / `bytepet123`，页面在 `192.168.4.1`。配置路由器失败后回落到 SoftAP。按键使用稳定边沿防抖；计龄改为实际经过的分钟，不受任务唤醒频率影响；修复睡眠消耗和整数衰减，加载 NVS 时校验状态范围。

上板核对：断网使用按钮和 OLED，短按/长按各一次只产生一次动作；连续观察一分钟与睡眠变化，再重启检查持久化。页面正常不能代替实体按键/OLED 验收。当前不包含 AI 对话或声音。

## 配置、构建与验证

在仓库根目录执行：

```bash
./build_all.sh bytepet --menuconfig
./build_all.sh bytepet
./build_all.sh bytepet --flash /dev/ttyUSB0
```

使用 ESP-IDF v5.5.1，目标 ESP32。构建目录为 `firmware/build/esp32-default/`；其他配置需在所有命令中保持相同 `--profile`。本轮已做交叉编译，未连接实体设备；具体结果见 [重构核对记录](../docs/refactor-review-2026-10-15.md)。

许可保留原项目 [LICENSE](LICENSE)。
