# ST-Sync

ST-Sync 用来在电脑和 Android 手机之间管好同一个 SillyTavern（酒馆）。

平时在电脑上玩酒馆，出门换手机接着聊，两边最麻烦的是装环境、更新和倒腾数据。ST-Sync 把这些事收在一个原生应用里：电脑端帮你接管已有酒馆或重新安装、管好各个组件的版本，手机端既能自己直接跑酒馆，也能和电脑局域网配对同步。聊天本身还是用官方酒馆页面。

## 主要功能

- **安装与接管**：可以直接接管电脑里现有的酒馆目录，也能从官方重新下载并配好依赖。Windows 带环境版里已经放好了 Node.js、npm 和 Git；如果电脑里本来就有，下精简版就行。
- **日常运行**：在应用里一键启动、停止或重启酒馆，随时看状态和日志，异常退出后按记录恢复。
- **版本管理**：分开管理酒馆本体、Launcher、第三方扩展和服务端插件，更新前自动留一份恢复点。
- **双端同步**：在局域网里同步角色卡、世界书、聊天记录、设置和常用资料。两边改重了会让你选留哪一份，不会直接覆盖；覆盖前有备份，删掉的文件进回收站，传完校验无误再落盘。

## 下载哪个版本

- **日常使用（推荐）**：[ST-Sync 0.1.1](https://github.com/Azora-Shiraho/ST-Sync/releases/tag/v0.1.1)。提供 Windows 带环境版、Windows 精简版和 Android APK。第三方组件的源码与许可文件单独放在 [0.1.1 配套资料](docs/release/0.1.1-第三方资料下载.md)。
- **抢先体验**：[ST-Sync 0.1.2 Beta 2](https://github.com/Azora-Shiraho/ST-Sync/releases/tag/v0.1.2-beta.2)。测试版用来试用新同步流程，建议先备份数据再试，暂时不要拿来替代 0.1.1。

## 使用说明

- 电脑端安装、连手机和卸载：[Windows 便携版使用说明](docs/user/Windows便携版使用说明.md)
- 手机端安装与升级注意：[Android 版安装与升级说明](docs/user/Android版安装与升级说明.md)
- 同步报错排查：[用户错误码对照](docs/user/用户错误码对照.md)
- 发行清单与第三方说明：[发布资料入口](docs/release/README.md) · [0.1.2 Beta 2 发布说明](docs/release/0.1.2-beta.2-发布说明草稿.md)

## 开发与目录结构

想看设计文档、构建环境或参与开发，可以从 [项目文档](docs/README.md) 和 [AGENTS.md](AGENTS.md) 开始。协议细节在 [protocol/README.md](protocol/README.md)，同步判定核心在 [core/README.md](core/README.md)。

| 路径 | 说明 |
| --- | --- |
| `core` | [公共核心](core/README.md)：同步判定、计划、共识、目录识别与范围模型 |
| `protocol` | [协议规范](protocol/README.md)：消息帧、JSON 规范化、能力与错误定义 |
| `jni` | [JNI 边界](jni/README.md)：Android 调用公共核心的原生桥接 |
| `apps/desktop` | [电脑端应用](apps/desktop/README.md)：Qt Widgets 桌面端与相关设计文档 |
| `apps/android` | [Android 应用](apps/android/README.md)：Kotlin/Compose 手机端与相关设计文档 |
| `integrations/sillytavern` | [SillyTavern 集成](integrations/sillytavern/README.md)：上游补丁、屏障与集成测试 |
| `tests` | [测试与固定样本](tests/README.md)：共享样本与自动化测试 |
| `tools` | [构建辅助工具](tools/README.md)：构建脚本与环境准备工具 |
| `packaging` | [打包脚本](packaging/README.md)：各平台打包与发布校验 |
| `docs` | [项目文档](docs/README.md)：用户说明、产品与跨模块设计、发布资料与历史归档 |

## 许可

ST-Sync 自有代码与文档使用 [Apache License 2.0](LICENSE)（版权信息见 [NOTICE](NOTICE)）。随包或引用的第三方软件（SillyTavern、Qt、Node.js、Git 等）继续沿用各自的开源许可，完整清单见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
