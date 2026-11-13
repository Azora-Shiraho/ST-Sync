# 初始化存储的 Robolectric 验证

本工程在云端 JVM 中直接编译生产 BootstrapFiles、BootstrapProtocol、BootstrapImportAdapter、InstanceBootstrapStore、BootstrapAuthority、BootstrapReceiveStore 与 InstanceBootstrapReceiver，使用 Robolectric API 34 的 Native SQLite 模式运行。不是 Android 真机或模拟器验收，不修改正式应用工程或发布开关。

## 入口与依赖

独立入口为 tools/android/test-bootstrap-store-robolectric.sh。GRADLE 可指定 Gradle 可执行文件，STSYNC_ROBOLECTRIC_HOME 可指定已准备的 Robolectric 运行库缓存所在用户主目录，其余 JDK、Android SDK 和 Gradle 缓存沿用调用方环境。入口接收 Gradle 参数，已准备全部依赖时可以离线运行；重新验证时应要求重新执行测试，避免将缓存的成功结果当成本轮执行。

固定依赖为 Gradle 8.11.1、Android Gradle Plugin 8.7.3、Kotlin 2.0.21、JUnit 4.13.2、Robolectric 4.14.1 和 kotlinx-coroutines-core 1.7.3。编译 SDK 为 35，测试模拟 API 为 34；云端使用 JDK 21.0.9。Robolectric API 34 的运行库版本为 android-all-instrumented 14-robolectric-10818077-i7，原生运行库通过 Robolectric 固定依赖解析。依赖来自 Google Maven 与 Maven Central。Gradle 离线模式不替代 Robolectric 自己的运行库缓存，需要两者都预先准备。

构建脚本明确选择初始化相关类、NativeNode 及其必要依赖，共十六个生产 Kotlin 文件和一个 Java 类型，不导入 Compose 或启动设备服务，也不维护生产实现副本。测试 Context 只重定向专用临时文件和数据库位置；SQLiteOpenHelper、SQL 事务和文件操作直接使用生产实现与宿主原生 SQLite。每项测试都断言 RELEASE_ENABLED 仍关闭。

## 覆盖

InstanceBootstrapStoreTest 覆盖作业、页面、verified 与 blob 的磁盘持久化，真实 SQLite 文件头与完整性，分页重放、乱序及跨页路径冲突，页中途和尾页摘要失败的事务回滚，verified 和完成候选写入失败，以及独立源码、资料复制与篡改/取消拒绝。

InstanceBootstrapReceiverSqliteTest 将真实 Receiver 与 BootstrapReceiveDatabase、真实 Store 接通，只替换传输。覆盖正常与零字节文件、取消及确定性排空后的迟到块、重新认证及重建恢复、verified 失败后复用已完成 blob、分页与完成事务失败、最后取消检查的前后边界、取消状态保存失败、T1/T2 提交成功但调用返回失败，以及独立读取不可用。T2 插入许可后 ready 更新失败时，两者同时回滚。线程关闭既等待真实 Store.close 信号，也等待 Receiver 工作线程退出，避免关闭信号先于所有权释放造成竞态。

BootstrapPermitTest 覆盖全部五个导出/验证入口的默认拒绝、候选跨 Store 与重建、真实 v1 ready 数据库迁移、许可 INSERT ABORT、许可版本/attempt/binding/缺失，逐项作业绑定损坏及跨作业复制许可、两个 Store 竞争完成尝试，以及真实 BootstrapImportAdapter 已有 prepared.json 时仍拒绝无许可来源。拒绝用例使用完整可验证副本，并有正常授权后的正向复制，避免缺少测试数据造成假阳性。

未提交视图测试在原 Store 的真实 writer 上使用 WAL 与非独占事务，明确断言 writer 看见 ready 与有效许可，独立连接仍看见 pending 与无许可；原 Store 及另一个 Store 的所有导出必须拒绝。没有替换 SQLite 或模拟数据库返回。

## 持久许可与取消

