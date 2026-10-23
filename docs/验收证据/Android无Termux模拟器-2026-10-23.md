# Android 无 Termux 模拟器验收记录

核验日期：2026-10-23。证据目录为 build/evidence/clean-emulator-20261023。

## 环境

专用虚拟设备为 STSync_Clean_API35，设备标识为 emulator-5580，Android 15、API 35、x86_64，当前用户为 0。模拟器使用 WHPX 硬件加速，独立保存虚拟设备数据。Redmi 真机及其 Termux、授权和资料保持原状。

系统镜像来自 Google 官方 Android SDK 仓库，Google APIs 修订 9，归档大小为 1738815903 字节。SHA-1 为 0103e6dab21290c4b9d16550a3ce99476f884eef，与保存的官方索引一致。Android Studio 位于 D:\Tools\JetBrains\Android Studio，SDK 位于 D:\Android\Sdk。

## 已验证范围

安装应用前，通过 ADB shell 采集当前用户完整包清单，确认实际缺少 com.termux。此结论来自系统包清单，独立于应用内的包可见性查询。原始记录为 before-install/packages.txt 和 before-install/installation.json。

现有 layoutQa APK 在该虚拟设备全新安装成功。启动记录为 Status: ok、LaunchState: COLD，启动 Activity 为 stsync.android.MainActivity。APK 摘要、应用包状态、页面树和截图分别保存在 apk-sha256.txt、app-package.txt、window.xml 和 cold-start.png，启动输出为 cold-start.txt。本次使用已有构建产物，其结果限定于记录中的 APK 摘要。

## 待验范围

页面逐项交互、电脑连接、文件接收与校验、短时锁屏、应用重启任务恢复均待专项验收。APK 内置酒馆宿主、组件准备、官方酒馆启停和资料加载尚未取得运行结果。手机安全写入、双向角色交换及完整双端接续保持待验。

模拟器结果限定于 Android 15 x86_64。真机普通权限后台行为及 arm64 内置宿主分别验收。
