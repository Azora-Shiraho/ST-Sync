# Android 安装恢复的主机验证

`tools/android/test-setup-host.sh` 在隔离临时目录执行源码切换回归，不需要 Android SDK、设备或用户实例。入口使用与工程相同的 Kotlin 2.0.21 编译器和标准库；通过脚本说明的环境变量提供编译器及其官方 Maven 依赖。

覆盖安装及恢复版本时写入切换日志后、旧源码移走后、新源码启用后的中断，以及无旧实例的首次安装；每个状态重复恢复两次，核对旧源码、已下载的新源码、独立用户资料和路径边界，同时验证未核验的更新提交被拒绝、存在待恢复日志时禁止启动。该测试只验证文件系统恢复函数，不替代 Android 的持久任务、网络取消、宿主进程、npm 本机依赖、实际 APK 构建和真机验收。

轻量及随包 APK 的源码材料清单验证位于 `tests/packaging/test_android_materials.py`，覆盖清单与实际 APK 内容不一致、摘要不匹配以及 npm 保留。发布脚本仍需要完整第三方材料、实际候选 APK 身份与对应应用源码提交。

大实例初始化的主机测试入口为 `tests/android/run_bootstrap_tests.py`，通过 `STSYNC_KOTLIN_TEST_CLASSPATH` 提供 Kotlin 标准库、Android API 与协程库。它编译真实接收及 NativeNode 接线，并在 64 MiB Java 堆中运行路径、摘要、公共协议样本与 5000/100000 条目有界页测试。它不执行 Android SQLite、TLS 或 APK/真机测试。实现和发布闸门见 [初始化接收实现与验证](..\..\apps\android\docs\初始化接收实现与验证.md)。

如提供 `STSYNC_JNI_LIBRARY_DIR`，同一入口还会加载实际原生桥接库，通过 Kotlin 的 `normalizeControlMessage` 对共享 bootstrap/messages 样本逐一检查扩展对象及任务身份保留；未提供时明确报告该步骤未运行。

初始化脚本还编译 InstanceSetup 的 computer_bootstrap 接线并测试真实任务编解码及导入适配器的文件安全行为。适配器的来源使用测试替身，宿主服务只提供编译期类型替身；不据此宣称 SQLite、npm 或 Android 服务经过运行验证。Data、DATA 首段投影保留下级原始文件名的规则由实际生产 helper 测试。

SAF 严格枚举回归入口为 `tools/android/test-setup-saf.sh`，使用同一 `STSYNC_KOTLIN_TEST_CLASSPATH` 和可选 `KOTLINC`。测试调用真实枚举与候选扫描 helper，通过 Android MatrixCursor 替身覆盖空查询、无效行、重复名称或文档、提供者加载与错误、游标中途失败、提前结束与关闭、取消，以及扫描深度、目录数量和单目录条目上限；扫描默认 8 层与 20000 目录的边界也执行。选择状态 helper 另覆盖新旧扫描结果交错、失败、同 URI 重选、取消、关闭和过期确认。旧 SAF 暂存缺失核验版本时拒绝复用的门槛由 helper 测试，字段默认值与往返另纳入初始化脚本；独立临时目录核对新尝试不会覆盖或删除来源、旧暂存和上次部分内容。该入口不运行 Compose、ContentResolver、真实 DocumentsProvider、Android AtomicFile 持久写入、npm、安装切换或设备测试，不能据此宣称大规模 SAF 导入完成。

同一入口执行 SetupSafRecoveryTest：元数据替身覆盖已知、未知、缺失与无效长度，流替身覆盖不足、超长、无进展、异常和取消；文件测试覆盖旧 SAF 暂存被拒绝后，显式调用既有回滚 helper 恢复五种切换布局并保持原资料与未核验副本。未知长度允许导入不表示截断可判定，自报长度也不能证明内容一致快照。测试不执行 Android 恢复协调器、AtomicFile 日志或宿主停止，不得将 helper 与静态接线通过表述为持久任务端到端恢复已经验收。

SetupTaskRetentionTest 覆盖 128 条边界、实际时间排序、待恢复日志和本次变更任务固定保留、成功状态不被误判为回滚、缺失关联任务或未知状态拒绝、未提交日志及历史备份布局，并逐步注入日志清理中断或删除失败，确认重试保持成功版本、回滚幂等与源文件保留。初始化脚本另运行真实 SetupTaskStore 的读取与写入前拒绝路径，核对损坏历史、重复标识、覆盖待恢复任务与缺失关联任务时原文件保持不变；不调用 Android AtomicFile 的成功写入。SAF 核验标记为版本 2，版本 0 与只包含严格枚举的版本 1 均需新任务重选，不通过字段迁移自动升级。

