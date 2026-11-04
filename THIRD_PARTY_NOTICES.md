# 第三方通知草案

状态：2026-11-03审阅草案。ST-Sync自有部分采用Apache-2.0；下列第三方保留原许可和版权。本文件不是最终分发通知全集，也不改变任何第三方条款。详细原文及摘要材料留在独立本地审阅目录build/evidence/third-party-notices-draft-20261103，未修改冻结包或把原始材料自动加入Git。

后续证据见[第三方许可补充核查](docs/release/0.1.1-第三方许可补充核查.md)：已取得Qt官方源码及XSVG许可、完成QtSvg单模块替换验证、移动Node摘要绑定和Android离线依赖解析。下表保留原草案范围；补充核查列明已补材料与尚未闭合部分。[运行时组件按需下载核查](docs/release/0.1.1-运行时组件按需下载核查.md)仅为设计调查，不代表已经移除或改造内置组件。

更新的[PortableGit与微软组件来源核查](docs/release/0.1.1-PortableGit与微软组件来源核查.md)已定位PATH中的Obsidian/Electron DirectX副本、MSVC具体文件，并提供逐包源码候选清单；复制来源确证不等于全部分发条件闭合。原Windows双版本包及Android包字节保持不变。

[2026-11-04材料收拢](docs/release/0.1.1-首发许可材料收拢-20261104.md)已实际取回PortableGit剩余源包和定制补丁，准备独立源码审阅包，并补SDK原始条款及DXIL程序内容匹配。当前重签DXIL文件的分发资格和有效VS工具许可事实仍未确认；这些事实不由已下载许可文本自动解决。下表保留最初草案范围，后续状态以补充记录为准。

后续SDK-DXIL候选另行替换为Windows SDK Redist/D3D/x64的原始dxil.dll，摘要95ac1bb413178c4596f49498e912c270f8f343282b63840f174cbf5154ad1557；该候选的该文件不再适用下方历史Obsidian来源描述。SDK原始许可、第三方通知和[分发说明](docs/release/Windows-SDK运行库分发说明.md)随新包licenses/Windows-runtime提供。这里只更换DXIL，dxcompiler及其他二进制保持原样；未正式发布，也未将旧包改写为新候选。

首发同时提供Windows含环境版与精简版，Android保留环境；精简版用户自备Git/Node/npm。graphics-path1.0.1的固定原生源码、版权头和许可已经补齐；对应Qt/微软、含环境组件及Android材料已实际收成独立附件，见[双版本联合复核](docs/release/0.1.1-Windows双版本首发交付复核-20261104.md)。含环境版的有效对应源码终审仍明确保留，不把归档已收集写成全部分发条件完成；亦不将材料补齐写成正式发布或完整UI性能验收通过。

本次核对针对Windows ZIP SHA256 `1a63cb1b4ff1050e72cf6cbfa9d2b9616910765673f5f8c0dc2778bd94c78d8a`和Android code3 APK SHA256 `3cae5607946ca3eaa31f3448f011e0cfd79698a7f2f63f6f45658109ff047662`。

## Windows

