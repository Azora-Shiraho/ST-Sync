# ST-Sync Android 应用

## 固定候选源码资产

Android 准备流程现打包固定 SillyTavern 上游的二十一份完整状态接续候选补丁输出、原始资格标记，以及对应输入、补丁与 AGPL 许可附件。第十八份修复默认浏览器入口的循环导入求值次序；第十九份接入离线 scoped-drain 已启用时的信号退出排空；第二十份将离线模式的真实发送按钮接入受审普通生成入口，普通模式仍保留既有路径；第二十一份为显式隔离父进程 IPC 接线，不开放网络发起命令接口。资产更新本身不设置该运行开关，不使默认模式拥有九域排空或完整状态接续资格。生产构建缺少任一候选资产或摘要不匹配时失败，不能退回普通上游资产。

官方在线安装及显式更新先核验固定上游归档和锁文件，再在隔离暂存目录核验三十三个输入并落入六十九个固定输出；可选离线组件使用相同步骤。恢复复用、激活前及实际运行服务启动前重新校验候选输出。候选与普通上游使用不同的本地源码基线名称，显式更新仍保留既有确认与恢复点。旧的官方来源普通上游实例不被自动改写，启动时提示显式更新；恢复旧实例仍保留原源码和资料，但不绕过启动校验。导入的其他目录不因此取得候选或可信来源资格。

这些资产保持原来的离线候选资格：production_enabled 为 false，partial_tree 为 true，生产初始化门继续关闭，不设置离线验证专用运行开关。包内候选字节及编译通过不代表完整状态接续、可信来源封存或跨端初始化已通过联合验收，也不代表旧实例的用户资料已迁移。

准备入口为 tools/android/prepare-embedded-runtime.ps1；新增候选准备器需要 Python 3 与 GNU patch。源码资产附有固定原始输入、全部补丁和许可；发布时仍须另外提供与 APK 对应的完整 ST-Sync 源码及上游来源材料。负测入口为 tools/android/test-continuity-assets.py，Android 单测 CandidateRuntimeAssetsTest 覆盖实际候选资产、旧普通上游拒绝、复用、链接及摘要篡改，不替代真机安装和运行验收。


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

工具链为 JDK 21、SDK 平台 35、构建工具 35.0.0、NDK 27.0.12077973、SDK CMake 3.22.1 与 Gradle 8.11.1，真机为小米 Redmi 23049RAD8C（Android 16、接口 36、arm64-v8a、4 KB 页）。当前状态：

- JVM JNI 核对的 375 项检查通过；Android Debug、Layout QA 与 Release 均完成 Kotlin、NDK 和 APK 构建；
- Release APK 包含 `arm64-v8a` 与 `x86_64`，原生库通过 `tools/android/check-elf-16kb.py` 的 16 KB ELF 对齐检查；当前候选 APK 未签名，尚不能安装为发布版本；
- Redmi arm64 设备上的 Layout QA 通过插件角色卡、聊天、设置与独立文件固定样本部署，群组/成员/群聊部署及缺失引用待处理检查；内置 SillyTavern 1.19.0 官方 API 实际加载插件角色卡、设置、群组与群聊。Termux 与 Termux:X11 保持安装，QA 使用独立应用包和应用私有数据；
- 短时熄屏后应用进程 PID 保持不变，唤醒后设备状态正常；此项属于当前设备的一次短时检查；
- 设备侧基础共享样本检查与运行报告仍由 Layout QA 包执行，报告保存在该包的应用私有目录。

## 原生会话验证范围

原生前台节点已完成 Windows—Android 的实际局域网 TLS、双方指纹确认、拒绝、重连、身份持久化、两端撤销、单方配对回执丢失及 NSD 联调。界面提供启停、可复制的完整指纹、配对确认和逐设备撤销；未配对的验证身份可在停止节点后显式清除。私钥保存在 Android Keystore，公开指纹回执保存在应用私有目录；应用备份关闭。节点只声明原生协议能力并处理存活探测，Activity 退出时关闭节点。

原生会话历史结果中，Windows—Android 的实际局域网 TLS、双方指纹确认、拒绝、重连、身份持久化、撤销及 NSD 已完成联调。该记录与本轮 ADB 设备本地回环检查分开；本轮未重新验证真实局域网。详见[原生跨端验收记录](..\..\docs\archive\evidence\legacy-2026-10\原生跨端验收记录-2026-10-19.md)。

## 未验证

- 低版本设备（接口 26）上的启动结果；
- `x86_64` 真机结果（仅有此前 AVD 与 APK 构建范围）；
- 大小写敏感存储、Android 17 局域网运行时授权与不同网络之间的漫游；
- Windows/Android 设置和群组资料的双端接续；
- Release 签名、候选 APK 安装/升级、任务迁移及升级后资料保留；
- 插件业务迁移、数据库和浏览器专属数据；后台保活与扩展设备矩阵。
