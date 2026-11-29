# ST-Sync 应用图标

本目录保留选定的第二版图标原始文件 [ST-Sync-02-Relay.svg](ST-Sync-02-Relay.svg)。SVG 的路径、配色、圆角、标题与描述保持原样。平台资源仅进行尺寸转换、系统遮罩适配与单色表达，不改画图形。

## 平台资源

- 电脑端资源位于 apps/desktop/resources。窗口、对话框默认图标与托盘共用嵌入 Qt 资源的透明 PNG；尺寸为 16、20、24、32、40、48、64、96、128、256、512 像素。Windows 可执行文件通过 application_icon.rc 嵌入 stsync.ico，包含前述尺寸中的 16 至 256 像素，共十层 32 位 PNG。
- Android 资源位于 apps/android/app/src/main/res。普通与圆形备用图标覆盖 mdpi 至 xxxhdpi，尺寸分别为 48、72、96、144、192 像素。普通备用图标保留 SVG 的圆角底板；圆形备用图标仅将底板适配为圆形。
- Android API 26 起采用自适应图标，背景铺满系统遮罩，前景保留两条原始路径与中心旋转。原始 512 单位画布映射到 108dp 图层中央的 72dp，保证图形相对可见底板的比例与原版一致。前景宽高均为 40.5dp，位于中央直径 66dp 的安全圆内。
- Android API 33 起提供同形单色图层，由系统决定主题色。普通与圆形声明均有 API 26 和 API 33 资源，不在旧系统资源中引用单色层。

## 生成与验证

[生成工具](../../tools/icons/generate-app-icons.py)只读取原始 SVG，使用配套的 [Qt SVG 渲染器](../../tools/icons/render-svg.cpp)产生 PNG，再封装 ICO，并从原始路径生成 Android XML。渲染器有独立的 CMake 工程，使用 Qt 6.11 及以上的 Core、Gui、Svg 模块，不需要构建应用。生成脚本的 renderer 参数接收已构建的渲染器路径，check 参数在临时目录重新生成并逐字节比较，不改写仓库。脚本仅依赖 Python 标准库。

普通应用构建直接使用已纳入仓库的资源，不运行生成脚本，也不增加 Python 或图像工具依赖。重新生成的二进制字节可能随 Qt 或 PNG 编码器版本改变，应先核对差异。

云端资源验证和仍待 Windows、Android 实机检查的范围见[应用图标资源验证记录](..\..\docs\archive\evidence\验收证据\2026-11-06-应用图标资源.md)。
