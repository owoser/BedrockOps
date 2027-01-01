# 客户端配置

在 BO 服务器按 **F10** 打开设置，也可以点击大厅、候场、复活等待和结算界面右上角的齿轮。关闭后返回原页面。设置期间对局照常进行，复活或离场时设置会自动关闭。下图的 ③ 就是设置入口。这些偏好只保存在本机，不影响其他玩家。

![玩家中心里的进房与设置入口](../assets/guide/player-hub.webp ":size=1180x391")

## 用界面调整 HUD

按 **F10 → 状态栏**，可单独选择延迟、抖动、帧率、TPS 和 MSPT。总开关会保留单项选择。点击「恢复状态栏默认」只重置这一页。常规页的「网络与性能」和位置按钮与这里同步。

每行最多三个指标，空间不足时提前换行。TPS 和 MSPT 保留两位小数，缺少数据时显示 —。关闭状态栏、取消所有指标或移到左上角后，击杀信息上移，长昵称仍会避让中央比分和罗盘。

下图为旧版示意。新版「网络与性能」默认在右上角，保留已保存的位置。可在常规页将状态栏移至左上角，再将 HUD 放大到 110%。

![客户端设置中的延迟、缩放、预览和封面开关](../assets/guide/client-settings.webp ":size=736x580")

1. 确认「网络与性能」已开启，点击 **状态栏位置**，直到显示「左上」。
2. 在 **② 缩放** 旁点击 **＋** 或 **−**，直到显示 110%。从默认的 100% 开始，点两次 **＋** 即可。
3. 开启 **③ 布局预览**，检查预览框中的延迟位置与比分大小。预览用于检查布局，里面的数值不代表当前对局。
4. 如需调整地图封面，在 **④ 加载外链** 选择。完成调整后，看到「设置已保存」再点 **⑤ 完成**。

若想单独撤回前两项，把位置切回右上，缩放调回 100%。「恢复默认」会同时重置其他偏好。

如果只想看服务器提供的本地地图封面，在「地图封面与隐私」里将「加载外链」切换到「关闭」。如果要看 HTTPS 封面，开启「加载外链」，保持「明文 HTTP」关闭。

## 文件位置

当前游戏实例下的 `mods/BedrockOps/config/client-ui.json`。没有该文件时使用默认值。手工修改前先退出游戏并备份，保存后重新启动。

文件使用 UTF-8 编码，大小不超过 **4096 字节**。顶层只能有一个 JSON 对象，字段名不能重复，不能嵌套对象或数组。布尔值直接写 `true` 或 `false`，不要加引号。

## HUD 与结算

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `schemaVersion` | `1` | 当前格式版本，保留整数 1 |
| `showPing` | `true` | 性能状态栏总开关 |
| `metricPing` | `true` | 信号图标及延迟（毫秒） |
| `metricJit` | `true` | 网络抖动（毫秒） |
| `metricFps` | `true` | 本机帧率 |
| `metricTps` | `true` | 服务器每秒刻数 |
| `metricMspt` | `true` | 服务器每刻耗时（毫秒） |
| `pingRight` | `true` | 默认在右上，关闭后移到左上 |
| `compass` | `true` | 显示对局罗盘，关闭后恢复原比分布局 |
| `compassLayout` | `2` | 0 罗盘置顶，1 比分优先，2 两翼比分 |
| `overlayWithModal` | `false` | 打开弹窗时仍显示战况 |
| `hudScale` | `1.0` | 缩放范围 0.65–1.30，界面每次调整 0.05 |
| `hudPreview` | `true` | 显示设置中的布局预览 |
| `autoOpenSettlement` | `true` | 对局结束时自动展开结算 |

## 战斗反馈

打开 **战斗反馈**，用左右箭头选择[内置或本地音效包](soundpacks.md)，用下方五个试听按钮逐项比较。新安装默认使用 WZ3 · 混搭，战斗音量 70%。已有配置保留之前选择的 C1 或本地包。点「恢复战斗默认」会切回 WZ3 并重置这一页的设置。动效档位跟随「音效与外观」。

个人死斗顶栏左侧为第一名，右侧为自己。自己领先时，右侧改为最接近的对手。中间显示目标分、倒计时和分差。并列时按相同名次显示。

准心右下方最多保留三行。两秒内连续命中同一目标会累计实际扣血。比如对手还剩 3 点生命，最后一击只累计扣掉的 3 点。团队死斗显示本队实际增加的分，个人死斗显示个人加分。没有直接加分时只显示事件，货币以对局结算为准。

三秒内接续击杀会居中排列最多五枚图标，更多击杀显示总次数。白色代表普通击杀，金色代表爆头。首杀按全场第一次有效击杀计算，击败上次击杀自己的对手会在主行显示一次 **复仇击杀**。如果同时爆头，显示 **复仇击杀 · 爆头**。复仇本身不额外加分。击败已有至少三连杀的对手会显示终结提示。

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `combatPack` | `"@builtin:WZ3"` | 内置包标识或本地文件夹、ZIP 文件名。空字符串选择 C1 |
| `combatVolume` | `70` | 战斗音量 0–100 |
| `combatSound` | `true` | 战斗音效总开关 |
| `combatHits`、`combatKills`、`combatAssists` | `true` | 命中、击杀与助攻音效 |
| `combatDamage`、`combatText` | `true` | 伤害数字、得分与文案 |
| `combatIcons`、`combatChain` | `true` | 击杀图标、连续击杀提示 |

