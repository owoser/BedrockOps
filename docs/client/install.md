# 客户端安装

客户端免费，玩家无需购买或输入激活码。要参加对局，你需要能连接一台已安装配套服务端的服务器。

## 安装前确认

1. 向服主索取服务器地址、端口、完整模组版本及所需的内容包清单。
2. 在 LeviLauncher 中选择 Windows x64 的基岩版实例，按[版本与依赖](../compatibility.md)核对游戏和 LeviLamina。
3. 关闭该实例的游戏进程，安装对应的 URDE 与 TaCZ-Bedrock 客户端，确认前置能够加载。

## 导入模组

1. 在 [GitHub Releases](https://github.com/owoser/BedrockOps/releases) 查看匹配构建。发布后，客户端文件名形如 `BedrockOps-client-v<完整版本>.mcmod`。如果列表没有对应版本，请联系服主确认分发渠道。GitHub 自动生成的 Source code 压缩包不能直接导入。
2. 用 LeviLauncher 将 `.mcmod` 导入刚才选定的实例。确认已启用 Bedrock Ops，避免同一实例保留多个版本。
3. 启动游戏，查看加载器日志，检查是否报告缺少前置或版本不兼容。
4. 加入服务器并接受服务器要求的资源包。进入大厅后按 **H**，能看到玩家中心和房间入口即可继续。

## 更新与恢复

更新前退出游戏，备份当前实例下的 `mods/BedrockOps/config/client-ui.json`。首次安装还没有该文件时可以跳过。和服主约好切换时间，替换客户端并复查前置。切换回旧服时一起恢复对应的模组版本与偏好备份。

第一次进入大厅请看[房间与对局](play.md)。若被断开连接或没有图标，按[常见问题](../faq.md)排查。
