# 公开电鸿资料与 OpenHarmony 4.0 来源（2026-11-11）

本轮找到并实际下载开放原子电鸿社区公开 PHM 资料，修正此前仅根据旧官网和旧 Gitee 地址得出的“公开网页没有 SDK/测试工具入口”的过宽结论。

## 官方公开入口与实际取得内容

- 社区组织：<https://gitcode.com/power-iot>，页面介绍为开放原子电鸿 OpenAtomPowerOS。
- PHM 分支：<https://gitcode.com/power-iot/dianhong/tree/PHM>。
- 通过匿名 HTTPS Git 成功获取该分支，提交 `c7f3eeaf5e5651ca55cb56760a75ffb11b8bff2b`；可复现命令：

```bash
git clone --depth 1 --single-branch --branch PHM \
  https://gitcode.com/power-iot/dianhong.git
```

下载文件及完整校验值位于 `power-iot-phm/manifest.json`：

| 文件 | 核实内容 |
| --- | --- |
| `电鸿PHM SDK开发指南v0.1.docx` | 版本日期 2026-02-10；说明 OpenHarmony 4.0 mini 基线加电鸿组件的构建路线 |
| `电鸿操作系统兼容性测试用例_PHMv1.0.docx` | 列出 Shell、HCTest、Bootstrap、IoT、SAMGR、HKS、DFX、Updater、HiEvent 等测试组 |
| `电鸿操作系统兼容性测试工具_PHM.zip` | 解包仅包含 `xts测试_v0.2.docx`，是 GR5515 的 XTS 编译说明，没有可直接运行的工具或预编译 S3 固件 |

DOCX 以标准 ZIP/XML 解析，原文件保留，另保存纯文本。文件名中的“工具”不能替代对包内容的检查。

指南给出的研发流程是拉取 `OpenHarmony-v4.0-Release`，选择 `ohos:mini`，下载构建工具并安装 hb，再以电鸿 `communication_dsoftbus` 替换基线组件；示例产品为 `gr5515_sk_iolink_demo`。XTS 说明示例为 `gr5515_sk_xts_demo`、`hb build --gn-args build_xts=true`。

## 源码留存与版本核对

`repository-lock.json` 固定本轮六个真实上游仓库的提交，`*-clone*.log` 保留获取结果。部分工作 checkout 位于 `/tmp`，实际使用/关键资料已持久保存：

- `power-iot-communication_dsoftbus-a3855f9d.tar.gz`：完整公开组件源码归档，提交 `a3855f9d992cf7519279409fd622d337588847d5`，归档 SHA-256/大小见 `dsoftbus-source-archive.json`。
- `openharmony4-manifest/`：4.0 发布 manifest，提交 `0c132f96aaafd5c89edd4eaa77532caba86091ad`，保留原文件与许可。
- `openharmony4-hctest/`：原始 HCTest 源码参考与许可证，来自 xts_tools 提交 `da66a6093fe0f230bda16863e593d3b6090e4c60`；本轮实机未使用该原生框架。
- `openharmony4-api/`：实际编译的两个原始 ACTS 文件、三份原始 IoT 头文件和许可证。ACTS 提交 `c77464766736dd01da3db368e503983c03032073`，IoT 接口提交 `0f99eeccee730cdaedfa1f333881dae6f48c3a30`。

公开 PHM 指南写的是 OpenHarmony 4.0，当前公开软总线 `README_PH.md` 则说明以 OpenHarmony 4.1 为基线并新增 GR5515/WM800 适配。后续集成须核对版本，不能把当前 master 直接覆盖后即认定系统已通过兼容验证。

## 与 ESP32-S3 的关系

4.0 发布 manifest 的 NiobeU4 配置包含 `device_soc_esp`、`device_board_openvalley`、`vendor_openvalley`。本轮核对的 `device_soc_esp` 提交 `85f7680fa5e9e13f219682ec43be4593c3058b38` 中，默认 `esp32/components/sdkconfig.gni` 明确为 `CONFIG_IDF_TARGET="esp32"`，不是一个现成 S3 产品配置。树内也有部分 S3 引导源文件，这不能单独证明完整 S3 内核/BSP 已就绪。

因此当前已经有公开 SDK 组合路线、组件源码和官方测试源；还没有在本板构建和运行完整原生 OpenHarmony/PHM。实机工程执行的是选定上游 API 用例体，由 ESP-IDF 后端与项目执行桥接器承载，字段明确 `native_openharmony_runtime=false`、`official_xts_run=false`。

## 其他入口检查

- 旧 `gitee.com/PowerHarmony/...` 三个 raw 地址本轮返回 404；GitHub API 有 rate limit；这些访问失败没有阻断通过 HTTPS Git 获取新社区和 OpenHarmony 源码。
- AtomGit/GitCode 的部分 raw/archive URL 返回 HTTP 200 HTML 页面，不是源码或 ZIP；使用 Git 克隆成功后才计入已取得。
- 检索到第三方 `gitee.com/bowang888/PowerHarmony_sdk_v10`，HEAD 为 `390fdda46594b2fd982601e521c7d100d745c7ac`，README 为空且根页面未声明整体许可。只核验公开页面/远端元数据，未把它计作本项目指定 SDK，也未用于本轮固件。

没有修改全局 Git 身份、全局 Python 版本或共享 ESP-IDF 源码，也没有代发申请或外部消息。
