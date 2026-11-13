# 认证完整树捕获正式接线（未发布 Beta）

当前正式入口将同一作业、映射、来源目录身份和原始 held deadline 绑定到实际 owned helper；helper 通过认证通道获取作业，消费恢复锁 custody，捕获私有完整树，逐块交给现有 staging/index。控制器在尾块后还要求实际子进程退出码零，不能把尾块 ACK 当来源授权。取消或拒绝发布只清理本实例已结束且获得独占 lease 的私有索引；未知归属或仍活动的目录保留。

Linux 严格 Qt 生产对象和 fixture 链接通过，v1/v2 资源桥接回归通过。此结果不验证 Windows 分支的实际编译、VSS、管道、设备或网络。生产 publication gate 保持关闭，真实完整写者保存协调和 Windows 实机验收仍是发布阻塞。

当前源捕获仍有 64 MiB / 8192 条目的上限、原始不续期 held 窗口，不宣称支持任意真实完整目录。Android 完整树保留依赖不等于跨平台 node_modules 可以运行。11 项跨语言联跑和 candidate28 官方 guard + 整应用 Kotlin 编译分别见 evidence；尚无 APK、安装或可用 Beta 发布。

## 保存协调与时间窗口的实际剩余缺口

- 本地协调入口现已接通 `NativeConnectionCoordinator::startCompleteCapture` → dialog → `NativeSession::start_local_bootstrap_capture` → `begin_bootstrap_live_hold` → 同一原始deadline内等待观察 → 私有捕获。账户与v2作业参数必须由本地调用者明确提供；尚未开放普通用户界面按钮，远端消息不能触发冻结。所有者销毁按job取消，不自动重启。
- 原生 `begin-scoped` / `observe-scoped-v1` 仅接收 `at-send-only`，并明确 `fullStateComplete=false`。不能把该观察当全部写者或浏览器本地状态已保存的凭证。
- 原始 30 秒窗口包含页面保存排空、VSS 捕获、完整树私有拷贝和索引封存；不随 IPC、重试或辅助进程启动续期。目前也没有独立的、可供窗口结束后长传输使用的捕获完成资格。
- `release_private_live_maintenance` 关闭 IPC，但现有 host 的断开处理关闭页面/服务 admission，且浏览器 participant 为终态；这不是恢复正常编辑。安全恢复需要验证全部保存完成后受控重启原实例并加载新页面，不能解冻旧 participant 或在保存未证明时自动重启。
- 无活动消息编辑器的普通页面保存入口正在独立修复，将产生新的候选身份；candidate28 编译证据不覆盖新候选。不能复用旧资产身份冒充新代码。

下一实际步骤是统一新候选与正常页面保存结果、建立本地作业开始/结束恢复流程，并把完整捕获资格与当前授权复核分开。前述证明缺失时继续失败关闭，不以扩大超时冒充闭环。

本地完成回调仅表示私有捕获是否完成，不表示写者资格、对端接收或发布成功；当前publication gate拒绝仍清理本实例索引并返回本地详细错误，不向无请求对端发送ready/error。候选29正常无编辑器最终保存已合并，新资产与构建声明需配套重建。

## 完整实例根绑定修正

受控捕获现在要求共享授权根精确等于已选实例的 `instance_directory`，不再把 `data_directory` 当完整实例。配置数据根必须明确存在且位于该实例根内；外置或未知数据根拒绝，不能静默漏掉或扩大授权到公共父目录。此限制尚不是多根实例支持。

浏览器跨端状态存在真实实现缺口：草稿localStorage与必要IndexedDB状态不在文件快照中；重启host并不能迁移这些状态。正在按明确来源/用户/作业绑定设计受控导出与隔离恢复，不能把磁盘复制完成称完整接续。
