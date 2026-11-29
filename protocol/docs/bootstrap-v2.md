# 完整树初始化协议 instance.bootstrap.v2（未开放发布）

v2 是显式新能力，不替换 v1，不改变日常同步默认排除规则。双方必须实际声明 `instance.bootstrap.v2` 才能发送或接受 v2；未知能力/版本/策略拒绝，不降级后静默丢失内容。发布开关仍关闭，以下合同及隔离测试不代表真实 Windows 快照、联网或运行时验收。

## 绑定

沿用 v1 控制信封、操作和帧类型、32 项分页、规范十进制字符串计数、控制帧/内容块上限。每条 bootstrap 消息包含数值 `version: 2` 和 `tree_policy: "preserve-dependencies-v1"`。作业、实例、快照、版本和策略必须一致，包括恢复和错误绑定。

scope_digest 的规范 JSON 保留 source_relative/categories/mapping_id/root_id，并增加数值 version 和 tree_policy；categories 排序。v1 digest 完全不变。共享编码样例见 `tests/fixtures/bootstrap/v2-codec.json`。

## 完整条目

- file：7 字段 `kind="file"`、entry_id、path、category、object_id、size_bytes、digest。
- directory：恰好4字段 `kind="directory"`、entry_id、path、category。没有伪造的 blob、大小或摘要。
- entry_id 是全部条目的连续序号，不是文件序号。文件传输/验收消息只能引用 file，目录通过实际目录落盘核验，不能伪装成 file_verified。
- ready/finish/complete 分别包含 total_entries、total_files、total_directories、total_bytes；entries=files+directories，bytes只计文件。索引摘要包含每个目录和文件的 canonical JSON 行。
- 路径排序允许目录在其子项前，拒绝文件成为父项、别名、重复和跨类型冲突。目录不可推断替代显式条目，空目录必须保留并核验。

## 路径和执行边界

v2 专属策略允许 `.git`、`node_modules`、`.cache`、`__pycache__` 普通历史内容。仍整体拒绝 `.stsync`、`_sync-report`，以及路径逃逸、非法编码、DOS保留名、ADS、大小写冲突、链接/reparse/special对象。不能跳过 node_modules/.bin 链接后声称完整。

保留依赖不等于可执行或跨平台可运行：Windows原生依赖不保证兼容Android。隔离验证不调用 npm/Git hooks、不运行脚本、不自动激活插件或启动实例。v2 最终投影必须核对依赖目录内容，不能使用 v1 generatedDependencies 跳过整个 node_modules 的豁免。

## 恢复与容量

持久索引记录协议版本、策略、条目kind及全部计数，重启保持原绑定。旧作业仅按v1恢复，缺失/错版/混版失败关闭。任何未完成或不匹配的目录、文件、摘要、计数、能力，整批不发布。

当前 Windows 完整树路径采用接收端预算与本机上限中的较小值：文件内容总量最高 8 GiB，单文件最高 1 GiB，源目录中的文件与目录合计最多 99,999 项。浏览器状态文件另占一项及相应字节预算，完整作业最多 100,000 项。捕获 helper 接收同一份预算，逐文件流式交接；传输索引按每页 32 项读取。

源树元数据预算为 32 MiB 减去 1 KiB 预留。每项计入 256 字节基础开销，并按每个路径组件的 UTF-16 码元数计入四倍字节数及 64 字节开销。目录越深、名称越长，元数据占用越高；条目数低于上限仍须满足该预算。对端路径继续遵守公共协议的 4096 字节限制。

Android 按当前可用空间扣除预留量后的四分之一提出内容预算，接收、索引落盘和独立导入阶段继续检查剩余空间。空间需求包含路径元数据、目录与 SQLite 开销、排序文件、接收内容、完整导入副本、独立资料副本及运行副本。运行副本扫描上限为 500,000 项和 20 GiB，依赖准备与完整性核验沿用各自边界。

这些数值描述实现的准入上限。实际规模支持范围以同一候选的 Windows 快照、跨端传输、隔离部署及目标运行验收为依据。
