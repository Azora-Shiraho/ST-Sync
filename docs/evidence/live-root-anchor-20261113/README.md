# 活宿主源目录对象绑定

基于 b43ca8b3308e7c76933c7f3b013a85d1cefdb467。此前授权与活宿主资料根只比较 canonical 路径，原目录移走后同路径建立新目录可能保留有效观察。

真实 granted live drain 现捕获目录原生对象，并在授权复核、每次 IPC 前后和最终观察时核对原对象身份。Linux 保持文件描述符并比较设备号与 inode；Windows 保持不共享删除的目录句柄并比较卷号与文件 ID。持有对象随 worker 状态共享，取消先使观察失效，排空后才释放最后句柄。诊断裸 grant 字符串入口不因此获得授权。

## 验证范围

- Linux GCC 14、Qt 6.11.2 严格构建桌面测试目标 84 步通过。
- 定向测试 16/16：runner 8 项、hold 与目录对象 8 项。实际临时目录同名替换使观察失效且不再发送 IPC；符号链接、相对/不存在/普通文件均拒绝；取消时对象留存至 worker 排空。测试显式验证目录内容仍可写，不将对象身份偷换为写者排除。
- 完整 desktop_engine 尝试在已有 native_bootstrap_snapshot_space_budget_keeps_metadata_reserve 之后长时间未继续，已主动终止，不能宣称全量通过。
- Windows 新增“最后持有者释放前拒绝重命名”用例尚未在 Windows 编译或运行。未使用实体电脑/手机，未执行 VSS，没有 GitHub Actions。

## 仍然不成立的能力

目录 anchor 不是不可变副本，不锁定子文件，不排除应用或外部写者。浏览器本地屏障、跨进程可信发行、VSS 与真实传输绑定仍待完成。ManagedLiveSourceHold 与 NativeBootstrapSource 的发布拒绝没有改动，不能据此发布完整 Beta。
