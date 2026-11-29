# 个人整实例隔离构建

2026-11-18，经用户批准在本机独立构建，不覆盖旧版、不上传产物。

## 源码

功能整合 7b7b279；后续必要固定候选打包修正 bec4e14、8778c29、3a2ca7d：同步固定 baseline 摘要与 48 份补丁计数，保留 79 输出及原资格标记，不放宽完整性检查。Windows C++ 与 7b7b279 相同；Android 以 3a2ca7d 完成。

## Windows

- Release / MSVC 19.44 / Qt 6.11.2，隔离 continuity 开关与 helper 开启。
- 仅 desktop/helper 目标，130/130 编译通过；头文件依赖 127 对象，最高 581 项，非空。
- 独立输出已部署 Qt 依赖，未替换旧程序。
- desktop SHA256：a533009a71811f4c60867897cce2057e9b0b10ee7c513acbbdac28294c04a858。
- helper SHA256：350e2e4052336579c9a7309d7a10d89ea3526faae385c9bb6f9e29ee37b5aab6。

## Android

- Gradle 离线缓存构建成功，arm64-v8a 与 x86_64，debug 签名核验通过。
- 使用构建目录内 init script 将隔离包名设为 stsync.android.betaqa20261118personal，不改产品源码包名，不替换旧包。
- APK 344719869 字节，SHA256：fb44bc0476bd595a19b26e8bb26b045e37281ada0fe7ca1fd1fe6f63b5755a5f。
- APK 内 baseline：35d2955e69de3a48a01aae377afbe111f1a3a845c24c88363851bba38a73a1cc；48 补丁/79 输出，overlay、sources 摘要与打包清单相符。
- 直接资产验证 16/16 通过，旧 pin 曾正确拒绝过期内容，修正后一致校验通过。
- emulator-5554 新包安装成功；旧 stsync.android.betaqa20261115 仍存在，未卸载或覆盖。

## 后续验收

新隔离源来自固定 bundled 上游及核验候选覆盖层，不从活动源拷贝聊天。新单用户配置、新 profile 与身份、独立端口 18918。源约 356 MB、23772 项，静态路径元数据估算 17830800 字节，小于 33553408 限制；最终以真实捕获核验为准。

构建/安装通过不代表端到端接续成功。目前真实普通 UI 配对、整树捕获、Android 导入启动与页面恢复仍待验证。未上传产物。
