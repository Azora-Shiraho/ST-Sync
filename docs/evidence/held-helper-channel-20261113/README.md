# held 作业与原生 helper 检查通道

在 1d94605 私有叶复制之上增加真实 WindowsPrivatePipe 双端检查协议，以及 ManagedLiveSourceHold 的真实作业绑定。没有启动 VSS，没有实现完整 helper executable、调度、资源完成回执或递归目录复制，不是 Beta 已完成。

ManagedLiveSourceHold 仅在 owner thread、真实 grants/映射/目录 anchor、observed 状态有效时产生 SHA256 绑定。输入包括实际维护 owner、job、user、grant epoch、page、持久运行记录、spec revision、generation、task reservation、peer。每次 helper_capture_current/serve_helper_capture_check 重新经过现有实际进程、授权存储、目录身份、固定 deadline 检查，不信任收到的布尔值。无真实 grant 的旧 diagnostic hold 不能产生绑定。

HelperCaptureChannel 在已认证的 WindowsPrivatePipe 上交换精确有界 canonical JSON；64位单调序列、64小写hex绑定、请求/响应类别及版本必须逐字匹配。重复/乱序/附加字段/错误绑定/关闭/超时/异常永久失效，不重连、不续期。每个 controller 请求在收取前、收取后、发送后重查真实 holder；helper 在收取后也检查其固定期限。错误时仅关闭自己的 IPC，不声称 native I/O 已排空，不删除 snapshot，也不释放目录维护。

协议正答只表示某个检查瞬间 holder 仍有效，不能证明之后不会撤销，不能作为文件入队/发布/删除凭据。仍必须在各原生边界复核，并实现资源 drain 和队列最终授权。已有 authorize_publication 保持无条件拒绝。

当前 serve 为同步单线程 API，未来控制器必须在其 holder owner thread 上受控调度；没有把阻塞检查挂入 GUI 的常规事件处理，也没有创建后台线程跨 QObject 访问。handler 不拥有/延长 holder、task 或 VSS 生命周期；在完整生命周期组合接通前，禁止用它启动资源作业。

Linux 独立严格编译协议策略 10/10：序列/重放/非canonical/绑定替换/过期/错误角色/各时点撤销/异常/断开后不可恢复。该目标单独链接合成 WindowsPrivatePipe 定义，不链接真实 pipe 或生产库；无生产 backend 注入入口。Windows 脚本新增原生双端连续检查、撤销和不同绑定用例，尚待实机执行，不能把合成结果算作 Windows 成功。

WindowsPrivatePipe 非 Windows 实现始终明确返回 unsupported，不提供模拟通道。

最终 Linux CMake 严格桌面编译通过；针对性 hold 6/6、runner 8/8、协议 10/10、既有 VSS helper 策略 26/26。首次复用脚本误选未构建 TLS 测试而失败，未计入结果；一次增量链接缺少 SDK LD_LIBRARY_PATH 导致 ICU73 符号错误，补回既有环境后链接成功。没有声称全套 desktop_engine 或真实 VSS 通过。
