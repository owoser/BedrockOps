# 客户端安装与更新

客户端与服务端均为免费开源版，玩家无需购买、激活或续期。当前版本为 `26.60.14032-120beta3`。要参加对局，你需要能连接一台已安装同版配套服务端的服务器。

## 安装前确认

1. 向服主索取服务器地址、端口、完整模组版本及所需的内容包清单。
2. 在 LeviLauncher 中选择 Windows x64 的基岩版实例，按[版本与依赖](../compatibility.md)核对游戏和 LeviLamina。LeviLamina 运行范围须为 `>=26.60.14 <26.61.0`。
3. 关闭该实例的游戏进程。安装匹配的 URDE 与 TaCZ-Bedrock 客户端，再安装与服务器同版的官方 [BedrockThrow 客户端](https://github.com/owoser/BedrockThrow/releases/tag/v1.0.2)（最低 1.0.2，兼容范围 `<2.0.0`），确认前置能够加载。
4. 客户端使用 Windows 自带的 XAudio2 播放菜单音效，头像从本机游戏中读取，两项功能均无需额外安装模组。

## 方式一：使用 Lip 安装（推荐）

LeviLauncher 内置兼容 Lip 的包管理器，会把 Bedrock Ops 记录到实例的 `.lip/state.json`，之后可以通过同一入口更新或移除。Lip 包名固定为 `github.com/owoser/BedrockOps`。

### 在 LeviLauncher 界面安装

1. 打开 LeviLauncher，选择已经装好 LeviLamina 与上述前置的目标实例，确认游戏没有运行。
2. 在 **资源中心 → LeviMC** 或包管理入口选择 `github.com/owoser/BedrockOps`，版本选 `26.60.14032-120beta3`，变体选 `client`、平台 `win-x64`。若目录尚未显示该版本，使用下方命令行安装。
3. 确认安装到正确实例。LeviLauncher 会下载对应客户端包并安装到实例的 `mods/BedrockOps/`。
4. 安装完成后，在 **资源管理 → 所有包** 或 **管理模组** 中确认只存在一个活动的 Bedrock Ops，版本为 `26.60.14032-120beta3`。

### 在命令行安装

在 PowerShell 中执行以下命令，把 `<实例名>` 替换为实际实例名称。`LeviLauncher.exe` 是窗口程序，通过管道输出可让 PowerShell 等待命令结束并显示结果。

```powershell
LeviLauncher.exe mod install github.com/owoser/BedrockOps@26.60.14032-120beta3 -i "<实例名>" | Out-String
LeviLauncher.exe mod list -i "<实例名>" | Out-String
```

`mod install` 可以安装、升级或降级指定版本。`-i` 用于指定实例；未指定时 LeviLauncher 会使用默认实例或唯一实例。

## 方式二：导入 .mcmod

如果没有使用 LeviLauncher 包管理器，也可以从 [GitHub Releases](https://github.com/owoser/BedrockOps/releases) 下载 `BedrockOps-client-v26.60.14032-120beta3.mcmod`。GitHub 自动生成的 Source code 压缩包不能直接导入。

1. 关闭目标实例的游戏进程。
2. 用 LeviLauncher 的 **导入资源** 或 **管理模组 → 导入** 选择 `.mcmod` 文件，确认安装到正确实例。
3. 这种方式会把客户端作为同名本地包放入 `mods/BedrockOps/`，不会跟踪远端 Lip 版本。后续请优先迁移到 Lip 包，不要用新的 `.mcmod` 直接覆盖 Lip 包。

## 第一次启动与玩家中心

启动游戏，查看加载器日志，确认 Bedrock Ops、TaCZ-Bedrock、URDE 和 BedrockThrow 均已加载，且没有缺少前置或版本不兼容提示。加入服务器并接受服务器要求的资源包。进入大厅后按 **K** 打开玩家中心。

进服后先看「行动总览」。图中的斜纹遮住了个人信息和示例数据，青色数字是操作提示。点击图片可以放大。

![玩家中心里的进房与设置入口](../assets/guide/player-hub.webp ":size=1180x391")

- **① 进入大厅**　浏览公开房间，或自己创建房间。
- **② 房码加入**　朋友已经发来六位房间码时，从这里直达输入框。
- **③ 齿轮**　打开[客户端设置](configuration.md)，调整延迟显示、界面大小和封面隐私。

## 更新客户端

更新前先退出游戏，并让服务端与客户端约好切换时间。两端完整版本必须一致。

先备份当前实例的 `mods/BedrockOps/config/client-ui.json`、整个 `mods/BedrockOps/soundpacks/`。若自定义过 `mods/BedrockOps/resources/client/branding/`，也一并备份到实例 `mods/` 之外的目录。再执行 `LeviLauncher.exe mod list -i "<实例名>" | Out-String` 或查看 `.lip/state.json`，记录当前版本。

使用 Lip 升级到最新可用版本：

```powershell
LeviLauncher.exe mod update github.com/owoser/BedrockOps -i "<实例名>" | Out-String
```

需要固定到本手册版本或回退到某个版本时，直接指定版本号：

```powershell
LeviLauncher.exe mod install github.com/owoser/BedrockOps@26.60.14032-120beta3 -i "<实例名>" | Out-String
```

也可以在 LeviLauncher 的 **所有包** 页面执行更新或切换版本。更新后重新启动游戏，检查 `mod list`、加载日志和服务器连接。Lip 清单会保留 `mods/BedrockOps/config/` 与 `mods/BedrockOps/soundpacks/`，自定义品牌资源和旧备份仍需手动恢复。

## 从旧 .mcmod、ZIP 或同名本地包迁移

旧版通过 `.mcmod` 或本地 ZIP 导入的客户端通常以本地包 `BedrockOps` 出现在 LeviLauncher 中，并占用 `mods/BedrockOps/`。新 Lip 包使用相同模组目录，因此旧本地包仍存在时会出现同名冲突。迁移的关键是保留旧目录作备份，清理活动目录，再安装 Lip 包。

1. 退出游戏。建议同时关闭 LeviLauncher，避免包状态在复制期间被改写。
2. 在实例目录外创建版本化备份，例如 `<备份根目录>/BedrockOps-client-14030/`。复制以下内容：
   - 整个 `mods/BedrockOps/`，包括 `config/`、`soundpacks/` 和自定义 `resources/client/branding/`。
   - 实例的 `.lip/state.json`，或执行 `LeviLauncher.exe mod list -i "<实例名>" | Out-String` 保存包列表。
   - 原来的 `.mcmod` 安装文件及对应版本号，供离线回退使用。
3. 在 LeviLauncher 的 **资源管理 → 所有包** 中移除旧的本地 `BedrockOps` 包，或在 **管理模组** 中删除它。如果旧包不是由包管理器跟踪，则把活动目录 `mods/BedrockOps/` 整体移到第 2 步的备份位置，确认实例的 `mods/` 下不再存在 `BedrockOps` 目录或第二份同名清单。
4. 按上文“使用 Lip 安装”步骤安装 `github.com/owoser/BedrockOps@26.60.14032-120beta3`。
5. 从备份中把 `config/` 和 `soundpacks/` 复制回新安装的 `mods/BedrockOps/`。如果自定义过 `resources/client/branding/`，再复制该目录。不要恢复旧版 DLL 或其他程序文件。
6. 启动游戏，确认 `mod list` 只显示 GitHub Lip 包，日志显示 `26.60.14032-120beta3` 已加载。

备份位置中的旧目录只用于回退。它必须放在实例 `mods/` 之外，避免加载器扫描到第二份 Bedrock Ops。迁移完成后，新版客户端只读写活动的 `mods/BedrockOps/`，不会读取或写入旧备份目录。

## 备份与回退

- **保留备份**：每次更新前同时保存旧安装件、`config/`、`soundpacks/` 和自定义品牌资源。备份目录按版本命名，不与活动目录混放。
- **回退到旧 Lip 版本**：先保存新版配置与备份，再执行 `LeviLauncher.exe mod install github.com/owoser/BedrockOps@<旧版本> -i "<实例名>" | Out-String`，随后恢复对应备份并重启游戏。
- **回退到旧 `.mcmod` 本地包**：先保存新版数据，再移除 Lip 包：

```powershell
LeviLauncher.exe mod remove github.com/owoser/BedrockOps -i "<实例名>" | Out-String
```

然后把备份中的旧 `mods/BedrockOps/` 恢复到实例 `mods/` 下，或重新导入旧 `.mcmod`：

```powershell
LeviLauncher.exe mod import "<旧版.mcmod路径>" -i "<实例名>" | Out-String
```

最后恢复对应的 `config/`、`soundpacks/` 和自定义品牌资源，并把服务器也切换到同版。旧备份目录继续保留，不参与新版运行。若被断开连接或没有图标，按[常见问题](../faq.md)排查。
