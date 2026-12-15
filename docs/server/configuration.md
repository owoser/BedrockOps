# 服务端配置

首次加载时，服务端会在 BDS 的 `mods/BedrockOps/config/config.json` 生成缺失的配置文件。修改前正常停服，备份原文件和数据。下文的分组对应 JSON 对象，例如 `defaults.maxPlayers` 是 `defaults` 里的 `maxPlayers`，不要把带点的路径用作键名。

## 从管理员终端进入设置

如果只是调整 AI 或队伍外观，可以直接在游戏里完成。以 OP 身份回到大厅并执行 `/bo admin`。

![管理员终端的两处实时配置入口](../assets/guide/admin-room.webp ":size=979x229")

- 打开 **① 房间与配置**。这里的改动会影响全服。若只想调整自己房间里的 AI 数量，请使用[房主控制台](../client/play.md)。
- **② AI 与性能**　设置是否允许房主添加机器人、每房上限和全服上限。
- **③ 名牌与队服**　调整名牌显示和队服外观。

## 哪些修改需要重启

| 改动 | 生效方式 |
| --- | --- |
| 大厅位置、保护边界、`arenaPool` | 正常停服后重启，检查槽位池初始化日志 |
| 人数、倒计时等默认规则 | 重载后按新模板或新房间的创建时机生效，已有房间不会整体重建 |
| AI、队服、名牌 | 可在管理员终端保存，等待确认。若其他管理员已更改配置，请重新读取后再改 |
| 商品目录、地图展示 | 使用 `/bo reload` 时分别检查结果，某项成功不代表全部成功 |

## 大厅与语言

| 字段 | 默认值 | 用途 |
| --- | --- | --- |
| `language` | `zh_CN` | 默认语言 |
| `globalLobby.configured` | `false` | 是否已设置大厅。用[管理员表单](admin.md)选点，不要只改这个标记 |
| `lobbyProtectRadius` | `16` | 保护半径，限制在 1–512，另设边界时检查实际保护区域 |

## 房间规则 defaults

| 字段 | 默认值 | 作用与范围 |
| --- | --- | --- |
| `maxPlayers` | 16 | **新模板**的最大人数。开房读取模板保存值，限制在 2–64，奇数向下取偶数 |
| `minPlayers` | 2 | 默认最少人数，仍受实际开局条件限制 |
| `countdownSec` | 10 | 倒计时 3–300 秒 |
| `waitTimeoutSec` | 120 | 等待超时 10–1800 秒 |
| `targetScore` | 50 | 目标分数 1–10000 |
| `matchDurationSec` | 600 | 对局时长 30–3600 秒 |
| `endingDurationSec` | 8 | 结算时长 0–60 秒 |
| `respawnDelaySec` | 3 | 复活等待 1–60 秒 |
| `friendlyFire` | `false` | 默认是否允许队友间伤害 |
| `allowJoinInProgress` | `true` | 允许中途加入，具体时机还受模式限制 |
| `enforceTeamBalance` | `true` | 启用队伍平衡 |

例如把 `maxPlayers` 从 16 改成 8，已经保存的 16 人模板不会变成 8 人模板。请检查对应模板的规则，再用新房间验证。

## 地图槽位 arenaPool

槽位是服务器为动态房间预留的地图区域。安排时应避开大厅和已有建筑，与大厅保持至少 3000 格距离，地图间净距至少 600 格。

| 字段 | 默认值 | 作用 |
| --- | --- | --- |
| `dimensionId` | 0 | 放置房间的维度 |
| `baseY` | 64 | 起始高度 |
| `originOffsetX`、`originOffsetZ` | 各 3000 | 相对大厅出生点的起始偏移 |
| `slotSpacing` | 600 | 地图间净距 |
| `maxSlots` | 16 | 槽位数，实际并发能力仍取决于服务器负载 |
| `maxTemplateSpan` | 512 | 模板水平边长上限 |
| `cleanupPolicy` | `cached_reuse` | 闲置地图暂存复用，`immediate` 表示立即清理 |
| `cachedReuseTtlSec` | 240 | 暂存复用的保留时间，0–3600 秒 |

## AI 设置 botSettings

例如，想允许房主添加 AI，但每个房间最多 4 个、全服最多 24 个。

