# ST-Sync

ST-Sync 把酒馆的安装、运行、更新和双端资料同步收进一个原生应用，让你在电脑上管理好酒馆，再让手机接续同一份资料。

它面向同时使用电脑和手机玩酒馆的人：电脑端负责目录接管、官方 SillyTavern 的安装与运行、版本管理和同步编排；手机端既能独立启动酒馆，也能作为电脑端的同步节点。两端的聊天仍然使用官方酒馆页面。

## 能帮你完成的事情

- 接管已有的酒馆目录，或直接下载官方 SillyTavern，并在方向选中后自动准备 Node.js、Git 与依赖。
- 启动、停止、重启酒馆，查看运行状态与日志，出错时按记录恢复。
- 分别管理酒馆、Launcher、第三方扩展和服务端插件的版本，更新前保留恢复点。
- 在电脑与手机之间双向同步角色卡、世界书、聊天、设置和插件资料，冲突逐项预览与裁决。
- 覆盖前备份、删除进回收站、接收校验后落盘，中断后按事务记录恢复。

## 当前状态

电脑端已完成 P3 文件同步基础验收，包含目录接管、本机管理、真实目录预览、裁决、备份、回收站及事务恢复。既有服务接收窗口支持核对节点、读取清单、流式校验暂存和接收任务恢复，已在电脑端专用服务副本验证；真实手机连接待验收。原生局域网已通过 TLS 基础验证，双端同步与运行资料部署按联合门槛推进。Android A0 已通过构建、真机安装及公共样本核对。当前提供源码与验证工具，安装包与功能声明以实际验收范围为准。

## 开始了解

- 需求与功能范围：[需求与功能总览](docs/product/需求与功能总览.md)。
- 技术方向与目录约定：[技术方案](docs/shared/ST-Sync-技术方案.md)、[仓库与安装目录设计](docs/shared/仓库与安装目录设计.md)。
- 电脑端实施顺序与验收方法：[电脑端实施计划](docs/desktop/电脑端实施计划.md)。
- 手机端实施顺序：[Android 端实施计划](docs/android/Android端实施计划.md)。

## 参与开发

文档入口见[项目文档](docs/README.md)，其中包含产品与设计主来源、构建环境、验证记录与当前进展。协作要求与代理读取路径见 [AGENTS.md](AGENTS.md)，协议字段布局与固定限额见 [protocol/README.md](protocol/README.md)。

公共判定与协议库位于 `core` 与 `protocol`，电脑应用位于 `apps/desktop`，Android 应用位于 `apps/android`，固定样本位于 `tests/fixtures`。

## 许可

ST-Sync由Azora-Shiraho拥有权利的自有代码与文档采用[Apache License 2.0](LICENSE)，版权归属见[NOTICE](NOTICE)。这不重新许可第三方代码、素材、运行时或工具；SillyTavern、Qt、Node.js、Git及其他依赖保留各自许可。

[第三方通知草案](THIRD_PARTY_NOTICES.md)和[许可采用与材料缺口](docs/release/0.1.1-许可采用与材料缺口.md)分别列出实际组件、材料和仍待完成的分发核对。项目自有许可已选定不代表整个安装包可以只按Apache-2.0分发。既有冻结候选保持原字节与历史清单，不因本次许可文件提交自动变成正式发布。

## 代码组织

| 路径 | 内容 |
| --- | --- |
| core | 平台无关的同步判定、计划、共识、目录识别与范围模型 |
| protocol | 消息帧、JSON 规范化、能力与错误定义 |
| jni | 公共核心的 JNI 边界，供 Android 接入 |
| apps/desktop | [Qt Widgets 电脑应用](apps/desktop/README.md) |
| apps/android | [Kotlin/Compose Android 应用](apps/android/README.md) |
| tests | 公共样本与端到端验证 |
| tools | 构建辅助、工具链准备与测试数据生成 |
| packaging | 各平台交付配置 |
| docs | 工程文档 |
