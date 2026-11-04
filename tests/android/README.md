# Android 安装恢复的主机验证

`tools/android/test-setup-host.sh` 在隔离临时目录执行源码切换回归，不需要 Android SDK、设备或用户实例。入口使用与工程相同的 Kotlin 2.0.21 编译器和标准库；通过脚本说明的环境变量提供编译器及其官方 Maven 依赖。

覆盖安装及恢复版本时写入切换日志后、旧源码移走后、新源码启用后的中断，以及无旧实例的首次安装；每个状态重复恢复两次，核对旧源码、已下载的新源码、独立用户资料和路径边界，同时验证未核验的更新提交被拒绝、存在待恢复日志时禁止启动。该测试只验证文件系统恢复函数，不替代 Android 的持久任务、网络取消、宿主进程、npm 本机依赖、实际 APK 构建和真机验收。

轻量及随包 APK 的源码材料清单验证位于 `tests/packaging/test_android_materials.py`，覆盖清单与实际 APK 内容不一致、摘要不匹配以及 npm 保留。发布脚本仍需要完整第三方材料、实际候选 APK 身份与对应应用源码提交。

大实例初始化的主机测试入口为 `tests/android/run_bootstrap_tests.py`，通过 `STSYNC_KOTLIN_TEST_CLASSPATH` 提供 Kotlin 标准库、Android API 与协程库。它编译真实接收及 NativeNode 接线，并在 64 MiB Java 堆中运行路径、摘要、公共协议样本与 5000/100000 条目有界页测试。它不执行 Android SQLite、TLS 或 APK/真机测试。实现和发布闸门见 [初始化接收实现与验证](../../docs/android/初始化接收实现与验证.md)。

如提供 `STSYNC_JNI_LIBRARY_DIR`，同一入口还会加载实际原生桥接库，通过 Kotlin 的 `normalizeControlMessage` 对共享 bootstrap/messages 样本逐一检查扩展对象及任务身份保留；未提供时明确报告该步骤未运行。

初始化脚本还编译 InstanceSetup 的 computer_bootstrap 接线并测试真实任务编解码及导入适配器的文件安全行为。适配器的来源使用测试替身，宿主服务只提供编译期类型替身；不据此宣称 SQLite、npm 或 Android 服务经过运行验证。Data、DATA 首段投影保留下级原始文件名的规则由实际生产 helper 测试。

SAF 严格枚举回归入口为 `tools/android/test-setup-saf.sh`，使用同一 `STSYNC_KOTLIN_TEST_CLASSPATH` 和可选 `KOTLINC`。测试调用真实枚举与候选扫描 helper，通过 Android MatrixCursor 替身覆盖空查询、无效行、重复名称或文档、提供者加载与错误、游标中途失败、提前结束与关闭、取消，以及扫描深度、目录数量和单目录条目上限；扫描默认 8 层与 20000 目录的边界也执行。选择状态 helper 另覆盖新旧扫描结果交错、失败、同 URI 重选、取消、关闭和过期确认。旧 SAF 暂存缺失核验版本时拒绝复用的门槛由 helper 测试，字段默认值与往返另纳入初始化脚本；独立临时目录核对新尝试不会覆盖或删除来源、旧暂存和上次部分内容。该入口不运行 Compose、ContentResolver、真实 DocumentsProvider、Android AtomicFile 持久写入、npm、安装切换或设备测试，不能据此宣称大规模 SAF 导入完成。
