# 完整固定酒馆 HTTP 验收

本目录是显式运行的云端 Linux 验收入口，不接入统一 run_checks，也不替代 real-express-http。默认调用准备器或 Node 子入口均不提取、不创建运行目录、不启动服务。参数及准确调用格式由 run_full_runtime.py 的帮助提供；准备器安全负测入口为 test_prepare.py，终态取消回归入口为 test_terminal.mjs。

## 输入与来源

运行需要完整上游只读树、候选输出只读树、官方 Git commit API 记录、完整递归 Git tree API 记录、已缓存的固定 npm 归档、指定 Node 二进制和一个尚不存在的输出目录。本入口不下载材料，不调用 npm，不重新解析版本，不执行 preinstall、install 或 postinstall。

固定上游为 SillyTavern 1.19.0、提交 06bde939fb1e9c4c8d8641d810f0a916b5bce127。根树 9218207b1e3bfe78224afe10e71ece3b8e79f572 来自[官方 Git commit 对象](https://api.github.com/repos/SillyTavern/SillyTavern/git/commits/06bde939fb1e9c4c8d8641d810f0a916b5bce127)的 tree.sha，保存记录内 verification.payload 的第一行亦绑定该树，不是 connector 查询提交时返回的 lookup sha。入口核对这些字段及 URL，并从 1010 个 blob 重新计算所有子树与根树，和[官方根树地址](https://api.github.com/repos/SillyTavern/SillyTavern/git/trees/9218207b1e3bfe78224afe10e71ece3b8e79f572)对应。未独立执行 PGP 签名验证，完整 JSON 由调用者提供，不纳入仓库。

候选通过仓库 baseline.json 的固定 SHA-256 91ab40e83993362f18a90651b72cee6f128f2518db2e86c841e088c3ce42a934 校验 69 个输出与 33 个上游输入；原 OFFLINE_FIXTURE_ONLY.json 另以固定摘要复制，partial_tree 必须保持 true，代表候选资格未升级，不因物理源码副本完整而改写。离线 HTML 从已核验上游 HTML 精确生成并核对固定摘要。只复制列入清单的文件，不复制外来数据、插件、Git 工作目录或额外源码。全部 829 个锁路径、754 个不同归档按原解析位置准备；提取复用已审查的 runtime-graph 安全提取 API，保持完整 SRI、精确别名和预算检查。

当前固定 Node 为现有已授权云端运行库 v24.22.1，ELF SHA-256 为 61ab14cd750fc24d5db53490ec5fc40f756e4b6e136b78cf7004265471d9bd1d。本入口没有将它和官方发行包重新比对，不将输入摘要、版本字符串或准备清单视为执行授权。仅在用户明确允许的云端验证范围内执行。

## 隔离与失败处理

需要 Linux、Python 3，以及支持 dir_fd、O_NOFOLLOW、O_DIRECTORY 的文件系统与可读的本次子进程 /proc 文件描述符信息。输入目录不可重叠，输出不可存在、包含输入或位于输入内；清单路径及祖先拒绝软链接，输入普通文件拒绝硬链接。归档路径冲突与文件/目录祖先冲突在创建输出前核验。

新输出为当前 UID 拥有的 0700 私有根。调用者必须独占该目录且无同 UID 或特权并发写者；这不是抵抗任意同 UID 攻击的沙箱。默认准备失败不启动服务、不写输入；提取阶段失败可能留下该次独立输出，绝不复用或覆盖旧输出。

Python 和 Node 均通过全新环境白名单启动后继进程，不继承 NODE_OPTIONS、NODE_PATH、NODE_USE_ENV_PROXY、代理、加载器注入、npm 或既有 STSYNC 变量；HOME、XDG、临时目录均指向此次私有根。候选默认模式不设置任何 STSYNC 运行开关；另一个独立资料根的候选模式仅明确设置离线 scoped drain、scoped command 及其回环 origin。账户、CSRF 和安全检查开启，浏览器、插件更新、模型下载及请求代理关闭。没有通过改系统权限、内核设置或浏览器参数绕过限制。

Node 子入口要求显式执行、准备清单摘要、当前父 PID 和仅通过 stdin 传递的一次性随机值。这是避免误用其他目录的关联检查，不是认证 Python 来源、防伪或同 UID 隔离机制。业务请求前确认监听 socket 属于本次创建的子进程且仅在 127.0.0.1。退出时只操作自己的 ChildProcess，不按端口杀进程；端口被他人占用或重绑时报告失败，不停止他人。正常及普通失败路径等待收尾，单次 SIGINT/SIGTERM 请求受控取消；最后一次 stop 等待结束后及总成功标记前均再检查取消，不能将迟到取消记成成功。必须退出为 0、无终止信号且端口拒绝连接，才能记成功。Python 在转发取消后最多等控制器 90 秒；重复信号打断等待、超时、SIGKILL 或宿主异常停止不保证完成收尾，可能没有完整最终报告，必须另行核查本次进程，不能依据局部 HTTP 结果认定完成。服务子进程的 SIGTERM 退出由本轮实际执行核验；验收控制器自身被 SIGINT/SIGTERM 中断后的取消闭环仍未实测。6 项确定性终态逻辑回归不替代控制器中断验收；重复信号、90 秒收尾超时和 SIGKILL 同样未验证。

## 用例与产物

入口运行完整 stock 与 candidate server.js，不替换模块、不注入协调器、不使用 DOM 模型。stock 与候选默认模式各有 13 个具名 HTTP 场景，启用离线协调的 candidate 有 24 个，另在重启后的准入场景内检查真实设置保存响应及落盘。候选最后一个场景改为真实聊天 multipart 上传：观察到实际暂存文件写入后发送 SIGTERM，在请求正文尚未结束时进程必须存活；发送尾边界后核验 HTTP 成功、目标内容、暂存清理和正常退出。

覆盖合成密码账户、匿名访问、CSRF 拒绝、完整 HTML、真实 Webpack bundle、设置/角色/群组/统计路由、设置保存、候选缺失或错误页面票据、注销后的旧会话重放、重启后的旧票据拒绝以及新会话恢复保存。bundle 不以 HTTP 200 判定成功：正文长度、固定 SHA-256、非 HTML 类型和本轮 dataRoot 下实际生成文件必须相符。设置保存调用官方 write-file-atomic 路径并核对磁盘，不等于验证故障或崩溃原子性。

prepared.json 记录此次已核验材料摘要；evidence/http-results.json 记录 HTTP 标签、状态、进程及端口收尾；evidence/final-summary.json 在运行副本与输入再次核验后才记总成功。不复用旧轮的测试、源码图或链接计数。结构化日志不记录密码、cookie、CSRF、页面票据、请求/响应原文；原始服务 stdout/stderr 不持久化，访问日志关闭。运行 dataRoot 内含合成账户散列和服务生成的会话密钥，仅用于重启验证，不得纳入提交或分享。下载缓存、node_modules、运行目录及生成 bundle 均不提交。

本入口没有真实浏览器。候选旗标模式通过实际信号退出路径调用九域私有协调器，默认模式不调用。实际慢上传场景覆盖在途聊天上传和暂存清理，但没有同时制造每个域的在途写入；fullDomainDrainVerified 仍为 false。完整页面执行、编辑与生成、全应用一致性、来源封存、外部写者以及 Windows/Android 接续均未通过本入口验证。productionEnabled、sourceQualified、exportReady、instanceBootstrap 始终为 false。

## 私有父进程专项

另有 private-parent 20 项真实服务场景：仅此变体继承 Node IPC 并设置显式私有父开关。先验证缺少IPC时拒绝监听，再用实际密码登录得到认证页面；HTML返回专用scheduler入口，父管道只得到随机页面句柄。HTTP伪造begin、父管道伪造句柄不能建立round；真实父IPC建立轮次，经过实际认证与九域排空后再检查真实注销使父端复查失效。

此专项发送明示的合成浏览器ACK，不执行浏览器代码。验证的是真实私有IPC、HTTP认证、实际服务器排空与撤销链，不是浏览器最终保存，也不产生生产或导出资格。
