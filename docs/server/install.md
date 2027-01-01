# 服务端安装与更新

本指南对应 Windows x64 服务端及其同构建的 Windows 客户端。当前版本为 `26.60.14032-120beta3`，客户端与服务端均为免费开源版，无需购买、激活或续期。请先核对[版本与依赖](../compatibility.md)。完整版本包含构建号和 TaCZ 后缀，服务端和客户端应使用同一次构建的配套安装件。

> 仅用于独立竞技服。玩家进入大厅、重连、离房和结算时会清理临时物品，不提供生存服背包托管。

## 准备

- 服务端目标版本为 BDS `1.26.60.6`，客户端目标版本为 `1.26.60.05`。LeviLamina 要求 `>=26.60.14 <26.61.0`，编译基线为 `26.60.14`。
- BO 14029 起，双端安装完全相同版本的官方 [BedrockThrow](https://github.com/owoser/BedrockThrow/releases/tag/v1.0.2)（`>=1.0.2 <2.0.0`）。首次开服前请确认 `worlds/<level-name>` 目录存在。更新时替换旧联调版并重启双端。
- 双端分别安装官方 TaCZ-Bedrock 对应侧，依赖范围为 `>=1.2.0-beta.3 <2.0.0`，核实基线为 `1.2.0-beta.3`。其官方前置 URDE 需要 `>=1.1.0 <2.0.0`。
- 服务端依赖 HologramLib `>=26.60.8 <26.61.0`。Lip 会单独解析该依赖。手动安装 ZIP 时，请另装 [HologramLib 26.60.8 的 LeviLamina 版本](https://github.com/Ieckseyr/HologramLib/releases/tag/v26.60.8)。
- 准备可写的服务器目录、`server.properties` 和世界存档。更新或迁移前先停止服务器并完成离线备份。

## 方式一：使用 Lip 安装（推荐）

在 BDS 工作区根目录执行 Lip 命令。请确认这是 Windows x64 的服务端工作区，已安装 BDS，并且网络可以访问所需的上游仓库。

1. 先确认当前工作区和已安装包：

```powershell
lip list
```

2. 核实已有模组的来源。若某个前置是手动解压的，先备份并处理同名本地安装，避免与 Lip 管理的文件冲突。
3. 安装 Bedrock Ops：

```powershell
lip install github.com/owoser/BedrockOps@26.60.14032-120beta3
```

4. 再执行 `lip list`，确认 `github.com/owoser/BedrockOps` 的版本为 `26.60.14032-120beta3`。Lip 会按包内 `place` 规则把归档根的 `BedrockOps/` 放到工作区的 `mods/BedrockOps/`。
5. 在 `server.properties` 设置 `texturepack-required=true`，让加入的客户端接收服务端资源包。
6. 启动服务器，检查加载日志和 Pack Stack。确认 Bedrock Ops、TaCZ-Bedrock、URDE、BedrockThrow 与 HologramLib 均加载成功，再[配置大厅与地图](admin.md)。

本版不需要控制台授权指令。若旧目录中残留 `data/license/`，新版服务端不会读取或写入它。

## 方式二：手动安装 ZIP

从 [GitHub Releases](https://github.com/owoser/BedrockOps/releases) 下载 `BedrockOps-server-v26.60.14032-120beta3.zip`。归档的唯一顶层目录为 `BedrockOps/`：

```text
BedrockOps/
  manifest.json
  BedrockOps.dll
  resources/
  behavior_packs/
  resource_packs/
  licenses/
```

1. 关闭服务端。把 ZIP 解压到 BDS 的 `mods/`，最终应得到 `mods/BedrockOps/manifest.json` 和 `mods/BedrockOps/BedrockOps.dll`。
2. 不要把 ZIP 解压到已有的 `mods/BedrockOps/` 内部。若解压工具创建了 `mods/BedrockOps/BedrockOps/`，说明多套了一层目录，需要把内层内容上移一层并删除多余目录。
3. 玩家将同构建的客户端导入 LeviLauncher，并安装匹配的客户端前置。
4. 在 `server.properties` 设置 `texturepack-required=true`。
5. 启动服务器，查看加载日志和 Pack Stack，确认大厅、管理员入口、地图创建、房间开始与正常结算均可用。客户端缺失或协议不兼容时不能加入。

## 更新服务端

更新前先与玩家约定切换时间，确保客户端会同步到同一完整版本。

先停止创建新房间，使用管理员 `/bostop` 或控制台 `stop` 正常清理地图并等待进程退出。仅在紧急情况下使用 `/bostop --force`，下次启动可能需要处理遗留槽位。

把备份写到 BDS 目录之外，至少包含以下内容：

- 整个 `worlds/<level-name>/`、`server.properties`、白名单与权限文件。
- `mods/BedrockOps/config/`、整个 `mods/BedrockOps/data/`（含 `shop.json`、数据库、模板与自定义封面）。
- 当前 Lip 状态 `.lip/state.json`，或旧服务端 ZIP、当前 DLL 和 `SHA256SUMS.txt`。
- 当前可用的双端安装件与校验和，供回退使用。

使用 Lip 更新时，先预览变更，再指定版本更新：

```powershell
lip list
lip update github.com/owoser/BedrockOps@26.60.14032-120beta3 --dry-run
lip update github.com/owoser/BedrockOps@26.60.14032-120beta3
```

服务端从 14031 起才提供 Lip 包。后续升级或回退时，请指定同时包含服务端与客户端的完整版本号。更早的客户端标签没有服务端安装包，回退到这类版本需要还原旧服备份。Lip 更新会保留清单声明的用户目录，升级后仍应核对 `config/`、`data/` 和商城文件是否完整。

使用手动 ZIP 更新时，先把旧活动目录 `mods/BedrockOps/` 整体移到 `mods/` 和 BDS 工作区之外的备份位置，再把新 ZIP 解压到 `mods/`，最后按下一节恢复配置和数据。不要直接覆盖旧目录，否则容易残留旧文件或出现嵌套目录。

先在隔离副本或测试世界启动，核对大厅、地图、商品、玩家数据和日志，再切换正式玩家。旧地图先验证，不要批量重新保存。

若旧服缺少商城数据、商城文件损坏或版本不受支持，先检查日志并从**该实例**的备份恢复。不要复制出厂示例或删除旧数据来触发初始化。

## 从旧 ZIP 迁移

旧版通过服务端 ZIP 安装时，活动文件位于 `mods/BedrockOps/`。迁移到 Lip 或新版 ZIP 时，旧目录应完整留作备份，新版只使用新的活动目录。

1. 正常停服并完成上一节的离线备份。备份中保留旧 ZIP、完整旧 `mods/BedrockOps/`、世界、配置、整个 `data/` 与商城文件。
2. 在 BDS 的 `mods/` 之外创建版本化备份目录，例如 `<备份根目录>/BedrockOps-server-14030/`。把旧 `mods/BedrockOps/` 整体移动到该备份目录，并确认 BDS 的 `mods/` 下不再存在 `BedrockOps/`。不要把带 `manifest.json` 的旧目录继续留在 `mods/` 下，加载器可能把它识别为第二份模组。
3. 按上文使用 Lip 安装 `github.com/owoser/BedrockOps@26.60.14032-120beta3`，或把新 ZIP 解压到 `mods/`。确认最终路径是 `mods/BedrockOps/manifest.json`，没有 `mods/BedrockOps/BedrockOps/`。
4. 从备份复制 `config/` 和 `data/` 到新的 `mods/BedrockOps/`，保留商城文件在 `mods/BedrockOps/data/shop.json`。旧版遗留的 `data/license/` 仅属于历史授权资料，新版不读取也不写入，建议只留在备份中，不要复制到新活动目录。
5. 启动并核对日志、大厅、地图模板、商城、玩家数据与房间流程。确认无误后再通知玩家切换到同版客户端。

迁移完成后，备份位置中的旧目录不再作为活动安装目录，新版服务端不会读取或写入它。它只用于审计或回退，不要从中启动，也不要让多个服务端进程共用同一活动目录。

## 备份与回退

需要回退时，先保存升级后的世界、配置、完整数据和商城文件，避免新版本写入的数据丢失。

1. 正常停服，备份当前新版本的全部数据与安装件。
2. 使用 Lip 安装的服务器，可把 Bedrock Ops 切换回旧 Lip 版本，或移除新包后恢复旧 ZIP。使用手动 ZIP 的服务器，把当前 `mods/BedrockOps/` 移到另一份备份位置，再把迁移前的旧目录恢复到 `mods/BedrockOps/`，或重新解压旧 ZIP 到 `mods/`。
3. 一并恢复同一份升级前的世界、配置、完整数据、商城文件、前置与配套旧客户端。旧程序直接读取新版本写入的数据可能不兼容。
4. 若回退到仍采用历史授权机制的旧版本，请恢复该版本原本的完整备份，包括其所需的旧版资料。不要在公开渠道上传旧授权文件、凭据或完整日志。
5. 回退后确认所有玩家也切回同一完整版本，再重新开放房间。
