# 候选 45 实机记录

日期：2026-11-15。源码 cc95b2b，固定候选包含 45 个补丁、79 个输出、35 个上游输入；baseline SHA256 为 d234607c34000a807a2c6949c5623880523987c7392934ae4a554fb7857c7c8d。

Windows 主程序 SHA256 为 fe10f8552628ea7161a839917b0bb01ca7f20a4941331238daaa79c9f4adc9ca，捕获 helper 为 b97fc0dab526b13a3c7ccb887c801f702f19e4bb40da2eb314860c361f11fd73。Android 独立验收 APK SHA256 为 a02776b67a6c032f341d7e2b5782a63f4ad352ac598860f51510e3a119123854，保留数据升级后配对记录摘要一致。

## 实际流程

手机通过局域网连接电脑，从产品界面请求完整接续，电脑选择隔离源并确认原测试账号。来源保存、浏览器状态读取及持有校验进入 helper 资源交接，返回 capture-resource-channel、helper-exit=0x0000004a。手机接收零文件、零字节，没有激活副本。

退出码对应 NativeCopyParent 打开失败。实际目录权限符合私有目录策略；捕获作业使用正斜杠规范路径，Windows 原生逐层目录校验要求本机路径分隔符，故在 VSS 前拒绝。

cb99030 完成本机边界格式转换并重新构建，主程序 SHA256 为 604b973c1c4d062a5370ec5d3313264861ba41c271653f5c0a592b736c695986，helper 为 49d68806598c126fcaf6cfd3f249b7413e75a6aaa5b45e81fe1df73b305601f3。配合同一候选 45 APK 实机复验，私有目录步骤通过，捕获事务返回 capture-resource-channel、helper-exit=0x80070005（拒绝访问）。当前进程使用普通权限，具体原生调用阶段尚未单独证明。没有取得真实快照点回执，手机仍显示零文件、零字节。

本次权限失败后源端运行代次从 22 增至 23，重新打开页面并登录后自动恢复精确聊天和草稿。未手动选择角色。截图位于 build/evidence/android-betaqa-20261115/candidate45-native-access-denied.png 与 build/evidence/candidate45-browser/source-access-denied-restored.jpg。

c62a47b 在暂停页面前查询有效管理员或备份操作员组成员资格，权限不足时返回启动提示。Windows 实际令牌检查通过，主程序与 helper 完成本机构建；主程序 SHA256 为 f91855bad5dd0b4bff43d649f2063b8c5798732c1bec04c36c8cc5a09237d357，helper 为 6463040dec819256edf6e6e4e300168dc44b5c212a95b7c71aaa08df6f53fcc9。前置检查不修改权限、不触发管理员提示，也不证明实际 VSS 可用。此构建的提升权限实测待授权。

Android 独立包只读核对有 10 个失败历史作业，接收数量均为零，没有完成许可、暂存目录或运行实例激活。Windows 完整捕获预算为 8 GiB 总量、1 GiB 单文件、100,000 项及 32 MiB 元数据；Android 按可用空间保留后的预算协商和校验，运行副本上限为 20 GiB、500,000 项。规定规模在数值范围内，实际规模验收仍待完成。

## 管理员权限实测

2026-11-15，用户允许本次同账号管理员启动并通过产品界面启动受管候选、批准手机初始化。c62a47b 主程序及 helper 使用上述校验值，候选与 APK 保持 45。启动核验完成后运行代次为 24；测试聊天完成一次实际生成，保留未发送草稿。

23:43，本次 helper 返回 capture-resource-channel、helper-exit=0x80004005。Windows VSS 事件 8231 的快照集合标识与本次隔离作业记录一致，证明已发起快照创建请求；记录状态为 PENDING，尚未证明快照点完成、内容导出或资源清理完成。该记录保留，没有据此删除或认领系统快照。手机显示零文件、零字节。截图位于 build/evidence/android-betaqa-20261115/candidate45-elevated-native-failure.png。

失败后源端自动恢复为代次 25。打开新页面并登录原测试账号，自动回到精确聊天及草稿；继续生成的新用户消息和固定回复在页面可见，JSONL 实际落盘核对均通过。截图位于 build/evidence/candidate45-browser/source-elevated-failure-restored.jpg 与 source-elevated-failure-continued.jpg。

## 11 月 18 日模拟器调试

Android Studio 独立 API 35 模拟器运行候选 45 APK。经本机端口转发完成双端配对，授权源为隔离目录 beta-tavern。Windows 使用 ef63633 本机构建，受管源运行代次为 26。测试聊天和固定回复已核对落盘，浏览器保留未发送草稿。

模拟器发起完整接续并在电脑授权后，11 月 15 日遗留的 PENDING 恢复记录触发准入保护。未启动新一轮捕获，源端在该作业失败时保持运行，目标接收零文件、零字节。

Windows 在旧作业之后于 11 月 16 日 16:13 重启。11 月 18 日 13:41，在用户确认管理员提示后，按旧作业的精确快照 ID 调用 Windows 只读属性查询，返回 0x80042308。随后在原独占准入锁下核对旧记录的路径、时间和 SHA256，以原样封存到隔离证据目录，保留原 PENDING 内容与查询结果。未删除系统快照。该操作仅处理这一隔离测试记录。

0a984ff 保留事务首个失败阶段与错误，e145672 向发起端说明准入失败原因。helper 完成本机构建，SHA256 为 8c338bd04cbe6749a5319652cee9639ba4476d697d3e30fe19fd391801678881。下一次捕获使用该 helper 与仍在运行的 ef63633 主程序，e145672 的提示尚未用于模拟器实测。

## 源端恢复

失败后源端自动停止旧进程并启动新进程，运行代次从 20 增至 21。关闭旧冻结页，打开新页面并登录原测试账号后，自动选回精确角色聊天并恢复未发送草稿，没有手动选择聊天。浏览器控制台无错误。继续生成的用户消息及固定测试回复均在页面显示，并核对 JSONL 实际落盘。

截图位于 build/evidence/candidate45-browser/source-auto-restored-chat-draft.jpg 与 source-auto-restored-continued.jpg；手机失败截图位于 build/evidence/android-betaqa-20261115/candidate45-helper-parent-failure.png。该结果覆盖本次捕获失败后的源端新进程、精确聊天及草稿恢复。

## 未完成范围

真实 VSS 快照点、完整 Windows 到 Android 传输、手机部署启动与浏览器恢复、规定规模及其他关键失败路径尚未通过。当前候选仅覆盖固定来源、无第三方扩展、单人非流式 GenericTextgen 路径。原实例只读核对发现 7 个第三方扩展；其中存在独立浏览器数据库与脚本写者，当前候选资格明确拒绝，尚不能承诺原实例完整接续。Beta Release 尚未发布。
