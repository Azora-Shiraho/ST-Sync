# ST-Sync Android 应用

Gradle/Compose 工程通过 JNI 接入公共核心与共享样本核对，提供默认进入的内置酒馆管理页，以及设备、活动和设置入口。内置宿主在 APK 专属工作目录准备源码与匹配依赖，不调用 Termux；Termux 保留为可选宿主。公共模型、消息与限额来自仓库的 core、protocol 与 jni。

## 结构

| 路径 | 作用 |
| --- | --- |
| `settings.gradle.kts`、`build.gradle.kts` | 仓库与插件配置，版本集中在 `gradle/libs.versions.toml` |
| `gradle.properties` | JDK 21 工具链、AndroidX、并行与缓存开关；应用字节码目标为 JVM 17 |
| `app/build.gradle.kts` | 应用模块、Compose、`externalNativeBuild` 指向 `app/src/main/cpp`；原生构建开启 NDK 灵活页大小支持以满足 16 KB 页对齐 |
| `app/src/main/AndroidManifest.xml` | 启动 Activity |
| `app/src/main/kotlin/stsync/bridge/StsyncBridge.kt` | JNI 声明（`object` 加 `@JvmStatic external fun`，与 JVM 验证程序同名同签名） |
| `app/src/main/kotlin/stsync/bridge/OnDeviceCheck.kt` | 设备侧核对：读取打包进 APK 的共享样本，经 JNI 逐项核对核心与协议 |
| `app/src/main/kotlin/stsync/android/MainActivity.kt` | 设备首页、确认码、文件夹授权、接收与独立开发诊断 |
| `app/src/main/kotlin/stsync/android/ui/` | 顶栏、分组行、确认码、设置与设备详情等界面组件 |
| `app/src/main/kotlin/stsync/android/AppPreferences.kt` | 界面材质等本机偏好，默认经典实色 |
| `app/src/main/kotlin/stsync/android/NativeInbox.kt` | 电脑到手机的隔离暂存、摘要校验与完成记录 |
| `app/src/main/kotlin/stsync/android/NativePush.kt` | 清单请求、分块接收确认、任务查询与恢复 |
| `app/src/main/kotlin/stsync/android/NativeShares.kt` | 按设备保存系统文件夹读取许可，复用公共路径与默认排除规则 |
| `app/src/main/kotlin/stsync/android/NativeNode.kt` | Keystore 身份、前台 TLS 连接、双方确认、NSD、授权清单与文件读取 |
| `app/src/main/cpp/CMakeLists.txt` | Android 原生入口，直接构建仓库的 `core`、`protocol`、`jni` |
| `build-debug.ps1` | 构建辅助脚本，见下节 |

原生库名为 `libstsync_jni.so`，由 `StsyncBridge` 的 `load` 通过 `System.loadLibrary` 以 `stsync_jni` 为名加载，导出符号为 `Java_stsync_bridge_StsyncBridge_<method>`。JNI 边界的完整说明见 [jni/README.md](../../jni/README.md)。

## 依赖版本

AGP 8.7.3、Kotlin 2.0.21、Compose BOM 2024.10.01、Gradle 8.11.1，运行在 JDK 21 上；应用与 Compose 的字节码目标为 JVM 17，即 Android 工具链支持的水平。已启用 `android.useAndroidX`。版本集中在 `gradle/libs.versions.toml`，仓库设置不在此重复。

## 构建

构建由 [build-debug.ps1](build-debug.ps1) 承担：先检查工具链，再调用 Gradle wrapper 构建调试包，并打印产出的 APK 路径。脚本头部注释列出全部参数与用法。

### 前置条件

| 条件 | 说明 |
| --- | --- |
| JDK 21 | 运行 Gradle 与 Kotlin 编译；低于 17 会被拒绝 |
| Android SDK | 必须含 `platforms/`；缺 `cmake/` 时脚本给出提示 |
| Android NDK | `ndk/<version>` 下至少安装一个版本，或用环境变量指定 |
| Gradle wrapper | 需要 `gradlew` 与 `gradle/wrapper/gradle-wrapper.jar`；仓库只提交了 `gradle-wrapper.properties`，wrapper 缺省时脚本可用 `-GenerateWrapper` 生成 |

`local.properties` 不提交；脚本按参数、环境变量、`local.properties` 中 `sdk.dir` 的顺序解析 SDK。

