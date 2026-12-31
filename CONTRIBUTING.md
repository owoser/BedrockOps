# 参与贡献

感谢你帮助改进 Bedrock Ops。本仓库同时维护客户端、服务端、共享协议、公开资源与文档，当前版本为 `26.60.14031-120beta3`。

## 范围与许可

- 双端均为免费开源版，仓库中由 OWOSER 拥有完整权利的自研源代码、构建脚本与文档采用 `GPL-3.0-only`。
- 第三方 SDK、依赖、图像、素材、商标与品牌按各自许可和条款处理。提交或再分发前请保留相应声明，不要移除第三方许可文件。
- 只提交公开、可再分发的源码、资源、测试与文档。不要带入私有历史、私有文档、商业授权实现、密钥、账号信息、本机配置、测试数据或运行数据。
- 仅可跟踪出厂模板 `resources/server/shop.json`。不要提交运行目录 `config/`、`data/`、线上 `shop.json`、数据库、日志、崩溃转储、`.lip/` 状态、旧授权目录或服务器世界存档。发布脚本也会拒绝把运行数据打入安装包。

## 开发环境

需要 Windows x64、Visual Studio C++ 工具链（含 `clang-cl`）、xmake、PowerShell 7 和 Python 3.11+。依赖与版本基线见[版本与依赖](docs/compatibility.md)。

## 构建与打包

在仓库根目录运行统一发布脚本：

```powershell
pwsh -File scripts/build-release.ps1 -Side both
```

`-Side` 可取：

- `client`：只构建并打包客户端。
- `server`：只构建并打包服务端。
- `both`：依次构建并打包双端。

产物输出到 `dist/`，包括客户端 `.mcmod`、服务端 `.zip` 与 `SHA256SUMS.txt`。脚本不会递增版本号、提交、推送、打标签或发布 Release。

打包结构约束：

- 客户端 `.mcmod` 的 `manifest.json`、`BedrockOps.dll` 与资源位于归档根目录。
- 服务端 ZIP 的唯一顶层目录为 `BedrockOps/`，解压到 BDS 的 `mods/` 后直接得到 `mods/BedrockOps/`，不得出现 `BedrockOps/BedrockOps/`。
- 安装包不得包含运行数据、数据库、日志、PDB 或本机路径。
- HologramLib 仅声明为服务端 Lip 依赖。手动安装 ZIP 时需另装 HologramLib。

修改版本时，请同步核对 `version.json`、`lip.toml`、双端 manifest、构建脚本断言、安装说明和更新日志。客户端与服务端完整版本必须一致。

## 持续集成和预览发行

推送到 main、提交 PR 或手动触发 Build BedrockOps 均会校验元数据、构建双端、执行测试并保存同一个构建产物。常规提交不会发布。仅在获得发行授权后，选择 main 手动运行工作流，在 `release_version` 填入与 `version.json` 完全相同的版本号（不带 v），才会在测试通过后创建对应提交的 GitHub 预览发行。留空仅执行构建。

## 文档

文档位于 `docs/`，使用 Docsify 4.13.1。新增页面时同步更新 `docs/_sidebar.md`，并检查 `docs/assets/site.js` 的导航图标顺序。可在仓库根目录预览：

```powershell
python -m http.server 18770 --bind 127.0.0.1 --directory docs
```

然后打开 `http://127.0.0.1:18770/`。提交前请检查所有相对链接、图片、锚点与外部链接，确认没有失效页面。文档应区分公开使用说明、历史版本事实和当前实现，不要加入购买、激活或续期引导。

## 提交前检查

1. 按上面的命令构建双端，确保本机已有依赖缓存。运行 `python -B -m unittest discover -s tests` 和 `pwsh -File tests/unit/run_unit_tests.ps1`。后者在独立临时目录中编译和运行服务端单测。
2. 确认双端产物与 `SHA256SUMS.txt` 生成成功。只改文档时至少运行文档链接检查。
3. 检查 `git diff`，确认没有混入运行数据、本机配置、旧目录备份或与本次改动无关的文件。
4. 确认新增或修改的第三方内容带有正确来源和许可说明。
