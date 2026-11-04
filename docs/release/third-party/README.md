# 第三方原始材料与来源索引

本目录是0.1.1许可审阅材料，第三方文本保留各自原版权和许可，不适用ST-Sync自有代码的Apache2重新许可。不是完整的对外通知合集，也不表示再分发条件已经满足。

- PortableGit-2.52.0-source-inventory.json：157个包/版本行的候选源码、摘要、配方声明与未确认关系。完整源归档保留在本地build/evidence/distribution-provenance-20261103/package-sources，未把大归档或构建产物提交Git。
- Windows-runtime-provenance.json：DirectX与MSVC文件来源、离线证书事实、Electron程序内容对比和条款入口；签名证书解析不等于链或吊销验证。
- DirectX-Shader-Compiler.LICENSE-from-Chromium.txt：实际安装副本和匹配Electron43.3.0的Chromium通知中该组件的完整文本；仅提取HTML的pre正文并解码字符实体，换行可不同，未改写条款。
- Electron.LICENSE.txt：相应Electron原始MIT许可。

原始获取来源、限定及首发缺项见[来源核查](../0.1.1-PortableGit与微软组件来源核查.md)。Microsoft二进制条款和工具授权须分别核对，不能将本目录中的开源许可统一套用到全部DLL。

2026-11-04补充材料见[首发许可材料收拢](../0.1.1-首发许可材料收拢-20261104.md)：

- PortableGit-2.52.0-supplemental-sources.json：新增4个官方源包、定制配方/源码/补丁、epoch和变体映射修正；不改写前一清单的历史状态。
- DXIL与VS授权核对.json：SDK程序内容绑定、NuGet不同版本的排除结果、实际阻碍及负责人需要确认的VS使用依据。
- Windows-SDK-10.0.26100.0-license.rtf、Windows-SDK-10.0.26100.0-third-party-notices.rtf：本机已安装SDK Licenses目录的原始文件，逐字节复制，摘要在JSON中。
- DXC-NuGet-1.8.2502.8-LICENSE-MS.txt：完整有效官方NuGet包内原文；该包DXIL不匹配候选，**仅为参考，不是候选的适用许可认定**。
- VS2022-BuildTools-terms.txt：已取得官方DOCX的文本提取版；原始DOCX保留本地证据目录，适用版本及授权问题见收拢记录。

这些材料不包含密钥、用户资料、APK或应用二进制；本地大型源码材料包未提交Git或发布。

后续[SDK候选与Android收拢](../0.1.1-SDK候选与Android许可收拢-20261104.md)记录替换SDK原始DXIL的新包、实际失败与对照，以及以下补充材料：

- git-extra-f684e74d5-checksum.patch及git-extra-checksum-correction.json：清晰标注为本项目提供的配方摘要修正，不改上游源码；35项修订后源码摘要全部匹配。
- Android-code3-materials-summary.json：212MB既有源码/通知集合、56组运行时坐标、两ABI libc++的strip对应关系和剩余原生材料缺项；不将Kotlin sources.jar冒充完整C++来源。
- VS2026-Community-terms.txt：微软官方Community2026 DOCX的全文提取，换行及行尾空白归一化；原始DOCX及其摘要保留本地并在核对JSON注明。
- VS个人开发与CLion核对.json：负责人个人开发事实、非预览Community与实际BuildTools版本、官方许可依据，以及CLion教育许可不能替代微软授权的判断范围。

[精简版子集复核](../0.1.1-精简版首发交付复核-20261104.md)记录5项子集文件，不代表整个首发范围。Graphics-Path-1.0.1-source-binding.json、原始Apache全文和明确标注的原生版权头索引补齐原生材料；MSVC-Runtime-2015-2022-terms.txt补运行库使用条款。animation-timing-review.json保留动效失败及原包对照结论。所有大型归档仍在被忽略的build目录，不进入Git。

[双版本联合复核](../0.1.1-Windows双版本首发交付复核-20261104.md)与first-release-delivery-review.json是当前首发清单，覆盖两个Windows包、Android和各自附件。Windows-full-environment-materials.json列明新增环境原文索引、已备PortableGit源码/修正和具体对应性复核边界；不把157个候选映射统一标为已证明。

最新指定来源复核见[PortableGit运行库源码对应复核](../0.1.1-PortableGit运行库源码对应复核-20261104.md)及runtime-gcc-source-binding.json：记录46补丁所得源码与固定22c9553源码的8个CI/测试差异、五处GCC DLL官方包字节匹配与配方/36补丁摘要，新增独立补充附件。当前联合清单为10项；此前清单与候选映射保留原证据范围。