| 组件 | 实际版本及版权依据 | 许可证及原文 | 对应材料状态 |
| --- | --- | --- | --- |
| Qt Core、Gui、Widgets、Network、Svg及11个插件 | 6.11.2；本机SPDX记录The Qt Company及其他贡献者，16个DLL与SDK一致；EXE动态导入 | SDK给出商业/LGPL3/GPL可选表达式；见[Qt6.11说明](https://doc.qt.io/qt-6.11/licensing.html)、[固定源码LGPL3](https://raw.githubusercontent.com/qt/qtbase/ef55f427f2c8b410d34f8a7681020a3000cf6866/LICENSES/LGPL-3.0-only.txt) | 原文与第三方归属已收集；Qt分发路径、对应源码交付及修改版DLL替换核验未完成 |
| Qt入口及内部第三方 | EntryPointPrivate为商业或BSD-3-Clause；包括实际SBOM可达的内置组件 | 每项版权、来源和表达式见本地qt-component-attributions.json；不能统一改标为LGPL | SBOM可达清单不等于最终二进制全部归属判断，继续筛选平台/构建项 |
| Node.js | 24.22.1；Node.js贡献者及各依赖权利人 | 主体MIT及依赖各自条款，[该版本完整LICENSE](https://raw.githubusercontent.com/nodejs/node/v24.22.1/LICENSE) | 最终包已有NODE-LICENSE.txt；保留完整组合文本 |
| npm | 11.19.1；npm, Inc.和贡献者，依赖另计 | [Artistic-2.0及组件说明](https://raw.githubusercontent.com/npm/cli/v11.19.1/LICENSE) | 包内原文和依赖许可已提取；需核对实际包清单及修改情况 |
| Git for Windows及PortableGit组件 | 2.52.0.windows.1；Git及所带组件各权利人 | [固定COPYING](https://raw.githubusercontent.com/git-for-windows/git/v2.52.0.windows.1/COPYING)，其他组件保留各许可 | 主许可和多层原文存在；GPLv2对应源码交付方式尚待落实，不以主页链接冒充书面提供承诺 |
| MSVC运行库及vc_redist.x64.exe | DLL为14.44.35211.0；Microsoft | [微软再分发说明](https://learn.microsoft.com/en-us/cpp/windows/redistributing-visual-cpp-files?view=msvc-170) | 需核对来源、适用VS授权与REDIST范围；未运行安装包 |
| DirectXShaderCompiler相关库 | dxcompiler1.9.2602.0为Google Dawn定制构建，dxil1.8.2502.11；候选与Obsidian副本逐字节一致，与Electron43.3.0程序内容一致、签名区域不同 | [实际Chromium组件通知](docs/release/third-party/DirectX-Shader-Compiler.LICENSE-from-Chromium.txt)、[来源及条款索引](docs/release/third-party/Windows-runtime-provenance.json) | 已找到来源；DXIL专用微软条款及整体分发条件仍单独核对，不以main或Electron主体MIT覆盖全部文件 |

## Android

| 组件 | 实际版本及来源 | 许可与材料 | 待处理范围 |
| --- | --- | --- | --- |
| SillyTavern | 1.19.0，06bde939fb1e9c4c8d8641d810f0a916b5bce127 | [AGPL3原文](https://raw.githubusercontent.com/SillyTavern/SillyTavern/06bde939fb1e9c4c8d8641d810f0a916b5bce127/LICENSE)；内嵌归档含LICENSE、源码、package-lock，1010个受跟踪文件与固定提交一致 | 核对宿主host.js适配、完整对应源码及依赖来源说明，不能仅凭上游文件一致认定整体组合义务闭合 |
| Node移动运行时 | fogtape/nodejs-mobile 24.22.1-0，Node24.22.1；固定摘要见embedded-components.json | [固定发布](https://github.com/fogtape/nodejs-mobile/releases/tag/v24.22.1-0)、[固定LICENSE](https://raw.githubusercontent.com/fogtape/nodejs-mobile/v24.22.1-0/LICENSE)；已取得全文 | 第三方移动构建，发布页标为Prerelease；补齐补丁、构建及二进制来源链，不称官方Node Android发行 |
| npm | 11.6.2，与Windows版本不同 | [Artistic-2.0原文及组件说明](https://raw.githubusercontent.com/npm/cli/v11.6.2/LICENSE)，内嵌npm.zip原文及依赖已提取 | 单独核对移动包，不能用Windows版本清单替代 |
| 酒馆及npm的JavaScript依赖 | 以内嵌package.json和package-lock及归档实际文件为准 | 本地javascript-package-metadata.json及逐文件许可证索引；原版权文本保持完整 | 这是归档元数据清单，不代替已解析依赖图或逐个许可证的法律判断 |
| libc++_shared.so | 项目使用c++_shared，NDK27.0.12077973/r27 | 本机NDK NOTICE和NOTICE.toolchain已保留，包含Apache2+LLVM例外等文本 | 将实际库与编译NDK来源进一步绑定，不用当前LLVM主分支代替历史材料 |
| Kotlin、AndroidX、Compose、graphics.path、coroutines | APK保存44份版本标记，其中43份可读版本；Compose1.7.5、Material3 1.3.1、graphics-path1.0.1、coroutines1.7.3等 | [Kotlin上游许可](https://raw.githubusercontent.com/JetBrains/kotlin/v2.0.21/license/LICENSE.txt)、[AndroidX上游许可](https://raw.githubusercontent.com/androidx/androidx/androidx-main/LICENSE.txt)，实际组件仍按版本核对 | arch.core标记含未解析构建占位文本；尚需完整releaseRuntimeClasspath、匹配POM/AAR版权与NOTICE，不把构建BOM当完整运行时清单 |
| libstsync_jni.so、libstsync_node_host.so、宿主及同步代码 | 项目自有源码及明确外部依赖 | 自有部分适用项目Apache-2.0，外部依赖另按原许可 | 不能以此覆盖Node移动运行时或SillyTavern许可 |

## 分发前须完成

实际通知应让用户能找到组件版权、许可全文、版本与来源、适用的修改说明和对应源码获取方式。Qt共享库机制及逆向调试相关条件、Git源码交付、Android内嵌酒馆与宿主组合、各依赖NOTICE和原生运行库来源仍需审查。未验证修改版Qt DLL可替换性，未承诺任何未经确认的源码提供期限或联系渠道。

完整缺口及项目许可范围见[许可采用与材料缺口](docs/release/0.1.1-许可采用与材料缺口.md)。冻结候选及其historical manifest保持不变，后续对外分发需使用复核完成的新通知集合。
