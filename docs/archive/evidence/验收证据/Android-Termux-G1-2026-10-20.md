# Android Termux G1 验收记录

## 验收环境

| 项目 | 实际环境 |
| --- | --- |
| 设备 | Redmi 23049RAD8C，Android 16 |
| 测试应用 | 独立 `layoutQa` 变体，包名 `stsync.android.layoutqa` |
| Termux | 0.118.3 |
| 调用方式 | Termux 官方 RUN_COMMAND 服务与 PendingIntent 回执 |
| 工作路径 | Termux 私有目录下 `.stsync-qa/termux-测试` |

测试数据限制在 Termux 专用目录。Termux 的外部应用调用设置由设备使用者在 Termux 中手动启用。

## 结果

| 场景 | 结果 | 观察值 |
| --- | --- | --- |
| 系统授权 | 通过 | Android 系统确认后授权生效；撤销后命令操作不可用 |
| 权限拒绝 | 通过 | 在 Android 授权对话框选择拒绝后，界面显示未授权且命令不可提交 |
| 重新授权 | 通过 | 系统流程初次授权成功；拒绝后因系统标记为固定拒绝，通过 ADB 恢复独立测试包权限 |
| 外部调用设置 | 通过 | 使用者在 Termux 中手动启用后，真实命令可返回结果 |
| 中文独立参数 | 通过 | Termux `printf` 回执包含中文文本与请求标识，退出状态为 0 |
| 中文工作路径 | 通过 | 在专用中文目录内读取版本与执行回执，退出状态为 0 |
| 非零退出 | 通过 | 固定 `false` 命令返回退出状态 1 |
| 命令入口错误 | 通过 | 固定的不存在入口返回 Termux 错误码 150；界面显示入口不可用原因 |
| 超时 | 通过 | 本机停止等待后显示超时；受限进程在 Termux 端 3 秒时限后结束 |
| 主动停止等待 | 通过 | 取消本机回执等待后，受限进程仍按时限自行结束 |
| Node.js | 通过 | 版本 `v24.18.0`，退出状态为 0 |
| Git | 通过 | 版本 `2.56.0`，退出状态为 0 |
| npm | 通过 | 版本 `11.20.0`，退出状态为 0 |

## 证据

- [命令成功与 Node 版本](Android-Termux-G1-2026-10-20/命令成功与Node版本.png)
- [固定命令入口失败](Android-Termux-G1-2026-10-20/固定命令入口失败.png)
- [系统拒绝后的权限状态](Android-Termux-G1-2026-10-20/系统拒绝后的权限状态.png)
- 本轮 ADB 现场核对：独立 `layoutQa` 的 `com.termux.permission.RUN_COMMAND` 为 `granted=true`；从运行环境页重新提交固定中文参数探测，界面显示退出状态 0。截图与权限状态位于 `build/evidence/android-termux-g1-20261020/current-adb-check`。
- `:app:assembleLayoutQa` 构建成功；安装与操作范围仅为独立 `layoutQa` 包。

## 尚未验证

未安装 Termux 的设备路径尚未在另一台设备上操作验证。命令回执目前只覆盖固定探测项。代理、能力探测与生命周期另见 [Android Termux G2 代理验收记录](Android-Termux-G2-2026-10-20.md)。酒馆识别、依赖检查、日志查看、进程身份核验、运行意图恢复及启停尚未实现。Termux 私有目录和真实酒馆数据未由本轮 G1 命令读取或修改。
