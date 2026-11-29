# 活宿主源目录对象绑定

基于 b43ca8b3308e7c76933c7f3b013a85d1cefdb467。此前授权与活宿主资料根只比较 canonical 路径，原目录移走后同路径建立新目录可能保留有效观察。

真实 granted live drain 现捕获目录原生对象，并在授权复核、每次 IPC 前后和最终观察时核对原对象身份。Linux 保持文件描述符并比较设备号与 inode；Windows 保持不共享删除的目录句柄并比较卷号与文件 ID。持有对象随 worker 状态共享，取消先使观察失效，排空后才释放最后句柄。诊断裸 grant 字符串入口不因此获得授权。

## 验证范围

- Linux GCC 14、Qt 6.11.2 严格构建桌面测试目标 84 步通过。
- 定向测试 16/16：runner 8 项、hold 与目录对象 8 项。实际临时目录同名替换使观察失效且不再发送 IPC；符号链接、相对/不存在/普通文件均拒绝；取消时对象留存至 worker 排空。测试显式验证目录内容仍可写，不将对象身份偷换为写者排除。
- 完整 desktop_engine 尝试已主动终止；停止前日志含 10 项失败（配置校验、工具探测、子进程参数、端口占用、安装及恢复用例），尚未逐项归因，不能宣称全量通过或断言全部属于环境问题。完整已捕获日志随本记录保存。
- 上述首轮 Linux 结果不包含 Windows；后续 Windows 结果及语义修正见下节。未执行 VSS，没有 GitHub Actions。

## 仍然不成立的能力

目录 anchor 不是不可变副本，不锁定子文件，不排除应用或外部写者。浏览器本地屏障、跨进程可信发行、VSS 与真实传输绑定仍待完成。ManagedLiveSourceHold 与 NativeBootstrapSource 的发布拒绝没有改动，不能据此发布完整 Beta。

## Windows 首轮构建问题与头隔离修复

49114e4 的 Windows 严格构建在 runtime_tests.cpp 失败：公开目录头导入 windows.h，提前加载 winsock.h，随后 ws2def.h 报 sockaddr C2011，winsock2.h 的 fd_set/timeval 重复。现将所有平台头、句柄与实现移动到单独 cpp 的 PImpl，公共头只保留标准库声明；Windows cpp 内单独设置 WIN32_LEAN_AND_MEAN/NOMINMAX。目录捕获、身份比对及关闭语义不变。CMake 运行时源表包含新 cpp。

修复后 Linux C++20 Wall/Wextra/Werror/pedantic 独立编译链接及真实目录替换、符号链接拒绝通过；Windows 严格重构建及定向测试交本机验证，结果另记。此前 Windows 待验证声明不能读成通过。

## Windows 实测纠正：句柄不保证阻止重命名

be296f4 已在 Windows 严格构建通过，但定向测试 14/15，其中“句柄必然阻止重命名”断言失败。独立真实目录 probe 确认：持有句柄时 rename 成功，旧路径消失，matches 返回 false；因此对象身份检测正确，但此前阻止 rename 的假设不成立。

安全契约现明确为：每次复核仍须匹配原目录对象，不承诺禁止系统重命名。Windows 测试接受 OS 拒绝 rename 并保持原对象，或 rename 成功后拒绝不存在/同名替换路径；日志区分实际分支。runner 同名替换用例也扩展到 Windows，必须验证观察失效、无新 IPC、维护锁保留。内容冻结、外部写者排除和发布资格仍然不成立。本轮修改待 Windows 同事严格复验，不能把此前 14/15 宣称全绿。
