# 第三方开源组件许可声明（Third-Party Notices）

ST-Sync 自有源码采用 **Apache-2.0** 许可证（见 [LICENSE](LICENSE)）。  
**重要说明**：ST-Sync 双端发布包均**不内置、不分发 SillyTavern 源码及其 `node_modules` 依赖**，用户按需在线下载、从本地目录或 `.stsync.zip` 备份包自行导入运行。

以下列出 ST-Sync 运行或构建所依赖的主要第三方组件（均保留各自原有版权与开源协议）：

## Windows（Desktop）

| 组件 | 许可证 | 说明 |
| --- | --- | --- |
| Qt 6（Core / Gui / Widgets / Network / Svg） | LGPL-3.0 / 商业可选 | 动态链接使用 |
| MSVC 运行库 | Microsoft Redistributable | 系统/运行库组件 |
| Node.js / npm / Git（仅含环境包或用户自备） | MIT / Artistic-2.0 / GPL-2.0 | 精简版不随包分发，由用户自备 |

## Android

| 组件 | 许可证 | 说明 |
| --- | --- | --- |
| `fogtape/nodejs-mobile`（Node.js 24 移动运行时） | MIT 及 Node.js 内含依赖许可 | 随包提供本地 Node.js 引擎（`libnode.so`） |
| `npm`（`npm.zip`） | Artistic-2.0 | 首次安装依赖时使用 |
| `libc++_shared.so`（Android NDK） | Apache-2.0 with LLVM Exception | C++ 标准库运行时 |
| Kotlin / AndroidX / Jetpack Compose / Coroutines | Apache-2.0 | Android 应用框架与 UI 组件 |

## 公共核心（Core）

| 组件 | 来源 | 许可证 | 说明 |
| --- | --- | --- | --- |
| Monocypher 4.0.2 | <https://github.com/LoupVaillant/Monocypher> | BSD-2-Clause OR CC0-1.0 | 跨平台 Ed25519 更新清单验签 |

## 图标与动效资产

| 组件 | 来源 | 许可证 |
| --- | --- | --- |
| Lucide Icons | <https://github.com/lucide-icons/lucide> | ISC |
