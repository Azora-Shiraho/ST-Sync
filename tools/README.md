# 构建辅助工具

本目录存放构建、环境准备与测试数据生成工具，不参与产品运行。

| 路径 | 用途 | 前置条件 | 结果 |
| --- | --- | --- | --- |
| scripts/build-windows.ps1 | 加载 MSVC 环境后按预设配置、构建并运行测试 | 已安装 Visual Studio 生成工具与 CMake；构建桌面应用时已准备匹配的 Qt SDK | 构建产物位于仓库 build 目录，测试退出码反映验证结果 |
| qt/install-qt-windows.py | 从 Qt 官方仓库获取固定版本 SDK | Python 与 py7zr；可访问 Qt 官方下载站 | SDK 安装到指定位置的版本与架构目录，可复现构建基准 |
| android/install-android-tools.ps1 | 从 Android 官方仓库获取命令行工具、平台、构建工具、NDK、SDK CMake 与 Gradle | JDK 21；可访问 Android 官方仓库与 Gradle 分发站 | SDK 安装到指定目录，用户级环境变量指向该 SDK，可复现 Android 构建基准 |
| android/check-elf-16kb.py | 检查 APK 内每个原生库的 ELF LOAD 段是否满足 16 KB 页对齐 | Python 3；已构建的 APK | 逐库输出合规结论与段对齐参数，不合规时以非零退出码结束 |
| fixtures/emit_protocol_fixtures.cpp | 生成协议控制消息固定样本 | 公共协议库已构建 | 样本写入 `tests/fixtures/protocol`，内容为编码器的规范输出 |
| evidence/check_desktop_shots.py | 对界面证据截图做客观统计：尺寸、平均亮度、明暗像素占比与取色数 | Python 与 Pillow、NumPy；已生成截图 | 每个截图的统计文本，可写入文件，用于确认截图来自真实窗口且主题符合声明 |

## 使用范围

工具只写入仓库内的构建目录与样本目录，不读取用户资料空间，不修改系统设置。Qt 安装程序把 SDK 放在调用者指定的目录，不写入系统路径。Android 工具链脚本默认安装到仓库之外的 `D:\Android`，并写入用户级 `ANDROID_HOME`、`ANDROID_SDK_ROOT`、`ANDROID_NDK_HOME` 与 `JAVA_HOME`，不改动系统级路径与系统设置。

脚本的具体参数、用法与示例见对应文件头部说明。构建环境、预设与验证范围见[构建与验证环境](../docs/构建与验证环境.md)。