## 快捷键

在设置顶部点击 **快捷键**，再点击想改的键位，按下新的单键即可保存。等待按键时按 Esc 取消。出现占用提示时，原有绑定保持不变。**恢复默认键位** 只重置这四项。旧版默认 H 和 F8 会在新键空闲时改为 K 和 F10，其他自定义绑定保留。

| 字段 | 默认值 | 功能 |
| --- | --- | --- |
| `keyHub` | 75（K） | 大厅中打开玩家中心 |
| `keyThrowable` | 51（3） | 参战时切换投掷物，观战时切换视角 |
| `keySettings` | 121（F10） | 打开或关闭设置 |
| `keyScores` | 9（Tab） | 按住显示计分板，松开收起 |

键位以 Windows 虚拟键码保存在本机。支持字母、F1–F12 和小键盘数字键，保留 W、A、S、D、E、Q、T、Z。主键盘数字只允许将 3 绑定到切换投掷物。只有计分板可绑定 Tab，编辑时 Tab 仍用于切换焦点。四个快捷键不能重复，设置不会检查其他模组的自定义按键。

## 音效与外观

点客户端设置右上角的 **音效与外观**，可调节菜单音效、动效和皮肤头像。想让菜单安静些，可以只关闭「掠过音效」，保留点击反馈。界面音量每次调整 5%。「恢复外观和音效」只重置本页。

默认界面音量为 65%，掠过音效开启。移过按钮会响一声低频嘟声，点击和返回使用光标轻点，确认时响起短叮声，操作受阻时有单独的错误音。

头像只在本机从当前玩家的标准皮肤中提取正脸，支持 64×32、64×64 和 128×128。关闭「头部外层」可以隐藏帽子等装饰。角色创建器形象、皮肤尚未加载或格式不兼容时会显示默认头像。模组不会上传或保存皮肤文件，离服即清除头像缓存。

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `uiSound` | `true` | 菜单音效总开关 |
| `uiHoverSound` | `true` | 移入可操作控件时播放轻提示 |
| `uiVolume` | `65` | 界面音量，整数 0–100 |
| `uiMotion` | `2` | 2 完整，1 精简，0 关闭过渡和按压动画 |
| `skinAvatar` | `true` | 用当前皮肤显示头像 |
| `skinOuter` | `true` | 叠加头部外层 |

## 地图封面隐私与缓存

外链封面由你的设备直接访问，图片服务可以看到你的 IP 地址。关闭外链仍可显示服务器提供的本地封面。历史记录只读取缓存，旧图可能不再显示。

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `remoteCoversDecided` | `false` | 是否已明确选择外链偏好 |
| `remoteCoversAllowed` | `true` | 允许远程封面，默认只允许 HTTPS |
| `httpCoversAllowed` | `false` | 额外允许明文 HTTP，需服主也开启 |
| `coverPrivacyInvalid` | `false` | 隐私配置异常标记，异常时关闭外链，请在设置里重新选择 |
| `coverCacheMiB` | `128` | 磁盘缓存预算，整数 32–512 MiB，下次启用时生效 |

前三项要一起填写。**完全关闭外链**时，把 `remoteCoversDecided` 设为 `true`，另两项都设为 `false`。未作选择时使用 HTTPS 默认策略，不能隐式开启 HTTP。明文图片可能被篡改，建议保持关闭。

## 完整默认配置

```json
{
  "schemaVersion": 1,
  "showPing": true,
  "metricPing": true,
  "metricJit": true,
  "metricFps": true,
  "metricTps": true,
  "metricMspt": true,
  "pingRight": true,
  "compass": true,
  "compassLayout": 2,
  "overlayWithModal": false,
  "hudScale": 1.0,
  "hudPreview": true,
  "autoOpenSettlement": true,
  "keyHub": 75,
  "keySettings": 121,
  "keyThrowable": 51,
  "keyScores": 9,
  "combatPack": "@builtin:WZ3",
  "combatVolume": 70,
  "combatSound": true,
  "combatHits": true,
  "combatKills": true,
  "combatAssists": true,
  "combatDamage": true,
  "combatText": true,
  "combatIcons": true,
  "combatChain": true,
  "uiSound": true,
  "uiHoverSound": true,
  "uiVolume": 65,
  "uiMotion": 2,
  "skinAvatar": true,
  "skinOuter": true,
  "remoteCoversDecided": false,
  "remoteCoversAllowed": true,
  "httpCoversAllowed": false,
  "coverPrivacyInvalid": false,
  "coverCacheMiB": 128
}
```

例如想把状态栏移到左上并将 HUD 放大 10%，只需将 `pingRight` 改为 `false`，`hudScale` 改为 `1.1`。这些设置只影响本机，不会改变房间规则。
