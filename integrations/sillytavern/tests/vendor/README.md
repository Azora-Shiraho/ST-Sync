# 离线依赖测试源码

这里只供角色磁盘缓存和真实上传解析链候选测试使用，不由 ST-Sync 或 SillyTavern 生产入口加载，也不是应用打包目录。

node-persist 子目录保存 node-persist 4.0.4、p-limit 3.1.0、yocto-queue 0.1.0 的最小未修改运行源码、package.json 和原始 MIT 许可证，共十个文件。vendor-files.json 固定逐文件 SHA-256；package-provenance.json 给出来自 npm 官方仓库的原始压缩包地址、SHA-256 和 SHA-512。原始压缩包未加入仓库。

固定 SillyTavern 提交 06bde939fb1e9c4c8d8641d810f0a916b5bce127 的 package-lock.json 已核对 Git blob ce010de8619da05fedb4e09048c7c0935dcc7b34 与完整文件 SHA-256 5ee4095a82d2b326e30290480b33529553cba60d2f418bc086ed3c08d874d888。相关锁项见 pinned-lock-excerpt.json，完整来源链接见 lock-provenance.json。三份原始压缩包的 SHA-512 与锁项相符，最小十个文件与解包源码逐字节相同。

测试直接运行这些实际源码，不在运行时下载或安装依赖。嵌套目录仅为夹具布局；候选的实际依赖核验按 Node 真实解析链检查，也验证了依赖提升布局。依赖不同、文件变化、工厂或方法变化、队列配置不符均拒绝启用。

这些 MIT 组件不因所在仓库而改用 Apache-2.0 或 AGPL。测试夹具来源身份不代替实际运行实例身份；候选另核验实际解析到的文件和函数。该核验用于兼容性与意外漂移检查，不是恶意插件隔离、系统安全沙箱或完整进程封存。

## 官方 Multer 源码夹具

multer-source 子目录保存固定 Multer 2.1.1、Busboy 1.6.0 及其所需十六个包位置的八十二个官方源码、元数据与原始许可证文件。source-manifest.json 固定官方 GitHub 仓库、不可变 Git blob、双摘要和长度；lock-subtree.json 保存固定上游锁文件来源及相关嵌套解析位置。许可证维持原 MIT 或 ISC。

加载前验证集合、路径、字节、冷 CommonJS 缓存及已审阅的字面量 require 解析链，执行后核对模块图。此处没有安装依赖、执行安装钩子或下载 npm 归档；锁文件的 integrity 只是来源记录，不能据 GitHub 源码通过声称 npm 归档 SRI 已验证。它与上方 node-persist 原归档验证证据分开。验证至加载间的外部并发篡改及运行中对象改写不在此范围。真实请求解析、暂存关闭及实际角色路由联合用例由统一检查入口执行，完整 Express、图片处理、浏览器和生产来源仍未覆盖。
