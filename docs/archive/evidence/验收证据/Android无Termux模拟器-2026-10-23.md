# Android 无 Termux 模拟器验收记录

核验日期：2026-10-23。证据目录为 build/evidence/clean-emulator-20261023。

## 环境

专用虚拟设备为 STSync_Clean_API35，设备标识为 emulator-5580，Android 15、API 35、x86_64，当前用户为 0。模拟器使用 WHPX 硬件加速，独立保存虚拟设备数据。Redmi 真机及其 Termux、授权和资料保持原状。

系统镜像来自 Google 官方 Android SDK 仓库，Google APIs 修订 9，归档大小为 1738815903 字节。SHA-1 为 0103e6dab21290c4b9d16550a3ce99476f884eef，与保存的官方索引一致。Android Studio 位于 D:\Tools\JetBrains\Android Studio，SDK 位于 D:\Android\Sdk。

## 已验证范围

安装应用前，通过 ADB shell 采集当前用户完整包清单，确认实际缺少 com.termux。此结论来自系统包清单，独立于应用内的包可见性查询。原始记录为 before-install/packages.txt 和 before-install/installation.json。

现有 layoutQa APK 在该虚拟设备全新安装成功。启动记录为 Status: ok、LaunchState: COLD，启动 Activity 为 stsync.android.MainActivity。APK 摘要、应用包状态、页面树和截图分别保存在 apk-sha256.txt、app-package.txt、window.xml 和 cold-start.png，启动输出为 cold-start.txt。本次使用已有构建产物，其结果限定于记录中的 APK 摘要。

## 待验范围

普通权限长期后台、完整恢复与界面矩阵继续专项验收。内置运行、正式接收与写入、角色加载的已覆盖范围见下文。完整第一批门槛仍按工程实施状态核对。

模拟器结果限定于 Android 15 x86_64。真机普通权限后台行为及 arm64 内置宿主分别验收。

## 内置宿主专项

APK 通过 JNI 加载 Node v24.22.1，移动构建标识为 24.22.1-0，发布来源为 fogtape/nodejs-mobile。运行库归档 SHA-256 为 d6fd9f610fe5d81fede8f0d400c5a62723247725a19831835f15abf4f0604250，与发布校验表一致。SillyTavern 固定提交为 06bde939fb1e9c4c8d8641d810f0a916b5bce127，依赖按该提交锁文件准备。

专用进程为应用的 tavern 子进程，使用同 UID 的私有 embedded 目录，服务绑定回环端口 18884。原生页面组件准备、启动、停止和再次启动已实际执行。首次服务就绪与再次启动后首页均返回 HTTP 200；停止后服务不可达，停止意图记录为 stopped。宿主不引用 Termux Node、工具或私有路径。运行后系统包清单仍确认当前用户没有安装 Termux。

设备侧 runtime-check.json 记录 platform 为 android、架构为 x64、文件读写成功、PNG 编码和解码成功。HTTPS 请求使用证书验证取得 307 响应。宿主提供限定依赖目录内 Wasm 文件的本地资源适配。前台服务记录为 isForeground=true，短时熄屏期间首页返回 HTTP 200。相关证据为 runtime-check.json、runtime-current.txt、foreground-ready.txt、lock-power.txt 和 locked-home.html。

角色卡部署及运行状态适配层的设备侧隔离专项为 17/17 通过，覆盖有效卡片、保存确认、首次写入、重复写入、目标变化、冲突阻止、备份替换、保留两份、越界路径、运行锁、事务复核、CRC 损坏、共用状态原子更新、历史任务持久化、取消写入和实际目录写权限失效。专项使用独立测试资料根和身份；结果不替代正式设备连接、传输和酒馆角色列表加载。该次专项根为 deployment-check-d482d7b2-faec-40b2-961a-aaa3dbe87e85，记录为 deployment-check-17-final.txt。初次专项因验证入口未先加载 JNI 退出，修正后的完整专项通过。

本轮 Windows 严格构建通过，头文件依赖最大 537 项、覆盖 121 个对象；CTest 五项全部通过，记录位于 windows-strict.txt。真机 arm64 结果与角色正式流程分别记录；长期后台和完整第一批联合门槛继续核对。

