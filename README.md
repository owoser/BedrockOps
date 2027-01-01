# 基岩行动 · Bedrock Ops

![Bedrock Ops](assets/banner.jpg)

《基岩行动》（Bedrock Ops）是面向 Minecraft 基岩版 Windows x64 的免费开源多人竞技模组，客户端与服务端在同一仓库维护，共享协议和完整版本号。当前文档对应 `26.60.14032-120beta3`。

| 玩家 · 客户端 | 服主 · 服务端 |
| --- | --- |
| [下载安装包 ↗](https://github.com/owoser/BedrockOps/releases) · [Lip 安装与更新](docs/client/install.md) | [下载安装包 ↗](https://github.com/owoser/BedrockOps/releases) · [Lip 与 ZIP 安装](docs/server/install.md) |
| 使用 Lip 或 `.mcmod` 安装，与服务器保持同版。 | 使用 Lip 或 `BedrockOps/` 根目录 ZIP 安装，管理地图、房间、AI 与商城。 |
| [玩家交流群 · A我的世界基岩版服务器（国际版） ↗](https://qm.qq.com/q/VNuN6BTWGm)　`995056604` | [服主交流群 · OWOSER奶龙&开发&资源分享 ↗](https://qm.qq.com/q/vmqLMAiTQs)　`863040320` |

## 中文文档

**[在线文档](https://owoser.github.io/BedrockOps/)** · [仓库内阅读](docs/README.md) · [版本与依赖](docs/compatibility.md) · [客户端安装与更新](docs/client/install.md) · [客户端配置](docs/client/configuration.md) · [服务端安装与更新](docs/server/install.md) · [服务端配置](docs/server/configuration.md) · [旧版授权与迁移](docs/server/license.md) · [更新日志](docs/changelog.md)

文档站采用 Docsify 4.13.1，静态资源与[第三方许可](docs/vendor/LICENSE)保存在仓库内。预览时在仓库根目录执行 `python -m http.server 18770 --bind 127.0.0.1 --directory docs`，然后打开 [本机文档站](http://127.0.0.1:18770/)。无需构建模组。

正文直接编辑 `docs/` 下的 Markdown。新增页面时在 [侧栏](docs/_sidebar.md) 登记，并同步 `docs/assets/site.js` 的导航图标。更新版本时核对 [版本文件](version.json)、依赖范围和更新日志。服主指南只记录公开使用方式。

## 安装

双端均为免费开源版，无需购买、激活或续期。优先使用 Lip 安装和更新：客户端由 LeviLauncher 内置的 Lip 兼容包管理器管理，服务端在 BDS 工作区执行 `lip install` 与 `lip update`。也可以手动导入客户端 `.mcmod`，或把服务端 ZIP 解压到 BDS 的 `mods/`。服务端 ZIP 的根目录为 `BedrockOps/`，最终应得到 `mods/BedrockOps/manifest.json`，不能再多套一层 `BedrockOps/`。

当前基线为基岩版客户端 `1.26.60.05`、BDS `1.26.60.6`、LeviLamina `>=26.60.14 <26.61.0`（编译基线 `26.60.14`）和 TaCZ-Bedrock `1.2.0-beta.3`。从 BO 14029 起，双端都需要安装相同版本的官方 [BedrockThrow](https://github.com/owoser/BedrockThrow/releases/tag/v1.0.2)（最低 1.0.2，兼容范围 `<2.0.0`）。服务端还需 HologramLib（验证基线 `26.60.8`）。Lip 按端解析依赖，手动安装时请按[依赖表](docs/compatibility.md)准备对应端的前置。仓库不包含 Minecraft、BDS、TaCZ 枪包或 HologramLib 运行程序。

从旧客户端 `.mcmod`/ZIP、同名本地包或旧服务端 ZIP 迁移时，请先按安装页备份，再移除活动目录中的旧包并安装同版安装包，优先使用 Lip 包。旧目录整体留在 `mods/` 之外的备份位置，只用于回退，新版不会读取或写入它。详见[客户端安装与更新](docs/client/install.md)和[服务端安装与更新](docs/server/install.md)。

在已准备好的 BDS Lip 工作区执行以下命令安装此预览版。已有旧版手动安装目录时，请先按上面的迁移步骤备份。

```powershell
lip install github.com/owoser/BedrockOps@26.60.14032-120beta3
```

## 从源码构建

准备 Windows x64、Visual Studio C++ 工具链（含 `clang-cl`）、xmake、PowerShell 7 和 Python 3.11+。在仓库根目录运行：

```powershell
pwsh -File scripts/build-release.ps1 -Side both
```

`-Side` 可取 `client`、`server` 或 `both`。脚本会配置并构建所选端，把产物写入 `dist/`：

- `dist/BedrockOps-client-v26.60.14032-120beta3.mcmod`
- `dist/BedrockOps-server-v26.60.14032-120beta3.zip`
- `dist/SHA256SUMS.txt`

客户端 `.mcmod` 的模组文件位于归档根目录。服务端 ZIP 的唯一顶层目录是 `BedrockOps/`，解压到 BDS 的 `mods/` 后直接得到 `mods/BedrockOps/`。贡献流程见 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 许可范围

本仓库中由 OWOSER 拥有完整权利的自研源代码、构建脚本与文档采用 [GPL-3.0-only](LICENSE)。第三方 SDK、依赖、图像、素材、商标与品牌仍按各自许可和条款处理，不在 GPL-3.0-only 范围内。`third_party/tacz-sdk` 遵循 [TaCZ-Bedrock 上游条款](https://github.com/MRUIAW/TACZ-Bedrock)，curl 的许可见 [COPYING](third_party/curl/COPYING)，Docsify 的许可见 [docs/vendor/LICENSE](docs/vendor/LICENSE)。完整说明见[第三方声明](THIRD_PARTY_NOTICES.md)。使用或再分发前请核对相应权利。

本项目为非官方社区项目，与 Mojang 或 Microsoft 无关联，未获其批准或背书。
