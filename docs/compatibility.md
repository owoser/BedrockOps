# 版本与依赖

本手册对应双端免费开源预览版 `26.60.14031-120beta3`。请先向服主确认完整版本，再选择安装件。表中列出本次开发基线，依赖范围内的其他组合仍需单独验证。

| 项目 | 玩家客户端 | 游戏服务端 |
| --- | --- | --- |
| 系统 | Windows x64 | Windows x64 |
| Minecraft 基岩版 | `1.26.60.05` | BDS `1.26.60.6` |
| LeviLamina 运行范围（正式版） | `>=26.60.14 <26.61.0` | `>=26.60.14 <26.61.0` |
| LeviLamina 编译基线 | `26.60.14` | `26.60.14` |
| TaCZ-Bedrock | `1.2.0-beta.3` 客户端 | `1.2.0-beta.3` 服务端 |
| BedrockThrow | 官方 `>=1.0.2 <2.0.0` | 官方 `>=1.0.2 <2.0.0` |
| URDE | 随 TaCZ 安装匹配版本 | 随 TaCZ 安装匹配版本 |
| HologramLib | 无需安装 | `>=26.60.8 <26.61.0`，验证基线 `26.60.8` |
| Bedrock Ops 安装形式 | Lip 包或 `.mcmod` | Lip 包或根目录为 `BedrockOps/` 的 ZIP |
| 商业授权 | 无，双端免费开源 | 无，双端免费开源 |

## 依赖范围

- LeviLamina 需 `>=26.60.14 <26.61.0`。Lip 清单会检查正式版范围，编译基线仍为 `26.60.14`。
- 从 BO 14029 起，BedrockThrow 要求 `>=1.0.2 <2.0.0`，两端实际加载版本必须完全相同。更换旧联调版后重启两端，旧版 BO 客户端也需同步升级。
- TaCZ-Bedrock 需 `>=1.2.0-beta.3 <2.0.0`，其前置 URDE 需 `>=1.1.0 <2.0.0`。双端分别安装与当前平台匹配的官方版本。
- 服务端通过 Lip 安装时，HologramLib 作为依赖单独解析。手动安装 ZIP 时请另装 [HologramLib 的 LeviLamina 版](https://github.com/Ieckseyr/HologramLib/releases/tag/v26.60.8)。
- 使用额外内容包时，向服主确认需要在本机另装的资源。使用 Lip 时由包管理器解析清单中的前置，额外内容包仍需另行准备。

## 安装包形式

- **Lip 包**：客户端通过 LeviLauncher 内置的 Lip 兼容包管理器安装，服务端在 BDS 工作区执行 `lip install` 与 `lip update`。完整包名为 `github.com/owoser/BedrockOps`。
- **客户端 `.mcmod`**：适合离线手动导入。它作为同名本地包管理，不会像 Lip 包一样跟踪远端版本。从旧 `.mcmod` 迁移到 Lip 前，先备份并移除同名本地包。
- **服务端 ZIP**：归档唯一顶层目录为 `BedrockOps/`。解压到 BDS 的 `mods/` 后应直接得到 `mods/BedrockOps/manifest.json` 和 `mods/BedrockOps/BedrockOps.dll`。不要解压到已有的 `mods/BedrockOps/` 内，否则会多套一层目录。

## 怎样对版本

游戏客户端与 BDS 的版本写法不同，按上表分别确认。再对照启动日志、Lip 包列表或安装包名称中的 Bedrock Ops 版本。以 `26.60.14031-120beta3` 为例，`26.60.14` 是加载器基线，`031` 是构建号，`120beta3` 对应 TaCZ `1.2.0-beta.3`。三部分都要一致。

例如，服主使用 `26.60.14031-120beta3`，玩家就需要同一版本的客户端。若没有相应安装包，请与服主确认升级计划，避免只更新一端。

状态栏的 TPS 和 MSPT 由服务端提供。双方协商支持后，服务端才会随延迟探测回复发送样本。暂时没有样本或回复超时，客户端显示「—」，不代表服务器停摆。

参阅[客户端安装与更新](client/install.md)或[服务端安装与更新](server/install.md)。
