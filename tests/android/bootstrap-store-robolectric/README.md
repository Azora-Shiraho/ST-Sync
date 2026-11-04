# 初始化存储的 Robolectric 验证

本工程在云端 JVM 中直接编译生产 BootstrapFiles、BootstrapProtocol、BootstrapImportAdapter、InstanceBootstrapStore、BootstrapReceiveStore 与 InstanceBootstrapReceiver，使用 Robolectric API 34 的 Native SQLite 模式运行。不是 Android 真机或模拟器验收，不修改正式应用工程或发布开关。

## 入口与依赖

独立入口为 tools/android/test-bootstrap-store-robolectric.sh。GRADLE 可指定 Gradle 可执行文件，STSYNC_ROBOLECTRIC_HOME 可指定已准备的 Robolectric 运行库缓存所在用户主目录，其余 JDK、Android SDK 和 Gradle 缓存沿用调用方环境。入口接收 Gradle 参数，已准备全部依赖时可以离线运行；重新验证时应要求重新执行测试，避免将缓存的成功结果当成本轮执行。

固定依赖为 Gradle 8.11.1、Android Gradle Plugin 8.7.3、Kotlin 2.0.21、JUnit 4.13.2、Robolectric 4.14.1 和 kotlinx-coroutines-core 1.7.3。编译 SDK 为 35，测试模拟 API 为 34；云端使用 JDK 21.0.9。Robolectric API 34 的运行库版本为 android-all-instrumented 14-robolectric-10818077-i7，原生运行库通过 Robolectric 固定依赖解析。依赖来自 Google Maven 与 Maven Central。Gradle 离线模式不替代 Robolectric 自己的运行库缓存，需要两者都预先准备。

构建脚本只选择六个所需生产 Kotlin 文件，不导入 Compose、服务或设备操作入口，也不维护生产实现副本。测试 Context 只重定向专用临时文件和数据库位置；SQLiteOpenHelper、SQL 事务和文件操作直接使用生产实现与宿主原生 SQLite。每项测试都断言 RELEASE_ENABLED 仍关闭。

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

## Receiver 与真实 Store 联测

InstanceBootstrapReceiverSqliteTest 在同一 Robolectric 运行环境中，通过 BootstrapReceiveDatabase 将生产 Receiver 连接到生产 SQLite Store。只替换远端传输，不模拟作业、条目、页面、verified 或完成状态。测试使用既有模块内部构造入口注入测试许可，正式 Context 构造入口和 RELEASE_ENABLED 均不修改。

十三项 Receiver 联测覆盖正常文件及零字节文件终结、文件中取消及已排空的迟到块、重建 Receiver 和 SQLiteOpenHelper 后复验完成文件并重传部分文件、持久页重放与页中途 SQL ABORT 后恢复、blob 已移动但 verified 提交失败后的安全重试、完成提交失败后的终结重试、完成检查期间取消与提交后的迟到取消，以及已核验 blob 被篡改后的恢复拒绝。每个测试都核对专用旧源码、旧资料和活动目标标记保持不变。

为了确定性覆盖取消窗口，观察包装器分别在真实事务最后一次取消检查前、检查通过后和 Store.finish 返回后注入取消；它不替换数据库结果，其他操作全部直接委托生产适配器。线程停止通过真实 Store.close 的完成信号确认，重建使用新的 Receiver 与 SQLiteOpenHelper。迟到块以排在其后的可观察状态变更作为 FIFO 屏障，避免未消费事件就提前结束测试。

## 边界

这组测试补充真实 Store 的宿主持久化、SQL 事务，以及 Receiver 与真实 Store 的联动证据。独立 JVM 的更广故障矩阵仍保留；此处虽已连接真实接收状态机与数据库，远端传输仍为 fake，不是 NativeNode/TLS 或双端网络链。关闭并重建 SQLiteOpenHelper 不等于 Android 进程被杀、系统断电或设备重启。尚未覆盖设备文件系统、实际磁盘满/损坏、DocumentsProvider、TLS、安装协调器、宿主服务或实例启用。旧资料断言只证明本次存储与导入副本操作未修改专用旧资料样本。

## 取消与完成的持久边界

组合故障的初始红灯记录证明：先提交 ready_for_import，再尽力改写 cancelled，会在第二次 SQLite 更新失败时产生取消表示与持久导入资格不一致。当前实现改为事务内核验、写入就绪和取消检查，不再在完成成功返回后尽力撤销就绪记录。

最后检查观察到取消时回滚 ready；后续 cancelled 更新再失败时显示 persistence_failed，明确不能确认取消成功，关闭重建后也无法取得导入凭据。最后检查通过且事务提交成功时，以持久完成结果为准，迟到取消不显示取消成功。新增测试分别覆盖检查前、检查后但尚未提交、提交成功后、取消状态写入失败，以及关闭重建后的资格核对。

移除 finish 事务而保留其余新逻辑的独立变异副本，会被“取消检查失败并且取消状态也写入失败”的用例拦下，证明确实依赖数据库回滚，而不是只调整内存或界面文字。当前共23项测试，包括13项 Receiver 联测与10项 Store 测试。

这些证据依赖 SQLite 报告的事务结果及本轮可读取的数据库。真实设备介质故障、COMMIT 结果无法确认、数据库无法读取和断电持久性未被模拟；不能仅凭内存状态承诺已经持久取消，也不把原生SQLite宿主结果当作这些失效模式的通过记录。正式开关继续关闭。

旧实现若已留下缺乏取消历史的 ready_for_import 记录，不能从该状态反推出曾有取消请求；本轮没有对用户数据库做迁移或追认这些记录。生产开关保持关闭，旧验证数据不能据此获得发布资格。

## 完成异常与只读核对

finish 抛异常不能证明事务没有提交。Receiver 使用独立只读数据库连接核对原作业的身份、范围、快照、索引摘要、总量和 verified 标记；已确认完成时保留完成结果，不再降级。已确认未完成时才走中断保存。原连接仍在事务中、独立读取失败或绑定/摘要不符时，显示 completion_unknown，并且不写入猜测的失败或取消状态。核对路径不创建、迁移、删除或修复数据库，也不以原写入连接可见的内容充当已提交证据。

故障注入在真实提交完成后抛异常，模拟“提交已成功但调用返回失败”；它不是对 SQLite 原生 endTransaction 内部或真实介质错误的模拟。另一项注入移走数据库路径，使原连接仍能读到 ready、独立读取却失败，验证状态为未知且没有降级写入。恢复路径后重建仍能看到 ready，测试明确保留这一限制：当前没有持久不确定性隔离日志，不能保证未知结果在重启后仍被单独禁用。生产功能继续关闭，这不是完整 fail-closed 的证明。
