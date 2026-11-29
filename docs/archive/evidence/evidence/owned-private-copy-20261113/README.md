# helper 私有副本原语：第一阶段

本阶段提取实际 Windows 私有叶文件和受控目录对象，不迁移旧 test source issuer，不提供发布资格。实际 VSS snapshot→source mapper、递归 tree 和 held→copy 组合尚未接通。

## 新接口与原生行为

NativeCopyParent 只能由真实本地目录打开流程产生，不能默认构造、复制或移动。每个 helper 进程最多一次父目录打开。输入应来自已认证的本地控制器，而非网络对端；原语自身没有验证控制器或 source exclusion。

打开路径先经过有界纯词法过滤，只接受驱动器绝对路径、单个正常组件、最多128层，拒绝网络/device命名空间、空组件、点/点点、尾随点空格、ADS、NUL等。然后从实际 drive 根开始，使用 NtCreateFile RootDirectory 句柄相对逐级打开目录并拒绝 reparses，保留所有祖先句柄。检查本地 NTFS、目录类型、无 delete pending；最终目录必须当前用户所有、protected DACL且仅当前用户一条完整访问 allow。不会创建目录、修复权限或重新按路径访问子项。

不共享 DELETE 仅为保守防护，不能保证现代 Windows 禁止 rename。安全边界是实际持有的对象及后续句柄相对创建，不是目录路径字符串保持不变。

NativePrivateLeaf 的公开 create 只接受 NativeCopyParent；没有公开任意 uintptr、名字或 backend 注入参数。名字来自内部 CoCreateGuid，只使用 FILE_CREATE，碰撞即失败、不覆盖。实际文件使用 share=0、DELETE_ON_CLOSE，独立显式 protected current-user DACL，避免继承父目录 ACL 变化。NT调用涉及的名字、SD/SID/ACL、父引用、IO_STATUS_BLOCK和输出都在heap请求中，在未知结果时保留。

append 有64KiB/块、64MiB/叶上限；finish 刷盘、丢弃写权限、只读重读全部内容与EOF并核对SHA256。read_at 错误不改变调用者输出和count；discard只关闭自身句柄，不按路径删除。未知create/read/write保留缓冲、重复父句柄与自身文件句柄，禁用后续创建，不能报告drained。NativeCopyParent未知open/close同样保留有限状态至helper退出。

这仍是资源 primitive：调用方可以向leaf append自己提供的字节，因此leaf成功仅证明其所接收字节的私有保存，不证明来自正确源、不证明完整资料、不证明浏览器停写、不证明外部写者排除。调用者仍要完成真实 held job授权、源目录在staging外、可信snapshot映射、生命周期及发布队列检查。

## 测试隔离

只有 STSYNC_OWNED_COPY_TEST_BUILD 构建才声明/实现 create_for_test；注入接口在copy_detail内部，不属于公开factory。生产宏变体独立编译链接，公开接口访问create_for_test的负编译必须失败。Native后端和parent只允许STSYNC_OWNED_VSS_HELPER_BUILD，不能默认加进GUI/desktop_support。

verify_private_copy.py 进行严格编译、测试、公开头OS隔离、无public injection负编译，以及无注入宏的可选native probe构建。该脚本从不运行native probe。

Linux C++20 Wall/Wextra/Werror/pedantic：26项通过（原leaf策略22、parent词法/unsupported4）。公开头无Windows污染，生产接口注入负编译通过；native probe生产变体编译链接通过但未执行。Windows预期24项（不含2个non-Windows unsupported项），SDK分支和原生copy未在本阶段执行。未使用实体设备、未调用VSS、未提交GitHub。

可选native_private_copy_probe仅在显式temp-only参数下运行，创建全新private临时根，实际parent walk→随机新leaf→append→finish→read→discard→close→非递归RemoveDirectory。任何未知/失败保留现场，不操作已有资料。它不是VSS或跨端测试，不自动注册CTest。

## 下一步 mapper 接口建议

不能把旧 VssSnapshotLeaseForTest 构造成新的 BorrowedOwnedSnapshot 或把JSON ID当source authority。推荐引入仅在helper内构造的 PinnedSourceOrigin：

1. 从已认证、当前holder拥有的源目录对象绑定产生输入，优先由控制器向已验证child进程 DuplicateHandle 受限源目录句柄，或从私有IPC传递不可重放binding后在helper实际打开并比对卷/FileID。单有路径、job字符串或epoch字符串不够。
2. helper对实际句柄建立卷GUID与无reparse祖先链；获取snapshot前及映射前后必须询问该job是否仍current，且不可续期/复活。
3. 仅在真实 BorrowedOwnedSnapshot 回调期间，将origin卷GUID与view.identity原卷严格匹配，打开view的实际shadow-device根，进行句柄相对祖先映射。不能假定original和snapshot文件ID相同。
4. mapper必须在每次枚举/打开/read边界以及最终finish调用view.current()，变化永久失效；不得让view或源reader逃出同步callback。未知I/O将所有源/父handle、缓冲与snapshot requester一起保留，绝不可删除snapshot。
5. 返回的private leaf/tree不是生产source证明，最终publish门仍拒绝，除非真实浏览器/所有写者资格和会话队列授权链全部满足。

## 仓库整合与此次验证

父提交 f8a6c16a4dc1756f27d8d3eff3d8646d7e45f410。真实父目录和leaf实现接入默认不构建的 stsync_owned_vss_helper_runtime，不加入桌面长期运行库。测试注入变体由 stsync_private_copy_policy_tests 独立编译，明确禁止与 production 宏混用。stsync_private_copy_native_probe 是显式可选目标，不注册 CTest，也未自动运行。

Linux 仓库实际 CMake 严格构建已通过；私有副本策略26/26与既有VSS资源事务26/26通过，两组独立用例。生产无注入宏的真实probe目标编译链接通过但未运行。实际公开头调用create_for_test负编译失败，符合预期。Windows 新private-copy组件和probe本轮均未验证。

前一IPC阶段 f8a6c16 已由Windows执行线程报告原生pipe52 checks通过，生产support严格构建也通过；这里是转述已验证报告，不声称其本机原始日志已上传。新leaf并未接入该IPC作业协议，不能将两个单项通过拼成完整跨进程捕获通过。
