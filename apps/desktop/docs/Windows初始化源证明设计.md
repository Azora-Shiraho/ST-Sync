# Windows 初始化源证明设计

日期：2026-11-07  
依据基线：371d85d 对应源码与[初始化可信来源合同](初始化可信来源合同.md)  
状态：实现约束与原生验收方案；不是 Windows 后端已实现或生产可用声明

## 1. 结论与边界

Windows 首个候选采用具体 VSS 请求器持有的单卷、非持久、自动释放快照。系统返回的异步最终结果、快照身份和已验证的根映射共同建立文件系统来源关系；应用一致性、私有内容封存及当前设备授权另行成立，缺一不可。生产初始化继续关闭，不发布 instance.bootstrap.v1，也不把本设计当作启用依据。

现有 Linux 句柄读取会话、匿名内容封存和纯策略测试不能替代 Windows 原生证据。Qt 无关的 VssAsyncCompletion 已列入生产源码构建清单，但尚无生产调用方，也没有原生 VSS 后端。它只判断单个异步操作能否进入结果核验，以及是否仍需排空；它不调用 VSS、不拥有快照、不签发证明、不产生删除目标，也不能使任何生产入口成功。主要阻塞是应用一致性发行条件及 Windows 真实资源边界未成立，不是单纯缺少 Qt 构建。

本设计落实[电脑端技术设计](电脑端技术设计.md)、[电脑端实施计划](电脑端实施计划.md)与[目录设计](..\..\..\docs\shared\仓库与安装目录设计.md)，不修改[初始化协议](..\..\..\protocol\docs\bootstrap-v1.md)的能力、预算、消息及恢复语义。正文中的“决定”是候选实现必须遵守的约束；第 10 节单列尚无原生证据的条件，不能将其填成成功事实。

## 2. 首个支持布局的决定

| 项目 | 候选约束 |
| --- | --- |
| 首个验收环境 | Windows 11 x64、本地固定 NTFS 卷；具体系统版本、补丁、驱动与过滤器组合以实际记录为准，不据此声称全部 Windows 版本支持 |
| 来源范围 | 一份已授权根内的单个实例；实例根、实际 dataRoot、所选附加内容及关联依赖均可解释为同一原卷内的位置 |
| 数据根 | 可以是同卷不同目录，但必须全部在当前批准范围内；独立数据卷、范围外依赖、需要追加第二源卷的 writer 组件均拒绝 |
| 路径拓扑 | 从原卷根至所有所选根，以及快照遍历中的实际条目均不得经过 junction、符号链接、挂载目录或其他重解析点；不能以卷序列号相同代替拓扑核验 |
| 首版拒绝 | UNC、网络共享、CSV、ReFS、可移动卷、未知虚拟卷拓扑；云占位/离线数据、无法解释的命名流、加密文件、多硬链接及特殊对象没有单独语义与证据时拒绝 |
| 暂存 | 可以在另一卷，但不得位于来源范围内；另行核验目标句柄、所有权、容量、封存及清理，不让源卷限制冒充暂存限制 |
| 提供程序 | 明确选择已登记的 Microsoft 系统软件提供程序；不使用 GUID_NULL 自动选择其他厂商 provider，不自动切换提供程序 |
| 生命周期 | 每个作业一份 IVssBackupComponents、一份集合、一个快照；不共享其他备份程序的快照，不持久化或暴露盘符/共享，不改差异存储配置 |

Microsoft 文档示例列出的系统提供程序 ID 为 {b5946137-7b9f-4925-af80-51abd60b20d5}。实际实现仍须查询登记信息、核验类型和结果中的 provider ID；显示名称不是可信标识。[提供程序依据](https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/list-providers)

IsVolumeSupported 必须同时得到调用成功和支持值为真，再向同一 provider 添加带末尾分隔符的卷 GUID 路径。它只说明该组合具有支持能力，不证明当前空间、快照数量或系统状态允许成功创建。[支持检查](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-isvolumesupported)、[添加卷](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-addtosnapshotset)