T1 只提交 completion_pending 与本次完成 UUID，不创建许可。T2 必须先独立确认 T1，再在独立写事务中重验身份、索引、总量与 verified，绑定许可和 ready 一起提交。全部导出依赖独立已提交视图中的有效许可；原 writer 的可见数据不能作为授权依据。v1 ready 缺少许可默认拒绝，升级不会自动追认。

T1 最后检查观察到取消则回滚；后续取消保存失败仍不能报告持久取消成功。T1 最后检查通过且提交成功后，迟到取消不能降级完成候选。候选和获许可作业的元数据被冻结，不能直接 resume 或重用 jobId。候选恢复仅有模块内部协调器，没有面向用户入口，启动也不会自动补许可。

T1 结果 UNKNOWN 时不会进入 T2，重建后依旧无许可。T2 自己提交成功但回执未知时，恢复读取后可能存在合法许可，这不等于完成事实未知。测试分别记录这两个结果，不能将“所有异常永久禁止导入”作为本实现的保证。

## 故障注入与范围

触发器注入测试使用真实 SQL ABORT 并核对异常消息、事务回滚和解除故障后的正向重试。返回异常注入发生在实际 Store.finish 或 authorize 提交成功之后，不是 SQLite 原生 endTransaction 内部故障。移走数据库路径使已打开 writer 仍能读取原 inode、独立路径读取失败；恢复路径后重建对象核对持久资格。

这是云端 Native SQLite 与实际文件操作的主机验证，不是真机、模拟器、Android 杀进程或断电验收。仍未验证真实 COMMIT/ROLLBACK 内部 I/O 故障、磁盘满与任意介质损坏、设备文件系统、DocumentsProvider、TLS、Android 服务和完整安装启用。冻结不撤销已有文件句柄，也不抵御同 UID 恶意文件系统竞争。文件字节交接继续逐项核验，数据库许可不是跨 SQLite/文件系统原子事务的证明。

生产 RELEASE_ENABLED、NativeNode 能力和安装入口闸门保持关闭。

## 保留型打开验证

BootstrapPreservingReadTest 覆盖摘要读取时的缺失、旧版、损坏、无效许可和未提交 WAL 视图。BootstrapStoreOpenTest 覆盖写入口对损坏头、损坏数据页、非数据库、零版本与未知版本、孤立旁文件的拒绝，合法 v1 迁移及并发首次打开，并以真实 SQLite DDL 命名冲突验证迁移失败回滚。损坏样本先断言原库和旁文件字节，再断言拒绝，避免默认 handler 已经删库却只因后续异常而通过。随机旁文件仅证明这些样本未被删除，不能作为热日志恢复证据。

全部打开路径使用抛错型非删除 handler。已有数据库写连接不带 CREATE_IF_NECESSARY，只有明确缺失且没有恢复旁文件的新库才由 helper 创建。文件属性或 native open 入口失败同样停用缓存 writer，恢复路径和 close 不会重置拒绝状态；新 Store 的正向创建与核对单独验证。Receiver 的未知完成结果用例不再允许通过旧 inode 读取作业，只在重建 Store 后核对持久状态。原许可事务与导出条件不变。只读 quick_check 是结构筛查，不检查全部 UNIQUE 与表索引对应关系；WAL 的共享内存 bookkeeping 和原生日志管理仍有边界。损坏样本、关闭重开和并发线程不是设备进程崩溃或掉电证明，功能继续关闭。

## 本地授权交错验证

BootstrapAuthorityReceiverTest 使用生产 Receiver、BootstrapAuthority、真实 Store 和私有文件，仅替换 transport 并在真实事务返回边界设置闸门。覆盖 T1 后取消、断开、能力失效和替换连接先到时无许可，T2 先提交时另一线程实际阻塞于授权 monitor，以及独立许可读回仍处于同一屏障。候选无许可时检查数据库许可行数、全部 blob、独立 Store 和重建后的导出拒绝。

