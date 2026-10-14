# 公共核心

本目录维护两端共用的内容模型、共同历史、三态判定、计划与裁决语义。核心保持平台无关，不依赖 Qt、Android 或运行宿主：电脑应用直接调用，Android 通过 JNI 边界接入（见 [Android 端技术设计](../../docs/android/Android端技术设计.md#2-应用结构)），两端用同一批[固定样本](../tests/fixtures/README.md)核对结果。

需求与联合语义的主来源是[双端协同实施约定](../../docs/shared/双端协同实施约定.md)，消息格式见[协议规范](../protocol/README.md)。

## 1. 模型职责

| 模块 | 职责 |
| --- | --- |
| 内容身份 | 文件大小与摘要组成的内容身份，时间戳只用于展示和变化提示；摘要由核心内置的 SHA-256 计算 |
| 相对路径 | 映射内相对路径的规范化、目标兼容校验与大小写碰撞检查 |
| 判定 | 依据共同历史、本端状态和对端状态计算动作、方向与原因 |
| 计划 | 生成可执行条目、保护标志与汇总，承载逐项裁决与批量裁决 |
| 共识 | 只按已验证结果推进基线，并报告未推进项及原因 |

## 2. 内容身份与共同历史

内容身份由大小与摘要构成，时间戳不参与相等判断。摘要是内容的 SHA-256，由核心自带的实现按字节流计算，不依赖 Qt、OpenSSL 或平台库，两端因此得到同一摘要；从对端收到的摘要只做十六进制形式校验，不重新计算。共同历史区分已确认存在、已确认删除与未知历史：缺少可信历史时，缺失状态不能证明另一端执行过删除。

共识基线按映射与设备对维护条目状态。文件块接收、完整校验、部署落盘和关联验证分别确认，只有完成且验证通过的条目推进基线；未确认、失败或跳过的条目保持原状，并返回原因供恢复计划使用。

## 3. 三态判定

判定输入为基线、本端与对端三份状态，输出动作、方向、变更类型、原因码与是否需要裁决。方向指影响落点：`to_remote` 表示对端变化，`to_local` 表示本端变化。

| 动作 | 方向 | 原因码 | 条件 |
| --- | --- | --- | --- |
| confirm_identical | 无 | identical_content | 两端内容一致，确认并建立共识 |
| confirm_deletion | 无 | both_deleted | 基线存在，两端均无内容 |
| copy_local_to_remote | to_remote | local_only_unknown_history | 缺少可信历史，本端独有 |
| copy_remote_to_local | to_local | remote_only_unknown_history | 缺少可信历史，对端独有 |
| copy_local_to_remote | to_remote | local_modified | 仅本端相对基线修改 |
| copy_remote_to_local | to_local | remote_modified | 仅对端相对基线修改 |
| copy_local_to_remote | to_remote | local_re_added | 基线为删除，本端重新出现 |
| copy_remote_to_local | to_local | remote_re_added | 基线为删除，对端重新出现 |
| propagate_delete_to_local | to_local | remote_deleted_local_unchanged | 对端删除，本端仍为基线内容 |
| propagate_delete_to_remote | to_remote | local_deleted_remote_unchanged | 本端删除，对端仍为基线内容 |
| conflict_content | 无 | content_conflict | 两端均修改且内容不同 |
| conflict_content | 无 | divergent_unknown_content | 两端与基线一致却互不相同，基线内容不可用 |
| conflict_same_name | 无 | same_name_added_twice | 同一位置两端各自新增不同内容 |
| conflict_delete_modify | 无 | delete_vs_modify | 一端删除，另一端修改 |
| none | 无 | no_content | 基线无记录且两端均无内容 |

前三类冲突需要逐项裁决。具备已验证合并能力的内容类型会把合并可用性随判定返回，界面据此提供合并入口；没有合并能力时保持逐项裁决。

## 4. 计划与裁决

计划条目包含动作、方向、保护标志、裁决状态与裁决键。复制类条目默认携带覆盖前备份与暂存校验，删除类条目携带回收站保护；保护标志按实际将执行的动作计算，供执行阶段逐项使用：未裁决的冲突与跳过条目不带保护，冲突裁决为复制后即获得覆盖前备份与暂存校验，裁决为删除后即获得回收站保护。

裁决只作用于冲突条目。独立新增与单端修改保持各自的同步任务，批量裁决只改变被选中的冲突条目，其余条目的判定与决议不变。保留双方副本的方案需要为副本指定目标名称，不能由批量操作代填。

## 5. 路径规则

两端各自报告文件系统规则，校验使用目标端的规则集。绝对路径、盘符、设备路径前缀、目录穿越、保留设备名、控制字符与超长组件属于阻塞问题；反斜杠字面含义、组合字符序列与超出 ASCII 的大小写折叠属于提示问题，进入目标兼容预览而不阻止同步。

大小写碰撞按目标端折叠规则检查：目标端区分大小写时按原样比较，不区分时使用 ASCII 折叠。非 ASCII 名称的大小写行为记为提示，交由预览确认。

## 6. 当前范围

已实现内容身份、相对路径规则、三态判定、计划与裁决语义、共识推进与共享样本。结构化类型的内容合并、跨文件关联写回、事务恢复计划与暂存校验属于后续阶段，按[电脑端实施计划](../../docs/desktop/电脑端实施计划.md)的 P3 交付。