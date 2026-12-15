# 客户端配置

在大厅按 **H**，点击右上角 **× 左边的齿轮**。下图的 ③ 就是设置入口。这些偏好只保存在本机，不影响其他玩家。

![玩家中心里的进房与设置入口](../assets/guide/player-hub.webp ":size=1180x391")

## 用界面调整 HUD

下图是延迟在左上角、缩放为 100% 时的设置。试着把延迟移到右上角，再将 HUD 放大到 110%。

![客户端设置中的延迟、缩放、预览和封面开关](../assets/guide/client-settings.webp ":size=736x580")

1. 确认「网络延迟」已开启，点击 **① 延迟位置**，直到显示「右上」。
2. 在 **② 缩放** 旁点击 **＋** 或 **−**，直到显示 110%。从默认的 100% 开始，点两次 **＋** 即可。
3. 开启 **③ 布局预览**，检查预览框中的延迟位置与比分大小。预览用于检查布局，里面的数值不代表当前对局。
4. 如需调整地图封面，在 **④ 加载外链** 选择。完成调整后，看到「设置已保存」再点 **⑤ 完成**。

若想单独撤回前两项，把位置切回左上，缩放调回 100%。「恢复默认」会同时重置其他偏好。

如果只想看服务器提供的本地地图封面，在「地图封面与隐私」里将「加载外链」切换到「关闭」。如果要看 HTTPS 封面，开启「加载外链」，保持「明文 HTTP」关闭。

## 文件位置

当前游戏实例下的 `mods/BedrockOps/config/client-ui.json`。没有该文件时使用默认值。手工修改前先退出游戏并备份，保存后重新启动。

文件使用 UTF-8 编码，大小不超过 **4096 字节**。顶层只能有一个 JSON 对象，字段名不能重复，不能嵌套对象或数组。布尔值直接写 `true` 或 `false`，不要加引号。

## HUD 与结算

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `schemaVersion` | `1` | 当前格式版本，保留整数 1 |
| `showPing` | `true` | 显示网络延迟 |
| `pingRight` | `false` | 默认在左上，开启后移到右上 |
| `overlayWithModal` | `false` | 打开弹窗时仍显示战况 |
| `hudScale` | `1.0` | 缩放范围 0.65–1.30，界面每次调整 0.05 |
| `hudPreview` | `true` | 显示设置中的布局预览 |
| `autoOpenSettlement` | `true` | 对局结束时自动展开结算 |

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
  "pingRight": false,
  "overlayWithModal": false,
  "hudScale": 1.0,
  "hudPreview": true,
  "autoOpenSettlement": true,
  "remoteCoversDecided": false,
  "remoteCoversAllowed": true,
  "httpCoversAllowed": false,
  "coverPrivacyInvalid": false,
  "coverCacheMiB": 128
}
```

例如想把延迟移到右上并将 HUD 放大 10%，只需将 `pingRight` 改为 `true`，`hudScale` 改为 `1.1`。这些设置只影响本机，不会改变房间规则。