其余场景核对旧代次的控制消息、文件块、能力报告和清理不改变新任务，同连接重试拒绝与重新连接后的正向恢复，排队 start/resume 被取消，满数据队列仍关闭活跃流，以及合并的连接替换后立即断开、能力失效后立即恢复。事件消费使用有时限的 FIFO 屏障，锁证据通过宿主 JVM 的线程 monitor 所有者核验，不用延时猜测。

NativeBootstrapLifecycleTest 另用反射注入已构造会话状态与 fake socket，直接执行真实 Session.close、NativeNode.close 与 revoke。它验证阻塞 flush 前已同步失效、T2 独立读回期间关闭等待、满数据队列不能阻塞关闭套接字；不调用 start、authenticate 或 loop，不建立 TLS、发现设备或发起 JNI 操作。默认创建的 Receiver 和测试 NativePush 线程均关闭并等待退出。原生握手、真实设备撤销、跨进程与远端撤销传播顺序仍未验收。每个认证会话仅一次初始化尝试的限制保留，生产功能继续关闭。


## 内部候选恢复验证

BootstrapRecoveryStoreTest 的 36 项测试使用真实 Native SQLite 与私有文件核对保留式候选检查、原尝试与许可、严格字段类型、路径和页索引、逐文件摘要、缺失与旧版拒绝、文件篡改与链接。额外注入数据库 close 之前或之后抛错，并用真实引用计数验证 close 正常返回而连接仍打开的边界；关闭未知永久保留，已尝试的自有引用不重复 close，也不以借用者稍后释放来确认所有权可移交。包括 helper 创建 writer 的单次关闭与重新打开、helper 调用未返回句柄的保守拒绝；原生 openDatabase 自身未返回句柄时的内部清理仍依赖平台 API 契约。

BootstrapCandidateRecoveryTest 将实际 Receiver、BootstrapRecoveryCoordinator、授权屏障与真实 Store 接通，只替换传输和边界故障。28 个测试方法循环展开绑定和并发场景：原快照/attempt 成功恢复、已存在许可仅观察、关闭开关及无确认先于查询拒绝、全部回执绑定与顺序、文件/元数据篡改、ready 与 complete 间再次散列、取消/断开/能力丢失/代次替换与核验/T2 的交错、实际 SQL 触发器回滚、提交或读回返回丢失、关闭未知、原 Store 永久退休、两个 Receiver 作业争用、旧代次输入与同连接重试拒绝。检查真实数据库行、原有源码/资料/活动标记和重建后的导出拒绝，用锁闸门与 awaitIdle/awaitStopped 确定事件已处理。

T2 提交成功但读回未知时，数据库仍可能已有合法许可，测试明确核对这个结果，不宣称任何异常都会永久禁止导入。进程内所有权可阻止另一 Receiver 接管未知旧句柄，但不是跨进程或外部 writer 防护。远端撤销的传播窗口、进程死亡、掉电、原生 SQLite COMMIT 内部 I/O 错误、真实 TLS 和设备/Provider 验收依旧未覆盖。该协调器没有 UI 接线，不修改发布开关。

只读 blob 流的关闭异常按核验失败退出本次恢复，不进入永久写者隔离；本轮没有该流关闭失败的专项故障注入，不能把数据库引用计数或原接收写流测试扩展为所有文件句柄关闭已验收。

## 显式跨语言私有快照往返

DesktopBootstrapRoundTripTest 只由显式的 stsync.bootstrap.desktopRoundTrip=true Gradle 属性选中，普通测试任务排除此类，不能将普通套件通过称为跨语言往返通过。tools/android/test-desktop-bootstrap-roundtrip.sh 是专用入口；STSYNC_BOOTSTRAP_FIXTURE 必须指向同一隔离测试树构建的 stsync_bootstrap_fixture 绝对可执行路径。入口把路径传为 stsync.bootstrap.fixtureExecutable Gradle 属性，再交给测试 JVM。显式选中但路径缺失、相对、不可执行或运行失败均直接失败，不跳过，不使用预制 Kotlin 数据替代。专用入口要求重新执行任务；直接使用显式属性时也不复用测试成功缓存。具体调用保留在该脚本中，JDK、Android SDK、Gradle、Robolectric 缓存与上一入口相同，桌面动态库必须在子进程可见的运行库路径中。

