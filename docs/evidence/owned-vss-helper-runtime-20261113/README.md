# 一次性 VSS 资源事务组件提取

本组件来自既有 VSS requester 候选的实际 Windows API 实现和状态机，但不复制测试 source issuer 或把测试 lease 改名为生产资格。它尚未接入 GUI、NativeSession、真实 held 会话或受控 copy，不应以此宣称可运行完整 Beta。

## 文件与接口

- runtime/owned_snapshot_driver：资源事务状态机，细分 initialize、StartSet、AddVolume、begin、query/cancel/drain、inspect、capture、Abort、精确删除、确认不存在、release/retain；后端接口只用于资源策略，不构成资格。
- runtime/owned_vss_capture：真实 Windows API 后端，使用系统 provider 和 FILE_SHARE_BACKUP，上下文不包含 VSS writers/application consistency。只允许专用一次性 helper 构建。Windows 每进程最多一次调用，不提供仅创建再删除的伪 capture CLI；必须有同步 capture 回调。
- runtime/capture_revocation：单线程不可复活的否决闩锁，绑定外部取消、固定期限、still_current。false、异常、超时或取消一经观察不可恢复；true 从不授予源权限。
- BorrowedOwnedSnapshot 只能由真实 native 后端在成功检查自有快照后构造，不能复制/移动/默认构造。回调只获得借用视图：实际快照身份、设备路径和重新检查方法，不获得 NativeBootstrapSource 或发布资格。
- 同步 capture 必须明确报告 resources_drained，默认 false。未知源 I/O 保留 requester/async 资源，不 Abort/Delete；已有取消也不能冒充 I/O 已排空。回调不允许将借用视图或未完成 I/O 留到返回后。

## 必须保留的隔离和调用者责任

这不是长期 GUI 内可重复使用的类。未知 COM 调用或源 I/O 必须保留，deadline 只请求 Cancel，不能保证阻塞调用终止；helper 进程终止不等于已证实快照删除。下一步需真实 held→helper IPC、helper 生命周期/崩溃恢复协议，不能直接在 GUI 进程调用后靠超时继续下一任务。

volume、journal、callbacks 目前是资源组件输入，调用者仍必须从实际 held 作业绑定产生它们。组件不信任调用者提供的 snapshot/set/provider 删除身份，只使用自身 StartSnapshotSet/AddToSnapshotSet 的返回值，删除前重新检查且仅 DeleteSnapshots 单个自有 snapshot，再确认不存在。

intent journal 目前只检验绝对路径和独占新建；父目录 ACL、位置在源外、路径父对象稳定性由调用者负责，组件没有完成这些证明。此前 Windows 实测已证实“不共享 DELETE”不能保证阻止重命名，因此下一步需要 protected parent 句柄相对 journal 创建/绑定，而不是依赖路径或这一 sharing 假设。still_current 失效时不会新建 journal；已经开始的事务按 drain/精确 cleanup 或 unresolved intent 保留处理。

公开 runtime 头不导入 Windows/POSIX 系统头。Windows 实现只在独立 cpp 中定义 WIN32_LEAN_AND_MEAN/NOMINMAX，以免再次污染 Winsock 调用方。

## 本轮验证

Linux GCC C++20，Wall/Wextra/Werror/pedantic 严格编译链接；26 项通过：原资源事务策略 20（其中 1 项真实非 Windows unsupported 分支）、撤销及默认未知排空 6。公开头 OS 隔离编译通过，不带 helper 构建标志时 implementation 编译明确拒绝。

Windows SDK 分支尚未编译，未执行真实 VSS、未使用实体设备、未运行 Actions、未发布。本轮未测试 helper IPC、真实 held binding、VSS 受控复制或双端传输。

verify.py 支持 GCC 或 MSVC，MSVC 链接 VssApi/Ole32，预期 25 项（不含 Linux unsupported 用例）；它不调用真实 Windows VSS。

## copy 后续迁移范围

当前完整快照映射/受控副本链至少涉及 20 个源头文件、约 2846 行，涵盖 snapshot mapping、flat native、source inspection、private leaf、private subdirectory、private copy/tree 及 tree diagnostic。另依赖 SHA256、VSS 元数据、日志与原生句柄隔离规则。

不能机械移除 test 宏或 ForTest 后缀：

1. 注入式 native backend 和 caller-owned parent handle 不是生产访问权；必须由真实 held 作业与受控 helper 分配。
2. 现有 snapshot mapper 要求同一组件的 scoped lease；新的借用视图只提供资源观察，不能伪造可交换的旧 lease。
3. copy 的 unknown native I/O、父句柄/缓冲区 quarantine、DELETE_ON_CLOSE 私有副本生命周期必须和 helper drain/退出语义一致。
4. 要从实际 source anchor 绑定原卷祖先链；同名目录、挂载/重解析、source→snapshot 映射不可仅比较路径或假定文件 ID 跨快照相同。
5. 真正 NativeSession 发布队列还要在现有 grant/identity permit 内核对 job/peer/epoch/generation；本组件完全没有放行它。
6. 浏览器未落盘状态、全部服务写者与外部写者仍未建立可信完整停写；VSS磁盘视图不能替代这部分。

## 仓库目标集成

基于源目录对象修复 7d87744699ea0a15f08e2edd9c84d34cac96c017。新增显式、默认不构建的 stsync_owned_vss_helper_runtime 静态库及 stsync_owned_vss_helper_tests 测试目标；未加入 GUI 运行时源表。CMake 严格构建和独立 CTest 共 26 项通过。实际尝试把该库链接 GUI，CMake 在生成阶段以 STSYNC_VSS_HELPER_PROCESS 属性冲突拒绝；负测改动已恢复并重新构建验证。这是编译/工程隔离，不能替代将来真正的一次性 helper 进程与 IPC。

本轮没有增加 source issuer、NativeSession 调用入口或伪装成完整受控 copy。最终发布门不变。真实 held 作业如何发行 helper 输入、受保护父目录句柄相对日志、原卷祖先链和 VSS copy 映射、helper 崩溃/未知 I/O 协调、最终授权锁内传输排队仍是必须补齐的集成工作。
