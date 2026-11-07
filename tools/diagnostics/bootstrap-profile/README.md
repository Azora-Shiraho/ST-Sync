# 初始化验证副本分阶段计时

## 用途与边界

仅供专用合成样本调查，不修改仓库源码，不提高测试时限，不跳过空间检查或缓存可用字节，不改变复制、取消、清理与发布判断。实体电脑上的构建仍须有用户授权。生成文件与日志保存在独立构建目录，不放入受跟踪工具目录；本工具不上传文件。

## 输入与文件

run_profile.ps1 接受 Repo、QtBin 与 Python 参数，要求已授权的 MSVC 开发者环境、CMake、Ninja、Qt 6.11.2 和 Python。执行命令与选项均在脚本内；脚本使用 windows-msvc-strict 预设，不要把配置或编译输出接入 Tee-Object 管道。

脚本核对每个筛选条件恰好执行一个用例，分别保存测试退出码和分阶段统计；任何用例失败时，全部计时完成后仍以失败结束。summary 中的 thread_finished 只表示工作线程退出，不表示快照成功、测试通过或生产能力可用。

测试进程的标准输出与标准错误通过进程 API 分别捕获，避免 Windows PowerShell 5.1 将计时标准错误包装成 NativeCommandError。合并日志按标准输出、标准错误分段保存，不保留两条流之间的原始交错顺序；每条计时流内部的事件顺序和墙钟值保持不变。

make_overlay.py 要求输入源文件、输出目录与预期 SHA-256；所有替换位置也必须匹配。当前原文件摘要为 07f2006fc06a1b981d0e21e55c093d873191466e7eb59115e0606878a0d274c6。仓库要求 LF，源文件漂移时必须停止并复核，不可跳过校验。

inject_profile.cmake 在配置结束时只替换 stsync_desktop_test_support 的单个源文件，要求显式启用、独立 bootstrap-profile 构建目录、fixture 属性及源文件、空间查询策略头文件、生成文件和计时头文件摘要一致。STSYNC_BOOTSTRAP_PROFILE_OVERLAY_DIR 可指定独立证据目录；未指定时使用注入脚本同级的 overlay。生产目标不变。

bootstrap_profile.hpp 使用固定容量线程局部计数器，不动态分配，不记录原始路径或文件内容。析构与记录函数不抛 C++ 异常，stderr 写入失败不改变作业结果。原来的每次查询和判断均保留。

## 读数

stderr 中 STSYNC_BOOTSTRAP_PROFILE 开头的行为 JSON。每个副本有独立 id；仅记录开始、首次进入各检查点、每 256 个已完成文件、排序与复验边界及最终汇总。

时间为纳秒墙钟值。scan 包含复制、安全检查和元数据操作，sort 包含外排序与其空间检查，verify 为源树复验。storage_query 包含空间查询策略及实际发生的构造与显式 refresh；storage_construct 和 storage_refresh 是其子项，不可与父项重复求和。本候选复用卷解析，构造次数可以少于刷新次数；每个未被取消拒绝的检查仍刷新可用空间。

检查点分别记录次数、总耗时、最大耗时、实际空间查询耗时和预算参数总和。预算参数总和不等于落盘字节数。拒绝检查点可以有调用而无实际查询；当前摘要使用本阶段通过检查的观察，不再有额外的未验证空间查询。

从 scan 减去 payload、file_metadata、directory_metadata、exclusion_metadata 的 query_ns，可估计除空间查询外的扫描开销。原测试仍可能在 15 秒或 60 秒处失败；最终 done 包含超时后可能发生的取消/清理，须同时查看最后的 scan_progress、sort_begin，不得把仪表运行当作回归已修复。

summarize.py 支持 UTF-8、UTF-8 BOM 和 Windows PowerShell 的 UTF-16 日志。它保留不完整运行的最后检查点，拒绝缺少起始记录、倒退或完成后继续输出的记录；不会把包括父子项的耗时相加，也不会从线程结束推断测试通过。日志及概要都留在本机指定构建目录。

## 已核实事实与下一步

5002 文件在排序前已有 10004 次 payload/file_metadata 检查。取消合并样本为 1031 文件；空间拒绝合并样本为 1032 文件，另有一个目录与一个排除记录。所有合并注入点都在复制之后。

Qt 6.11.2 官方源码确认带路径构造函数经 setPath 调用 doStat，紧接的 refresh 再调用 doStat；Windows 两次均执行卷信息、设备标识、剩余空间与存储属性查询。已提供的 Windows 基线中，5002 文件运行约 62.8 秒，空间查询约 36.3 秒，其中构造约 35.8 秒、显式刷新约 0.56 秒。此数据属于旧实现，不是新候选的速度。

- https://raw.githubusercontent.com/qt/qtbase/v6.11.2/src/corelib/io/qstorageinfo.cpp ：73–76、134–140、334–337 行。
- https://raw.githubusercontent.com/qt/qtbase/v6.11.2/src/corelib/io/qstorageinfo_win.cpp ：90–103 行及辅助函数。

当前候选保留每个检查点的显式刷新和判断，仅复用有界的卷解析，并固定作业卷身份；策略、纯模型覆盖及限制见[初始化空间查询复用](../../../docs/验收证据/2026-11-07-初始化空间查询复用.md)。须用相同 Windows 样本和时限比较，并保留全部失败关闭测试。每文件提交、权限和路径核验、最终源复验及排序键重复解析也是候选，当前没有证据支持删减安全操作。

## 验证范围

GCC 14.2、C++20 严格警告下，Qt 无关计数器测试和 JSON 核验通过，覆盖重复 stop、拒绝、异常退栈、线程隔离与有限进度。模拟 CMake 项目确认仅替换 fixture 源文件、生产目标不变，并验证显式 overlay 目录。错误输入摘要被拒绝且未创建输出目录。

本目录有独立 CMake 测试入口，不需要 Qt，也不加入生产应用构建。Release 模式保留计数断言；一项 CTest 承载五项 Python 检查，覆盖计数器与 JSON、不完整记录、日志编码、源摘要及锚点漂移、复制操作保留、生产和接收测试目标不被替换、被篡改的计时头文件及空间查询策略头文件拒绝、未启用及混合生产宏拒绝。CMake 4.4.4、GCC 14.2 的严格 Release 构建与上述检查通过。

计数器的 ASan 与 UBSan 检查通过。LeakSanitizer 因云端 ptrace 环境报错，未完成泄漏检查；该限制不计为通过。

云端无 Qt：本候选的完整仪表化 NativeBootstrapSource、Windows 计时及 run_profile.ps1 尚未执行。模拟配置和纯策略测试不替代 Qt/MSVC 构建；未访问、编译或上传用户实体电脑上的项目。旧基线已定位构造开销，候选能否在原有 15 秒和 60 秒内通过仍须复验。