## 手机正式接收与写入

Windows 原生专项服务与模拟器完成实际 TLS 配对，手机允许后接收 PcNew.png，大小为 551901 字节。连接采用开发用 ADB 端口转发，应用仍执行实际身份验证、共享授权和分块传输。该结果独立于真实局域网发现验收。

手机在活动详情预览内置酒馆默认用户的新增角色目标，按页面确认保存关闭和停止状态后执行写入，显示已写入并核验。目标 SHA-256 为 8a71e8270f54fafbccf905b1bdf053a6a55f57bea89c01fcd8c0e87ee76a2d52，与电脑来源一致。事务标识为 316aff84-444b-4b5d-8fac-e72c0b34ffee。重新启动内置酒馆后，实际角色接口返回 avatar 为 PcNew.png 的记录。浏览器目视列表另行验收。

手机酒馆通过自身创建接口新增 PhoneNew.png，角色文件保留在独立资料根。原生设备详情向已配对电脑授权只读共享内置角色目录后，电脑接收专项完成三张角色卡的校验暂存，包含 PhoneNew.png 和 PcNew.png。电脑证据位于 build/evidence/batch1-joint-20261023，接收日志为 reverse-receive-tasks.txt。专项工具复用原生会话的正式任务持久化，正式部署对话框已列出 PhoneNew.png。

电脑副本使用 Node v24.12.0 出现原生异常 0xC0000409；改用经过官方发布摘要核对的便携 Node v24.22.1 后，专用端口 18887 服务就绪。版本差异的具体原因尚未完成归因。正式部署窗口已写入 PhoneNew.png 并推进本次成功条目的基准，电脑酒馆角色接口同时加载 PcNew.png 与 PhoneNew.png。真实强退发现的恢复路由缺口已修复并重新验收，见[电脑部署恢复记录](第一批电脑部署恢复-2026-10-23.md)。浏览器目视加载和完整交付范围单独核验。

## Redmi 内置运行专项

Redmi 23049RAD8C、Android 16、arm64 上保留既有 layoutQa 数据升级安装，冷启动成功，已有电脑记录保留。通过内置运行页面准备组件、启动官方酒馆，专用回环服务返回 HTTP 200。runtime-check.json 记录 Node v24.22.1、平台 android、架构 arm64，文件读写和 PNG 编解码通过，HTTPS 返回 307。执行停止后运行意图为 stopped，HTTP 服务不可达。证据位于 build/evidence/batch1-redmi-20261023。

本项使用 APK 自己的运行库和工作目录，保留 Termux 安装、授权及资料。真机结果与实际未安装 Termux 的模拟器结果分别成立。真机重新启动、短时锁屏与完整资料联合流程仍待验。

2026-10-24 在 Redmi 的 Layout QA 专用数据根以最新 APK 复验内置宿主生命周期。APK SHA-256 为 10ad1720871bbd0697246e84f74ba925739cef154e3a3c227de7e419c78a2b66。首次启动与再次启动均返回 HTTP 200，两个酒馆进程身份不同，运行代次从 3 增至 5；原有角色文件摘要保持一致，结束后酒馆处于 stopped。设备侧报告为 build/evidence/batch1-redmi-20261023/latest-embedded-lifecycle-20261024.json。该结果使用保留 Termux 的 Redmi，独立验证 APK 内置进程，不替代最新包在实际缺少 Termux 环境的复验。

## 可丢弃模拟器的宿主状态矩阵

初始缺包运行与资料接收验收结束后，模拟器安装 Termux 0.118.3。完成首次初始化，在 Termux 终端执行固定文本输出，截图为 termux-used.png。该环境的操作独立于 Redmi，真实手机的 Termux 安装、授权与资料保持原样。

安装后未授予命令权限时，原生页显示需要授权。撤销后的应用探测记录为 termux-command-revoked.json。授予命令权限、保持外部调用关闭时，真实命令回执为错误码 2，明确要求在 Termux 配置中开启 allow-external-apps；记录为 termux-command-external-off.json。代理未连接的页面与日志另存，未将外部调用拒绝归为依赖或文件同步失败。

