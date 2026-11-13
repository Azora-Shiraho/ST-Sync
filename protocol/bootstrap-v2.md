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

容量预算必须包括路径元数据、目录/SQLite开销、排序和双份payload峰值。当前原生捕获验证仍有64MiB/8192项上限；本协议升级本身不取消该上限。扩容须独立提供有界磁盘spool、活动句柄及同一快照完整树证据。
