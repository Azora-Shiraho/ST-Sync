# 原生 helper 私有通道双向进程身份

基于 e0b76821b42cb8aba06af690b01aef7351dbc64f。已有父端使用单实例随机管道和实际 CreateProcess 保留句柄，核对连接子进程 PID/创建时间。本轮加入真实 Windows 原生客户端：限定本地 STSync 随机管道名，打开只用于查询/等待的预期父进程句柄，核对创建时间及存活，再向内核查询实际管道 server PID。客户端只允许 identification 级别安全服务质量，不给服务端 impersonation 权限。后续每帧仍复核保留进程身份，超时关闭且排空重叠 I/O，不重连。

真实 ProcessStartRequest 的 private channel 路径自动提供当前父进程 PID/创建时间，并覆盖调用者传入的同名环境变量；无法取得当前身份时不启动子进程。其用途仅是连接指定父端，绝不等于作业授权或源发行资格。

## 验证与限制

公开头 Linux C++20 严格语法/OS头隔离检查通过。新增 Windows 真子进程 native↔native 往返、错误父创建时间、实际 server PID 不匹配用例，保留既有 28 项私有pipe回归；Windows 新源码和这些用例待实机编译运行，不能提前宣称通过。测试只生成专用管道及合成子进程，不调用 VSS、不读取用户资料。

这一步提供的是 helper 端真实私有传输，不是完整 held→helper 协议。目前尚无 helper 可执行文件、作业/peer/epoch/generation 请求绑定、复制协议或 NativeSession 发布调用。后续不能仅凭 JSON 成功或 parent PID 把 VSS/浏览器观察升级为 source proof。VSS runtime 的一次性进程/未知 I/O 保留限制不变，最终生产发布门保持关闭。
