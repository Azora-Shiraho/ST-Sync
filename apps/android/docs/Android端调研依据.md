# Android 端调研依据

核验日期：2026-10-14  
用途：Android 技术决策、来源与验证条件  
状态：文档和源码核验完成，本机缺少 Android 构建与真机工具链，平台运行能力按验证门槛验收

## 1. 核验范围

依据 Android 官方文档、Termux 接口、Shizuku API、Node 发布资料和 ST 源码，确定 Android 原生管理应用的工程结构与兼容边界。

本机 ST 核验版本为 1.19.0，提交为 06bde939fb1e9c4c8d8641d810f0a916b5bce127。运行环境、前台服务、USB 和保活的最终可用状态由构建、模拟器和真机结果确定。

## 2. 核验结果与设计影响

| 编号 | 核验结果 | 设计影响 | 来源 |
| --- | --- | --- | --- |
| R01 | Android 17 对应 API 37，官方已提供 SDK 与发布资料 | 编译和目标 SDK 采用 API 37 候选基准，纳入相应行为验收 | [SDK](https://developer.android.com/about/versions/17/setup-sdk)、[发布资料](https://developer.android.com/blog/posts/android-17-is-here) |
| R02 | AGP 9.2 支持 API 37，官方说明列出 Gradle 9.4.1、JDK 17 和 NDK 28.2.13676358，并提供 9.2.1 修复版 | 工具链按兼容组合验证并锁定，Kotlin 和 Compose 编译器以实际解析版本对齐 | [AGP 9.2](https://developer.android.com/build/releases/agp-9-2-0-release-notes) |
| R03 | Compose BOM 统一管理 Compose 库版本；官方说明使用 2026.09.00 | 采用稳定 BOM 候选，基础构建通过后锁定依赖 | [Compose BOM](https://developer.android.com/develop/ui/compose/bom) |
| R04 | Android 14 起，前台服务需要明确类型及对应权限 | 酒馆宿主、设备连接和有限传输分别声明真实用途 | [前台服务类型](https://developer.android.com/develop/background-work/services/fgs/service-types) |
| R05 | 目标 Android 15 及以上的后台 dataSync 服务，在 24 小时周期内累计存在 6 小时时限，并限制开机广播启动 | dataSync 用于有限任务，持续酒馆服务采用独立方案 | [运行时限](https://developer.android.com/develop/background-work/services/fgs/timeout)、[类型限制](https://developer.android.com/develop/background-work/services/fgs/service-types) |
| R06 | WorkManager 的长任务使用前台服务；Android 16 上仍可能消耗任务配额 | WorkManager 用于可延期的有限工作，酒馆进程由运行控制器管理 | [长任务](https://developer.android.com/develop/background-work/background-tasks/persistent/how-to/long-running) |
| R07 | Termux 的 RUN_COMMAND 需要命令权限和 allow-external-apps；结果回调依赖版本能力 | 先检测授权、版本和命令结果，再启动本机控制代理 | [命令接口](https://github.com/termux/termux-app/wiki/RUN_COMMAND-Intent) |
| R08 | Termux 工具包绑定其前缀与应用环境，应用私有文件由 Android 沙箱保护 | 文件操作由 Termux 代理执行，独立 APK 工具环境单独构建 | [文件系统布局](https://github.com/termux/termux-packages/wiki/Termux-file-system-layout) |
| R09 | 目标 Android 10 及以上的普通应用，直接执行可写应用主目录中的文件受到限制 | 独立宿主以 APK 内的原生库和 JNI 嵌入 Node，下载文件与可执行组件分别管理 | [执行限制](https://developer.android.com/about/versions/10/behavior-changes-10) |
| R10 | ST 1.19.0 声明 Node 20 及以上；nodejs-mobile 核验到的稳定发布物为 Node 18.20.4 | 独立宿主采用受维护的 Node 24 LTS 系列作为验证方向，旧 Node 18 发布物不满足该 ST 基线 | [ST 依赖要求](https://github.com/SillyTavern/SillyTavern/blob/06bde939fb1e9c4c8d8641d810f0a916b5bce127/package.json)、[旧发布物](https://github.com/nodejs-mobile/nodejs-mobile/releases/tag/v18.20.4)、[Node 发布状态](https://nodejs.org/en/about/previous-releases) |
| R11 | 移动 Node 的进程创建、运行目录、原生模块和实例数量有独立限制 | 单实例使用专用宿主进程，重启更换宿主代次，工具与插件分项验收 | [移动运行时说明](https://raw.githubusercontent.com/fogtape/nodejs-mobile/recipe/docs/FAQ.md) |
| R12 | Android 15 起存在 16 KB 内存页设备，原生库需要相应构建与对齐 | 同步核心、Node 和所有原生依赖均纳入 4 KB 与 16 KB 验证 | [内存页要求](https://developer.android.com/guide/practices/page-sizes) |
| R13 | Shizuku UserService 以 shell 或 root 身份运行，普通应用自身权限保持独立；无 root 的启动状态通常需要在重启后重新建立 | 权限提供方与运行宿主分别建模，Binder 消失和设备重启后重新探测 | [API](https://github.com/RikkaApps/Shizuku-API)、[启动说明](https://shizuku.rikka.app/guide/setup/) |
| R14 | SAF 提供文档 URI，Android 11 起对 Android/data 等目录选择有限制 | 文档目录用于导入导出，运行目录采用宿主可访问的真实文件位置 | [文档访问](https://developer.android.com/training/data-storage/shared/documents-files) |
| R15 | 目标 API 37 的局域网访问需要处理 ACCESS_LOCAL_NETWORK 或适用的系统选择器授权 | 配对和设备发现前检测局域网访问，拒绝与撤销进入独立状态 | [局域网权限](https://developer.android.com/privacy-and-security/local-network-permission) |
| R16 | USB Accessory 需要硬件支持和用户授权；电脑作为 USB 主机 | AOA 作为候选，测试附件模式、权限、驱动与重连 | [Android 接口](https://developer.android.com/develop/connectivity/usb/accessory)、[AOA 协议](https://source.android.com/docs/core/interaction/accessories/aoa) |
| R17 | Android 提供标准 TLS 服务端套接字和 Keystore | 新协议使用标准 TLS 与持久设备身份，本机控制通道另行认证 | [TLS 接口](https://developer.android.com/reference/javax/net/ssl/SSLServerSocket)、[Keystore](https://developer.android.com/privacy-and-security/keystore) |
| R18 | ST 的内置 Git 客户端核验范围包含克隆，扩展更新及多项管理仍使用 simple-git 和系统 Git | 原生版本控制能力与 ST 页面中的 Git 工具能力分别报告 | [Git 客户端](https://github.com/SillyTavern/SillyTavern/blob/06bde939fb1e9c4c8d8641d810f0a916b5bce127/src/git/client.js)、[扩展接口](https://github.com/SillyTavern/SillyTavern/blob/06bde939fb1e9c4c8d8641d810f0a916b5bce127/src/endpoints/extensions.js) |

## 3. 独立运行时的候选评估

| 路径 | 核验范围 | 采用状态 |
| --- | --- | --- |
| nodejs-mobile 的 Node 18 预编译库 | 稳定发布版本与 Android 包可核验 | 用于历史技术参考，不作为 ST 1.19.0 运行基线 |
| 基于官方 Node 24 LTS 的 Android libnode 构建 | Node 版本维护状态已核验，Android 补丁、构建和执行能力需要验收 | 独立宿主的工程方向 |
| fogtape 移动构建配方 | 文档描述 Node 24、Android 库和构建校验；发布物可获取性与来源核验尚未完成 | 补丁和构建方法的候选参考 |
| Termux Node/Git/npm | 官方命令接入与宿主边界已核验 | 第一条完整工具环境验证路径 |

独立宿主的依赖基线包含官方 Node 标签、移动补丁集合、构建提交、NDK、ABI、原生库摘要和运行样本结果。第三方说明用于候选评估，产品发布物通过独立来源与实测验收。

## 4. 验证结果的记录规则

本机已定位 JDK 21.0.9（Liberica），可用于公共核心经 JNI 在 JVM 上的行为核对；本机没有 Android SDK、NDK、Kotlin 编译器和 Gradle，Android 构建、真机运行与宿主能力无法在本机验收，需要具备对应工具链的机器。核对范围与结果记录在 [工程实施状态](..\..\..\docs\工程实施状态.md)。

每项运行能力记录设备型号、Android 版本、宿主与权限身份、应用版本、ST 提交、组件版本、存储位置、网络方式及实际结果。

文档事实、工程决策和运行验收分别记录。候选方案通过验证后更新能力矩阵，失败项保留具体失败阶段与可用路径。

## 5. 配套文档

- [双端协同实施约定](..\..\..\docs\shared\双端协同实施约定.md)：公共接口、状态、确认语义与联合验收。
- [电脑端调研依据](..\..\desktop\docs\电脑端调研依据.md)：Qt 平台、TLS、进程、USB 与交付组件。
- [Android 端技术设计](Android端技术设计.md)：工程、宿主、权限、存储、通信和状态管理。
- [Android 端实施计划](Android端实施计划.md)：验证门槛、阶段交付和验收矩阵。
- [酒馆数据与插件同步设计](..\..\..\docs\shared\酒馆数据与插件同步设计.md)：数据分类、完整会话和插件覆盖。
