# 电鸿来源证据与 OpenHarmony 参考快照

此目录保存 2026-11-04 取得的官方公开资料与真实上游参考源。**没有包含数研院发放的指定电鸿 SDK，也不是可独立构建的完整 OpenHarmony 工程。**

- `official-index.html`：南网数研院电鸿网页。
- `adaptation-guide-202504.pdf`、对应 `.txt`：官方适配指南；文本含 PDF 物理页码标记。
- `adapted-devices-202510.pdf`、对应 `.txt`：官方适配清单。
- `openharmony-reference/`：OpenHarmony 官方 GitHub 同名仓库的选定源文件；板级目标实际为经典 ESP32U4WDH/NiobeU4。另含 `OpenHarmony-v3.2-Release` 的 `iothardware_peripheral` 原始 UART/GPIO 等接口头。
- `source-manifest.json`：源 URL、精确 Git 提交、逐文件 SHA256 和本次官方 Gitee 入口访问结果。
- `local-sdk-search-20261104.json`：Downloads 与 workspace 相关目录的只读查找结果；未发现指定电鸿 SDK。

参考快照未修改上游源文件，保留 LICENSE、EULA、NOTICE 及文件级版权头；省略图片和 SoC 非选定文件。源文件的许可按原文件判断，不能把无线二进制库与全部 SDK 统一视为 Apache-2.0。PDF 的版权与许可没有因下载而改变。

来源结论、实际 S3 移植差异和接口审查见 [SDK 来源核查文档](../../../docs/electric-harmony-sdk-source-audit-20261104.md)。
