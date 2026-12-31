<div class="banner"><img src="assets/banner.webp" alt="Bedrock Ops 基岩行动"></div>

# 基岩行动

基岩行动（Bedrock Ops）是面向 Minecraft 基岩版的免费开源多人竞技模组，客户端与服务端位于同一公开仓库。玩家可以在大厅浏览房间、组队对局、查看战绩。服主可以用地图模板同时开设多个房间，配置比赛规则和 AI 陪练。当前文档对应 `26.60.14031-120beta3`。

<div class="routes">
<div><a href="https://github.com/owoser/BedrockOps/releases" target="_blank" rel="noopener"><i data-icon="monitor"></i><span><b>下载客户端安装包 ↗</b><small>免费开源，选择与服务器匹配的 MCMOD 或 Lip 包</small></span></a><a href="client/install.md">客户端安装与更新 →</a></div>
<div class="host"><a href="https://github.com/owoser/BedrockOps/releases" target="_blank" rel="noopener"><i data-icon="server"></i><span><b>下载服务端安装包 ↗</b><small>免费开源，提供 Lip 包与 BedrockOps/ 根目录 ZIP</small></span></a><a href="server/install.md">服务端安装与更新 →</a></div>
</div>

## QQ 交流群

- [玩家交流群 · A我的世界基岩版服务器（国际版） ↗](https://qm.qq.com/q/VNuN6BTWGm)　`995056604`
- [服主交流群 · OWOSER奶龙&开发&资源分享 ↗](https://qm.qq.com/q/vmqLMAiTQs)　`863040320`

## 常用文档

- [版本与依赖](compatibility.md) · 核对游戏、加载器和双端构建
- [客户端安装与更新](client/install.md) · Lip、旧 `.mcmod` 迁移、备份和回退
- [服务端安装与更新](server/install.md) · Lip、手动 ZIP、旧目录迁移、备份和回退
- [客户端配置](client/configuration.md) · 调整 HUD、网络延迟和封面隐私
- [服务端配置](server/configuration.md) · 设置人数、时长、槽位和 AI 上限
- [单服性能实测](server/performance.md) · 对照不同房间数下的 TPS 和 AI 调度耗时
- [更新日志](changelog.md) · 查看当前开发版本与升级提醒

更多内容请查看[房间与对局](client/play.md)、[旧版授权与迁移](server/license.md)、[地图管理](server/admin.md)、[常见问题](faq.md)和[反馈与许可](about.md)。

## 双端如何配合

客户端与服务端均为免费开源版，无需购买、激活或续期。玩家优先通过 LeviLauncher 的 Lip 兼容包管理器安装客户端，服主优先通过 Lip 在 BDS 工作区安装服务端，也可以使用手动安装包。两端的 **Bedrock Ops 完整版本号必须一致**，包括构建号和 TaCZ 后缀。

Lip 按端解析前置，服务端依赖包含 HologramLib。手动安装时请参考[依赖表](compatibility.md)，另行准备枪包等内容。项目不会随安装包分发 Minecraft、BDS、TaCZ 运行程序、第三方枪包或 HologramLib。
