package stsync.android.ui

import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import stsync.android.EmbeddedHost
import stsync.android.TavernConfigManager
import stsync.android.TavernConfigValues

private data class ConfigTextEditDialogState(
    val title: String,
    val label: String,
    val initial: String,
    val numericOnly: Boolean = false,
    val allowNegative: Boolean = false,
    val isPassword: Boolean = false,
    val validate: (String) -> Boolean = { true },
    val onConfirm: (String) -> Unit,
)

@Composable
fun TavernConfigPage(
    onBack: () -> Unit,
) {
    val context = LocalContext.current.applicationContext
    val palette = LocalGlassPalette.current
    val material = LocalUiMaterial.current
    val scope = rememberCoroutineScope()

    var editorMode by remember { mutableIntStateOf(0) } // 0 = 可视化编辑, 1 = 原始 YAML
    var loaded by remember { mutableStateOf(false) }
    var values by remember { mutableStateOf(TavernConfigValues()) }
    var rawYaml by remember { mutableStateOf("") }
    var saving by remember { mutableStateOf(false) }
    var restarting by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf("") }
    var noticeError by remember { mutableStateOf(false) }
    var needsRestartPrompt by remember { mutableStateOf(false) }
    var activeDialog by remember { mutableStateOf<ConfigTextEditDialogState?>(null) }

    fun reloadConfig() {
        scope.launch {
            val result = withContext(Dispatchers.IO) { runCatching { TavernConfigManager.load(context) } }
            result.onSuccess { snap ->
                values = snap.values
                rawYaml = snap.rawYaml
                loaded = true
            }.onFailure { err ->
                notice = err.message ?: "无法读取 config.yaml"
                noticeError = true
                loaded = true
            }
        }
    }

    LaunchedEffect(Unit) {
        reloadConfig()
    }

    fun checkRunningAndPromptRestart(savedMessage: String) {
        scope.launch {
            val running = withContext(Dispatchers.IO) {
                runCatching {
                    val snap = EmbeddedHost.snapshot(context)
                    snap.httpReady || snap.state == "ready" || snap.state == "starting"
                }.getOrDefault(false)
            }
            needsRestartPrompt = running
            notice = if (running) "" else savedMessage
            noticeError = false
        }
    }

    fun saveStructured() {
        if (saving || restarting) return
        saving = true
        notice = ""
        noticeError = false
        scope.launch {
            val result = withContext(Dispatchers.IO) { TavernConfigManager.save(context, values) }
            saving = false
            result.onSuccess { snap ->
                values = snap.values
                rawYaml = snap.rawYaml
                checkRunningAndPromptRestart("配置已保存，并已自动备份 config.yaml.bak。")
            }.onFailure { err ->
                notice = err.message ?: "保存配置失败，请检查输入项。"
                noticeError = true
            }
        }
    }

    fun saveRawYaml() {
        if (saving || restarting) return
        saving = true
        notice = ""
        noticeError = false
        scope.launch {
            val result = withContext(Dispatchers.IO) { TavernConfigManager.saveRaw(context, rawYaml) }
            saving = false
            result.onSuccess { snap ->
                values = snap.values
                rawYaml = snap.rawYaml
                checkRunningAndPromptRestart("原始 YAML 已保存，并已自动备份 config.yaml.bak。")
            }.onFailure { err ->
                notice = err.message ?: "保存原始 YAML 失败，请检查语法。"
                noticeError = true
            }
        }
    }

    fun restartTavern() {
        if (restarting || saving) return
        restarting = true
        notice = ""
        noticeError = false
        scope.launch {
            val result = withContext(Dispatchers.IO) {
                runCatching {
                    EmbeddedHost.stop(context)
                    EmbeddedHost.configure(context)
                    EmbeddedHost.start(context)
                }
            }
            restarting = false
            result.onSuccess {
                needsRestartPrompt = false
                notice = "酒馆已重启，新配置已生效。"
                noticeError = false
            }.onFailure { err ->
                notice = err.message ?: "重启酒馆未完成，可返回主页手动重启。"
                noticeError = true
            }
        }
    }

    GlassScaffold(
        title = "酒馆配置",
        onBack = onBack,
        actions = {
            GlassTextButton(
                text = if (saving) "保存中…" else "保存",
                enabled = loaded && !saving && !restarting,
                onClick = { if (editorMode == 0) saveStructured() else saveRawYaml() },
            )
        },
    ) {
        // Mode switcher separating Visual UI editing and Raw YAML editing into distinct pages
        GlassSegmentedControl(
            options = listOf("可视化编辑", "原始 YAML"),
            selectedIndex = editorMode,
            onSelect = { editorMode = it },
        )

        if (needsRestartPrompt) {
            val bannerShape = RoundedCornerShape(18.dp)
            val bannerBg = if (material == UiMaterial.Classic) palette.solidSurface else palette.contentTint
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(bannerShape)
                    .background(bannerBg)
                    .border(1.dp, palette.accent.copy(alpha = 0.45f), bannerShape)
                    .padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Text(
                    text = "配置已保存，重启酒馆后生效",
                    style = MaterialTheme.typography.titleSmall,
                    color = palette.textPrimary,
                )
                Text(
                    text = "已自动保留 config.yaml.bak 备份，当前酒馆仍在运行中。",
                    style = MaterialTheme.typography.bodySmall,
                    color = palette.textSecondary,
                )
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    GlassPrimaryButton(
                        text = if (restarting) "正在重启…" else "重启酒馆以生效",
                        enabled = !restarting,
                        onClick = ::restartTavern,
                        modifier = Modifier.weight(1f),
                    )
                    GlassSecondaryButton(
                        text = "稍后",
                        enabled = !restarting,
                        onClick = { needsRestartPrompt = false },
                    )
                }
            }
        }

        if (notice.isNotEmpty()) {
            SetupNotice(
                title = if (noticeError) "操作未完成" else "提示",
                detail = notice,
                warning = noticeError,
                onDismiss = { notice = "" },
            )
        }

        AnimatedContent(
            targetState = editorMode,
            transitionSpec = { fadeIn() togetherWith fadeOut() },
            label = "tavern_config_mode_switch",
        ) { mode ->
            if (mode == 0) {
                Column(verticalArrangement = Arrangement.spacedBy(14.dp)) {
                    // 1. 扩展与插件
                    SectionHeader("扩展与插件")
                    ListGroup {
                        ListRow(
                            title = "启用界面扩展",
                            subtitle = "extensions.enabled",
                            onClick = { values = values.copy(extensionsEnabled = !values.extensionsEnabled) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.extensionsEnabled,
                                    onCheckedChange = { values = values.copy(extensionsEnabled = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "扩展自动更新",
                            subtitle = "extensions.autoUpdate",
                            onClick = { values = values.copy(extensionsAutoUpdate = !values.extensionsAutoUpdate) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.extensionsAutoUpdate,
                                    onCheckedChange = { values = values.copy(extensionsAutoUpdate = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "自动下载扩展模型",
                            subtitle = "extensions.models.autoDownload",
                            onClick = { values = values.copy(extensionsModelsAutoDownload = !values.extensionsModelsAutoDownload) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.extensionsModelsAutoDownload,
                                    onCheckedChange = { values = values.copy(extensionsModelsAutoDownload = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用服务端插件",
                            subtitle = "enableServerPlugins",
                            onClick = { values = values.copy(enableServerPlugins = !values.enableServerPlugins) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableServerPlugins,
                                    onCheckedChange = { values = values.copy(enableServerPlugins = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "服务端插件自动更新",
                            subtitle = "enableServerPluginsAutoUpdate",
                            onClick = { values = values.copy(enableServerPluginsAutoUpdate = !values.enableServerPluginsAutoUpdate) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableServerPluginsAutoUpdate,
                                    onCheckedChange = { values = values.copy(enableServerPluginsAutoUpdate = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "扩展 Git 后端",
                            subtitle = "git.backend",
                            onClick = {
                                val next = when (values.gitBackend) {
                                    "auto" -> "system"
                                    "system" -> "builtin"
                                    else -> "auto"
                                }
                                values = values.copy(gitBackend = next)
                            },
                            trailing = {
                                ValueChevron(
                                    when (values.gitBackend) {
                                        "system" -> "系统 Git"
                                        "builtin" -> "内置"
                                        else -> "自动"
                                    },
                                )
                            },
                        )
                    }

                    // 2. 访问与网络
                    SectionHeader("访问与网络")
                    SectionCaption("本机运行项，双向同步时不会覆盖其他设备")
                    ListGroup {
                        ListRow(
                            title = "服务端口",
                            subtitle = "port",
                            onClick = {
                                activeDialog = ConfigTextEditDialogState(
                                    title = "修改服务端口",
                                    label = "端口号（1 - 65535）",
                                    initial = values.port.toString(),
                                    numericOnly = true,
                                    validate = { it.trim().toIntOrNull()?.let { n -> n in 1..65535 } == true },
                                    onConfirm = { v -> values = values.copy(port = v.trim().toInt()) },
                                )
                            },
                            trailing = { ValueChevron(values.port.toString()) },
                        )
                        RowDivider()
                        ListRow(
                            title = "允许局域网访问",
                            subtitle = "listen",
                            onClick = { values = values.copy(listen = !values.listen) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.listen,
                                    onCheckedChange = { values = values.copy(listen = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用 HTTP Keep-Alive",
                            subtitle = "enableKeepAlive",
                            onClick = { values = values.copy(enableKeepAlive = !values.enableKeepAlive) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableKeepAlive,
                                    onCheckedChange = { values = values.copy(enableKeepAlive = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用 CORS 代理",
                            subtitle = "enableCorsProxy",
                            onClick = { values = values.copy(enableCorsProxy = !values.enableCorsProxy) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableCorsProxy,
                                    onCheckedChange = { values = values.copy(enableCorsProxy = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用出站请求代理",
                            subtitle = "requestProxy.enabled",
                            onClick = { values = values.copy(requestProxyEnabled = !values.requestProxyEnabled) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.requestProxyEnabled,
                                    onCheckedChange = { values = values.copy(requestProxyEnabled = it) },
                                )
                            },
                        )
                        if (values.requestProxyEnabled) {
                            RowDivider()
                            ListRow(
                                title = "出站代理地址",
                                subtitle = "requestProxy.url",
                                onClick = {
                                    activeDialog = ConfigTextEditDialogState(
                                        title = "出站代理地址",
                                        label = "例如 http://127.0.0.1:7890",
                                        initial = values.requestProxyUrl,
                                        onConfirm = { v -> values = values.copy(requestProxyUrl = v.trim()) },
                                    )
                                },
                                trailing = { ValueChevron(values.requestProxyUrl.ifBlank { "未填写" }) },
                            )
                        }
                        RowDivider()
                        ListRow(
                            title = "启用 HTTPS / SSL",
                            subtitle = "ssl.enabled",
                            onClick = { values = values.copy(sslEnabled = !values.sslEnabled) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.sslEnabled,
                                    onCheckedChange = { values = values.copy(sslEnabled = it) },
                                )
                            },
                        )
                        if (values.sslEnabled) {
                            RowDivider()
                            ListRow(
                                title = "SSL 证书路径",
                                subtitle = "ssl.certPath",
                                onClick = {
                                    activeDialog = ConfigTextEditDialogState(
                                        title = "SSL 证书路径",
                                        label = "相对路径或绝对路径",
                                        initial = values.sslCertPath,
                                        onConfirm = { v -> values = values.copy(sslCertPath = v.trim()) },
                                    )
                                },
                                trailing = { ValueChevron(values.sslCertPath.ifBlank { "未填写" }) },
                            )
                            RowDivider()
                            ListRow(
                                title = "SSL 私钥路径",
                                subtitle = "ssl.keyPath",
                                onClick = {
                                    activeDialog = ConfigTextEditDialogState(
                                        title = "SSL 私钥路径",
                                        label = "相对路径或绝对路径",
                                        initial = values.sslKeyPath,
                                        onConfirm = { v -> values = values.copy(sslKeyPath = v.trim()) },
                                    )
                                },
                                trailing = { ValueChevron(values.sslKeyPath.ifBlank { "未填写" }) },
                            )
                        }
                    }

                    // 3. 安全与账号
                    SectionHeader("安全与账号")
                    ListGroup {
                        ListRow(
                            title = "启用 IP 白名单",
                            subtitle = "whitelistMode",
                            onClick = { values = values.copy(whitelistMode = !values.whitelistMode) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.whitelistMode,
                                    onCheckedChange = { values = values.copy(whitelistMode = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "检查代理转发头 IP",
                            subtitle = "enableForwardedWhitelist",
                            onClick = { values = values.copy(enableForwardedWhitelist = !values.enableForwardedWhitelist) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableForwardedWhitelist,
                                    onCheckedChange = { values = values.copy(enableForwardedWhitelist = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用基础登录认证",
                            subtitle = "basicAuthMode",
                            onClick = { values = values.copy(basicAuthMode = !values.basicAuthMode) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.basicAuthMode,
                                    onCheckedChange = { values = values.copy(basicAuthMode = it) },
                                )
                            },
                        )
                        if (values.basicAuthMode) {
                            RowDivider()
                            ListRow(
                                title = "认证用户名",
                                subtitle = "basicAuthUser.username",
                                onClick = {
                                    activeDialog = ConfigTextEditDialogState(
                                        title = "认证用户名",
                                        label = "用户名",
                                        initial = values.basicAuthUsername,
                                        onConfirm = { v -> values = values.copy(basicAuthUsername = v.trim()) },
                                    )
                                },
                                trailing = { ValueChevron(values.basicAuthUsername) },
                            )
                            RowDivider()
                            ListRow(
                                title = "认证密码",
                                subtitle = "basicAuthUser.password",
                                onClick = {
                                    activeDialog = ConfigTextEditDialogState(
                                        title = "认证密码",
                                        label = "密码",
                                        initial = values.basicAuthPassword,
                                        isPassword = true,
                                        onConfirm = { v -> values = values.copy(basicAuthPassword = v) },
                                    )
                                },
                                trailing = { ValueChevron(if (values.basicAuthPassword.isEmpty()) "未设置" else "••••••") },
                            )
                        }
                        RowDivider()
                        ListRow(
                            title = "启用多用户账号",
                            subtitle = "enableUserAccounts",
                            onClick = { values = values.copy(enableUserAccounts = !values.enableUserAccounts) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableUserAccounts,
                                    onCheckedChange = { values = values.copy(enableUserAccounts = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "隐藏登录页用户列表",
                            subtitle = "enableDiscreetLogin",
                            onClick = { values = values.copy(enableDiscreetLogin = !values.enableDiscreetLogin) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableDiscreetLogin,
                                    onCheckedChange = { values = values.copy(enableDiscreetLogin = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "会话超时时间（秒）",
                            subtitle = "sessionTimeout",
                            onClick = {
                                activeDialog = ConfigTextEditDialogState(
                                    title = "会话超时时间（秒）",
                                    label = "-1 为不过期，0 为关闭浏览器即过期",
                                    initial = values.sessionTimeout.toString(),
                                    numericOnly = true,
                                    allowNegative = true,
                                    validate = { it.trim().toIntOrNull()?.let { n -> n in -1..31536000 } == true },
                                    onConfirm = { v -> values = values.copy(sessionTimeout = v.trim().toInt()) },
                                )
                            },
                            trailing = { ValueChevron(if (values.sessionTimeout < 0) "不过期" else "${values.sessionTimeout} 秒") },
                        )
                        RowDivider()
                        ListRow(
                            title = "允许界面查看 API Key",
                            subtitle = "allowKeysExposure",
                            onClick = { values = values.copy(allowKeysExposure = !values.allowKeysExposure) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.allowKeysExposure,
                                    onCheckedChange = { values = values.copy(allowKeysExposure = it) },
                                )
                            },
                        )
                    }

                    // 4. 性能与缩略图
                    SectionHeader("性能与缩略图")
                    ListGroup {
                        ListRow(
                            title = "角色卡懒加载",
                            subtitle = "performance.lazyLoadCharacters",
                            onClick = { values = values.copy(lazyLoadCharacters = !values.lazyLoadCharacters) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.lazyLoadCharacters,
                                    onCheckedChange = { values = values.copy(lazyLoadCharacters = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用磁盘缓存",
                            subtitle = "performance.useDiskCache",
                            onClick = { values = values.copy(useDiskCache = !values.useDiskCache) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.useDiskCache,
                                    onCheckedChange = { values = values.copy(useDiskCache = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "内存缓存上限",
                            subtitle = "performance.memoryCacheCapacity",
                            onClick = {
                                activeDialog = ConfigTextEditDialogState(
                                    title = "内存缓存上限",
                                    label = "例如 100mb、512mb、1gb",
                                    initial = values.memoryCacheCapacity,
                                    validate = { it.trim().isNotEmpty() },
                                    onConfirm = { v -> values = values.copy(memoryCacheCapacity = v.trim()) },
                                )
                            },
                            trailing = { ValueChevron(values.memoryCacheCapacity) },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用大请求 Gzip 压缩",
                            subtitle = "performance.requestCompression.enabled",
                            onClick = { values = values.copy(requestCompressionEnabled = !values.requestCompressionEnabled) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.requestCompressionEnabled,
                                    onCheckedChange = { values = values.copy(requestCompressionEnabled = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用缩略图缓存",
                            subtitle = "thumbnails.enabled",
                            onClick = { values = values.copy(thumbnailsEnabled = !values.thumbnailsEnabled) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.thumbnailsEnabled,
                                    onCheckedChange = { values = values.copy(thumbnailsEnabled = it) },
                                )
                            },
                        )
                        if (values.thumbnailsEnabled) {
                            RowDivider()
                            ListRow(
                                title = "缩略图质量",
                                subtitle = "thumbnails.quality",
                                onClick = {
                                    activeDialog = ConfigTextEditDialogState(
                                        title = "缩略图质量",
                                        label = "1 - 100",
                                        initial = values.thumbnailsQuality.toString(),
                                        numericOnly = true,
                                        validate = { it.trim().toIntOrNull()?.let { n -> n in 1..100 } == true },
                                        onConfirm = { v -> values = values.copy(thumbnailsQuality = v.trim().toInt()) },
                                    )
                                },
                                trailing = { ValueChevron("${values.thumbnailsQuality}%") },
                            )
                            RowDivider()
                            ListRow(
                                title = "缩略图格式",
                                subtitle = "thumbnails.format",
                                onClick = {
                                    values = values.copy(
                                        thumbnailsFormat = if (values.thumbnailsFormat == "png") "jpg" else "png",
                                    )
                                },
                                trailing = { ValueChevron(values.thumbnailsFormat.uppercase()) },
                            )
                        }
                    }

                    // 5. 自动备份
                    SectionHeader("自动备份")
                    ListGroup {
                        ListRow(
                            title = "允许完整数据备份",
                            subtitle = "backups.allowFullDataBackup",
                            onClick = { values = values.copy(allowFullDataBackup = !values.allowFullDataBackup) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.allowFullDataBackup,
                                    onCheckedChange = { values = values.copy(allowFullDataBackup = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "通用备份保留份数",
                            subtitle = "backups.common.numberOfBackups",
                            onClick = {
                                activeDialog = ConfigTextEditDialogState(
                                    title = "通用备份保留份数",
                                    label = "保留份数（0 - 9999）",
                                    initial = values.numberOfBackups.toString(),
                                    numericOnly = true,
                                    validate = { it.trim().toIntOrNull()?.let { n -> n in 0..9999 } == true },
                                    onConfirm = { v -> values = values.copy(numberOfBackups = v.trim().toInt()) },
                                )
                            },
                            trailing = { ValueChevron("${values.numberOfBackups} 份") },
                        )
                        RowDivider()
                        ListRow(
                            title = "启用聊天自动备份",
                            subtitle = "backups.chat.enabled",
                            onClick = { values = values.copy(chatBackupEnabled = !values.chatBackupEnabled) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.chatBackupEnabled,
                                    onCheckedChange = { values = values.copy(chatBackupEnabled = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "保存前校验聊天完整性",
                            subtitle = "backups.chat.checkIntegrity",
                            onClick = { values = values.copy(chatBackupCheckIntegrity = !values.chatBackupCheckIntegrity) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.chatBackupCheckIntegrity,
                                    onCheckedChange = { values = values.copy(chatBackupCheckIntegrity = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "聊天备份总量上限",
                            subtitle = "backups.chat.maxTotalBackups",
                            onClick = {
                                activeDialog = ConfigTextEditDialogState(
                                    title = "聊天备份总量上限",
                                    label = "-1 为不限，或输入上限份数",
                                    initial = values.chatBackupMaxTotal.toString(),
                                    numericOnly = true,
                                    allowNegative = true,
                                    validate = { it.trim().toIntOrNull()?.let { n -> n in -1..10000 } == true },
                                    onConfirm = { v -> values = values.copy(chatBackupMaxTotal = v.trim().toInt()) },
                                )
                            },
                            trailing = {
                                ValueChevron(if (values.chatBackupMaxTotal < 0) "不限" else "${values.chatBackupMaxTotal} 份")
                            },
                        )
                    }

                    // 6. AI 接口专项
                    SectionHeader("AI 接口专项")
                    ListGroup {
                        ListRow(
                            title = "Claude 系统提示词缓存",
                            subtitle = "claude.enableSystemPromptCache",
                            onClick = { values = values.copy(claudeSystemPromptCache = !values.claudeSystemPromptCache) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.claudeSystemPromptCache,
                                    onCheckedChange = { values = values.copy(claudeSystemPromptCache = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "Claude 历史消息缓存深度",
                            subtitle = "claude.cachingAtDepth",
                            onClick = {
                                activeDialog = ConfigTextEditDialogState(
                                    title = "Claude 历史消息缓存深度",
                                    label = "-1 为关闭，0 为常规推荐深度",
                                    initial = values.claudeCachingAtDepth.toString(),
                                    numericOnly = true,
                                    allowNegative = true,
                                    validate = { it.trim().toIntOrNull()?.let { n -> n in -1..100 } == true },
                                    onConfirm = { v -> values = values.copy(claudeCachingAtDepth = v.trim().toInt()) },
                                )
                            },
                            trailing = { ValueChevron(if (values.claudeCachingAtDepth < 0) "关闭" else "${values.claudeCachingAtDepth}") },
                        )
                        RowDivider()
                        ListRow(
                            title = "Claude 1 小时缓存 TTL",
                            subtitle = "claude.extendedTTL",
                            onClick = { values = values.copy(claudeExtendedTtl = !values.claudeExtendedTtl) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.claudeExtendedTtl,
                                    onCheckedChange = { values = values.copy(claudeExtendedTtl = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "Claude 自适应思考",
                            subtitle = "claude.enableAdaptiveThinking",
                            onClick = { values = values.copy(claudeAdaptiveThinking = !values.claudeAdaptiveThinking) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.claudeAdaptiveThinking,
                                    onCheckedChange = { values = values.copy(claudeAdaptiveThinking = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "Gemini API 版本",
                            subtitle = "gemini.apiVersion",
                            onClick = {
                                values = values.copy(
                                    geminiApiVersion = if (values.geminiApiVersion == "v1alpha") "v1beta" else "v1alpha",
                                )
                            },
                            trailing = { ValueChevron(values.geminiApiVersion) },
                        )
                        RowDivider()
                        ListRow(
                            title = "Gemini 思考签名",
                            subtitle = "gemini.thoughtSignatures",
                            onClick = { values = values.copy(geminiThoughtSignatures = !values.geminiThoughtSignatures) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.geminiThoughtSignatures,
                                    onCheckedChange = { values = values.copy(geminiThoughtSignatures = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "Gemini 系统提示词缓存",
                            subtitle = "gemini.enableSystemPromptCache",
                            onClick = { values = values.copy(geminiSystemPromptCache = !values.geminiSystemPromptCache) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.geminiSystemPromptCache,
                                    onCheckedChange = { values = values.copy(geminiSystemPromptCache = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "OpenAI 随机 User ID",
                            subtitle = "openai.randomizeUserId",
                            onClick = { values = values.copy(openaiRandomizeUserId = !values.openaiRandomizeUserId) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.openaiRandomizeUserId,
                                    onCheckedChange = { values = values.copy(openaiRandomizeUserId = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "Mistral 允许助手回复预填",
                            subtitle = "mistral.enablePrefix",
                            onClick = { values = values.copy(mistralEnablePrefix = !values.mistralEnablePrefix) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.mistralEnablePrefix,
                                    onCheckedChange = { values = values.copy(mistralEnablePrefix = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "Ollama 模型驻留时间（秒）",
                            subtitle = "ollama.keepAlive",
                            onClick = {
                                activeDialog = ConfigTextEditDialogState(
                                    title = "Ollama 模型驻留时间（秒）",
                                    label = "-1 为常驻内存，0 为用完立即卸载",
                                    initial = values.ollamaKeepAlive.toString(),
                                    numericOnly = true,
                                    allowNegative = true,
                                    validate = { it.trim().toIntOrNull()?.let { n -> n in -1..86400 } == true },
                                    onConfirm = { v -> values = values.copy(ollamaKeepAlive = v.trim().toInt()) },
                                )
                            },
                            trailing = { ValueChevron(if (values.ollamaKeepAlive < 0) "常驻" else "${values.ollamaKeepAlive} 秒") },
                        )
                    }

                    // 7. 日志与系统
                    SectionHeader("日志与系统")
                    ListGroup {
                        ListRow(
                            title = "记录访问日志",
                            subtitle = "logging.enableAccessLog",
                            onClick = { values = values.copy(loggingAccessLog = !values.loggingAccessLog) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.loggingAccessLog,
                                    onCheckedChange = { values = values.copy(loggingAccessLog = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "终端最低日志级别",
                            subtitle = "logging.minLogLevel",
                            onClick = {
                                values = values.copy(loggingMinLevel = (values.loggingMinLevel + 1) % 4)
                            },
                            trailing = {
                                ValueChevron(
                                    when (values.loggingMinLevel) {
                                        1 -> "INFO"
                                        2 -> "WARN"
                                        3 -> "ERROR"
                                        else -> "DEBUG"
                                    },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "跳过默认内容更新检查",
                            subtitle = "skipContentCheck",
                            onClick = { values = values.copy(skipContentCheck = !values.skipContentCheck) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.skipContentCheck,
                                    onCheckedChange = { values = values.copy(skipContentCheck = it) },
                                )
                            },
                        )
                        RowDivider()
                        ListRow(
                            title = "按需下载分词器",
                            subtitle = "enableDownloadableTokenizers",
                            onClick = { values = values.copy(enableDownloadableTokenizers = !values.enableDownloadableTokenizers) },
                            trailing = {
                                GlassSwitch(
                                    checked = values.enableDownloadableTokenizers,
                                    onCheckedChange = { values = values.copy(enableDownloadableTokenizers = it) },
                                )
                            },
                        )
                    }

                    GlassPrimaryButton(
                        text = if (saving) "正在保存…" else "保存配置",
                        enabled = loaded && !saving && !restarting,
                        onClick = ::saveStructured,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    Spacer(Modifier.height(8.dp))
                }
            } else {
                // Dedicated Raw YAML Editor Page
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    ListGroup {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(14.dp),
                            verticalArrangement = Arrangement.spacedBy(10.dp),
                        ) {
                            Text(
                                text = "保存前会自动备份 config.yaml.bak，仅支持空格缩进。",
                                style = MaterialTheme.typography.bodySmall,
                                color = palette.textSecondary,
                            )
                            OutlinedTextField(
                                value = rawYaml,
                                onValueChange = { rawYaml = it },
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .height(420.dp),
                                textStyle = TextStyle(
                                    fontFamily = FontFamily.Monospace,
                                    fontSize = 12.sp,
                                    lineHeight = 18.sp,
                                    color = palette.textPrimary,
                                ),
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                horizontalArrangement = Arrangement.spacedBy(10.dp),
                            ) {
                                GlassPrimaryButton(
                                    text = if (saving) "保存中…" else "保存原始 YAML",
                                    enabled = loaded && !saving && !restarting,
                                    onClick = ::saveRawYaml,
                                    modifier = Modifier.weight(1f),
                                )
                                GlassSecondaryButton(
                                    text = "重新加载",
                                    enabled = !saving && !restarting,
                                    onClick = ::reloadConfig,
                                )
                            }
                        }
                    }
                    Spacer(Modifier.height(8.dp))
                }
            }
        }
    }

    activeDialog?.let { dlg ->
        var draft by remember(dlg) { mutableStateOf(dlg.initial) }
        val valid = dlg.validate(draft)
        AlertDialog(
            onDismissRequest = { activeDialog = null },
            title = { Text(dlg.title) },
            text = {
                OutlinedTextField(
                    value = draft,
                    onValueChange = { input ->
                        draft = if (dlg.numericOnly) {
                            input.filterIndexed { idx, ch ->
                                ch.isDigit() || (dlg.allowNegative && idx == 0 && ch == '-')
                            }.take(6)
                        } else {
                            input
                        }
                    },
                    label = { Text(dlg.label) },
                    singleLine = true,
                    visualTransformation = if (dlg.isPassword) PasswordVisualTransformation() else VisualTransformation.None,
                    keyboardOptions = KeyboardOptions(
                        keyboardType = if (dlg.numericOnly) KeyboardType.Number else KeyboardType.Text,
                    ),
                    modifier = Modifier.fillMaxWidth(),
                )
            },
            confirmButton = {
                Button(
                    enabled = valid,
                    onClick = {
                        dlg.onConfirm(draft)
                        activeDialog = null
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("确定") }
            },
            dismissButton = {
                TextButton(onClick = { activeDialog = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}

@Composable
private fun ValueChevron(value: String) {
    val palette = LocalGlassPalette.current
    Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Text(
            text = value,
            style = MaterialTheme.typography.bodyMedium,
            color = palette.textSecondary,
        )
        TrailingChevron()
    }
}
