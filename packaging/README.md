# 候选包制作

候选文件与校验摘要保存在 `build/candidates/2026-10-27/`。该目录是本机生成产物，不提交到版本库。

## Windows x64 便携包

运行 `packaging/scripts/create-windows-portable.ps1`，从 Release 构建生成 `ST-Sync-0.1.0-Windows-x64-portable.zip`。包内含桌面程序、Qt 运行组件、MSVC 运行库、Node.js 24.22.1/npm 11.19.1、Git 和使用说明。Node.js 使用仓库环境记录中的固定 Windows 运行库；缺少该运行库时脚本会停止打包。该文件是解压即用的便携 ZIP，不含安装器或卸载器。

候选资料范围：角色卡、单人聊天、世界书、`settings.json`、群组定义及已识别成员和群聊。设置保留未知字段，合并双方独立变化，保护目标端凭据与设备偏好；同一共享字段冲突由操作者选择。群组引用不完整时保持待处理。卡片、聊天和设置文件中的插件附属字段随原文件保留。预设、独立用户文件、插件目录、数据库和浏览器状态不列为 Windows 当前支持内容。

## Android Release APK

运行 `packaging/scripts/create-android-candidate.ps1`，生成双 ABI Release APK 和 `Android-候选说明.md`。未配置 Release 签名时，输出文件名带 `unsigned`，`apksigner` 不会验证签名，文件不可作为发布 APK 分发。

签名需要设置以下环境变量：

| 环境变量 | 用途 |
| --- | --- |
| `STSYNC_ANDROID_KEYSTORE_FILE` | Android Release keystore 文件路径 |
| `STSYNC_ANDROID_KEY_ALIAS` | 签名密钥别名 |
| `STSYNC_ANDROID_KEYSTORE_PASSWORD` | keystore 密码 |
| `STSYNC_ANDROID_KEY_PASSWORD` | 密钥密码 |

配置完整后重新生成候选 APK；脚本使用 `apksigner` 验证签名，并在说明文件记录 SHA-256。密钥与密码不应写入仓库。

## 验收边界

生成成功只说明构建产物已输出。干净安装、首次配置保存、任务迁移、升级后保留资料与卸载行为按候选包类型分别验收。Windows 便携包不执行安装器或卸载器流程。Android Release APK 在签名后执行安装和升级核对；真机资料适配可由独立 Layout QA 包按隔离数据验证。

插件固定文件样本用于核对原始字段和文件保真，不表示插件实际加载、插件业务迁移、外部数据库或浏览器状态已通过。
