# 首次设置的 Compose 主机验证

使用真实 FirstSetupPage、FirstSetupState、GlassScaffold、GlassTheme、NavigationMotion、SetupSafSelection 和 TavernOperationModel，不用文本匹配脚本替代 Compose。入口为 tools/android/test-first-setup-ui.sh，通过 GRADLE 指定 Gradle 8.11.1。需要 JDK 21、Android SDK 35 和依赖缓存；测试 Android API 为 34。

验证来源选择、显式确认、单/多候选选择与语义、过期候选拒绝、系统返回、活动状态与取消、成功/失败/中断/待确认、恢复门槛、任务身份和减少动效。状态恢复测试覆盖 Compose 保存恢复；ActivityScenario 另实际销毁重建测试 Activity，检查相同 ViewModel 和任务身份保留、确认不自动提交。窄屏深色 200% 字号检查滚动与固定主按钮可达。

使用 Robolectric NATIVE 绘图模式，避免默认 LEGACY 模式不真实的中文文字度量。截图测试直接把实际 Android View 绘入 Skia Bitmap，输出到构建目录的 first-setup-screenshots；这些是注入固定状态的主机渲染，不是设备或模拟器窗口截图。当前环境的 PixelCopy 重绘回调不能完成，不能把直接绘制称为设备截图。

测试回调使用明确的固定任务状态，没有执行网络下载、DocumentsProvider、完整安装协调器、Node/npm、真实服务或用户数据。保存状态恢复与 Activity 重建不代表 Android 进程终止恢复。TalkBack 实听、外接键盘、多窗口、完整设备视觉检查和真实 SAF 提供者仍需专用设备或 AVD。
