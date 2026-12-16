# 自定义战斗音效包

在大厅按 **H**（默认），打开齿轮 → **战斗反馈**。战斗音量独立于菜单音量，初始为 70%。可以单独关闭命中、击杀或助攻声音。

## 换掉一声击杀音

1. [下载 C1 示例包](../assets/BO-C1-example.zip)，点 **打开音效包目录**，把示例解压到新文件夹 `MyPack`。
2. 确认存在 `mods/BedrockOps/soundpacks/MyPack/pack.json`。修改其中的 `name`，把自己的声音替换到 `sounds/kill.wav`。如果使用 OGG，把对应的文件名和清单路径一起改成 `sounds/kill.ogg`。
3. 点击 **重新加载**，用左右箭头选中这个包。页面会显示加载数。只保留想换的几项也可以，缺失或不合规的项目沿用 C1。
4. 也可以把 `pack.json` 和 `sounds` 一起压成 ZIP，直接放在音效包目录里。打开 ZIP 后应直接看到清单。不要再套一层文件夹。改文件后点 **重新加载** 就能生效。

音效包只在本机读取，服务器不会上传或下发声音。**恢复战斗默认** 会切回 C1 并重置本页开关，保留自定义文件。

## 事件与优先级

| 清单键 | 何时播放 |
| --- | --- |
| `headshot` | 爆头击杀，显示金色爆头图标 |
| `longshot` | 距离至少 40 格的非爆头击杀 |
| `kill` | 其他击杀，显示白色头颅 |
| `assist` | 服务端确认助攻，不增加头颅 |
| `hit` | 有效命中，连续命中间隔至少 55 毫秒才再响 |

同帧按上表从上到下选一种声音。爆头与远距离都由击杀音效开关控制。远距离爆头保留远距离文字，只响一次爆头音。

## 清单与音频规格

```json
{
  "format": 1,
  "name": "C1 · 自定义示例",
  "author": "Bedrock Ops",
  "version": "1.0",
  "description": "替换 sounds 内的同名文件即可使用自己的音效。",
  "sounds": {
    "hit": "sounds/hit.wav",
    "kill": "sounds/kill.wav",
    "headshot": "sounds/headshot.wav",
    "assist": "sounds/assist.wav",
    "longshot": "sounds/longshot.wav"
  }
}
```

- 清单使用 UTF-8，最大 16 KiB。必填 `format`、`name` 和 `sounds`。名称最多 96 字节。作者、版本和介绍可选。
- 路径使用 `sounds/` 加英文、数字、下划线或短横线组成的文件名，加小写 `.wav` 或 `.ogg`。不读取脚本、外部链接、子目录或快捷方式。
- 使用 WAV（16 位整数 PCM）或 OGG Vorbis，单声道或双声道，采样率 8–48 kHz。每个文件最长 3 秒、最大 1 MiB。建议 44.1 kHz 单声道。ZIP 最大 8 MiB，最多 128 个条目，不加密。列表最多显示 32 个本地包。
- 分享前确认声音允许再分发。示例内附 `credits.txt`，列出 BMacZero、Till Behrend 和 syncopika 的 CC0 录音来源。
