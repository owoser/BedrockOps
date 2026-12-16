# 更新日志

这里只记录可以从公开仓库核对的变动。日期是仓库变更日期，安装包的正式发布情况以 [Releases](https://github.com/owoser/BedrockOps/releases) 为准。

## 2026 年 12 月 16 日

**构建版本**　`26.60.14002-120beta3` 改用三位构建号与 TaCZ 版本后缀。双端安装包请按完整版本配对。

**文档更新**

- [玩家指南](client/play.md)和[服主指南](server/admin.md)加入带编号的实机截图，点击图片可放大查看。
- 新增 [R12 单服性能实测](server/performance.md)，对比 12 月 15 日两个构建在不同 Bot 数量下的表现。

**Beta 3 · 开发预览**　`26.60.14001-beta3-202612160052`

- [同步客户端构建版本](https://github.com/owoser/BedrockOps/commit/b85554b)，与配套服务端使用相同的完整版本号。
- 本构建对应基岩版客户端 `1.26.60.05`、LeviLamina `26.60.14` 和 TaCZ-Bedrock `1.2.0-beta.3`。

**升级提醒**　服主先备份世界、配置与完整数据目录，确认能正常开房后再通知玩家切换。玩家请核对完整版本。详见[服务端升级步骤](server/install.md)。

## 2026 年 12 月 15 日

**独立客户端仓库**

- [公开客户端与共享协议](https://github.com/owoser/BedrockOps/commit/32e91cf)，提供客户端源码、构建说明与资源。
- 客户端包含房间浏览、候场、局内 HUD、战绩与结算界面。服务端单独交付，玩家无需 CDK。