BootstrapReceiverTest 在同一初始化入口中运行真实接收状态机，独立快速入口为 tools/android/test-bootstrap-receiver.sh（STSYNC_RECEIVER_TEST_REPEATS 可重复执行竞态矩阵），注入内存元数据存储与可失败传输，执行真实暂存文件写入、摘要和恢复复验。覆盖重复/乱序、身份错配、取消和队列满竞态、接收器重建、传输与保存失败，以及不发布导入就绪和旧资料保持。页重放规则由内存替身模拟，重建后复用的是替身元数据，不是 Android SQLite 或进程持久化；不覆盖 DocumentsProvider、TLS、安装协调器或实际启用。生产开关保持关闭，测试仅通过模块内部构造边界启用隔离接收器。恢复闸门用存在作业与零查找探针验证，迟到块用 FIFO 后置屏障确认已消费后再核对原文件。

## Android API 下的安装任务存储与恢复

`tools/android/test-setup-storage.sh` 使用工程的 Android SDK 35、JDK 21 与 Gradle 8.11.1，运行 Robolectric 4.14.1 的 API 34 测试。通过 `GRADLE` 指定可执行文件，额外 Gradle 参数由脚本转发。首次执行需解析固定测试依赖和对应 Android 运行库；缓存完备后可离线复跑。

SetupStorageRecoveryTest 调用未修改的生产 SetupTaskStore、AndroidSetupManager、RuntimeStore 和 RuntimeLease，在测试专用 Context 的临时目录中执行实际 Android AtomicFile 提交、未提交写入、备份恢复与对象重建读取。覆盖 128 条保留边界、全部待恢复任务固定保留、恢复任务创建、成功事务保留、五种中断布局回滚、首次安装回滚、缺失或未知关联状态拒绝，以及多 Store 对象并发写入。回滚后旧版本任务仍能重选，未经 v2 核验的旧暂存不会自动采用；来源、用户资料与新暂存内容逐项核对。测试禁止启动或绑定宿主服务。

这类检查实际执行磁盘文件和 Android API，但重建的是同一主机测试进程中的 Store/Manager 对象。未提交现场与中断布局由测试明确构造，不代表真实 Android 进程终止、断电或设备文件系统持久性已经验收；也不覆盖 DocumentsProvider、SAF 流、Compose、真实宿主停止、JNI、APK 运行或大规模导入。既有 helper 测试和本节的 Android API 测试应分别报告，发布能力闸门保持不变。


## 首次设置分步界面

`tools/android/test-first-setup-ui.sh` 运行独立的真实 Compose/Robolectric 工程，覆盖分步来源、显式确认、状态恢复、Activity 重建、取消、无障碍语义与主机渲染。工程直接编译生产界面及选择状态 helper，业务回调使用固定测试状态，不执行网络安装、真实文件提供者或用户实例。具体范围见 [首次设置主机验证](first-setup-robolectric/README.md) 与 [分步验证记录](..\..\apps\android\docs\Android首次设置分步验证.md)。

EmbeddedSetupRecoveryPageTest 在应用自身的 Robolectric 测试中运行真实 EmbeddedSettingsPage、AndroidSetupManager 和 SetupTaskStore，使用隔离 Context 与 ActivityResultRegistry。故障注入仅替换实例观察与系统权限边界，验证启动核对失败不能被普通轮询覆盖、显式安全重试、历史入口门槛和 SAF 持久授权失败/撤权。用户文件、原记录与偏好逐项核对；不会启动真实服务、网络或 DocumentsProvider。

## Beta 原生文件接收中断恢复

`tools/android/test-native-receive-recovery.py` 在专用证据目录编译完整 NativeInbox、NativePush 和 StsyncBridge，运行十七项真实目录与独立 JVM 异常退出回归，并复跑已有错误说明、选择规则与操作状态检查。通过 KOTLINC、STSYNC_KOTLIN_TEST_CLASSPATH 和 STSYNC_JNI_LIBRARY_DIR 提供 Kotlin 编译器、标准库、可执行 Android API 类库、协程库及实际公共 JNI 库；固定云端依赖的版本、来源和摘要见 native-receive-host/dependencies.json。

测试替换设备 Context、对端消息传输和仅用于清单的 Android AtomicFile；接收内容、任务 JSON 持久化、恢复与摘要计算均执行生产实现，路径验证调用实际 JNI。部分文件以原任务从零重试，不实现字节偏移续传。包含非特权 POSIX 读取故障，进程直接退出不代表整机掉电或真机验收。覆盖范围、先红后绿与证据位置见 [Beta 接收中断恢复验证](..\..\docs\archive\evidence\验收证据\2026-11-11-Beta接收中断恢复.md)。
