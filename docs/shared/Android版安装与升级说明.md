# Android 版安装与升级说明

Android 0.1.1 发布包为正式包名 `stsync.android` 的 0.1.1/code3 签名 APK，包含运行环境，已在私有仓库发布。文件身份见[联合交付清单](../release/third-party/first-release-delivery-review.json)，版本选择与限制见[发布说明](https://github.com/Azora-Shiraho/ST-Sync/releases/tag/v0.1.1)。

## 安装

将 APK 复制到 Android 设备，在系统文件应用中打开并完成安装，然后启动 ST-Sync。系统询问安装来源时，按设备提示允许当前文件应用安装 APK。

## 升级

本轮 code3 候选在 Redmi 完成的是首次安装与隔离资料联测，首版支持范围为全新安装。历史同签名升级记录绑定当时的旧候选，不能证明当前包覆盖已有版本后的兼容性；当前版本不保证升级保留结果。

升级前保留原应用，不要先卸载或清除应用数据。卸载或清除数据会移除应用私有空间中的内容。通过系统文件夹选择器管理的酒馆目录位于所选位置。

新装使用上述正式包名签名 APK。独立包名的 QA APK 用于隔离验收，不作为交付包。