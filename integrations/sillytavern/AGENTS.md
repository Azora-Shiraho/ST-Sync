# SillyTavern 集成代理规则

本文件适用于 `integrations/sillytavern` 及子目录，继承仓库根目录 [AGENTS.md](../../AGENTS.md)。

## 必读路由

| 任务 | 必读 |
| --- | --- |
| 补丁批次、屏障约束与检查入口 | [README.md](README.md) |
| Android 1.19.1 集成说明 | [android-1.19.1/README.md](android-1.19.1/README.md) |
| 源码图清单与只读核验 | [runtime-graph/README.md](runtime-graph/README.md) |
| 完整状态接续系统设计 | [完整状态接续实施设计](../../docs/shared/完整状态接续实施设计.md) |

## 局部约束

- 许可边界：含 SillyTavern 上游代码片段及修改的补丁与辅助文件保留上游 GNU AGPL v3 许可（见 [LICENSE-AGPL-3.0.txt](LICENSE-AGPL-3.0.txt)），不得改标为仓库自有 Apache-2.0；第三方依赖夹具保留原许可文件。
- 输入绑定：`baseline.json` 与对应清单按 SHA-256 与 Git blob 精确绑定上游提交，不得按版本号字符串放宽兼容性校验。
- 隔离执行：准备器与 `run_checks.py` 的输出仅写入仓库 `build` 下的新建隔离目录，不下载依赖、不连接用户真实酒馆资料。
- 生产门槛：未通过联合验收的离线候选开关与实验控制器保持默认关闭，不得将离线夹具通过表述为生产可用。
