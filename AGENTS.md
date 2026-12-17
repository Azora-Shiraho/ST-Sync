# 代理协作入口

本文件面向在 `ST-Sync` 仓库执行任务的代理，说明作用范围、写入边界、共享约定与条件读取路径。各子模块的特殊要求由对应目录的局部 `AGENTS.md` 维护。

## 1. 仓库定位与状态入口

`ST-Sync` 是电脑与 Android 的原生酒馆（SillyTavern）管理与同步应用。面向用户的说明集中在根 `docs/user/`；产品与跨模块设计在 `docs/product/` 与 `docs/shared/`；各模块自身的设计与计划位于对应模块下的 `docs/`。

当前阶段进展、门槛结论与未验证范围以 [docs/工程实施状态.md](docs/工程实施状态.md) 为准。未通过门槛的能力保持验证状态，不得在用户文案或发布说明中标注为可用。

## 2. 写入边界

| 路径 | 归属 |
| --- | --- |
| `core`、`protocol` | 双端公共契约，修改须同步固定样本与两端核对 |
| `tests/fixtures` | 共享样本，属于公共契约 |
| `apps/desktop` | 电脑端应用及电脑端模块文档（含局部规则） |
| `apps/android`、`jni` | Android 应用、JNI 边界及 Android 模块文档（含局部规则） |
| `integrations/sillytavern` | SillyTavern 上游补丁、屏障候选与集成测试（含 AGPL 边界） |
| `tools`、`packaging` | 构建辅助、环境脚本与交付打包配置 |
| `docs` | 用户说明、产品与跨模块设计、发布资料、构建环境与工程状态 |

工作区中位于本仓库之外的 `ST-Android同步`、`SillyTavern-reference`、`dsh-bridge` 与 `旧版存档` 为只读参考，不移动、不删除、不改写。用户真实资料空间与在用酒馆目录不属于本仓库范围。

## 3. 条件读取路由

| 任务 | 先读 |
| --- | --- |
| 了解产品范围与用户可见功能 | [docs/product/需求与功能总览.md](docs/product/需求与功能总览.md) |
| 修改用户指南或错误码说明 | [docs/user/Windows便携版使用说明.md](docs/user/Windows便携版使用说明.md)、[docs/user/Android版安装与升级说明.md](docs/user/Android版安装与升级说明.md)、[docs/user/用户错误码对照.md](docs/user/用户错误码对照.md) |
| 修改判定、计划、共识或目录映射 | [core/README.md](core/README.md)、[docs/shared/双端协同实施约定.md](docs/shared/双端协同实施约定.md)、[docs/shared/仓库与安装目录设计.md](docs/shared/仓库与安装目录设计.md) |
| 修改协议消息、能力、状态或错误 | [protocol/AGENTS.md](protocol/AGENTS.md)、[protocol/README.md](protocol/README.md) |
| 修改更新、版本对齐或资料插件规则 | [docs/shared/更新与同步协同设计.md](docs/shared/更新与同步协同设计.md)、[docs/shared/酒馆数据与插件同步设计.md](docs/shared/酒馆数据与插件同步设计.md) |
| 电脑端界面、运行层与平台实现 | [apps/desktop/AGENTS.md](apps/desktop/AGENTS.md)、[apps/desktop/README.md](apps/desktop/README.md) |
| Android 应用与原生桥接实现 | [apps/android/AGENTS.md](apps/android/AGENTS.md)、[apps/android/README.md](apps/android/README.md) |
| SillyTavern 补丁、屏障与集成测试 | [integrations/sillytavern/AGENTS.md](integrations/sillytavern/AGENTS.md)、[integrations/sillytavern/README.md](integrations/sillytavern/README.md) |
| 修改固定样本或运行自动化测试 | [tests/README.md](tests/README.md)、[tests/fixtures/README.md](tests/fixtures/README.md) |
| 构建、打包与验证环境 | [docs/构建与验证环境.md](docs/构建与验证环境.md)、[packaging/README.md](packaging/README.md) |
| 发布资料、许可附件或发布说明 | [docs/release/AGENTS.md](docs/release/AGENTS.md)、[docs/release/README.md](docs/release/README.md) |

## 4. 仓库共享约定

- 文档正文、提交信息与发布说明使用简体中文；代码标识符与代码注释使用英文。
- 文档只描述当前状态与当前约定，不写程序片段，不记录写作过程；命令与可执行示例保留在脚本与程序文件中，正文说明用途、输入、结果与条件。
- 面向用户的文档统一放在根 `docs/user/`；模块专属设计、计划与调研放在对应模块的 `docs/` 目录。
- 公共行为以主来源为准，各端实现与文档通过链接引用主来源，不复制规则正文。
- 协议主版本号内只允许追加可选字段与新增能力名；不兼容变更须先更新 `protocol/README.md` 并同步两端样本。
- 所有验证使用仓库 `build/` 下的专用隔离目录与样本；覆盖前备份、删除进回收站、接收校验后落盘。

## 5. 提交、分支与持续集成

- 提交信息使用简体中文，标题格式为 `类型(范围): 描述`。类型取 `feat`、`fix`、`docs`、`refactor`、`test`、`perf`、`build`、`ci`、`chore`、`revert`；范围取写入边界中的模块名，如 `core`、`protocol`、`desktop`、`android`、`sillytavern`、`release`。标题不超过 50 个汉字，细节写入正文。
- 关联议题时在正文末尾写 `Refs #编号` 或 `Closes #编号`；由代理完成的提交在正文末尾追加 `Agent: 代理名称`。
- 提交身份使用 GitHub 隐私邮箱；历史身份由根 `.mailmap` 合并。
- `main` 只接收发布合并与发布标签，日常开发在 `develop`；发布标签采用 `v` 加 `version.properties` 对应版本号的附注标签。
- 多个代理并行时，每个代理使用独立 git worktree 与 `agent/<任务简称>` 分支，开工前在对应议题加 `in progress` 标签并留言认领；代理不直接推送远端，由维护者或协调代理在本地合并到 `develop` 后推送。
- 同一时间只允许一个代理修改 `core`、`protocol` 与 `tests/fixtures`；其余模块按写入边界划分，跨模块修改先在议题中说明范围。
- GitHub Actions 只在手动触发与推送 `v*` 标签时运行，不作为日常验证手段。代理不得以推送、手动触发工作流或等待云端结果代替本地验证，也不得在提交信息中使用 `[skip ci]`。

## 6. 完成依据

- 所有代码修改：交付前在本地运行 `tools/scripts/verify.ps1`，按修改范围选择 `-Scope`，并在交付说明中引用其生成的 `build/evidence/verify-*/summary.json` 结论。

- 公共核心与协议修改：严格构建通过，核心与协议测试全通过，样本与两端文档一致，JNI 边界核对通过。
- 界面修改：在真实原生窗口检查键盘导航、焦点、深浅色、文字缩放与减少动态效果，并保留构建与检查记录。
- 文档修改：受影响的导航、相对链接、主来源及代理路由均已核对无断链。
- 构建与验证命令参数见 [docs/构建与验证环境.md](docs/构建与验证环境.md) 与 `tools/scripts/build-windows.ps1` 头部说明。
