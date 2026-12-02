# ESP32 智能电表采集终端汇报材料

材料记录日期：**2026-11-30**。主稿用于项目汇报，专题文件补充技术细节，图片按图号集中管理。

## 阅读与使用入口

| 文件 | 用途 |
| --- | --- |
| [完整汇报稿](project-report.md) | 可直接用于技术汇报、研发总结或套入后续版式的主稿 |
| [硬件架构与供电设计](modules/hardware-and-power.md) | 原理图、器件职责、接口、电源及实物说明，可单独复用 |
| [固件与工程开发](modules/firmware-and-development.md) | 协议、任务、网络、持久缓存和关键问题处理 |
| [云端与观测平台](modules/cloud-and-dashboard.md) | MQTT、数据落库、日志、网页功能及平台化方向 |
| [测试与阶段成果](modules/testing-and-results.md) | 测试条件、样本量与结果 |
| [图片清单](assets/README.md) | 图号、建议文件名、存放位置、图注和补图要求 |
| [通用写作规范与模板](../templates/project-reporting-standard-and-template.md) | 后续其他项目可沿用的规则和空白骨架 |
| [交付需求与执行记录](internal/requirements-and-worklog.md) | 本次材料任务、分工及最终检查记录 |
| [证据与开放问题总索引](internal/evidence-and-open-issues.md) | 数据来源、版本映射与后续事项 |

## 固定目录

```text
esp32-meter-terminal/
├── project-report.md          完整主稿
├── modules/                   可独立复用的专题材料
├── assets/
│   ├── README.md              插图清单
│   ├── schematics/            系统图、原理图和电源图
│   ├── hardware/              PCB、整机和接线照片
│   ├── platform/              MQTT、服务和网页截图
│   └── tests/                 报文、采样、补传及供电试验图
└── internal/                  需求、事实核对、证据和未决问题
```

按图号将图片添加到 `assets/`，再把正文占位替换为 Markdown 插图。复制主稿到其他模板时，建议同时保留 `assets/` 目录，并检查相对路径。

## 编辑与复用

主稿采用“背景—方案—开发—结果—计划”的结构，使用简洁、直接的表述。需要扩充技术细节时，可从 `modules/` 选择相应章节；版本映射和原始证据在 `internal/` 查询。

图片按 `assets/README.md` 的清单添加，再替换主稿中的占位。主稿保留系统路线、完整原理图、实物和平台四类图片位置。
