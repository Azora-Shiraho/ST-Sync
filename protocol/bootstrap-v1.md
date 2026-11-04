# 大批量初始化协议 instance.bootstrap.v1

状态：合同与纯逻辑验证；能力仅在相应端完整接入并通过验收后发布。它不改变第 14 节日常共享的 4096 项限制，也不表示已有 APK 支持初始化传输。

## 协商与隔离

双方都声明 instance.bootstrap.v1 才能使用本扩展，协议主号仍为 1。沿用控制信封、帧类型、256 KiB 控制帧上限、64 KiB 发送块和逐块确认。扩展消息必须含顶层 bootstrap 对象。所有下述字段均放在该对象中，除公共信封外不得与旧清单字段混用。无能力时不得发送扩展，也不得静默退化成旧完整共享清单。

bootstrap 对象共有字段：version 为整数 1；op 为操作名；job_id、mapping_id、root_id 为 1 至 128 字节的非控制字符标识；snapshot_id 为同样的标识，prepare 时为空字符串；尚未 ready 的 cancel 也允许为空。公共 task_id 必须等于 job_id；request_id、session_id 非空。源端另将作业绑定认证设备，不接受仅凭可猜测 job_id 访问。所有大小、计数、序号均为规范十进制字符串，范围为 0 至 9223372036854775807，不接受 JSON number、负数或前导零。

## 请求与响应

| 帧 | op | 附加字段 |
| --- | --- | --- |
| task_submit (11) | prepare | source_relative、categories、max_bytes、max_file_bytes |
| task_submit (11) | resume | 与 prepare 相同，snapshot_id 必须为原快照非空身份 |
| task_result (13) | ready | scope_digest、index_digest、total_files、total_bytes |
| manifest_request (6) | page_request | sequence |
| manifest_response (7) | page | sequence、more、entries |
| file_request (8) | file_request | entry、stream_id |
| file_end (10) | file_end | entry、stream_id |
| task_status (12) | file_ack | entry、stream_id、transferred_bytes |
| task_result (13) | file_verified | entry、stream_id、transferred_bytes |
| task_status (12) | finish | scope_digest、index_digest、total_files、total_bytes |
| task_result (13) | complete | scope_digest、index_digest、total_files、total_bytes |
| task_cancel (14) | cancel | 无 |

source_relative 是当前授权根内的规范相对路径，可以为空。categories 为无重复的类别集合：source、user_data、plugins、other；source 必选。用户只选择可理解类别，不逐文件审批。源码必需文件及类别关联依赖由源端自动展开。未知内容属于 other，不得消失；排除的类别和可重建依赖必须在准备摘要中明确解释。上层只有在已解释所有排除且用户确认范围后才能发送 prepare。

max_bytes 和 max_file_bytes 是接收方按实际剩余空间、暂存、恢复点及本机依赖开销计算的正数预算，不是新固定总量上限。源端超预算必须失败，不能截断。日常同步的配额不适用于本扩展。

ready 声明不可变快照的全部选定文件数、字节数和两个摘要。total_files 必须为正；零字节文件允许。未选范围不得混入。接收端先核验 scope_digest 与自己批准的 prepare 一致，再开始分页。snapshot_id 必须是本次生成且绑定当前授权的身份，不因同名目录而复用。

page 每页 1 至 32 项，控制消息编码后仍须不超过公共上限；最后一页 more 为 false。sequence 从 0 连续递增。重连可重放已经持久化的页，但必须逐字节一致；验证器只接受下一页，重放处理由持久层在提交验证器前完成。每次只请求下一页，发送方不能无限推送页。全部页面完整结束前不得标记安装资料已就绪。

entry 字段为 entry_id、path、category、object_id、size_bytes、digest。entry_id 从 0 连续递增，用十进制字符串；path 为不超过 4096 字节的规范 Windows 兼容相对路径，禁止链接、越界与默认排除路径；category 属于四项类别之一；object_id 为 1 至 128 字节标识，表示业务对象及其关联组，不由显示名称充当身份；size_bytes 为十进制字符串；digest 为 sha256: 加 64 位小写十六进制。条目必须按公共 Windows 路径折叠键严格升序，防止跨页重复及大小写碰撞。路径层次中的文件/目录冲突还须由源端和接收持久层核验。

