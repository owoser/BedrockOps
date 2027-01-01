# Bedrock Ops 许可与第三方声明

OWOSER 对本仓库拥有完整权利的自研源码、脚本和文档采用 GPL-3.0-only。发行包附带 GPL 正文。原客户端 MIT 版本的许可声明保留在 `LICENSES/BedrockOps-MIT.txt`，既有版本的许可不变。对应版本源码取自 [BedrockOps](https://github.com/owoser/BedrockOps) 的同名版本标签。

## 依赖与 SDK

| 组件 | 用途与来源 | 随附声明 |
| --- | --- | --- |
| [TaCZ-Bedrock](https://github.com/MRUIAW/TACZ-Bedrock/releases/tag/v1.2.0-beta.3) | 双端使用上游 SDK 头文件和导入库，运行模组另装 | 见上游许可和 `third_party/tacz-sdk/README.md` |
| [BedrockThrow](https://github.com/owoser/BedrockThrow) | 受管对局 API 头文件，运行模组另装 | 服务端 `bedrock-throw-sdk.txt` |
| [HologramLib](https://github.com/Ieckseyr/HologramLib) | 服务端接口，运行模组另装 | 服务端 `hologramlib.txt` |
| StructGenPack | 结构包读写，见 `third_party/sgpk` | 服务端 `sgpk.txt` |
| [SQLite](https://sqlite.org/copyright.html) | 服务端数据库 | 公有领域 |
| [nlohmann/json](https://github.com/nlohmann/json) | JSON 解析 | 双端 `nlohmann-json.txt` |
| [miniz](https://github.com/richgel999/miniz) | 压缩和校验 | 双端 `miniz.txt` |
| [curl](https://curl.se/) | 客户端 HTTP | 客户端 `curl.txt` |
| [stb](https://github.com/nothings/stb) | 客户端音频解码 | 客户端 `stb.txt` |

[LeviLamina](https://github.com/LiteLDev/LeviLamina) 及其运行环境由用户另行安装。分发包的上述声明位于模组的 `licenses/` 目录。各 SDK、第三方组件及其依赖保留原有许可。文档站使用的 Docsify 许可见 `docs/vendor/LICENSE`。

## 素材

客户端随包提供项目方选定的按钮提示音及 WZ1、WZ2、WZ3 战斗音效包。五种事件的素材对应关系见 [sounds/credits.txt](resources/client/sounds/credits.txt)。C1 使用的 CC0 录音及作者另见 [combat/credits.txt](resources/client/sounds/combat/credits.txt)。保留的 Kenney 许可只适用于对应原素材。导出示例会复制当前加载的音频，分享前请替换为有权分发的声音或另行核对许可。

游戏素材、图像、商标和品牌的权利归相应权利人所有，项目的代码许可不授予这些内容的额外使用权。安装包不附带 Minecraft 本体、服务端程序、枪包或前置模组 DLL。