2026 年 10 月 24 日，在已核验的可丢弃模拟器中移除 Termux。卸载结果为 termux-removal.txt，完整包清单与用户安装状态位于 after-termux-removal。此时系统包清单再次确认 com.termux 实际未安装。应用内缺包探测与系统包清单分别记录，包可见性结论仅说明应用观察范围。

移除后在原生页重新准备经摘要核验的组件，启动酒馆返回 HTTP 200。单独结束界面进程再冷启动，宿主进程编号 9056、启动标识 2240178 与运行代次 1 保持一致，准备和启动任务保留已完成状态。界面重启前后的记录为 before-ui-restart-state.json 与 after-ui-restart-state.json，服务检查为 after-ui-restart-home.html。手机实际角色列表接口同时返回 PcNew.png 与 PhoneNew.png，结果为 mobile-characters-final.json。短时熄屏期间仍返回 HTTP 200，电源与首页记录为 removed-termux-lock-power.txt、removed-termux-locked-home.html；这项结果限定于短时熄屏。

当前两种宿主使用共用运行实例和任务记录模型，持久化文件按宿主分隔。Termux 环境不可用时保留最近核验的实例引用与历史任务，界面显示环境待检查；运行进程按当前观测重新核验。内置模式单独保存运行意图、代次及进程身份，界面回到前台时不主动启动 Termux 代理。共用 JNI 样本专项在更新 APK 上为 358/358 通过，记录为 latest-on-device-check.txt；原生库 16 KB 对齐检查为 latest-elf-16kb.txt。

## 2026-10-24 最新包与手机资料写入复核

Layout QA APK 最新构建成功，SHA-256 为 10ad1720871bbd0697246e84f74ba925739cef154e3a3c227de7e419c78a2b66。该包安装在 Redmi 23049RAD8C、Android 16、arm64 的 `stsync.android.layoutqa` 验收变体。Gradle 构建记录、摘要和大小位于 build/evidence/batch1-redmi-20261023/latest-termux-character-acceptance-build-20261024.txt。

手机保留 Termux 0.118.3、系统命令服务及已授予权限。本次写入使用 Termux 专用 QA 酒馆实例，代理运行库为 Node v24.18.0；没有操作用户在用的酒馆或用户资料。应用接收任务 97ff032e5e2a342414ba02960d9e0011 收到 Termux QA 20261024T131326.png，SHA-256 为 4b12b5b655312fb87982db2a34129fa1ad90b823365c696ff6125a8a4fde2ec3。目标原先不存在，重复预览的任务、名称、来源摘要、目标摘要、作用域和宿主字段一致。事务 226884e2-29ce-499f-85e4-1febfc3c1a32 写入后通过目标摘要复验。

酒馆启动后，按官方接口要求获取 CSRF 会话，再请求 `/api/characters/all`。接口返回 HTTP 200，并加载该 PNG 角色卡，名称为 Termux QA Card。只读复核在相同隔离酒馆返回五张卡片，包含四张本轮生成的 QA 卡及原有示例卡。写入和接口复核报告分别为 latest-termux-character-check-20261024-csrf.json 与 latest-termux-character-list-check-20261024.json。验收前酒馆停止，复核按原停止意图结束。

## 最新 APK 的干净 AVD 复验

2026-10-24 尝试在专用 STSync_Clean_API35 AVD 冷启动并安装上述最新 APK。Android 系统启动完成，但 ADB 未出现模拟器设备记录，端口 5557 连接被拒绝；本机 ADB 仅列出 Redmi 真机。模拟器启动和 ADB 状态保存在 emulator-final-coldboot-20261024.stdout.txt、emulator-final-coldboot-20261024.stderr.txt 与 latest-clean-avd-adb-status-20261024.txt。

本次无法从模拟器重新读取安装状态、包清单或安装最新 APK，因此不计为最新 APK 的无 Termux 通过。前述实际缺少 com.termux 的包清单、冷启动、内置宿主及资料流程结果仍限定于其记录中的旧 APK；最新 APK 的无 Termux 复验待 AVD 恢复 ADB 连接后完成。Redmi 结果单独按保留 Termux 的真机环境记录。