测试把真实 Receiver 发出的 prepare 和作业 UUID 交给 C++ 程序，程序只在本测试新建输出目录内生成自有合成酒馆，调用实际 NativeBootstrapSource 创建私有快照。ready、分页、complete 使用 C++ 实际协议编码结果；文件来自实际 open_snapshot 字节。替代层仅为传输：按真实接收器的请求取页和取文件，以不超过 65536 字节的块发送并逐块等待实际确认；file_end 显式回显真实请求的 entry 与 stream。没有运行桌面 NativeSession、TLS、发现、网络或 Android 服务。

正向用例包含超过 5000 个文件、多页、四类内容、非 ASCII 路径、大于一块的资料文件、空资料文件，以及不进入索引的 .git 和 node_modules。生产 Receiver、BootstrapReceiveDatabase 和 InstanceBootstrapStore 使用 Native SQLite 实际接收与完成授权。全部文件已核验、尚未收到电脑 complete 时，实际描述与导入入口仍拒绝，SQLite 许可行数为零且没有创建导入根；收到终结回执后，再由 BootstrapImportAdapter(context) 创建并重新打开独立源码、资料副本。核对持久索引、总量、分类摘要、全部内容摘要、资料根投影、prepared.json 及副本之间的独立文件身份，重建 Store 和 Receiver 后再次核对，并验证重复准备产生另一独立副本。

小型用例验证部分文件取消后的实际线程关闭与 SQLite 重建、原作业和原快照恢复、已核验文件身份和修改时间保留、未完成文件截断重传；另验证传输内容篡改、页内容与完整索引摘要不符、快照身份变化，以及完成授权后 blob 被改动时的实际导入拒绝。失败后重建存储再核对不得导入。完成许可不替代导入时逐文件校验，篡改 blob 的用例明确区分元数据许可仍存在和独立副本未准备成功。

每例断言生产 RELEASE_ENABLED 为 false，并持续核对原活动标记、运行记录、旧源码与旧资料未变。桌面自有源树通过 C++ 提供的完整 guard 和测试侧摘要、大小、修改时间核对，包括被排除文件；不接收任意源目录，也不访问用户真实数据。测试临时目录在本独立工程 build 目录内，先等待真实 Store.close 和 Receiver.awaitStopped，再清理自有文件，不使用延时猜测处理完成。

本范围仅证明云端 C++ 私有文件快照与 Android 主机接收、持久化、独立导入的兼容性。摘要仍明确 live_transaction_consistency_proven=false、publishable=false；不能推论活动酒馆事务一致性、真实跨设备撤销传播、Android 进程死亡或掉电恢复、设备文件系统及 Provider、运行依赖安装、插件启用或完整首次运行验收。正式能力与安装开关继续关闭。

## 完整树 v2 接收与独立投影

`BootstrapV2StoreTest` 使用真实 SQLite 验证显式目录、空目录、`.git` 与 `node_modules` 普通内容的保留，文件与目录分别计数；导入复核不对 v2 依赖目录或生成标记提供豁免。接收器仅在本地与对端均明确支持所选版本时接受 v2，正式默认能力及发布门禁未开启。

初始化存储结构升级为版本 3，新增总条目与总目录计数；原 `received_files` 列在 v2 中保存收到的索引条目数，文件进度另按文件累计。版本 1、2 存储的迁移保留原记录与许可，不从旧 ready 状态补造授权。测试保留旧 v1 协议与许可绑定，并覆盖真实版本 2 数据库迁移后原许可仍可核对。未知结构版本的故障注入使用版本 4。

这些验证是云端 Robolectric 与应用私有临时目录验证，不证明真实网络、手机运行、Windows VSS 或跨平台依赖的可执行兼容性；不会执行导入的脚本、Git hook 或 npm。
