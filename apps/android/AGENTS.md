# Android 模块代理规则

本文件适用于 `apps/android` 及子目录，继承仓库根目录 [AGENTS.md](../../AGENTS.md)。

## 必读路由

| 任务 | 必读 |
| --- | --- |
| 了解工程结构、构建参数与真机验证范围 | [README.md](README.md) |
| 修改宿主、权限、存储或界面设计 | [Android 端技术设计](docs/Android端技术设计.md) |
| 核对交付顺序、阶段门槛与设备矩阵 | [Android 端实施计划](docs/Android端实施计划.md) |
| 核对工具链、运行库与源码核验依据 | [Android 端调研依据](docs/Android端调研依据.md)、[构建与验证环境](../../docs/构建与验证环境.md) |
| 修改 JNI 导出符号或原生桥接 | [JNI 边界](../../jni/README.md) |

## 局部约束

- 公共同步判定与协议解析只经由 `jni` 与 `StsyncBridge` 调用 `core` 与 `protocol`，不得在 Kotlin 层复制判定或帧解析逻辑。
- Android 构建固定使用 JDK 21、NDK r27（`27.0.12077973`）与 `gradle/libs.versions.toml` 中声明的版本；不提交 `local.properties`。
- 所有原生库（`arm64-v8a`、`x86_64`）必须保持 16 KB ELF LOAD 段对齐，改动原生构建或依赖后须通过 `tools/android/check-elf-16kb.py` 与 `zipalign -P 16` 检查。
- 内置宿主为默认运行路径，Termux 保留为可选宿主；隔离验证使用独立包名的 QA 变体，不触碰用户现有 Termux 环境与资料。
- Release 签名密钥与 DPAPI 加密口令不写入仓库、构建日志或提交记录。
