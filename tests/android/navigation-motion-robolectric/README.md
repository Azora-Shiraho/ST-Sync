# 导航转场 Compose 主机验证

独立 Android 测试工程直接引用生产 NavigationMotion、NavigationMotionPolicy 和 GlassTheme 源码，不复制转场实现，也不修改应用构建依赖。组合页面内容为测试探针，不代表完整 MainActivity 或业务页面验收。

固定使用 AGP8.7.3、Kotlin2.0.21、Compose BOM2024.10.01、Robolectric4.14.1，SDK34运行。通过官方 ui-test-junit4 与 ui-test-manifest 驱动 Compose。

覆盖实际组合重组后快速 A→B→A 时唯一页面语义节点、当前页面返回回调、受控时钟中的位移中间帧及终态，使用与MainActivity相同的section:route键验证rememberSaveableStateHolder状态隔离，以及真实 GlassTheme 对系统减少动态设置的观察与零位移动画。手动时钟推进前后显式等待宿主 idle，使断言读取已提交页面，而不是排队中的旧组合；不等待180毫秒动画结束后才检查快切。

用 Gradle8.11.1 在本目录执行 testDebugUnitTest。需要 JDK21、Android SDK35和可写用户目录。受限环境可用 stsyncTestHome Gradle属性指定测试缓存目录；代理及系统证书参数从Gradle传入测试JVM。源码无用户目录或设备路径。

本测试没有运行Android设备/仿真器，没有原生截图、屏幕阅读器实际播报、系统返回手势或真实触屏验收。Robolectric结果不可替代这些门槛。测试报告位于build/reports/tests，构建缓存与报告不提交。
