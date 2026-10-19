# 构建辅助工具

本目录存放构建、环境准备与测试数据生成工具，不参与产品运行。

| 路径 | 用途 | 前置条件 | 结果 |
| --- | --- | --- | --- |
| scripts/build-windows.ps1 | 加载 MSVC 环境后按预设配置、构建并运行测试 | 已安装 Visual Studio 生成工具与 CMake；构建桌面应用时已准备匹配的 Qt SDK | 构建产物位于仓库 build 目录，测试退出码反映验证结果 |
| scripts/acceptance-p3.ps1 | 安装、插件清单、同步回归、两轮 DG3 及窗口截图验收 | 严格桌面构建、DG3 工具与指定的只读 Launcher 参考目录 | 检查退出码、证据落点和两轮指纹，写入专用证据目录 |
| scripts/acceptance-network.ps1 | 既有服务只读兼容与原生 TLS 基础验收 | 严格构建的两项网络验收工具、既有服务源码、Node 与 OpenSSL | 既有服务运行于专用目录和随机端口，输出兼容及 TLS 逐项结果 |
| scripts/acceptance-p4a.ps1 | 兼容服务流式接收、持久任务恢复与原生窗口验收 | 严格桌面应用、两项网络验收工具与既有服务源码 | 专用目录完成认证、真实断线、接收和重开恢复，保存报告与窗口截图 |
| scripts/acceptance-native.ps1 | Windows 持久身份、TLS 配对与发现报文解析验收 | 严格构建的原生验收工具、Qt 与测试证书生成工具 | 专用凭据目录完成逐项核对，明文测试私钥在导入后清理 |
| scripts/acceptance-p4b.ps1 | 原生运行层与真实连接窗口验收 | 严格桌面应用与原生验收工具 | 专用配置、回环节点与窗口截图分别记录，真机结果独立验收 |
| scripts/acceptance-ui.ps1 | 控件、主题、字号、窗口尺寸与按钮状态矩阵 | 严格桌面应用，系统显示设置与 SystemScale 指定比例一致 | 独立配置和身份，实际比例断言、控件几何、SVG 边界、逐页截图与报告 |
| fixtures/legacy-agent.cjs | 启动专用既有服务副本 | 通过参数提供只读服务源码与专用数据目录 | 临时认证与随机回环端口供父验收进程使用 |
| qt/install-qt-windows.py | 从 Qt 官方仓库获取固定版本 SDK | Python 与 py7zr；可访问 Qt 官方下载站 | SDK 安装到指定位置的版本与架构目录，可复现构建基准 |
| android/install-android-tools.ps1 | 从 Android 官方仓库获取命令行工具、平台、构建工具、NDK、SDK CMake 与 Gradle | JDK 21；可访问 Android 官方仓库与 Gradle 分发站 | SDK 安装到指定目录，用户级环境变量指向该 SDK，可复现 Android 构建基准 |
| android/check-elf-16kb.py | 检查 APK 内每个原生库的 ELF LOAD 段是否满足 16 KB 页对齐 | Python 3；已构建的 APK | 逐库输出合规结论与段对齐参数，不合规时以非零退出码结束 |
| android/acceptance-native-android.ps1 | Windows 与 Android 前台节点的真机 TLS、双方确认、撤销、发现与切网验收 | 已解锁并允许联网的专用验证手机、ADB 与严格构建的原生探测工具 | 共享样本、逐项结果、原生窗口、每次重连结果和诊断日志写入新证据目录；可选安装当前 APK，切网检查结束恢复 Wi-Fi |
| fixtures/emit_protocol_fixtures.cpp | 生成协议控制消息固定样本 | 公共协议库已构建 | 样本写入 `tests/fixtures/protocol`，内容为编码器的规范输出 |
| evidence/check_desktop_shots.py | 对界面证据截图做客观统计：尺寸、平均亮度、明暗像素占比与取色数 | Python 与 Pillow、NumPy；已生成截图 | 每个截图的统计文本，可写入文件，用于确认截图来自真实窗口且主题符合声明 |

## 使用范围

验收工具将写入限定在专用构建目录与样本目录。P3 验收按指定位置只读核验真实 Launcher 与插件，运行、安装和同步使用专用副本与数据根。Qt 安装程序把 SDK 放在调用者指定的目录。Android 工具链脚本默认安装到仓库之外的 D:\Android，并写入其声明的用户级环境变量。

脚本的具体参数、用法与示例见对应文件头部说明。构建环境、预设与验证范围见[构建与验证环境](../docs/构建与验证环境.md)。
