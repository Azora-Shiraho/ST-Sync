# 初始化存储的 Robolectric 验证

本工程在云端 JVM 中直接编译生产 BootstrapFiles、BootstrapProtocol、BootstrapImportAdapter 与 InstanceBootstrapStore，使用 Robolectric API 34 的 Native SQLite 模式运行。不是 Android 真机或模拟器验收，不修改正式应用工程或发布开关。

## 入口与依赖

独立入口为 tools/android/test-bootstrap-store-robolectric.sh。GRADLE 可指定 Gradle 可执行文件，STSYNC_ROBOLECTRIC_HOME 可指定已准备的 Robolectric 运行库缓存所在用户主目录，其余 JDK、Android SDK 和 Gradle 缓存沿用调用方环境。入口接收 Gradle 参数，已准备全部依赖时可以离线运行；重新验证时应要求重新执行测试，避免将缓存的成功结果当成本轮执行。

固定依赖为 Gradle 8.11.1、Android Gradle Plugin 8.7.3、Kotlin 2.0.21、JUnit 4.13.2 和 Robolectric 4.14.1。编译 SDK 为 35，测试模拟 API 为 34；云端使用 JDK 21.0.9。Robolectric API 34 的运行库版本为 android-all-instrumented 14-robolectric-10818077-i7，原生运行库通过 Robolectric 固定依赖解析。依赖来自 Google Maven 与 Maven Central。Gradle 离线模式不替代 Robolectric 自己的运行库缓存，需要两者都预先准备。

构建脚本只选择四个所需生产 Kotlin 文件，不导入 Compose、服务或设备操作入口，也不维护生产实现副本。测试 Context 只重定向专用临时文件和数据库位置；SQLiteOpenHelper、SQL 事务和文件操作直接使用生产实现与宿主原生 SQLite。每项测试都断言 RELEASE_ENABLED 仍关闭。

## 覆盖

- 作业、页面、条目、verified 标记与 blob 在关闭并重建 Store 后保持一致，检查真实 SQLite 文件头和完整性。
- 部分文件与中断状态重开后仍不具备导入资格。
- 持久化页面的相同重放幂等，变更重放和跳页拒绝，之后正常下一页可继续。
- SQLite 触发器在页面第二个条目插入时抛出指定 ABORT，核对 jobs、entries、paths、pages 全部回滚；重建 Store 并解除故障后可重试。
- 尾页索引摘要不符及跨页目录大小写碰撞均回滚，路径占用不影响正确重试。
- verified 与 ready_for_import 更新发生指定 SQLite ABORT 后，重开仍不具备导入资格；解除故障后可完成。
- 完成作业重开后可生成全新独立源码和资料副本，已有目标拒绝覆盖。
- 导入时取消或已核验 blob 被篡改时拒绝验证，模拟旧源码与旧资料保持不变。

失败注入检查具体异常类型或错误说明，不只检查“发生任意异常”；事务失败后同时核对数据库内容和正向重试。

## 边界

这组测试补充真实 Store 的宿主持久化与 SQL 事务证据，不替代之前 Receiver 的 fake transport 故障矩阵，也没有把两者合成真实网络链。关闭并重建 SQLiteOpenHelper 不等于 Android 进程被杀、系统断电或设备重启。尚未覆盖设备文件系统、实际磁盘满/损坏、DocumentsProvider、TLS、安装协调器、宿主服务或实例启用。旧资料断言只证明本次存储与导入副本操作未修改专用旧资料样本。
