# 协议模块代理规则

本文件适用于 `protocol` 及子目录，继承仓库根目录 [AGENTS.md](../AGENTS.md)。

## 必读路由

| 任务 | 必读 |
| --- | --- |
| 帧头、消息类型、能力名、错误类别与限额 | [README.md](README.md) |
| 完整树初始化协议（v1 / v2） | [bootstrap-v1.md](docs/bootstrap-v1.md)、[bootstrap-v2.md](docs/bootstrap-v2.md) |
| 双端协同语义与联合验收 | [双端协同实施约定](../docs/shared/双端协同实施约定.md) |
| 固定样本生成与核对要求 | [固定样本说明](../tests/fixtures/README.md) |

## 局部约束

- S0 冻结的 32 字节帧头、消息类型编号、标志位、资源上限与错误类别属于双端公共契约；主版本号内只允许追加可选字段与新增能力名。
- 涉及不兼容变更或新增能力、消息字段时，先更新 [README.md](README.md) 或 `docs/` 下对应协议规范，再同步 C++ 实现、JNI 边界、固定样本与两端测试。
- 64 位长度、偏移与纳秒时间戳在 JSON 控制内容中发送端一律编码为十进制字符串，避免跨端数值精度丢失。
- 修改本目录后必须重新生成并核对 `tests/fixtures/protocol`，确保 C++ 单元测试、JVM JNI 核对与 Android 端对同一批样本结果一致。
