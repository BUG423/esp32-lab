# Bassline — 麦克风频谱灯

真实麦克风采样经过 Hann 窗、FFT、对数频段和灯带映射驱动 WS2812。网页显示同一批采样的频谱。

默认 INMP441：BCLK GPIO26、WS GPIO25、SD GPIO33、L/R 接地、3.3 V 供电；WS2812 DIN GPIO5。灯带使用匹配容量的独立 5 V 电源并共地，可使用适当电平转换。模拟麦克风模式仅支持 ADC1，默认 GPIO36，避免 ADC2 与 Wi-Fi 竞争。16 kHz 默认采样率、256 点 FFT；参数在菜单中选择。

重构修复了超过奈奎斯特频率的频带边界、ADC 软件采样节拍、I2S 超时单位和 RMT 发送缓冲区生命周期。HTTP 请求有长度边界，频谱广播在 HTTP 任务中执行。ADC 模式仍由软件节拍控制，不能当作精密采样仪；精确采样优先使用 I2S。

上板核对：先用已知频率音源检查主峰，再测试静音、讲话与音乐对应灯效；更改采样率后检查高频频段没有异常数值。确认灯带长度、供电和亮度匹配实际硬件，验证长时间运行与网页反复重连。

## 配置、构建与验证

在仓库根目录执行：

```bash
./build_all.sh bassline --menuconfig
./build_all.sh bassline
./build_all.sh bassline --flash /dev/ttyUSB0
```

使用 ESP-IDF v5.5.1，目标 ESP32。构建目录为 `firmware/build/esp32-default/`；其他配置需在所有命令中保持相同 `--profile`。本轮已做交叉编译，未连接实体设备；具体结果见 [重构核对记录](../docs/refactor-review-2026-10-15.md)。

许可保留原项目 [LICENSE](LICENSE)。