Microsoft 对挂载目录的规则是分别捕获目标卷并正确映射。首版不实现这种多卷语义，因此拒绝这些布局，不能跳过目标内容后仍声称完整。[挂载与重解析点](https://learn.microsoft.com/en-us/windows/win32/vss/working-with-reparse-and-mount-points)

## 3. 最小提权边界与 COM 初始化

### 3.1 进程职责

决定采用按作业启动的专用提权辅助进程，而非提升整个 Qt 界面、网络栈或长期安装系统服务。普通进程保留配对认证、范围解释、类别解析、磁盘索引、内容读取和传输；辅助进程仅处理本作业的 VSS 创建、属性复核、终止及精确清理，持有对应 COM 对象与所有权状态。

提权不是资料读取授权。辅助进程不得提供任意路径读取、调用方指定 GUID 删除、命令执行、卷回滚或配置快照存储等通用接口。来源访问应先在原用户权限下通过；快照读取继续受原用户 ACL 与批准范围限制，拒绝访问时不得靠备份特权静默越过限制。以具备备份特权的令牌配合 FILE_FLAG_BACKUP_SEMANTICS 打开目录可能绕过常规访问检查，不能把此标志当成单纯的目录标志使用。[文件打开与备份语义](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew)

内部通道限定本机、当前启动者及一次作业，核验用户 SID、登录会话、被保留的父进程身份和启动代次，使用一次会话随机量抵御旧请求重放；拒绝远端客户端。通道中的路径、设备标识、代次和摘要均为待核验输入，不是授权凭据。原根句柄需在辅助端重新核验；生产发行者还必须持有普通进程中当前已认证设备授权的活动关系。两个进程任一退出、通道断开或授权撤销都先失效，再排空。此 IPC 的身份核验与跨进程句柄限制尚须安全测试。

### 3.2 初始化顺序

2026-11-18 的隔离候选新增两阶段辅助进程接线，Windows 两目标已完成本机构建，原生运行验收尚未完成。普通桌面进程在保存与暂停来源之前，通过系统 UAC 启动固定同目录辅助程序；准备阶段不传递来源路径、恢复句柄或捕获授权。父进程保留系统返回的实际进程句柄，双方通过私有管道核对 PID 与创建时间。辅助进程还核对父进程用户 SID、Windows 会话及登录身份；拆分令牌只允许系统关联令牌所对应的登录身份，不接受另一个管理员账户。

准备成功后仍重新核对设备配对和共享授权，再获取原有来源持有。辅助程序收到单次捕获绑定及原始截止时间后才进入既有捕获流程；UAC 等待不占用或延长来源冻结窗口。恢复目录与锁由辅助程序从已认证且持续保留的父进程句柄表复制，普通界面不取得高权限子进程的句柄复制权限。句柄元数据、单次交接、退出观察、快照清理与发布门槛保持独立。取消提权、身份改变、准备超时或通道中断均拒绝捕获。

这项接线不证明 VSS 成功，也不代表完整接续已通过。最小原生验证为：普通权限界面发起一次隔离完整接续；验证 UAC 取消未暂停来源；核对成功作业的源端恢复、目标内容及浏览器接续。只对本次改动涉及的路径验证，不展开无关冒烟矩阵。详见[辅助进程提权接线记录](..\..\..\docs\archive\evidence\验收证据\2026-11-18-辅助进程提权接线.md)。

1. 在辅助进程的专用拥有者线程使用 CoInitializeEx，选择 COINIT_MULTITHREADED。S_OK 与 S_FALSE 都须匹配 CoUninitialize；RPC_E_CHANGED_MODE 拒绝，不借用未知 apartment。COM 接口不直接交给 Qt 线程，也不由未初始化的取消线程调用。[COM 线程初始化](https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex)
2. 在任何隐式 COM 安全初始化前，进程只调用一次 CoInitializeSecurity。首版本地卷不需要 RVSS，采用 RPC_C_AUTHN_LEVEL_PKT_PRIVACY、RPC_C_IMP_LEVEL_IDENTIFY、EOAC_NONE；明确回调访问描述符包含 VSS 必需主体，不能只允许当前用户而意外阻断 writers。不得修改机器级 VssAccessControl 注册表来绕过拒绝。[请求器安全要求](https://learn.microsoft.com/en-us/windows/win32/vss/security-considerations-for-requestors)
3. CoInitializeSecurity 返回 RPC_E_TOO_LATE 时，不能把未知的先前设置当成满足设计，当前辅助进程拒绝服务。独立进程正是为了避免 Qt 或其他库抢先固定进程级安全设置。[COM 安全初始化](https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializesecurity)
4. 检查辅助进程实际令牌与备份权限；只在该进程启用所需 SeBackupPrivilege，不申请还原、取得所有权、调试或修改源 ACL 的权限。AdjustTokenPrivileges 返回非零后仍检查 GetLastError，ERROR_NOT_ALL_ASSIGNED 必须失败；记录并恢复实际改变的原状态。此 API 不能凭空授予令牌不存在的特权。[备份权限](https://learn.microsoft.com/en-us/windows/win32/vss/working-with-file-system-and-security-features)、[令牌调整](https://learn.microsoft.com/en-us/windows/win32/api/securitybaseapi/nf-securitybaseapi-adjusttokenprivileges)
5. 通过 SDK 的 CreateVssBackupComponents 取得接口，不能直接调用导出名 CreateVssBackupComponentsInternal。精确检查返回值与非空接口，再使用空备份文档调用 InitializeForBackup。每个接口只执行一次备份生命周期，失败后不得恢复或复用旧接口。[接口创建](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-createvssbackupcomponents)、[备份初始化](https://learn.microsoft.com/en-us/windows/win32/vss/overview-of-backup-initialization)

提权被拒、权限不足或配置不满足时正常结束，不修改安全设置，不要求用户把整个桌面应用改为管理员运行。精确令牌、回调访问描述符、过滤器兼容性与辅助程序交付方式是第 10 节的验收条件，不是已解决的部署事实。

## 4. 具体请求器生命周期

### 4.1 上下文与应用组件

生产候选固定使用 VSS_CTX_BACKUP，保留自动释放、非持久与 writer 参与的语义，不加入持久、传输或可写暴露属性。VSS_CTX_FILE_SHARE_BACKUP 只能供隔离的文件系统诊断工具使用，其结果类型不得转成生产来源证明；该上下文没有 writer 参与，也不能调用 AddComponent、PrepareForBackup 或 BackupComplete。[上下文](https://learn.microsoft.com/en-us/windows/win32/api/vss/ne-vss-vss_snapshot_context)、[创建顺序](https://learn.microsoft.com/en-us/windows/win32/vss/shadow-copy-creation-details)

SetBackupState 采用组件选择、非系统启动状态、VSS_BT_COPY、无部分文件支持。GatherWriterMetadata 完成后，由受支持的应用适配器识别实际 writer 实例、完整组件及依赖，检查其文件范围全部在批准根和唯一源卷内，再在 StartSnapshotSet 前 AddComponent。不能宣称备份整个卷，却只复制所选酒馆目录。[备份状态](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-setbackupstate)

所有选中 writer 必须明确支持 VSS_BS_COPY。Microsoft 规定不支持 COPY 的 writer 会按 FULL 处理；因此只设置 VSS_BT_COPY 不能保证不影响备份历史，首版不接受这种隐式回退。[备份类型](https://learn.microsoft.com/en-us/windows/win32/api/vss/ne-vss-vss_backup_type)

当前仓库没有已经验收的 SillyTavern 保存协调或覆盖其资料的 writer 适配器。故本节是实现顺序约束，当前生产路径应在创建快照前因应用一致性缺失而拒绝；发现几个系统 writer 正常不改变这一结论。

### 4.2 顺序、持有资源与结果门槛

| 阶段 | 必须完成的动作 | 允许保留的事实或资源 |
| --- | --- | --- |
| 授权与根绑定 | 绑定设备、会话、作业、mapping/root、授权代次与时间、原始 prepare、两个预算；按第 6 节打开根链；核验应用覆盖 | 当前授权关系、原根句柄链；尚无快照 |
| 请求器初始化 | 第 3 节初始化、InitializeForBackup、SetContext、SetBackupState、提供程序和卷支持核验 | 一份本作业 COM owner；不意味着系统快照存在 |
| writer 元数据 | GatherWriterMetadata 经第 5 节完成核验；选择确切组件、依赖与 COPY 支持，必要 AddComponent | 同一 requester 的 writer 元数据；缺少预期 writer 必须拒绝 |
| 集合开始 | StartSnapshotSet 成功并返回非空 set ID | 本次调用取得的 set ID；只证明集合身份已经取得 |
| 添加唯一卷 | AddToSnapshotSet 成功返回非空 snapshot ID，立刻登记其所属集合及原卷 | 本次操作取得的资源标识；不说明快照已经创建 |
| 准备 writer | PrepareForBackup 经完成核验，再 GatherWriterStatus、GetWriterStatusCount/GetWriterStatus 核验预期组件的 writer 状态 | writer 准备结果；不存在“不检查状态也默认成功”的分支 |
| 创建快照 | DoSnapshotSet，保留 IVssAsync，按第 5 节等待最终成功，再收集 writer 状态 | 允许核验系统结果；仍未取得发布许可 |
| 结果与根对应 | GetSnapshotProperties 核验全部绑定；按第 6 节取得并验证快照根链 | 活动系统资源及原根到快照根的关系 |
| 私有复制 | 当前授权和源有效性共同约束读取；完成类别/关联、全遍历、索引、字节校验和 Windows 私有封存 | 私有内容完成结果，不能替代源许可 |
| writer 收尾 | 如实 SetBackupSucceeded，BackupComplete 经完成核验，再查询同一 requester 的 writer 状态 | VSS writer 协议完成；不是网络 complete，也不是安装成功 |
| 发布与结束 | 当前授权、应用一致性、私有封存及活快照均成立才允许实际入队；取消/失效/完成后排空并清理 | 确认属于本作业的精确资源；结束不能自动恢复酒馆 |

所有返回 IVssAsync 的阶段各自拥有独立完成围栏和时间预算，不复用前一阶段的成功。DoSnapshotSet 的同步 S_OK 只表示取得异步接口，不是快照完成；空间不足和 provider 错误可能在最终查询才返回。[创建快照](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-dosnapshotset)

writer 状态必须来自同一 requester 的正确阶段，不能拿其他程序的状态列表代替。PrepareForBackup、DoSnapshotSet、BackupComplete 后分别检查，缺失预期实例、失败状态、未知阶段或失败 HRESULT 都拒绝。每次收集后按接口约定释放状态数据；元数据与属性字符串亦独立释放。[writer 状态](https://learn.microsoft.com/en-us/windows/win32/vss/determining-writer-status)

SetBackupSucceeded 仅对真实完成备份的组件设置成功。DoSnapshotSet 失败时不调用 SetBackupSucceeded 或 BackupComplete，走中止。成功路径的 BackupComplete 也必须核验异步最终结果；晚到失败使尚未发布的作业失败。[组件结果](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-setbackupsucceeded)、[备份完成](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-backupcomplete)

决定让 requester、快照和来源关系持续存活至传输结束或作业过期，不能在私有复制完后立即释放，再凭 complete.json 恢复发布。自动释放上下文不提供跨进程重启恢复；首版进程或 owner 丢失后对旧作业返回 stale_generation。同一进程内短暂网络重连也须重新认证并逐项匹配原作业，不追加新文件或重建替代快照。

## 5. 异步结果、取消、超时与所有权

### 5.1 结果必须按两个层次解释

QueryStatus 的直接返回值是查询本身的 HRESULT，输出 pHrResult 才是异步操作状态；pReserved 必须为空。每次查询前把输出置为无效哨兵，直接返回不是精确 S_OK 时不得消费输出，包括旧输出。正值不等于成功，不能使用统一的 SUCCEEDED 分支放行。[QueryStatus](https://learn.microsoft.com/en-us/windows/win32/api/vss/nf-vss-ivssasync-querystatus)

| 观察 | 本作业处理 |
| --- | --- |
| 启动调用 S_OK 且 IVssAsync 非空 | 进入等待；不发读许可，不发布 |
| 启动返回失败、未知正值或空接口 | 拒绝；是否存在资源须结合已有集合/快照标识核验，不能推定未执行 |
| Wait 返回 S_OK | 只说明等待调用成功；继续 QueryStatus |
| Wait 返回失败 | 首个失败保持；不因随后 FINISHED 恢复可用，可继续查询以排空 |
| QueryStatus 直接返回失败或未知正值 | 状态未知、永久拒绝当前操作成功；保留 owner，继续有界核验 |
| 查询 S_OK，输出 VSS_S_ASYNC_PENDING | 仍在运行；不能释放为“已完成”，不能删资源或重建 |
| 查询 S_OK，输出 VSS_S_ASYNC_FINISHED | 无此前拒绝时，仅允许核验后续系统结果；此前取消/超时/错误不被清除 |
| 查询 S_OK，输出 VSS_S_ASYNC_CANCELLED | 已取消终态；不可读，不表示不存在快照残留 |
| 查询 S_OK，输出失败 HRESULT | 异步失败终态；记录原始错误并核验本作业可能留下的资源 |
| 查询 S_OK，输出 S_OK、S_FALSE 或其他未识别正值 | 不接受为 FINISHED；按无法解释的结果拒绝并保持待排空，不默认为终态 |

Wait 的官方页面没有给出可依赖的专用“等待超时”返回值。因此用单调时钟和 QueryStatus 判断是否仍在运行，不能假设 Wait 返回 S_FALSE、WAIT_TIMEOUT 或任一自拟值代表最终状态。[Wait](https://learn.microsoft.com/en-us/windows/win32/api/vss/nf-vss-ivssasync-wait)

QueryStatus 的说明还允许查询方法自身返回原始异步操作的错误。完成围栏有意把所有这种直接失败统一保留为 Unknown，忽略输出并继续要求核验；不能假设真实对象最终一定会返回 S_OK 加终态。后端必须实现下述有界观察与未决资源保留，不能靠无限轮询补足这个证据缺口。

### 5.2 取消是不可逆的本地拒绝

取消请求先在共同判定点使本作业不可再读取或发布，再交由唯一拥有者线程调用 Cancel，最多发起一次。用户取消、超时、授权撤销及 owner 关闭都保留首次原因；晚到 FINISHED 仅使系统排空可继续，不恢复发布。

Microsoft 对 Cancel 返回值的定义如下：S_OK 表示成功取消，VSS_S_ASYNC_CANCELLED 表示此前已取消，VSS_S_ASYNC_FINISHED 表示取消前已经完成；操作此前失败时也可能直接返回该错误。不能把 S_OK 描述成仅“已排队取消”。本设计额外要求随后从同一 IVssAsync 取得可解释的终态，再核验资源；这是更保守的工程策略，不是把它冒充 Windows 对 Cancel 的要求。[Cancel](https://learn.microsoft.com/en-us/windows/win32/api/vss/nf-vss-ivssasync-cancel)

取消线程只能提交请求，不并发调用 Wait、QueryStatus、Cancel 或释放 COM 指针。读块提交与授权撤销另有共同判定锁；该锁不包围 COM、磁盘 I/O、回调或对象析构。先取得提交权的内容可能稍后返回，不能承诺撤销追回已交付的字节。

### 5.3 时间预算与未知结果

候选后端默认每次 Wait 不超过 250 ms；GatherWriterMetadata、PrepareForBackup、GatherWriterStatus、BackupComplete 各 120 s，DoSnapshotSet 为 180 s。到期先拒绝当前作业，再发一次 Cancel，并给终态排空另设 120 s 观察预算。这些数值是待原生测量的本地策略，不是 VSS 的超时保证，也未由纯完成围栏实现计时。

排空预算耗尽不等于操作终止。辅助进程保留活动接口和资源记录，进入“结果未知、禁止新作业”的隔离状态；界面可以报告失败，但不得报告资源已清理。同步 COM 调用本身可能阻塞，250 ms 的 Wait 参数不能保证其他调用在相同时间内返回。不能从另一线程释放其对象、强杀线程或启动替代创建来假装解决阻塞。

在迟到终态到达后只恢复中止/核验/清理，不恢复原作业。辅助进程崩溃或系统服务失联时记录不确定结果；非持久自动释放是系统生命周期语义，不是此次清理成功回执。没有可信 owner 时，磁盘日志只供诊断，不能反序列化出新证明或删除许可。

## 6. 原根到快照根的对应关系

### 6.1 原卷中的位置

决定由实际打开的句柄确定原卷与卷内组件，不从显示盘符、用户字符串或目录文件 ID 猜测。以原用户权限打开原卷根至授权根、实例根和 dataRoot 的完整祖先链；逐组件使用 OPEN_EXISTING、FILE_FLAG_BACKUP_SEMANTICS 与 FILE_FLAG_OPEN_REPARSE_POINT，核验目录类型、重解析属性、卷身份及规范最终路径。所有组件受长度、深度与总句柄预算约束；任何失败都拒绝。

链上目录句柄不共享删除，允许普通读写共享，以阻止常规删除/改名破坏路径绑定；已有冲突句柄使打开失败而不是退化。FILE_SHARE_DELETE 的文档语义覆盖删除和改名，但这不是应用停写锁，也不证明目录属性或重解析状态永不改变。祖先链必须持续持有到快照根绑定完成，且创建前后复核；原生竞争测试尚未通过，不能先启用发行。[文件共享语义](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew)

GetFinalPathNameByHandleW 使用 FILE_NAME_NORMALIZED 与 VOLUME_NAME_GUID 得到原卷 GUID 路径和卷内组件；按组件解析，不能用文本前缀比较造成同名前缀逃逸，也不能把 FILE_NAME_OPENED 当规范路径。缓冲增长有界，失败不回退使用调用方路径。[句柄最终路径](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getfinalpathnamebyhandlew)

源根授权必须最终绑定于上述句柄和位置。用户路径仅用于定位；绑定前发生替换要重新确认当前授权身份，不能悄悄把替换目录加入已有作业。完整源树是否含不支持条目还须在不可变快照内遍历；准备阶段没有看见问题不等于全树已核验。

### 6.2 系统结果与快照中的位置

DoSnapshotSet 最终成功后，以本次 AddToSnapshotSet 返回的 snapshot ID 调用 GetSnapshotProperties。核验 snapshot ID、set ID、provider ID、原卷名称、本机来源关系、创建状态、上下文属性及非空设备对象；单卷集合创建时计数应为 1。属性结构先清零，成功取得的字符串按 VssFreeSnapshotProperties 释放，不能悬空引用结构内字符串。[快照属性](https://learn.microsoft.com/en-us/windows/win32/api/vss/ns-vss-vss_snapshot_prop)、[属性查询](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-getsnapshotproperties)

Microsoft 的映射规则是以快照设备对象作为卷根，保留原卷内路径。因而绑定依据为“由该 requester 创建的原卷快照 + 已固定的卷内组件”，不是原根与快照根的文件 ID 相等。具体执行为：

1. 只取已核验系统属性中的设备对象，不接受外部传入的 GLOBALROOT 或快照路径。
2. 将已验证原卷内组件依次应用到该设备根；逐组件打开并检查快照链，不跟随重解析点，不访问另一设备，不允许路径穿越、命名流或不符合协议的名称。
3. 核验打开句柄的最终 NT 设备路径与系统返回设备对象对应，且卷内组件与目标位置一致。快照可能没有普通盘符或可用 GUID 映射，不能因 VOLUME_NAME_GUID 查询失败就转向活动卷。
4. 原链前后核验、快照链核验与系统属性复核全部成功后，才保存不可伪造的活动关系；快照根和后续文件使用各自的本机句柄身份。

以上不是“直接拼接字符串即证明正确”：组成部分的来源、持有时间、逐层打开和系统结果复核都是必要条件。官方的路径映射规则支持这个方案，但不能单独证明第 10 节中的所有 Windows 并发与设备复用边界。[快照访问规则](https://learn.microsoft.com/en-us/windows/win32/vss/requestor-access-to-shadow-copied-data)

FILE_ID_INFO 的卷序列号与文件 ID 用于本机文件身份核验；该结构文档没有赋予 ST-Sync 把原卷和快照中的 ID 直接相等作为映射证明的契约。原树与快照树分别记录身份，不要求其相等，也不把相等当作充分条件。[文件身份](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-file_id_info)

### 6.3 读取中的失效

快照根绑定后只从该快照读取，不再按活动路径重新打开。每个文件打开、读取提交和最终观察都核验本作业当前授权及 source owner 的有效性；系统资源丢失、通道失效、快照属性不匹配或读错使整个作业失败。发布前还要重新核验快照存在及原绑定，不允许某一文件成功掩盖其他文件失败。

这些检查不承诺特权管理员或内核级恶意程序无法破坏系统；其威胁边界是可信 Windows/VSS、可信应用二进制以及不受信任的网络输入和可并发变动的资料目录。设备名字复用、原链短暂变更及过滤器行为必须用专用卷实测，未证实前仍不发行生产证明。

## 7. 中止、删除和未知结果

### 7.1 终止次序

先失效作业并停止新操作，再排空内容读写和当前 VSS 异步操作。对于已经进入备份准备/快照创建的提前终止，调用 AbortBackup 并等其返回，再释放 requester；它与 IVssAsync::Cancel 不同，不是删快照操作。仅 GatherWriterMetadata 的只读探测没有进入准备时，不要求备份中止；但也须先确认同步调用和异步探测均已结束、没有在途使用者，才能释放。结果未决时仍遵守第 5.3 节，不存在“只读即可提前释放”的例外。已 StartSnapshotSet 后在创建完成前终止也执行中止，覆盖接口文档列出的区间。[AbortBackup](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-abortbackup)、[中止规则](https://learn.microsoft.com/en-us/windows/win32/vss/aborting-vss-operations)

AbortBackup 失败、COM 未返回或当前异步状态仍未知时，保持不可发布并记录清理不确定；不能继续 BackupComplete 伪装成功，也不能由普通析构提前摧毁仍被使用的对象。

### 7.2 精确删除范围

自动释放是正常收尾机制；需要显式删除时，只能从当前 owner 的内存记录取得本作业 snapshot ID，先复核所属 set、provider、原卷和设备，再使用 VSS_OBJECT_SNAPSHOT、bForceDelete 为 false 删除该一个对象。首版不使用整集合删除，即使预期集合只有一个成员；不接受来自 UI、网络或可编辑日志的删除 GUID。

所有删除由同一拥有者串行执行。记录 DeleteSnapshots 的 HRESULT、删除数和首个未删除 ID：单对象成功应报告删除数 1、未删除 ID 为空，并在随后精确查询中确认不存在。计数异常、返回与属性矛盾或 RPC 中断均归为结果未知；先查该同一 ID，再决定是否仍需原范围重试。不得无条件重复请求，更不得扩大到整卷、全部快照或其他程序的集合。[删除接口](https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-deletesnapshots)

GetSnapshotProperties 在快照尚在创建时也会返回 VSS_E_OBJECT_NOT_FOUND，因此“查不到”只有在异步已经明确结束、不会再迟到创建的前提下，才可作为精确资源不存在的依据。它不能使等待中的作业变成可重试，也不能证明创建从未执行。[创建状态与查询限制](https://learn.microsoft.com/en-us/windows/win32/api/vss/ne-vss-vss_snapshot_state)

如果 StartSnapshotSet 或 AddToSnapshotSet 结果未知且没有取得可信 ID，先保留 requester、诊断和只读核对，不猜测 ID，也不根据时间相近就删除系统对象。释放仍须遵守第 5.3 与 7.1 节：确认同步调用和异步工作已经结束、没有在途使用者，并完成该阶段要求的中止及资源核验处置；否则保持隔离，不能直接释放。AbortBackup 已返回失败时，后端须明确记录仍未确认的资源和后续处置，不能把普通 Release 当作清理成功证明，也不推导出所有失败均必须永久持有对象的系统规则。非持久快照正常应随 owner 释放，但释放期间崩溃或查询失败仍须报告未能确认，不把“应当自动释放”写成“已删除”。

快照清理与私有暂存清理是两个独立结果。后者只允许基于已固定父目录、作业目录与文件句柄所有权清理，不能递归删除一个刚好同名的路径；Windows 私有目录抗替换写入与封存尚未完成，因此本设计不能给现有测试复制器补发生产许可。

### 7.3 不可越过的资源边界

不删除其他快照，不运行全部清理，不调整 shadowstorage，不扩大配额，不整卷回滚，不停止其他备份服务，不自动重启酒馆。VSS 差异区会随原卷写入增长；空间压力可能影响既有快照，即使程序主动删除的只有自己对象，也不能承诺其他备份绝对不受影响。[VSS 存储行为](https://learn.microsoft.com/en-us/windows-server/storage/file-server/volume-shadow-copy-service)

真实创建前必须明确测试卷、现有恢复点、差异区位置与可用空间、预计持续时间和权限范围。首次使用可丢弃 Windows 测试卷，不能在用户资料卷上用“只读复制”理由省略系统资源授权。本设计与云端状态机检查不执行真实 VSS 操作。

## 8. 应用一致性仍是生产阻塞项

VSS 的卷快照保证不等于 SillyTavern 已保存业务资料的一致性。没有参与 writer 的应用至多获得崩溃一致视图；系统 writer 成功不说明浏览器已提交保存，也不说明插件数据库与聊天、角色、配置之间的关联事务完成。[writer 与崩溃一致性](https://learn.microsoft.com/en-us/windows/win32/vss/writers)

生产发行前必须存在经过验收的具体应用协调，实现下列内容：

- 标识实际实例与 dataRoot，明确支持的版本、资料类别和插件；不能由界面勾选或通用回调声称覆盖。
- 使全部被支持写入方在可解释的边界完成保存，并与此次 VSS 时点绑定；受管主进程退出、扫描相同或用户声称已关闭不够。
- 已选 writer 的组件、日志和依赖完整覆盖该应用范围，并核验本次 writer 实例与状态。无对应 writer 时，另一个经过验证的应用保存/停写方案仍需独立设计与验收，不自动退化。
- 浏览器未保存内容明确不属于已落盘快照；不借此掩盖已经落盘但关联不完整的业务资料。外部插件数据库无法解释时拒绝该作业，而不是漏传。

当前没有上述证据。即使全部 VSS API 和路径核验将来通过，也只能说明系统来源层成立，不能宣称完整初始化可用。

## 9. 生产类型与测试隔离

具体 Windows 发行者只能在真实执行初始化、持有 owner、核验系统结果及其他门槛后私有构造生产来源对象。该对象不可复制生成新的所有权，不可从目录路径、公共 facts 结构、JSON、布尔 enable、任意 provider 或完成围栏状态构造。网络只传协议快照身份，不能访问 Windows 资源 GUID 或让对端选择清理目标。

纯完成围栏允许注入 HRESULT 以验证拒绝策略，但其“可核验结果”只是控制流决定，不是完成凭据；生产发行者不接受调用方提供的围栏结果作为权威。Windows 后端必须把真实 API 的原始返回值送入围栏，并在其后独立核验第 4、6、8 节。无 Windows 后端、无应用一致性或无私有封存时，任何组合都不能解锁生产。

测试专属 Linux 来源和封存对象继续保留编译拒绝边界。未来 Windows 诊断模式也只返回诊断，不得通过基类、多态 provider、模板特化或测试宏转换成生产对象。持久记录只保留诊断标识与恢复线索，不保存可被重新解释成所有权的授权事实。

## 10. 未解决证据与验收顺序

| 条件 | 已有依据 | 尚须提交的 Windows 证据 |
| --- | --- | --- |
| API 与 ABI | 本文核对的 Microsoft 生命周期与 HRESULT 语义 | 目标 SDK 下类型/常量核对，MSVC 严格构建，真实 COM 对象调用与释放；纯状态机测试不代替 |
| 提权与回调 | 独立辅助进程、最小功能面、明确 COM 初始化方案 | UAC 拒绝、非管理员/缺权限、回调主体、错误令牌、IPC 伪造/重放、父进程退出、身份复用 |
| 原根固定 | 文档支持共享模式、句柄最终路径与 VSS 卷内映射 | 每一级祖先删除/改名、挂载或重解析切换、属性短暂变化、根同名替换、长路径/中文、过滤器干预；无法闭合则继续拒绝 |
| 快照关系 | 精确 snapshot/set/provider/原卷/设备绑定 | 设备名复用、创建后立即丢失、句柄打开与属性查询间竞争、普通用户读取 ACL、快照内链接拒绝 |
| 异步生命周期 | 两层结果、不可逆拒绝、唯一 owner 的决定 | 每个阶段取消、期限到达、Cancel 各返回值、迟到 FINISHED、查询/RPC 失败、同步调用阻塞、owner 退出、无重入释放 |
| 清理 | 单对象、非强制、终态后才认定不存在 | 无对象、部分/异常返回、删除返回丢失、再次查询失败、自动释放、异常退出残留；验证其他备份对象未被主动删除 |
| 应用一致性 | 已明确缺失，生产阻塞 | 具体 SillyTavern 版本与保存协调、插件/数据库覆盖、浏览器旧页回写、writer COPY 支持和全部依赖 |
| 私有内容 | Linux 单文件测试原型，与 Windows 隔离 | Windows 目标目录句柄写入、落盘、抗替换清理、封存和恢复；不能只验摘要 |
| 联合上线 | 公共合同与当前拒绝边界 | 100000 文件和真实体积的内存/句柄/磁盘峰值、空间耗尽、快照失效、真实 TLS/Android 持久化、重连/重启、独立安装与首次运行 |

当前应先明确应用一致性的实现边界与产品承诺，具体选项见[Windows 初始化一致性选择](Windows初始化一致性选择.md)。保留完整初始化承诺时，须建立可验收的 ST 应用协作路线；原生请求器、私有封存和双端联合验证仍各自必需。可丢弃测试卷上的真实 VSS 操作需单独授权，不能把它作为绕开应用一致性缺口的先行解锁条件。不得以某一层通过为理由提前打开初始化能力。

本文引用的官方页面已于 2026-11-07 核对其相关段落。它们是平台规则依据，不是 ST-Sync 的运行测试结果。当前没有创建快照、修改快照存储、接触真实酒馆目录或完成 Windows 原生验收。
