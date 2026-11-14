# 候选 45 实机记录

日期：2026-11-15。源码 cc95b2b，固定候选包含 45 个补丁、79 个输出、35 个上游输入；baseline SHA256 为 d234607c34000a807a2c6949c5623880523987c7392934ae4a554fb7857c7c8d。

Windows 主程序 SHA256 为 fe10f8552628ea7161a839917b0bb01ca7f20a4941331238daaa79c9f4adc9ca，捕获 helper 为 b97fc0dab526b13a3c7ccb887c801f702f19e4bb40da2eb314860c361f11fd73。Android 独立验收 APK SHA256 为 a02776b67a6c032f341d7e2b5782a63f4ad352ac598860f51510e3a119123854，保留数据升级后配对记录摘要一致。

## 实际流程

手机通过局域网连接电脑，从产品界面请求完整接续，电脑选择隔离源并确认原测试账号。来源保存、浏览器状态读取及持有校验进入 helper 资源交接，返回 capture-resource-channel、helper-exit=0x0000004a。手机接收零文件、零字节，没有激活副本。

退出码对应 NativeCopyParent 打开失败。实际目录权限符合私有目录策略；捕获作业使用正斜杠规范路径，Windows 原生逐层目录校验要求本机路径分隔符，故在 VSS 前拒绝。

cb99030 完成本机边界格式转换并重新构建，主程序 SHA256 为 604b973c1c4d062a5370ec5d3313264861ba41c271653f5c0a592b736c695986，helper 为 49d68806598c126fcaf6cfd3f249b7413e75a6aaa5b45e81fe1df73b305601f3。配合同一候选 45 APK 实机复验，私有目录步骤通过，捕获事务返回 capture-resource-channel、helper-exit=0x80070005（拒绝访问）。当前进程使用普通权限，具体原生调用阶段尚未单独证明。没有取得真实快照点回执，手机仍显示零文件、零字节。

本次权限失败后源端运行代次从 22 增至 23，重新打开页面并登录后自动恢复精确聊天和草稿。未手动选择角色。截图位于 build/evidence/android-betaqa-20261115/candidate45-native-access-denied.png 与 build/evidence/candidate45-browser/source-access-denied-restored.jpg。

## 源端恢复

失败后源端自动停止旧进程并启动新进程，运行代次从 20 增至 21。关闭旧冻结页，打开新页面并登录原测试账号后，自动选回精确角色聊天并恢复未发送草稿，没有手动选择聊天。浏览器控制台无错误。继续生成的用户消息及固定测试回复均在页面显示，并核对 JSONL 实际落盘。

截图位于 build/evidence/candidate45-browser/source-auto-restored-chat-draft.jpg 与 source-auto-restored-continued.jpg；手机失败截图位于 build/evidence/android-betaqa-20261115/candidate45-helper-parent-failure.png。该结果覆盖本次捕获失败后的源端新进程、精确聊天及草稿恢复。

## 未完成范围

真实 VSS 快照点、完整 Windows 到 Android 传输、手机部署启动与浏览器恢复、规定规模及其他关键失败路径尚未通过。当前候选仅覆盖固定来源、无第三方扩展、单人非流式 GenericTextgen 路径。原实例只读核对发现 7 个第三方扩展；其中存在独立浏览器数据库与脚本写者，当前候选资格明确拒绝，尚不能承诺原实例完整接续。Beta Release 尚未发布。
