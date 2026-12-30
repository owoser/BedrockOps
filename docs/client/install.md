# 客户端安装

客户端免费，玩家无需购买或输入激活码。要参加对局，你需要能连接一台已安装配套服务端的服务器。

## 安装前确认

1. 向服主索取服务器地址、端口、完整模组版本及所需的内容包清单。
2. 在 LeviLauncher 中选择 Windows x64 的基岩版实例，按[版本与依赖](../compatibility.md)核对游戏和 LeviLamina。
3. 关闭该实例的游戏进程，安装对应的 URDE 与 TaCZ-Bedrock 客户端，再安装与服务器同版本的 [BedrockThrow 客户端](https://github.com/owoser/BedrockThrow/releases/tag/v1.0.2)（最低 1.0.2，兼容范围 `<2.0.0`），确认前置能够加载。

客户端使用 Windows 自带的 XAudio2 播放菜单音效，头像从本机游戏中读取。两项功能均无需额外安装模组。更新时请保留安装包里的 `resources/client/branding` 和 `resources/client/sounds` 目录。

## 导入模组

1. 在 [GitHub Releases](https://github.com/owoser/BedrockOps/releases) 查看匹配构建。发布后，客户端文件名形如 `BedrockOps-client-v<完整版本>.mcmod`。如果列表没有对应版本，请联系服主确认分发渠道。GitHub 自动生成的 Source code 压缩包不能直接导入。
2. 用 LeviLauncher 将 `.mcmod` 导入刚才选定的实例。确认已启用 Bedrock Ops，避免同一实例保留多个版本。
3. 启动游戏，查看加载器日志，检查是否报告缺少前置或版本不兼容。
4. 加入服务器并接受服务器要求的资源包。进入大厅后按 **H**，能看到玩家中心和房间入口即可继续。

## 第一次打开玩家中心

进服后按 **H**，先看「行动总览」。图中的斜纹遮住了个人信息和示例数据，青色数字是操作提示。点击图片可以放大。

![玩家中心里的进房与设置入口](../assets/guide/player-hub.webp ":size=1180x391")

- **① 进入大厅**　浏览公开房间，或自己创建房间。
- **② 房码加入**　朋友已经发来六位房间码时，从这里直达输入框。
- **③ 齿轮**　打开[客户端设置](configuration.md)，调整延迟显示、界面大小和封面隐私。

## 更新与恢复

更新前退出游戏，备份当前实例下的 `mods/BedrockOps/config/client-ui.json`。首次安装还没有该文件时可以跳过。和服主约好切换时间，替换客户端并复查前置。切换回旧服时一起恢复对应的模组版本与偏好备份。

第一次进入大厅请看[房间与对局](play.md)。若被断开连接或没有图标，按[常见问题](../faq.md)排查。
