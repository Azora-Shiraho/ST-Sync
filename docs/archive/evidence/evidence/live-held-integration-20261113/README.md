# 活会话与浏览器本地持有合流（2026-11-13）

## 范围与身份

合流提交 `7075f5f907ab8481ecb38120f73a5bdc6a40ab79`：以生产活会话恢复/传输准入 `d80a90469cdcebdfcfa53c1640fec1263de9fb5e` 为第一父提交，浏览器本地持有及通用 Android candidate 身份 `a73b39159b8cc4bef834033d202026b6c9e57585` 为第二父提交。两支自 `1e4d94b` 的改动路径无重叠；14 个文件使用已有远端 blob 原样合入，保留桌面全部恢复锁、传输拒绝与撤销语义。

通用 candidate 是 **28 patches / 71 outputs**。这不是诊断 Android 28/70 分支，不修改任何诊断压缩清单、APK 或实机安装，不对等价性作假定。随后仅修复 GCC `-Werror=range-loop-construct` 暴露的既有测试 QString 循环复制，改为 const 引用，不关闭警告、不修改断言。

## 本次云端验证

- Linux GCC 14、Qt 6.11.2，生产接收目标严格构建 69 步通过。
- 真正本地 TLS 会话测试 13/13：含持有/撤销后阻止新入站文件、清单及本地接收；非 Android/Windows 端到端测试。
- 桌面测试目标严格构建通过；私有活宿主 runner 7/7、live source hold 4/4（进程/IPC adapter 测试，不是真实 Windows 命名管道）。
- VSS 恢复准入 16/16、持久意图日志 10/10：真实临时文件、跨进程锁及异常退出；**未调用 VSS，没有断电持久性验证**。
- 固定候选准备 33/33；通用 Android 打包身份 16/16；71 个产物 hash 与 Node syntax 均通过，固定上游输入 hash 未改变。
- 完整 Node 命令执行 983 项，982 通过、1 失败。失败为 `windows-private-channel-stream.test.mjs` 的 Unix-domain socket `listen EPERM`。原沙箱和获批非沙箱命令均有此限制，未改成假 socket、未跳过并冒称全绿。第二次完整 aggregate 在独立 Node 重跑确认同一限制后停止；**不宣称 aggregate 通过**。
- 初次 aggregate 在 Node 前的源码/候选 graph、V8 link-only、导入顺序、准备和 bundle 前置回归均通过；这些不等于浏览器运行证明。
- CSS 7/7 属于以上最终 Node 范围，不能再叠加计数。

## 尚未解决的发布阻塞

`ManagedLiveSourceHold::authorize_publication` 和 `NativeBootstrapSource::authorize_publication` 保持拒绝。浏览器内的闭包持有真实存在，失效/取消/过期会撤销本地状态；但 Node 收到的 HTTP ACK 和原生端收到的私有 IPC 观察都只证明发送时状态，不是持续的跨进程 source authority。

下一步必须接通实际受信发行链，而不是将 observation 改名为 proof：

1. 在实际浏览器/宿主组合中维持可撤销、不可续租且绑定同一页面/作业/用户/授权代次的写者屏障，补足当前明确列出的未覆盖浏览器存储、生成/事件路径和服务端写者。
2. 原生活会话拥有实际冻结/快照及复制生命周期，绑定真实授权/进程/卷/快照身份；快照之前记录意图，取消先撤销发布权并排空 I/O，再按精确身份清理，不从日志恢复发布权。
3. 将真实私有副本接入会话发送队列，每次入队验证同一授权与有效生命周期，避免退回普通文件发布；随后验证完整跨设备恢复、断链与取消。

VSS 只能提供磁盘时间点视图，不能替代浏览器未落盘状态及应用一致性。当前合流没有新增 source issuer 或实测 VSS bridge，不能发布为“完整可用 Beta”。
