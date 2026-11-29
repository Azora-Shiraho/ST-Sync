# held 原生目录身份 → helper → owned VSS 单文件复制组合

基于 0048c53。没有发布 Beta，没有执行真实 VSS，没有打开生产 source/publication 门。

## 实际代码链

LiveSourceDirectory 从自己持有的 Windows 目录 HANDLE 读取 volume GUID、64-bit volume serial 和 128-bit FileID；不是根据外部路径字符串生成身份。ManagedLiveSourceHold 仅在绑定的真实 grant、进程、维护任务、目录对象和固定期限仍有效时导出该身份，前后复核。无真实授权映射、错误作业绑定、期限已过或非 Windows 平台均不导出。

HelperCaptureChannel 新增同一互相认证管道、同一 job binding 和连续 sequence 下的 source-identity 请求。响应包含有界精确编码的实际身份；非法 GUID、零身份、错误字段/绑定/序列/回复类别均永久撤销。ManagedLiveSourceHold 的响应方法在每个通信边界重新比对实际 held 身份。这不是可续期 lease，也不是写者停写证明。

PinnedSourceOrigin::open_bound 在 helper 中实际进行无 reparse 祖先遍历、固定本地 NTFS/卷GUID/对象身份观察，必须与 controller 给出的实际 held 身份精确一致。原 open 仅观察，不能进行 copy；不再仅凭同名路径认为绑定成功。身份输入必须来自上述私有控制器调用，网络任务的任意结构体不能当授权。

capture_owned_selected_files 实际组合 open_bound → run_owned_vss_capture → 私有构造 BorrowedOwnedSnapshot → 快照原卷核对及实际 shadow-device 句柄相对映射 → source read → 新建私有 leaf → 完整只读重读/hash → source close。原目录与 snapshot 的 FileID 不被假定相同。取消/固定期限/holder current 同源，所有原生读和结束边界复查。未知 I/O/失败 close 保留资源，drained=false 单向聚合，不因随后成功或进程退出改回 true。

此组合仅处理冻结的预选列表（最多256个文件、origin总计64MiB），不是递归完整树或完整资料迁移。私有目标的实际对象/路径必须在 source 外，并在复制过程中复核；不把私有ACL当成排除同用户外部写者的证明。

## 仍未接通/不能宣称

- diagnostic helper executable 仍没有资源命令；未将同步资源调用接入 GUI、跨线程 holder 生命周期、资源drain回执或生产调度。
- journal 仍使用既有裸绝对路径 API；保护父目录对象/ACL/位于 source 外的可靠句柄相对绑定尚未完成，组合调用要求可信调用者提供此前提。因此不能仅增加一个命令行开关就对真实用户源运行此链。
- 没有完整递归 tree/manifest、浏览器本地权威持有、全部外部写者排除、跨设备完整状态测试和最终enqueue授权。
- VSS磁盘快照不是应用/browser freeze证明。所有最终发布门保持拒绝。

## 验证

Linux实际CMake严格桌面/生产helper构建和生产无test seam链接通过。针对性：hold6/6、runner8/8、directory5/5、mapper+selected24/24、VSS策略26/26、私有通道14/14。策略目标独立含test-only backend，生产helper不含该宏；没有伪造 BorrowedOwnedSnapshot。

初次构建脚本误选未构建TLS测试产生一次测试启动失败，未计入上述定向结果，未声称全套desktop测试通过。最终目标和定向日志见本目录。

Windows原生分支本次尚未编译/运行，VSS未执行。新增 stsync_native_source_identity_probe 只接受 --temp-only-bound 或 --temp-only-mismatch：创建随机新临时目录，实际anchor身份→helper native open_bound匹配/拒绝错身份→显式close→仅删除自己的空目录；失败保留现场，不碰用户目录、不调用VSS。此probe未自动注册CTest，仅可在获准的Windows环境明确运行。原生pipe脚本新增身份帧互通；它使用合成身份输入，不能替代上述真实目录probe或真实VSS测试。
