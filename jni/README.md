# ST-Sync JNI 边界

本目录把 `core`（命名空间 `stsync::core`）与 `protocol`（命名空间 `stsync::protocol`）暴露给 Java/Kotlin。它只做边界封装：协议版本、限额、能力名、消息/状态/错误名与状态码全部来自公共库，本目录不重复定义，Android/Kotlin 侧也不重复定义。

## 构建入口

构建与验证由 [run-jni-verification.ps1](../tests/jni/run-jni-verification.ps1) 一键完成，脚本头部注释列出全部参数与用法：加载 MSVC 环境、以 `STSYNC_BUILD_JNI=ON` 配置并构建本目录、用 `javac` 编译 `tests/jni/java`、再运行 JVM 验证程序，日志写入 `build/evidence/jni/`。该脚本退出码 0 表示本目录构建成功且全部检查通过；`-SkipBuild` 复用已有产物，`-CheckAndroidWiring` 额外做 Android 原生入口的接线检查（宿主编译器，不是 NDK 构建）。

CMake 目标与链接规则见 [CMakeLists.txt](CMakeLists.txt)，其头部注释给出直接用 CMake 配置与构建的命令形式。

### 参数与解析顺序

| 参数 | 作用 | 解析顺序 |
| --- | --- | --- |
| `STSYNC_BUILD_JNI` | 是否构建本目录，默认关闭 | 由构建入口显式设为 `ON` |
| `STSYNC_JAVA_HOME` | 桌面 JNI 构建使用的 JDK | 该参数 → `JAVA_HOME` 环境变量 → CMake 的 `FindJNI` |
| `ANDROID` | 由 NDK 工具链设置的平台标记 | 为真时不寻找 JVM：`jni.h` 取自 NDK sysroot，不链接 JVM 导入库 |

### 前置条件

桌面构建需要带 `jni.h` 的 JDK 21 与 JVM 导入库（Windows 为 `lib\jvm.lib`）；Android 构建需要 Android NDK 工具链。两者都不引入第三方 C++ 依赖，JSON 与协议实现全部复用 `protocol`。

### 产物

| 平台 | 产物 | 加载方式 |
| --- | --- | --- |
| Windows 桌面（JVM 验证） | `stsync_jni.dll` | `System.load` 绝对路径 |
| Linux 桌面 | `libstsync_jni.so` | `System.load` 绝对路径 |
| Android | `libstsync_jni.so` | 由 `System.loadLibrary` 以 `stsync_jni` 为名加载 |

Android 侧由 [apps/android/app/src/main/cpp/CMakeLists.txt](../apps/android/app/src/main/cpp/CMakeLists.txt) 直接引入本目录，构建与运行步骤见 [apps/android/README.md](../apps/android/README.md)。

## 方法名约定

导出符号为 `Java_stsync_bridge_StsyncBridge_<method>`。两端必须声明同一组静态 native 方法：

| 端 | 声明文件 |
| --- | --- |
| JVM 验证 | [StsyncBridge.java](../tests/jni/java/stsync/bridge/StsyncBridge.java) |
| Android | [StsyncBridge.kt](../apps/android/app/src/main/kotlin/stsync/bridge/StsyncBridge.kt) |

Kotlin 侧用 `object` 加 `@JvmStatic external fun` 生成同名静态方法。

## 错误模型

不抛出异常穿越边界。失败时返回 `null`、`0` 或 `-1`，并把原因写入线程局部错误记录。

| 访问器 | 含义 |
| --- | --- |
| `lastErrorCode` | 桥状态码：1 `null_argument`、2 `invalid_argument`、3 `invalid_utf8`、4 `out_of_memory`、5 `jni_failure`、6 `frame_rejected`、7 `json_rejected`、8 `message_rejected`、9 `internal_error` |
| `lastErrorName` / `lastErrorDetail` | 状态名与说明 |
| `lastErrorCategory` / `lastErrorCategoryName` | 协议错误类别 `ErrorCategory` 及其名称 |
| `lastFrameError` / `lastFrameErrorName` | `FrameError` 数值与名称，如 `too_short`、`bad_magic`、`unknown_message_type` |

`lastError*` 与 `lastFrameError*` 只读不清；其余入口在调用开始时清空记录。`validatePayload` 返回桥状态码本身（0 为通过），帧层原因由 `lastFrameErrorName` 给出。

