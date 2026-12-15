# 客户端配置

打开玩家中心的「客户端设置」即可调整本机偏好。用「布局预览」确认缩放和延迟的位置，预览中的数字仅用于展示。想重置全部选项时，选择「恢复默认」。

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
