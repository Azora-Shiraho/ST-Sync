# 实际会话签名与 CSRF 回环验证

2026-11-08，云端隔离源码和临时样本验证。生产启动、完整应用一致性、来源资格及导出资格均为 false。未访问实体电脑、用户资料、浏览器或 Actions；没有安装依赖、创建外部凭据、部署或启用生产。

## 来源与许可

SillyTavern 上游固定提交为 06bde939fb1e9c4c8d8641d810f0a916b5bce127；基线为第十四份预算与 heartbeat 顺序补丁生成的候选。baseline-inputs.json 记录执行输入摘要；该文件自身不授予执行资格。统一检查先由固定清单准备并验证完整候选，再传入夹具，单独运行也必须先完成这一外部验证。后续候选需另外复核。

按固定 package-lock.json 的实际嵌套依赖解析，cookie-session 与 csrf-sync 共十五个包位置；加上 Express 后为八十五个包位置。lock-inventory.json 保存全部版本、npm resolved、integrity、依赖边及锁文件摘要，不把不同位置的 debug、safe-buffer 或 mime-types 错并为顶层版本。

本批仅复制十五包的五十一个官方源文件，包括运行实现、package.json 和逐包许可。source-manifest.json 记录仓库、不可变提交、Git tree/blob 与锁记录；source-downloads.json 保存逐文件不可变 URL 与 blob SHA。测试校验所有字节与 Git blob 一致，版本与锁精确相符，依赖解析全部留在夹具内。

cookie-session 2.1.1 对应 beb3ece1bacf56b4e9970bce628f8831855560d6。csrf-sync 仓库没有版本标签，采用官方 release 4.2.1 提交 b1b2a4d766409f3d08db06a8d4d9a2eec0d71937，package.json 版本亦为 4.2.1。

cookie-session、cookies、keygrip、tsscmp、debug、ms、safe-buffer、depd、http-errors、on-headers、statuses、toidentifier 保留其 MIT 许可；inherits 与 csrf-sync 保留 ISC，setprototypeof 保留 ISC。以各包原始 LICENSE 为准。测试对许可文件存在和原始字节均作校验。

这些是官方 GitHub 源码夹具，不是下载并校验过 npm 压缩包；npmArchiveIntegrityVerified 为 false。csrf-sync 仓库没有发布 lib，本批使用现有 Node 24.22.1 的 stripTypeScriptTypes 擦除原始 TS 类型，只把类型重导出相对路径补为 .mjs。生成结果逐字对照相同转换，不声称执行了 npm 发布构建或通过 tsup 构建。没有引入近似版本或替代 CSRF 实现。

## 执行范围

真实 Node HTTP Server/Client 仅监听 127.0.0.1 随机临时端口；请求和响应通过 socket 传输。真实 cookie-session、cookies、keygrip、tsscmp 执行序列化、签名及校验，csrf-sync 执行令牌生成与请求保护，账号用已有固定 node-persist 4.0.4 在临时目录落盘。会话密钥每次仅夹具内随机生成，不保存、不输出。

直接执行候选 server-main 的 cookie/CSRF 配置段、退出优先路由段及实际 ping 会话写入函数；执行固定 users 的初始化、密码哈希、版本、setUserData 和 requireLogin，以及原始密码登录与退出处理函数。page fence 与固定授权/control 模块直接导入。实际 ping extend 写入会话 touch，再由真实 cookie-session 签名回写并经客户端解码断言。

Express 没有安装，也没有被复制或模拟为真实实现。最小路由适配器负责路径挂载、响应便捷方法和 JSON 请求体读取；账号函数仍由真实源文本定向提取执行，未启动完整 users 模块或 server-main。限流器、路径配置及八域 server drain 返回值仍为显式夹具。不能把本批当作 Express、完整服务、设置文件写入、八域真实排空或浏览器验收。

## 验证结果

九项 Node 测试通过，无失败、取消、跳过或待办：来源字节及版本、五条 HTTP 场景、全部依赖解析、TS 转换一致性，以及元数据/源文件/额外影子文件/软链变异拒绝。

五条 HTTP 场景覆盖正常两阶段 ACK、服务排空期间退出、开放页面退出、停写后账号改写意图撤销，以及排空期间六百次真实 HTTP 轮询后仍完成 ACK。每次通过真实会话/CSRF链校验持有有效 CSRF 的匿名会话仍被拒绝、缺失或错误 CSRF、错误密码、正确密码登录、文档绑定、缺失页面票据、实际 ping 写会话、cookie 内容篡改以及缺失签名。停写拒绝后写入计数不增加。退出清空 cookie，旧 cookie/票据不能恢复写入。ACK 后错误 CSRF 的退出不会撤销健康结果；正确退出则立即撤销。账号改写意图即使最终返回 423，也使宿主终止并取消本轮。

run-verification.sh 需要显式传入已经验证的候选树 STSYNC_PATCHED_TREE 和既有 node-persist 源码夹具 STSYNC_VENDOR。脚本只在每个子进程的独立临时目录复制已验证依赖、产生 CSRF 类型擦除派生文件并运行测试，无安装或网络步骤。test-results.txt 为基线结果。

完整 Express 八十五包路线、完整模块启动、生产实例、持久浏览器、Windows/Android 闭环及外部写者排除仍未验证。候选 server drain 新增域时，须同步显式夹具并重新执行本组测试，不得以旧八域结果替代新域验证。

## 执行前验证及整合

http-worker 独立调用执行前验证。下载清单、来源清单与完整嵌套锁清单的 SHA-256 固定在校验器代码中，不能仅修改清单后自洽通过。拒绝重复路径、路径逃逸、软链、缺失与额外影子文件；五十一个源文件必须与固定 Git blob 一致，十五包全部运行依赖必须解析到正确锁位置。既有 node-persist 及两项依赖的十个文件亦按既有 vendor-files 摘要逐字验证后复制，执行前不加载第三方模块。动态 CommonJS 解析额外限制在两组已核验临时目录内，避免可选模块落到外部搜索路径。

类型擦除输出只存在于每次新建的临时目录，测试完成后清理。被跟踪源目录不生成可执行派生文件。变异测试只调用验证器，恶意源语句不执行。integration-wrapper.test.mjs 用于放入 integrations/sillytavern/tests，目录主体放其 real-auth-http 子目录，再由统一检查器包含该 wrapper。wrapper 启动独立测试进程，五条 HTTP 场景各自再启动独立进程。

六百次轮询每次都经真实 cookie 反序列化、固定账号读取及 CSRF 检查，返回 204；解除人工排空等待后成功完成 recheck ACK。此项验证请求数量压力，不等价于三十秒真实后台工作或浏览器持久在线。


CommonJS 解析边界只限制该夹具的后续解析目标，不是安全沙箱，也不是 ESM 或预先注入 require cache 的完整防护。当前通过独立新进程与私有临时目录隔离，没有专门的 require cache 注入或运行期逃逸变异测试。源码在验证和复制期间必须静止，不声称抵御恶意并发文件系统改写。