stream_id 为 1 至 4096 的整数。同一会话每个活跃编号只有一个所有者；二进制块没有 bootstrap 字段，必须通过已验证文件请求建立的所有权表路由。file_request/end/ack/verified 的 entry 必须与本 snapshot 持久索引完全相等，不允许仅比较路径。每文件长度和摘要全部验证后才能记录 verified。当前 V1 未完成文件从头重传，不承诺任意字节断点恢复；已完成文件复用前重新校验内容。恢复不扩大用户批准的范围。

接收端完成本地核验后发送 finish；源端核对其汇总与仍有效的原快照一致后返回 complete。该响应仅声明源快照完整，不证明接收文件存在。复用的已完成本地文件经重新校验计入本地 verified，不要求伪造已经结束的网络流回执。

complete 只能在页收齐、所有声明的文件均 verified 后接受。其中四个汇总字段必须与 ready 和实际累计相等，且快照、授权根不变。成功只意味着 ready_for_import，不意味着安装完成，不推进日常同步共识。

错误沿用现有 ErrorMessage 顶层 category、category_name、retryable、detail；另外附 bootstrap 绑定（version、op 为 error、job_id、mapping_id、root_id、snapshot_id）用于路由，ready 前 snapshot_id 可空。这是已有错误字段的保留，不将它们迁入 bootstrap。使用 bootstrap_error_to_json / bootstrap_error_from_json 处理；收到带 bootstrap 的错误不得送入旧 NativePush。接收端核对当前作业及阶段身份，detail 不是可执行指令。cancel 在 ready 前允许 snapshot_id 为空，但必须匹配认证设备、job_id、mapping_id、root_id 的当前准备作业；ready 后必须携带并匹配非空 snapshot_id。公共解码器只检查语法，服务端必须检查该阶段约束。cancel 停止后续扫描/文件块，保留已验证暂存；删除临时数据由单独本地操作决定。作业重连恢复发送 resume，携带原 job_id、非空 snapshot_id 及原 source_relative/categories 和预算；源端严格匹配原索引后返回 ready，禁止重建替代快照。恢复以原 job_id、snapshot_id 和原 prepare 范围查询当前索引为前提，源端不再拥有该快照时返回 stale_generation，不允许把新内容拼入旧作业。

## 摘要与安全收尾

scope_digest 的输入为如下四字段对象的规范 UTF-8 JSON：source_relative、categories、mapping_id、root_id。categories 按 UTF-8 字节排序。使用公共 write_canonical 形式（键按字节排序、紧凑分隔、不转义普通 UTF-8）。摘要为 sha256: 加十六进制。预算不属于资料范围，因此不加入范围摘要。

index_digest 为依 entry_id 顺序连接每个完整 entry 的规范 UTF-8 JSON，且每项后追加一个 LF 字节，对该字节流计算 SHA-256。不包含页边界，因此分页大小变化不改变索引摘要。没有对象额外字段参与摘要；新增字段需要明确版本扩展，禁止双方各自猜测散列规则。

接收验证器只保留计数、哈希状态、上一条路径键和当前页；平台用磁盘索引保存全部条目、流归属和已验证状态。禁止重新引入全量内存清单或每个文件一个普通 UI 任务。内存上限随页和块大小而非文件总量增长。

验证器证明收到的内容与声明索引一致，不能证明源端枚举本身没有遗漏。源端必须保证类别解析、依赖展开、排除报告和目录遍历完整；任何权限/读取失败、发现变动或无法解释的条目都使作业未完成。运行中用户资料须保存协调、暂停写入或可靠快照；不能仅靠时间戳称为一致备份。授权撤销、根变化和配对撤销在下一块边界停止。安装目标非空时保留恢复点并取得覆盖确认，不静默传播删除或覆盖。

## 实现接口与验证门槛

公共 bootstrap.hpp 提供独立消息模型、编解码、能力检查、范围/索引散列、流绑定与有界接收完整性验证器。接收平台必须在实际文件核验成功后按索引顺序提交 verified；不能把收到页当成文件已收到。持久化检查点必须原子保存，进程恢复重放已持久化页/verified 状态重建验证器。

桌面负责磁盘索引、后台扫描、授权检查和源文件内容服务。Android 独立 BootstrapStore/Controller 负责索引、暂存和恢复，NativeNode 按扩展字段/流所有权路由，InstanceSetup 仅接纳通过终结校验的作业。旧 NativePush/NativeInbox 不承担本协议。

上线要求双端同一组固定样本、5000 与 100000 文件的内存测试、乱序/重复/缺页、身份错配、预算溢出、路径冲突、未选类别、漏文件、摘要错误、提前结束、撤销、取消、低空间、重启恢复及旧端兼容通过。仅公共逻辑测试通过不得发布完整传输能力。