### 参数与解析顺序

| 参数 | 作用 | 解析顺序 |
| --- | --- | --- |
| `-JavaHome` | 指定 JDK | 参数 → `JAVA_HOME` → PATH 上的 `javac` |
| `-AndroidSdk` | 指定 SDK | 参数 → `ANDROID_HOME` → `ANDROID_SDK_ROOT` → `local.properties` |
| `-Task` | Gradle 任务，默认 `assembleDebug` | 追加到 `:app:` 前缀后执行 |
| `-GradleVersion` | 生成 wrapper 时使用的 Gradle 版本，默认 8.11.1 | 仅配合 `-GenerateWrapper` 使用 |
| `-GenerateWrapper` | 用 PATH 上的 Gradle 生成 wrapper | 缺少 `gradlew` 或 wrapper JAR 时 |

### 结果与退出码

| 退出码 | 含义 |
| --- | --- |
| 0 | 构建成功；若产生了 APK，脚本打印其绝对路径与字节数 |
| 2 | 前置条件缺失（JDK、SDK、NDK、Gradle），脚本给出对应的修复提示 |
| 其他 | Gradle 自身的退出码，原样返回 |

## 已在本机与真机验证

工具链为 JDK 21、SDK 平台 35、构建工具 35.0.0、NDK 27.0.12077973、SDK CMake 3.22.1 与 Gradle 8.11.1，真机为小米 Redmi 23049RAD8C（Android 16、接口 36、arm64-v8a、4 KB 页）。已验证：

- 同一份 `jni/src/stsync_jni.cpp` 在 JVM 上构建成功，当前共享样本通过 `tests/jni/run-jni-verification.ps1` 的全部 329 项检查；
- Kotlin 编译、NDK 原生构建、APK 打包、签名与安装全部完成，`libstsync_jni.so` 与 `libc++_shared.so` 同时产出 `arm64-v8a` 与 `x86_64`，APK 约 13.4 MB；
- 真机冷启动成功（约 0.5 秒），进程存活，`System.loadLibrary` 解析成功，启动后前台窗口为本应用，没有系统兼容性提示；
- APK 内六个原生库的 ELF LOAD 段全部按 16 KB 对齐（`p_align` 为 0x4000 且偏移与地址同余），`zipalign -P 16` 校验通过；对齐检查由 `tools/android/check-elf-16kb.py` 完成；
- 设备侧核对使用与 JVM 侧同一批共享样本（样本由 Gradle 以资产目录引用 `tests/fixtures`，未复制文件），322 项检查全部通过，覆盖协议标识与固定限额、帧头往返与拒绝路径、负载校验、12 个协议样本的逐字节往返、64 位精度、规范 JSON 的拒绝路径、判定用例与共识推进；
- 设备侧报告写入应用私有目录，日志标签为 `STSYNC-ONDEVICE`。

## 原生会话验证范围

原生前台节点已完成 Windows—Android 的实际局域网 TLS、双方指纹确认、拒绝、重连、身份持久化、两端撤销、单方配对回执丢失及 NSD 联调。界面提供启停、可复制的完整指纹、配对确认和逐设备撤销；未配对的验证身份可在停止节点后显式清除。私钥保存在 Android Keystore，公开指纹回执保存在应用私有目录；应用备份关闭。节点只声明原生协议能力并处理存活探测，Activity 退出时关闭节点。

共享协议样本共 12 项，JVM 329 项与设备侧 322 项分别通过。Wi-Fi 丢失时节点释放当前会话和待确认请求，保留设备身份及监听；网络恢复后重新认证，实测第一次超时、第二次重试成功。专用脚本提供有界重试并保存每次结果。系统关闭本应用网络访问时监听被拒绝，允许联网后恢复，详见[原生跨端验收记录](../../docs/原生跨端验收记录-2026-10-19.md)。

## 未验证

- 低版本设备（接口 26）上的启动结果；
- `x86_64` 真机与模拟器结果（当前仅构建出该 ABI 的库）；
- 大小写敏感存储、Android 17 局域网运行时授权与不同网络之间的漫游；
- 电脑到手机接收、任务查询、进程异常退出恢复已在真机验证；切网恢复、更多设备、后台保活与运行资料部署待验证；
- 独立宿主、Termux 接入与保活属于后续阶段，未开始。
