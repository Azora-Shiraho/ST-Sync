# 候选包制作

候选文件与校验摘要保存在 `build/candidates/2026-10-28/`。该目录是本机生成产物，不提交到版本库。

## Windows x64 便携包

运行 `packaging/scripts/create-windows-portable.ps1`，从 Release 构建生成与项目版本一致的 Windows x64 便携 ZIP。包内含桌面程序、Qt 运行组件、MSVC 运行库、Node.js 24.22.1/npm 11.19.1、Git 和使用说明。Node.js 使用仓库环境记录中的固定 Windows 运行库；缺少该运行库时脚本会停止打包。该文件是解压即用的便携 ZIP，不含安装器或卸载器。使用与升级说明见[Windows 便携版使用说明](../docs/shared/Windows便携版使用说明.md)。

候选资料范围：角色卡、聊天、世界书、预设 JSON、`user/files` 独立文件、`settings.json`、群组定义及已识别成员和群聊。预设与用户文件按原始字节接收，经过目标检查、摘要复验、备份和事务写入。设置保留未知字段，合并双方独立变化，保护目标端凭据与设备偏好；同一共享字段冲突由操作者选择。群组引用不完整时保持待处理。卡片、聊天和设置文件中的插件附属字段随原文件保留。插件目录、外部数据库和浏览器状态仍需专项适配。

## Android Release APK

运行 `packaging/scripts/build-android-candidate.ps1`，从当前 Windows 账户的 DPAPI 加密凭据加载本机 Release 密钥，生成双 ABI 签名 Release APK 和 `Android-0.1.1-候选说明.md`。提供隔离 QA 输出目录时，可生成使用同一发布密钥的独立 Release QA APK；`releaseQaArm64` 使用独立包名，便于在保留现有应用的真机上验收。QA 包仅用于隔离检查，不能作为正式安装包。内部 `create-android-candidate.ps1` 保留未签名构建用途；交付构建要求签名完整并通过 `apksigner` 验证。

签名需要设置以下环境变量：

| 环境变量 | 用途 |
| --- | --- |
| `STSYNC_ANDROID_KEYSTORE_FILE` | Android Release keystore 文件路径 |
| `STSYNC_ANDROID_KEY_ALIAS` | 签名密钥别名 |
| `STSYNC_ANDROID_KEYSTORE_PASSWORD` | keystore 密码 |
| `STSYNC_ANDROID_KEY_PASSWORD` | 密钥密码 |

本机 Release keystore 位于 `%LOCALAPPDATA%\ST-Sync\signing\stsync-android-release.p12`，口令保存在同目录的 DPAPI 加密文件中。受限访问的 keystore 和加密口令备份位于 `D:\ST-Sync-Key-Backup\AndroidRelease-2026-10-27\`。DPAPI 口令副本绑定创建它的 Windows 账户；恢复到其他电脑时，从账户密码管理器取回口令并在目标账户重新加密保存。密钥与口令不进入仓库或构建日志。离线备份至少保留一份，限制到发布维护者可读。

## Android 源码与历史材料收集

`packaging/scripts/collect_android_license_materials.py` 要求显式提供 APK、SHA-256、对应源码的完整 40 位提交、新输出目录及已有 Android SDK 的 aapt 路径；参数说明见脚本帮助。旧 code3 路径、摘要和提交默认值已移除，旧的无参数调用会失败，不会自动套用到新候选。附件名和清单版本直接读取 APK，项目源码及 LICENSE、NOTICE 从指定提交读取，不混入工作区改动。源码范围包括 Android 工程、公共核心、协议、material、JNI、Android 工具、共享样本和 CMake 辅助文件；不包含完整桌面工程、生成运行库或外部工具链。

该收集器仍引用 2026-11-03 的固定依赖材料目录、56 份源码 JAR、57 行清单和本机 NDK 27.0.12077973 路径。它未重新解析新 APK 的完整依赖，清单明确将这些材料标为历史资料、未验证适配当前候选。APK 与所填源码提交的对应关系仍须发布者用构建记录核对；生成归档不代表新候选对应源码、依赖来源或整体许可已通过。当前 APK 的实际依赖、运行库和分发形式需另行复核，不得直接将旧资料称为 alpha 的完整配套。

## 验收边界

Windows x64 便携 ZIP 已在隔离解压目录完成首次设置、酒馆启动和版本替换保留检查。Android 双 ABI Release APK 已在 x86_64 AVD 完成安装、同签名升级、启动和数据保留核对。Redmi Android 16 arm64 使用独立包名的同签名 Release QA 变体完成首次启动、版本号递增升级、设置与资料摘要复核、后台返回、短时熄屏和应用重启恢复；QA 包不用于日常安装。Windows 安装器、卸载器及更广系统和设备矩阵另行验收。

插件固定文件样本用于核对原始字段和文件保真，不表示插件实际加载、插件业务迁移、外部数据库或浏览器状态已通过。