![AI 与性能 · 图中每房 15、全服 128 是调整前的值](../assets/guide/ai-settings.webp ":size=979x581")

1. 在「房间与配置」打开「AI 与性能」，选择 **① AI 配置**。
2. 确认 **② 启用 AI** 和 **③ 允许房主 Bot** 都显示「开」。
3. 用加减按钮把 **④ 每房 Bot** 调到 4、**⑤ 全服 Bot** 调到 24。
4. 点击 **⑥ 保存并应用**，等待服务端确认。重新进入面板，确认这两个值仍是 4 和 24。

这两个数字是上限。房主还要在自己的房间里选择添加数量。比如全服已经有 23 个 AI，即使新房间空位充足，也只能再加 1 个。

| 字段 | 默认值 | 用途 |
| --- | --- | --- |
| `enabled` | `true` | AI 总开关 |
| `allowHostBots` | `true` | 允许房主添加 AI |
| `hideAnnouncements` | `true` | 精简进退服消息 |
| `compactConsole` | `true` | 精简控制台输出 |
| `navigation` | `true` | 开启导航 |
| `stuckRecovery` | `true` | 允许卡住时恢复 |
| `adaptiveLoad` | `true` | 超预算时限制新增任务 |
| `maxPerRoom` | 15 | 每房 AI 上限，1–32 |
| `maxGlobal` | 128 | 全服 AI 上限，1–240 |
| `budgetMs` | 2 | 调度软预算，1–5 毫秒 |

想估算自己的服务器能同时开几间房，可以先看[单服性能实测](performance.md)。先对照各档的最低 TPS，再根据地图和玩家数量留出余量。

AI 参数类型错误或越界会被拒绝。想禁止 AI 时关闭 `enabled`，不要把人数上限填成零。实际数量还取决于房间空位和全服剩余名额。

## 配置片段示例

以下示例将新房间时长设为 8 分钟，每房最多 4 个 AI，全服最多 24 个。**只合并相应字段，保留原文件其他配置**。如果已经有 `defaults` 等分组，直接在原分组内修改。

```json
{
  "defaults": {
    "matchDurationSec": 480,
    "countdownSec": 10,
    "allowJoinInProgress": true
  },
  "botSettings": {
    "maxPerRoom": 4,
    "maxGlobal": 24,
    "budgetMs": 2
  },
  "mapCovers": { "allowHttp": false }
}
```

## 队服与名牌

想让玩家只在正式团队对局里穿队服，打开「房间与配置」里的「名牌与队服」。

![名牌与队服 · 图中候场穿戴仍然开启](../assets/guide/appearance-settings.webp ":size=979x631")

1. 保持 **① 阵营队服** 开启，点击 **② 候场穿戴**，让它显示「关」。
2. 如果希望机器人也穿队服，保持 **③ 机器人穿戴** 开启。
3. 点击 **④ 保存并应用**，等待服务端确认。进入候场区检查玩家是否已恢复自己的外观。

队服样式支持 `full_leather` 和 `helmet`，红蓝队默认颜色分别为 `#CC2222` 和 `#2266EE`。两种颜色应为不同的六位十六进制 RGB 色值，带 `#` 前缀。可分别决定候场区和 AI 是否应用队服。

名牌可分别控制大厅、队友和 AI 的显示。对方名牌可见时间默认 2 秒，允许 0.5–10 秒。队友的穿墙显示选项不适用于对方。

## 封面与数据目录

`mapCovers.allowHttp` 默认为 `false`。外链优先使用公开 HTTPS 直链，不能含凭据、查询参数、片段或非默认端口，网址最长 2048 字节。避免需要跳转的链接。明文 HTTP 还需要[玩家明确允许](../client/configuration.md)。图片服务会看到玩家 IP。

以下路径相对于 `mods/BedrockOps/`。升级时请备份整个 `data/`，避免只保存模板。

| 位置 | 内容 |
| --- | --- |
| `data/templates/` | 地图模板，包含 `.sgpk` 与 `template.json` |
| `data/map_covers/` | 管理员导入本地封面的位置。使用 PNG 或 JPEG，最大 4 MiB、1600 万像素 |
| `data/shop.json` | 商城数据，损坏时从本服备份恢复 |
| `data/license/` | 本服授权资料，限制访问，迁移请按[授权指南](license.md)操作 |
