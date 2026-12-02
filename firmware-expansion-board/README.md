# MicroPython 扩展板固件

保留 TXD 传感器、舵机、OLED 和灯光辅助代码，通过冻结 manifest 组合上游 **MicroPython v1.27.0**。不再复制 overlay 到上游源码树。项目需要 ESP32 与对应实体外设，主机 mock 测试只验证驱动计算和调用契约。

## 构建

安装并导出 ESP-IDF **v5.5.1**。在本仓库根目录执行：

```bash
git clone --branch v1.27.0 --depth 1 https://github.com/micropython/micropython.git /tmp/micropython
MICROPYTHON_DIR=/tmp/micropython ./build_all.sh firmware-expansion-board
```

脚本严格核对版本，构建 `mpy-cross`、必需子模块和 ESP32_GENERIC，冻结本仓库 `overlay/extmod/txd`。完整构建已通过；生成的 `frozen_content.c` 中包含所有选定的 TXD 模块。上游工作树中的构建缓存、下载的子模块和管理依赖会更新，辅助库源文件保持在本仓库。

产物放在 `binaries/generated/expansion-board-<UTC时间>/`；可用 `OUTPUT_DIR` 指定一个尚不存在的目录。通用打包器读取实际 IDF flash 元数据和哈希清单，包含 bootloader、分区和应用，提供可在任意目录执行的 `flash.py --port PORT`。先加 `--dry-run` 检查。

## 驱动变化与使用

- PCA9685 统一为一个 `machine.I2C` 实现，保留旧方法别名，修正预分频和 full-on/full-off。参考 [NXP 数据手册](https://www.nxp.com/docs/en/data-sheet/PCA9685.pdf)。25 MHz 是标称振荡器频率，精确舵机脉宽需结合实物校准。
- `ServoMotor(scl=..., sda=..., i2c=...)` 尊重传入引脚，可复用外部 I2C；仅在拥有总线时主动关闭，移除析构时驱动全部舵机的隐式行为。`motor.motor` 重用同一实现。
- 土壤模块使用独立模拟/数字引脚，`None` 表示未连接，GPIO0 不再被当作空值；提供 `read_analog`、`read_digital`、`moisture_percent`。旧 `getMoisAo/Do` 的历史反向行为保留，新代码使用明确名称。
- 超声波超时抛 `OSError`，不会返回负距离；RGB 渐变可升可降并校验参数。

```python
from txd import ServoMotor, SoilMoistureSensor
servo = ServoMotor(scl=22, sda=21)
servo.position(0, degrees=90)
servo.release(0)
soil = SoilMoistureSensor(pin=35, p_in=34, dry=4000, wet=2000)
print(soil.moisture_percent())
```

土壤干湿标定值必须现场测量。使用实际扩展板原理图选择引脚、舵机电源与共地；舵机不能由 GPIO 供电。分别验收舵机脉宽/行程、模拟量和数字量、超声波无回波、OLED 和灯光，再测试组合外设的引脚冲突。主机测试覆盖寄存器计算、共享总线、GPIO0、标定和超时；没有实际外设验收记录。

来源：原 `BUG423/ESP32-Factory` 的 TXD overlay；上游版本固定为 MicroPython v1.27.0。保留文件内原有第三方版权与许可声明。
