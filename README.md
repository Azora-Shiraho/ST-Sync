# ST-Sync

ST-Sync 把酒馆（SillyTavern）的安装、运行、更新和双端资料同步收进一个原生应用，让你在电脑上管理好酒馆，再让手机接续同一份资料。

它面向同时使用电脑和手机玩酒馆的人：电脑端负责目录接管、官方 SillyTavern 的安装与运行、版本管理和同步编排；手机端既能独立启动酒馆，也能作为电脑端的同步节点。两端的聊天仍然使用官方酒馆页面。

## 能帮你完成的事情

- 接管已有的酒馆目录，或直接下载官方 SillyTavern 并准备依赖；Windows 带环境版随包携带 Node.js、npm 与 Git，精简版复用本机工具。
- 启动、停止、重启酒馆，查看运行状态与日志，出错时按记录恢复。
- 分别管理酒馆、Launcher、第三方扩展和服务端插件的版本，更新前保留恢复点。
- 在电脑与手机之间双向同步角色卡、世界书、聊天、设置和插件资料，冲突逐项预览与裁决。
- 覆盖前备份、删除进回收站、接收校验后落盘，中断后按事务记录恢复。

## 当前版本

- 稳定版：[ST-Sync 0.1.1](https://github.com/Azora-Shiraho/ST-Sync/releases/tag/v0.1.1)，提供 Windows 带环境版、Windows 精简版和 Android 签名 APK；[第三方源码与许可资料](docs/release/0.1.1-第三方资料下载.md)另设下载入口。
- 预发行版：[ST-Sync 0.1.2 Beta 2](https://github.com/Azora-Shiraho/ST-Sync/releases/tag/v0.1.2-beta.2)（基于 Beta 1 的同步与文档整理更新，供尝鲜试用，不替代稳定版 0.1.1）。

具体安装条件、已验证范围与已知限制见各版本发布说明。

## 开始使用

- 选择版本与了解限制：[0.1.1 发布说明](https://github.com/Azora-Shiraho/ST-Sync/releases/tag/v0.1.1) · [0.1.2 Beta 2 发布说明](docs/release/0.1.2-beta.2-发布说明草稿.md)。
- 电脑端安装、连接手机与卸载：[Windows 便携版使用说明](docs/user/Windows便携版使用说明.md)。
- 手机端安装与已有资料保护：[Android 版安装与升级说明](docs/user/Android版安装与升级说明.md)。
- 遇到同步错误提示时排查：[用户错误码对照](docs/user/用户错误码对照.md)。
- 发布文件与第三方材料：[发布资料入口](docs/release/README.md)。

## 参与开发

- 文档总导航见[项目文档](docs/README.md)，包含产品主来源、跨模块设计、构建环境与阶段状态。
- 代理与协作者边界见 [AGENTS.md](AGENTS.md)，各模块另有局部规则与模块内 `docs/`。
- 协议规范见 [protocol/README.md](protocol/README.md)，公共判定核心见 [core/README.md](core/README.md)。

## 许可

ST-Sync 由 Azora-Shiraho 拥有权利的自有代码与文档采用 [Apache License 2.0](LICENSE)，版权归属见 [NOTICE](NOTICE)。第三方代码、素材、运行时与工具（如 SillyTavern、Qt、Node.js、Git 等）保留各自许可；实际组件清单与配套材料见 [第三方组件通知](THIRD_PARTY_NOTICES.md) 和 [发布资料入口](docs/release/README.md)。

## 代码组织

| 路径 | 内容 |
| --- | --- |
| `core` | [公共核心](core/README.md)：平台无关的同步判定、计划、共识、目录识别与范围模型 |
| `protocol` | [协议规范](protocol/README.md)：消息帧、JSON 规范化、能力与错误定义 |
| `jni` | [JNI 边界](jni/README.md)：公共核心的 JNI 封装，供 Android 接入 |
| `apps/desktop` | [电脑端应用](apps/desktop/README.md)：Qt Widgets 桌面应用与电脑端设计文档 |
| `apps/android` | [Android 应用](apps/android/README.md)：Kotlin/Compose 移动应用与 Android 设计文档 |
| `integrations/sillytavern` | [SillyTavern 集成](integrations/sillytavern/README.md)：酒馆补丁、屏障候选与上游集成验证 |
| `tests` | [测试与固定样本](tests/README.md)：公共样本与端到端验证 |
| `tools` | [构建辅助工具](tools/README.md)：构建脚本、工具链准备与测试数据生成 |
| `packaging` | [候选包制作](packaging/README.md)：各平台打包与发布校验脚本 |
| `docs` | [项目文档](docs/README.md)：用户指南、产品与跨模块设计、发布资料及历史验收归档 |
