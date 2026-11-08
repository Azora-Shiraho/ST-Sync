# 离线依赖测试源码

这里只供角色磁盘缓存候选测试使用，不由 ST-Sync 或 SillyTavern 生产入口加载，也不是应用打包目录。

node-persist 子目录保存 node-persist 4.0.4、p-limit 3.1.0、yocto-queue 0.1.0 的最小未修改运行源码、package.json 和原始 MIT 许可证，共十个文件。vendor-files.json 固定逐文件 SHA-256；package-provenance.json 给出来自 npm 官方仓库的原始压缩包地址、SHA-256 和 SHA-512。原始压缩包未加入仓库。

固定 SillyTavern 提交 06bde939fb1e9c4c8d8641d810f0a916b5bce127 的 package-lock.json 已核对 Git blob ce010de8619da05fedb4e09048c7c0935dcc7b34 与完整文件 SHA-256 5ee4095a82d2b326e30290480b33529553cba60d2f418bc086ed3c08d874d888。相关锁项见 pinned-lock-excerpt.json，完整来源链接见 lock-provenance.json。三份原始压缩包的 SHA-512 与锁项相符，最小十个文件与解包源码逐字节相同。

测试直接运行这些实际源码，不在运行时下载或安装依赖。嵌套目录仅为夹具布局；候选的实际依赖核验按 Node 真实解析链检查，也验证了依赖提升布局。依赖不同、文件变化、工厂或方法变化、队列配置不符均拒绝启用。

这些 MIT 组件不因所在仓库而改用 Apache-2.0 或 AGPL。测试夹具来源身份不代替实际运行实例身份；候选另核验实际解析到的文件和函数。该核验用于兼容性与意外漂移检查，不是恶意插件隔离、系统安全沙箱或完整进程封存。
