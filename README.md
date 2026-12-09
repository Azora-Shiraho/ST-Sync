# ST-Sync

ST-Sync 是一款原生应用，帮你在 Windows 电脑和 Android 手机之间安装、运行和同步同一个 SillyTavern（酒馆）。

平时在电脑上聊酒馆、出门换手机接着用，最耗神的是配环境、跟进版本和来回倒腾数据。ST-Sync 把酒馆接管、本地运行、版本更新和局域网同步收在一个界面里，聊天本身仍使用官方 SillyTavern 页面。

## 主要功能

- **接管与安装酒馆**：电脑端可以直接接管已有的酒馆目录，也能从官方仓库、镜像或备份包重新安装并配好依赖；Windows 精简版缺少 Git / Node.js 时支持按需一键下载校验版运行组件。
- **手机端独立运行**：Android 版内置 Node.js 与 npm 运行环境，支持从电脑迁移、在线下载或导入本地目录/备份包，启动后在系统浏览器里直接打开；也保留可选的 Termux 运行方式。
- **运行管理与更新**：在应用内启动、停止、打开酒馆以及创建/导入 `.stsync.zip` 备份包，随时查看运行记录；更新或导入前会自动保存恢复点。
- **局域网双端同步**：电脑和手机连在同一 Wi-Fi 下，核对确认码完成配对后，可按配置的同步范围双向同步酒馆资料（含角色卡、聊天记录、世界书、群组、预设、设置、外观与附加目录）。同一文件两端都改过时，由你逐项选择保留哪一端；默认严格限制仅局域网传输、写入前先备份并做 SHA-256 校验。

## 下载与使用说明

前往 [GitHub Releases](https://github.com/Azora-Shiraho/ST-Sync/releases) 获取安装包：Windows 提供解压即用的便携版（含环境版与无环境精简版），Android 提供支持 Android 8.0 及以上（`arm64-v8a` / `x86_64`）的签名 APK。

- [Windows 便携版使用说明](docs/user/Windows便携版使用说明.md)：版本选择、首次设置、连接手机、升级与移除
- [Android 版安装与升级说明](docs/user/Android版安装与升级说明.md)：安装准备、覆盖升级注意事项、权限与连接电脑
- [常见问题与排查（FAQ）](docs/user/常见问题与排查.md)：连接、权限、运行与备份常见问题
- [用户错误码对照](docs/user/用户错误码对照.md)：常见 `ST-E` 报错原因与处理方法

## 参与开发

如需查看架构设计、协议规范、构建环境或参与开发，请从 [项目文档](docs/README.md) 开始。

## 许可

ST-Sync 自有代码与文档采用 [Apache License 2.0](LICENSE) 许可（版权声明见 [NOTICE](NOTICE)）。随包或引用的第三方软件（如 SillyTavern、Qt、Node.js、npm、Git 等）沿用各自的开源许可，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
