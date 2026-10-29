# macOS 与 Linux 桌面适配实施及验收

日期：2026-10-30  
参考基线：`709756276dfc06ec6732eaa9d9e1d3e4978056df`  
实施分支：`feature/desktop-macos-linux-20261030`

## 当前能力

桌面应用继续采用 Qt Widgets 与 C++20，共用现有目录、安装、同步和资料部署业务层。CMake 为 macOS 配置应用包元数据与 bundle 安装目标，为 Linux 配置 `bin` 安装位置和相对库搜索路径。运行组件的收集仍需目标平台打包步骤完成。

Windows x64 便携 ZIP 的既有验收范围未改变。无 ADB USB 不属于本次交付范围。

## 平台缺口

| 区域 | 当前源码状态 | 交付前工作 |
| --- | --- | --- |
| 进程与子进程 | Windows 使用 CreateProcess；非 Windows 路径已有 POSIX 实现 | 在 macOS、Linux 验证进程身份、停止、输出捕获及异常恢复 |
| 设备身份 | 原生身份加密仅接入 Windows DPAPI | 接入 macOS Keychain 与 Linux Secret Service，明确服务缺失时的安全行为 |
| 工具定位 | 工具发现包含 Windows 专用目录分支 | 验证系统 PATH、包管理器安装位置和随包 Node/Git 定位 |
| 应用包 | CMake 提供 macOS bundle 与 Linux 安装布局 | 携带 Qt 插件、TLS 后端、Node/npm、Git、许可与资源，生成可复现归档 |
| TLS 与发现 | 共用 Qt TLS、发现和原生同步实现 | 核对各平台 TLS 后端、mDNS、防火墙与本地网络权限 |
| 界面 | 共用 Qt Widgets 界面 | 检查 macOS 文件选择器与窗口行为、Linux X11/Wayland、辅助功能及主题 |

## 本轮环境与结果

本机为 Windows 环境。未发现 CMake、Ninja、Apple Clang、GCC、Qt SDK 或 macOS/Linux 运行主机。构建、目标系统启动、原生窗口和关键用户流程均未执行；因此没有 macOS/Linux 安装包产物。无头源码检查也未替代构建结果。

本轮仅完成 CMake 原生包布局声明及交付计划记录。该改动尚未通过 CMake 配置与构建验证。

## 支持声明与后续门槛

macOS 和 Linux 暂不列入可用平台。macOS 需以无付费 Apple 开发者身份的环境验证本地构建应用包、嵌套组件签名状态、首次打开提示及本地权限行为，并提供实际打开步骤。Linux 首选 Ubuntu 24.04 x64，需固定构建镜像与依赖版本，验证桌面启动、Qt 平台插件、TLS、凭据服务和应用内关键流程，再决定归档包格式及最低系统依赖。

电脑端交付至少需要：目录选择与接管、配置保存、依赖准备、酒馆启停、设备身份保护、TLS 配对与发现、资料部署及恢复保护，在原生窗口和隔离用户数据中通过代表性流程。Windows 既有结果沿用其原验收记录，不作为其他平台的替代证据。
