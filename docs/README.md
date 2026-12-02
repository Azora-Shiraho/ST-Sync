# 项目文档

本目录维护 ST-Sync 的用户指南、产品主来源、跨模块技术方案、发布资料、构建环境说明以及历史验收归档。各代码模块的专属设计、实施计划与调研资料位于各自模块下的 `docs/` 目录。

## 1. 面向用户的文档

| 阅读目的 | 入口 |
| --- | --- |
| 了解产品功能与适用范围 | [需求与功能总览](product/需求与功能总览.md) |
| 在 Windows 上安装、连接手机与升级 | [Windows 便携版使用说明](user/Windows便携版使用说明.md) |
| 在 Android 上安装、升级与保护已有资料 | [Android 版安装与升级说明](user/Android版安装与升级说明.md) |
| 查看常见问题与故障排查 | [常见问题与排查（FAQ）](user/常见问题与排查.md) |
| 排查同步错误提示 | [用户错误码对照](user/用户错误码对照.md) |
| 选择发行版本、查看发布说明与第三方材料 | [发布资料入口](release/README.md) |

## 2. 跨模块设计与工程总览

| 内容 | 主来源 |
| --- | --- |
| 技术方向、系统职责与下载源策略 | [技术方案](shared/ST-Sync-技术方案.md) |
| 仓库组织、安装布局、目录范围与映射 | [仓库与安装目录设计](shared/仓库与安装目录设计.md) |
| 公共身份、协议、状态、判定、确认与联合阶段 | [双端协同实施约定](shared/双端协同实施约定.md) |
| 更新执行方、源码分类与程序版本对齐 | [更新与同步协同设计](shared/更新与同步协同设计.md) |
| 酒馆资料、关联关系与插件存储规则 | [酒馆数据与插件同步设计](shared/酒馆数据与插件同步设计.md) |
| 配对设备一键同步设计 | [配对设备一键同步设计](shared/配对设备一键同步设计.md) |
| 完整状态接续系统设计 | [完整状态接续实施设计](shared/完整状态接续实施设计.md) |
| 首版必验流程、复验条件与补充专项 | [首版验证范围](shared/首版验证范围.md) |
| 构建组合、预设与验证入口 | [构建与验证环境](构建与验证环境.md) |
| 阶段进展、门槛结论与待决事项 | [工程实施状态](工程实施状态.md) |

## 3. 各模块文档入口

| 模块 | 模块入口 | 模块文档与局部规则 |
| --- | --- | --- |
| 电脑端应用 | [apps/desktop/README.md](../apps/desktop/README.md) | [电脑端技术设计](../apps/desktop/docs/电脑端技术设计.md)、[实施计划](../apps/desktop/docs/电脑端实施计划.md)、[调研依据](../apps/desktop/docs/电脑端调研依据.md)、[局部规则](../apps/desktop/AGENTS.md) |
| Android 应用 | [apps/android/README.md](../apps/android/README.md) | [Android 端技术设计](../apps/android/docs/Android端技术设计.md)、[实施计划](../apps/android/docs/Android端实施计划.md)、[调研依据](../apps/android/docs/Android端调研依据.md)、[局部规则](../apps/android/AGENTS.md) |
| 公共核心 | [core/README.md](../core/README.md) | 判定、计划、共识、目录识别与范围语义 |
| 协议规范 | [protocol/README.md](../protocol/README.md) | [bootstrap-v1](../protocol/docs/bootstrap-v1.md)、[bootstrap-v2](../protocol/docs/bootstrap-v2.md)、[局部规则](../protocol/AGENTS.md) |
| JNI 边界 | [jni/README.md](../jni/README.md) | 公共核心到 Android 的 JNI 导出规范 |
| SillyTavern 集成 | [integrations/sillytavern/README.md](../integrations/sillytavern/README.md) | [Android 1.19.1](../integrations/sillytavern/android-1.19.1/README.md)、[源码图](../integrations/sillytavern/runtime-graph/README.md)、[局部规则](../integrations/sillytavern/AGENTS.md) |
| 测试与固定样本 | [tests/README.md](../tests/README.md) | [固定样本说明](../tests/fixtures/README.md)、[Android 测试](../tests/android/README.md) |
| 工具与打包 | [tools/README.md](../tools/README.md) | [候选包制作](../packaging/README.md) |

## 4. 历史验收与证据归档

各阶段历史验收记录、设备证据与候选快照统一归档在 `docs/archive/evidence/`，保留原快照事实，不作为当前使用入口：

- `docs/archive/evidence/legacy-2026-10/`：早期（2026-10）电脑端与双端验收记录
- `docs/archive/evidence/验收证据/`：阶段验收记录与清单（中文命名）
- `docs/archive/evidence/evidence/`：候选批次与集成验证记录（2026-11）
- `docs/archive/evidence/validation/` 与 `docs/archive/evidence/root-evidence/`：专项核验与来源摘要

## 5. 维护约定

- 代理作用范围、写入边界与共享约定见仓库根 [AGENTS.md](../AGENTS.md)。
- 工程文档随实现同步更新：能力通过门槛后写入[工程实施状态](工程实施状态.md)，未通过的能力保持验证状态；协议或公共语义变化先更新主来源，再同步实现与样本。
- 文档只描述当前状态与当前约定，不写程序片段；命令与可执行示例保留在脚本和程序文件中。
