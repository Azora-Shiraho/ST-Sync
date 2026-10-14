# ST-Sync Android 应用（P0 骨架）

最小 Gradle/Compose 工程：一个 Activity 通过 JNI 读取公共核心的协议版本并在界面显示，用于确认 Android 端接入的是同一份 `core`、`protocol` 与 `jni` 源码。本目录只交付源码与构建配置。

## 结构

| 路径 | 作用 |
| --- | --- |
| `settings.gradle.kts`、`build.gradle.kts` | 仓库与插件配置，版本集中在 `gradle/libs.versions.toml` |
| `gradle.properties` | JDK 21 工具链、AndroidX、并行与缓存开关；应用字节码目标为 JVM 17 |
| `app/build.gradle.kts` | 应用模块、Compose、`externalNativeBuild` 指向 `app/src/main/cpp` |
| `app/src/main/AndroidManifest.xml` | 启动 Activity |
| `app/src/main/kotlin/stsync/bridge/StsyncBridge.kt` | JNI 声明（`object` 加 `@JvmStatic external fun`，与 JVM 验证程序同名同签名） |
| `app/src/main/kotlin/stsync/android/MainActivity.kt` | Compose 壳，显示协议版本、构建信息与能力数量 |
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

## 本机验证状态

本机（JDK 21、MSVC、无 Android SDK/NDK/kotlinc/Gradle）已实际验证：

- 同一份 `jni/src/stsync_jni.cpp` 在 JVM 上构建成功，并通过 `tests/jni/run-jni-verification.ps1` 的全部 309 项检查；
- `app/src/main/cpp/CMakeLists.txt` 的仓库根解析与 `core`/`protocol`/`jni` 子目录接线，用宿主编译器配置并链接成功，记录在 `build/evidence/jni/android-cmake-wiring.log`，属于接线检查而非 NDK 构建；
- `build-debug.ps1` 的三条前置条件分支（缺 SDK、缺 wrapper、仅 PATH 上的 JDK）均返回退出码 2 与明确提示。

## 未验证

本机缺少 Android 工具链，以下项目未验证，不得据此声称已构建或真机通过：

- Gradle/AGP/Kotlin/Compose 插件解析与依赖下载；
- Kotlin 源码编译，以及 `@JvmStatic external` 生成的 JNI 符号与 C++ 导出名一一对应；
- NDK 工具链下的 `libstsync_jni.so` 构建、`ANDROID_STL=c++_shared` 链接与 ABI（`arm64-v8a`、`x86_64`）产物；
- `System.loadLibrary` 在设备上的解析、`MainActivity` 界面显示与进程启动；
- APK 打包、签名、安装与真机运行。