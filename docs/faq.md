# 常见问题

## 导入成功，为什么进不了服

先确认 LeviLauncher 启动的是导入模组的那个实例。检查加载器日志中 Bedrock Ops、TaCZ-Bedrock、URDE 和 BedrockThrow 的加载结果。再和服主逐字核对[完整版本](compatibility.md)，特别是构建号和 TaCZ 后缀。不要用源码压缩包代替客户端安装包。

## 升级时提示同名 BedrockOps 冲突

客户端旧 `.mcmod` 导入后与新的 GitHub Lip 包都占用 `mods/BedrockOps/`，不能同时启用。先退出游戏，把整个 `mods/BedrockOps/` 备份到 `mods/` 之外，再在 LeviLauncher 的「所有包」或「管理模组」中移除旧本地包。确认活动 `mods/BedrockOps/` 已清理后，再安装 Lip 包并恢复配置。详细步骤见[客户端迁移](client/install.md)。

## 进了大厅却没有菜单或图标

先退出聊天框，在大厅按 K。若能看到菜单但缺少物品图标，请服主检查行为包、资源包挂载日志和 `texturepack-required=true`。重新加入时接受所需资源包。

## 找不到朋友的房间

重置筛选条件，确认在同一台服务器。私密房间用六位房间码加入，密码单独填写。房间满员、禁止中途加入或当前阶段受限时请等待下一局。爆破模式仅可在允许中途加入时于回合之间加入。

## 房间不能开始

先看候场准备状态、参战人数和房主设置。AI 数量受全服额度限制。服主还应确认服务端已加载 HologramLib（验证基线 `26.60.8`），并检查 TaCZ-Bedrock、URDE 与 BedrockThrow 的加载日志，以及地图模板和房间报错。本版不需要授权或激活步骤。

## 更新后配置和音效包还在吗

Lip 更新会保留清单中声明的 `mods/BedrockOps/config/` 与 `mods/BedrockOps/soundpacks/`。自定义的 `resources/client/branding/` 不属于保留目录，更新前应另行备份。旧安装目录整体移到 `mods/` 之外的备份位置后，只用于回退，新版不会读取或写入它。

## 改了配置却没有生效

玩家先退出游戏，确认编辑的是当前实例的 `mods/BedrockOps/config/client-ui.json`，检查是否有重复键或嵌套。服主请区分新模板、新房间和需要重启的设置，参考[生效方式](server/configuration.md)。例如已有地图的最大人数保存在模板里。

## 地图封面空白

检查[封面隐私](client/configuration.md)。旧记录只查缓存，当前地图也无法显示时，请服主检查图片大小、格式和直链限制。如果客户端提示隐私设置异常，在设置里重新选择。无需为排错打开明文 HTTP。

问题仍在时，请按[反馈说明](about.md)准备最小复现信息。
