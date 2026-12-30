# 基岩行动 · Bedrock Ops 客户端

![Bedrock Ops](assets/banner.jpg)

适用于 Minecraft 基岩版 Windows x64 的原生客户端模组。提供房间交互、玩家界面与局内 HUD。玩家无需商业激活码。

| 玩家 · 免费客户端 | 服主 · 商业服务端 |
| --- | --- |
| [下载客户端 MCMOD ↗](https://github.com/owoser/BedrockOps/releases) · [安装教程](docs/client/install.md) | **[前往 OWOSER 授权中心获取服务端 ↗](https://license.owoser.cn/store/BedrockOps-Server)** · [开服教程](docs/server/install.md) |
| 向服主确认版本后即可安装，无需购买授权。 | 搭建独立竞技服，管理地图、房间、AI 陪练和武器商城。 |
| [玩家交流群 · A我的世界基岩版服务器（国际版） ↗](https://qm.qq.com/q/VNuN6BTWGm)　`995056604` | [服主交流群 · OWOSER奶龙&开发&资源分享 ↗](https://qm.qq.com/q/vmqLMAiTQs)　`863040320` |

## 中文文档

**[在线文档](https://owoser.github.io/BedrockOps/)** · [仓库内阅读](docs/README.md) · [版本与依赖](docs/compatibility.md) · [客户端安装](docs/client/install.md) · [客户端配置](docs/client/configuration.md) · [服务端安装](docs/server/install.md) · [服务端配置](docs/server/configuration.md) · [更新日志](docs/changelog.md)

文档站采用 Docsify 4.13.1，静态资源与[第三方许可](docs/vendor/LICENSE)保存在仓库内。预览时在仓库根目录执行 `python -m http.server 18770 --bind 127.0.0.1 --directory docs`，然后打开 [本机文档站](http://127.0.0.1:18770/)。无需构建模组。

正文直接编辑 `docs/` 下的 Markdown。新增页面时在 [侧栏](docs/_sidebar.md) 登记，并同步 `docs/assets/site.js` 的导航图标。更新版本时核对 [版本文件](version.json)、依赖范围和更新日志。服主指南只记录公开使用方式。

## 安装

使用与房主完全相同的模组版本。当前开发基线为基岩版 1.26.60.05、LeviLamina 26.60.14 和 TaCZ-Bedrock 1.2.0-beta.3。从 BO 14029 起，请安装和服务器同版的 [BedrockThrow 正式客户端](https://github.com/owoser/BedrockThrow/releases/tag/v1.0.2)（最低 1.0.2，兼容范围 `<2.0.0`）。请独立安装官方前置。从 Releases 选择与服务端同版的客户端 .mcmod 文件，导入 LeviLauncher。仓库不包含 Minecraft 或 TaCZ 的运行程序和枪包。

## 从源码构建

准备 Windows x64、Visual Studio C++ 工具链、clang-cl、xmake、PowerShell 7 和 Python 3.11+。在本目录运行以下命令。

```powershell
xmake f -y -m release
xmake build -y
pwsh -NoProfile -File scripts/build-release.ps1 -PackageOnly
```

从源码单独构建沿用 version.json 的配套版本。输出在 dist 目录，文件名为 `BedrockOps-client-v<version>.mcmod`。工程固定构建客户端，src-common 保存与同版本服务端配套的协议和公共类型。协议变更需双端回归。

## 许可范围

[MIT](LICENSE) 适用于 OWOSER 拥有完整授权的自研源代码和构建脚本。第三方 SDK、依赖、图像、素材、商标和品牌不在该许可范围内。third_party/tacz-sdk 为上游 SDK 的头文件与客户端导入库，遵循 [TaCZ-Bedrock 上游条款](https://github.com/MRUIAW/TACZ-Bedrock)。curl 的许可见 [COPYING](third_party/curl/COPYING)。使用或再分发前请核查相关权利。

本项目为非官方社区项目，与 Mojang 或 Microsoft 无关联，未获其批准或背书。
