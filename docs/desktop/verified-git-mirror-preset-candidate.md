# 按仓库匹配的 Git 镜像预设候选

基于 4cfd4f6（含首次设置前隐藏安装配置），整合 b38e676 的来源 UI/旧值兼容。源码候选，未编译、下载、克隆、运行镜像内容或操作用户设备。

## 范围与证据
唯一预设：官方 https://github.com/SillyTavern/SillyTavern（以及精确 .git 形式）→ https://gitee.com/mirrors/sillytavern.git。2026-11-19 公开网页 release 引用 06bde939fb1e9c4c8d8641d810f0a916b5bce127 与官方对应提交相同，服务标注按日同步。不是实际 clone/fetch 核验，可能滞后，缺少提交时正常失败，不自动换源。
Launcher 的仓库/引用完整性未确认，不录入端点。镜像任务需要获取 Launcher 时，计划阻止并要求明确选择官方源；不会把酒馆镜像套到 Launcher，也不静默回退。

## 真实调用链
InstallPage → InstallRequest → plan_install → InstallController::fetch_into_staging / 默认 run_install_step：
- 新 ST clone 参数保留官方 URL，仅该 Git 子进程环境携带已知 URL 改写，暂存与发布原流程不变。
- ST 更新在执行前用本地 git config 读取 origin，要求唯一精确官方 URL；抓取参数使用精确 Gitee 地址及 origin 追踪引用 refspec，不改存储 remote，不做前缀匹配任意仓库。
- checkout 不访问新的外部端点；自定义仓库/扩展/外部命令不套用预设。
- 未改用户全局 Git 配置或代理。未将 Node/npm 镜像纳入 Git；运行组件与 npm 不随此预设切换。

## 来源与旧状态
设置、向导、安装页仅“自定义 Git 地址”显示输入框；Gitee 镜像为只读选项与说明。
新预设持久来源写 mirror-preset-v1。旧 mirror+非空gitMirror只读解释为custom，地址保留，不强制改默认；选官方/预设不清除自定义草稿。
安装请求用内部 builtin:gitee-st-v1 标识，不把标识当 URL。恢复任务的旧自填镜像/前缀及原地址仍保留，但旧镜像 journal 的继续执行明确阻止，等待单独显式迁移，绝不把旧镜像请求静默解释为自定义仓库或新预设。引擎收到未迁移旧镜像请求也明确阻止，原 journal 不被此迁移代码改写。

## 定向检查和未完成项
静态核对精确匹配、伪前缀拒绝、clone保留官方参数、fetch的origin前置检查、UI三态与旧URL保留。既有本地Git验证中“任意前缀改写”旧期望替换为新预设离线计划断言，没有执行预设网络步骤，也没有扩大测试矩阵。

尚未实际验证镜像clone/fetch、迟滞/缺少提交错误、恢复journal新旧来源转换或Windows构建。Launcher无可用预设；此补丁不宣称“所有Git都已镜像”。外部Launcher脚本、扩展管理、用户自行运行Git均不拦截。自定义现有工作区仍沿用原origin更新语义，不擅自重写用户remote。

## 防回退与旧任务限制
预设更新在 checkout 前执行本地祖先关系检查，要求现有 HEAD 是目标提交祖先（相同也允许）。目标缺失、落后、分叉或无法检查都阻止检出；不自动降级、不自动回官方。此检查尚未实际运行。旧自填镜像的中断任务目前被明确保留并阻止续作，未实现显式迁移工作流；不能声称该类恢复已兼容。界面与任务标题明确标为 Gitee 第三方镜像。
