# Android 发布签名与发版说明

> **安全边界**：本仓库**绝不保存**任何 `.jks` / `.keystore` 签名私钥文件、密钥库密码或本机私人绝对路径。私钥仅保存在发布者本机安全位置及加密备份中（或在 CI 中通过 Encrypted Secrets 注入）。

## 1. 公开证书指纹（用于校验安装包真伪）

自 `v0.2.0-alpha.20261207` 起，官方 Android Release 安装包使用以下发布证书签名：

- **Subject (DN)**：`CN=ST-Sync, OU=Android Release, O=ST-Sync, C=CN`
- **算法与密钥长度**：RSA 3072-bit（`SHA384withRSA`）
- **证书 SHA-256 指纹**：`C2:61:27:18:82:2A:A2:ED:5B:B4:F9:BF:6B:D2:0F:17:9F:CA:3E:A3:67:4D:CB:B5:DA:C6:50:C1:88:D4:B9:62`

用户可通过 `apksigner verify --print-certs <apk>` 核对安装包指纹是否一致。

## 2. 本地 Release 打包环境变量

`apps/android/app/build.gradle.kts` 在执行 `:app:assembleRelease` 时会读取以下 4 个环境变量（推荐保存在操作系统用户环境变量或受 `.gitignore` 保护的本地脚本中，不要提交到 Git）：

| 环境变量 | 说明 | 示例值（占位） |
| --- | --- | --- |
| `STSYNC_ANDROID_KEYSTORE_FILE` | PKCS12 / JKS 密钥库文件路径 | `~/.android/stsync-release.jks` |
| `STSYNC_ANDROID_KEY_ALIAS` | 签名密钥别名 | `stsync-release` |
| `STSYNC_ANDROID_KEYSTORE_PASSWORD` | 密钥库密码 | `<保存在密码管理器>` |
| `STSYNC_ANDROID_KEY_PASSWORD` | 私钥密码 | `<保存在密码管理器>` |

## 3. 版本号与构建命令

1. 更新仓库根目录 `version.properties`（桌面端 CMake 与 Android Gradle 共同读取）。
2. 构建 Android Release 签名包：

```powershell
Set-Location apps/android
.\gradlew.bat :app:assembleRelease
```

产物位于 `apps/android/app/build/outputs/apk/release/app-release.apk`。

## 4. 开源项目签名管理最佳实践

- **本地开发/发版**：私钥存放在 `~/.android/` 等仓库外目录，并用密码管理器做好加密备份（一旦丢失将无法直接覆盖升级已安装用户）。
- **CI/CD 自动化发版**：将 `.jks` 进行 Base64 编码后存入 GitHub Repository Secrets（如 `ANDROID_KEYSTORE_BASE64` 等），仅在 Release Workflow 运行时临时解码使用，任务结束自动销毁。
- **仓库防护**：`.gitignore` 屏蔽 `*.jks`、`*.keystore`，防止误提交私钥。