字符串统一为 UTF-8：Java 字符串经 UTF-16 转换后读写；原生侧出现非法 UTF-8 时返回 `invalid_utf8`，不会交给 `NewStringUTF`。

## 数据约定

### 帧头数组

`decodeHeader` 的返回值与 `validatePayload` 的入参为固定 8 项的数组，顺序为 `headerVersion`、`type`、`flags`、`headerLength`、`streamId`、`sequence`、`payloadLength`、`payloadCrc32`；前四项以 64 位整型承载 16 位字段。

### 判定入参与返回

`judgeItem` 的三组快照各由一个状态码、一个字节数与一个摘要构成：状态码 `0` 未知、`1` 存在、`2` 缺失；摘要为 64 位小写十六进制，可带 `sha256:` 前缀，空串表示没有内容身份。

| 字段 | 类型 | 含义 |
| --- | --- | --- |
| `action` | 字符串 | 同步动作名 |
| `direction` | 字符串 | 生效方向名 |
| `local_change` | 字符串 | 本地相对基线的变更类型名 |
| `remote_change` | 字符串 | 远端相对基线的变更类型名 |
| `reason` | 字符串 | 原因码 |
| `requires_decision` | 布尔 | 是否需要逐项裁决 |
| `merge_available` | 布尔 | 是否具备已验证的合并能力 |
| `retains_both_copies` | 布尔 | 冲突时是否保留双方副本 |

### 共识入参与返回

`applyTaskResult` 的入参与返回是桥内 JSON，仅边界使用，不是协议字段。下列三张表按结构路径给出字段、类型与含义。

`baseline` 入参：

| 路径 | 字段 | 类型 | 含义 |
| --- | --- | --- | --- |
| 根 | `mapping_id` | 字符串 | 映射标识，与结果不一致时整批拒绝 |
| 根 | `device_pair` | 字符串 | 设备对标识，与结果不一致时整批拒绝 |
| 根 | `revision` | 十进制字符串 | 基线修订号 |
| 根 | `entries` | 对象 | 以路径为键的已确认条目 |
| `entries.<path>` | `state` | 字符串 | `present` 或 `deleted`/`absent` |
| `entries.<path>` | `size_bytes` | 十进制字符串 | 内容字节数 |
| `entries.<path>` | `digest` | 字符串 | `sha256:<hex>` 或空 |
| `entries.<path>` | `last_task_id` | 字符串 | 最近确认该条目的任务 |
| `entries.<path>` | `revision` | 十进制字符串 | 条目修订号 |

`result` 入参：

| 路径 | 字段 | 类型 | 含义 |
| --- | --- | --- | --- |
| 根 | `task_id` | 字符串 | 任务标识 |
| 根 | `mapping_id` | 字符串 | 映射标识 |
| 根 | `device_pair` | 字符串 | 设备对标识 |
| 根 | `generation` | 十进制字符串 | 代次 |
| 根 | `items` | 数组 | 逐项结果 |
| `items[]` | `path` | 字符串 | 映射路径，不可为空 |
| `items[]` | `outcome` | 字符串 | `pending`、`received`、`verified`、`deployed`、`linked`、`failed`、`skipped` |
| `items[]` | `state` | 字符串 | `unknown`、`present`、`absent`/`deleted` |
| `items[]` | `size_bytes` | 十进制字符串 | 确认后的内容字节数 |
| `items[]` | `digest` | 字符串 | 确认后的内容摘要，空表示无身份 |
| `items[]` | `detail` | 字符串 | 说明文本 |

返回：

| 路径 | 字段 | 类型 | 含义 |
| --- | --- | --- | --- |
| 根 | `mapping_id` / `device_pair` | 字符串 | 推进后的基线归属 |
| 根 | `revision` | 十进制字符串 | 有推进时加一，否则不变 |
| 根 | `changes` | 数组 | 与 `items` 等长的逐项结论 |
| `changes[]` | `path` | 字符串 | 映射路径 |
| `changes[]` | `outcome` | 字符串 | `unchanged`、`added`、`updated`、`cleared`、`rejected` |
| `changes[]` | `reason` | 字符串 | 未推进原因，如 `not_confirmed:verified`、`missing_content_identity`、`device_pair_mismatch` |
| 根 | `entries` | 对象 | 推进后的基线条目，字段同 `baseline` 入参 |

全部 64 位字段（偏移、长度、字节数、修订号、代次、时间戳）一律用十进制字符串，避免任何 JSON 数字实现丢精度。