package stsync.android.ui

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
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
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
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import stsync.android.EmbeddedHost
import stsync.android.TavernConfigManager
import stsync.android.TavernConfigValues

@Composable
fun TavernConfigPage(
    onBack: () -> Unit,
) {
    val context = LocalContext.current.applicationContext
    val palette = LocalGlassPalette.current
    val material = LocalUiMaterial.current
    val scope = rememberCoroutineScope()

    var loaded by remember { mutableStateOf(false) }
    var values by remember { mutableStateOf(TavernConfigValues()) }
    var rawYaml by remember { mutableStateOf("") }
    var saving by remember { mutableStateOf(false) }
    var restarting by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf("") }
    var noticeError by remember { mutableStateOf(false) }
    var needsRestartPrompt by remember { mutableStateOf(false) }

    var showPortDialog by remember { mutableStateOf(false) }
    var portDraft by remember { mutableStateOf("") }
    var showBackupDialog by remember { mutableStateOf(false) }
    var backupDraft by remember { mutableStateOf("") }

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

    val switchColors = SwitchDefaults.colors(
        checkedThumbColor = palette.switchThumb,
        checkedTrackColor = palette.switchOnTrack,
        uncheckedThumbColor = palette.switchThumb,
        uncheckedTrackColor = palette.switchOffTrack,
        uncheckedBorderColor = palette.hairline,
    )

    GlassScaffold(
        title = "酒馆配置",
        onBack = onBack,
        actions = {
            GlassTextButton(
                text = if (saving) "保存中…" else "保存",
                enabled = loaded && !saving && !restarting,
                onClick = ::saveStructured,
            )
        },
    ) {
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

        SectionHeader("插件与扩展")
        ListGroup {
            ListRow(
                title = "启用扩展支持",
                subtitle = "enableExtensions",
                onClick = { values = values.copy(enableExtensions = !values.enableExtensions) },
                trailing = {
                    Switch(
                        checked = values.enableExtensions,
                        onCheckedChange = { values = values.copy(enableExtensions = it) },
                        colors = switchColors,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "启用服务端插件",
                subtitle = "enableServerPlugins",
                onClick = { values = values.copy(enableServerPlugins = !values.enableServerPlugins) },
                trailing = {
                    Switch(
                        checked = values.enableServerPlugins,
                        onCheckedChange = { values = values.copy(enableServerPlugins = it) },
                        colors = switchColors,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "服务端插件自动更新",
                subtitle = "enableServerPluginsAutoUpdate",
                onClick = { values = values.copy(enableServerPluginsAutoUpdate = !values.enableServerPluginsAutoUpdate) },
                trailing = {
                    Switch(
                        checked = values.enableServerPluginsAutoUpdate,
                        onCheckedChange = { values = values.copy(enableServerPluginsAutoUpdate = it) },
                        colors = switchColors,
                    )
                },
            )
        }

        SectionHeader("访问与安全")
        SectionCaption("本机运行项，双向同步时不会覆盖其他设备")
        ListGroup {
            ListRow(
                title = "服务端口",
                subtitle = "port",
                onClick = {
                    portDraft = values.port.toString()
                    showPortDialog = true
                },
                trailing = {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Text(
                            text = values.port.toString(),
                            style = MaterialTheme.typography.bodyMedium,
                            color = palette.textSecondary,
                        )
                        TrailingChevron()
                    }
                },
            )
            RowDivider()
            ListRow(
                title = "允许局域网访问",
                subtitle = "listen",
                onClick = { values = values.copy(listen = !values.listen) },
                trailing = {
                    Switch(
                        checked = values.listen,
                        onCheckedChange = { values = values.copy(listen = it) },
                        colors = switchColors,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "启用 IP 白名单",
                subtitle = "whitelistMode",
                onClick = { values = values.copy(whitelistMode = !values.whitelistMode) },
                trailing = {
                    Switch(
                        checked = values.whitelistMode,
                        onCheckedChange = { values = values.copy(whitelistMode = it) },
                        colors = switchColors,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "启用基础登录认证",
                subtitle = "basicAuthMode",
                onClick = { values = values.copy(basicAuthMode = !values.basicAuthMode) },
                trailing = {
                    Switch(
                        checked = values.basicAuthMode,
                        onCheckedChange = { values = values.copy(basicAuthMode = it) },
                        colors = switchColors,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "启用多用户账号",
                subtitle = "enableUserAccounts",
                onClick = { values = values.copy(enableUserAccounts = !values.enableUserAccounts) },
                trailing = {
                    Switch(
                        checked = values.enableUserAccounts,
                        onCheckedChange = { values = values.copy(enableUserAccounts = it) },
                        colors = switchColors,
                    )
                },
            )
        }

        SectionHeader("性能与备份")
        ListGroup {
            ListRow(
                title = "角色卡懒加载",
                subtitle = "performance.lazyLoadCharacters",
                onClick = { values = values.copy(lazyLoadCharacters = !values.lazyLoadCharacters) },
                trailing = {
                    Switch(
                        checked = values.lazyLoadCharacters,
                        onCheckedChange = { values = values.copy(lazyLoadCharacters = it) },
                        colors = switchColors,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "启用缩略图缓存",
                subtitle = "thumbnails.enabled",
                onClick = { values = values.copy(thumbnailsEnabled = !values.thumbnailsEnabled) },
                trailing = {
                    Switch(
                        checked = values.thumbnailsEnabled,
                        onCheckedChange = { values = values.copy(thumbnailsEnabled = it) },
                        colors = switchColors,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "自动备份保留份数",
                subtitle = "backups.common.numberOfBackups",
                onClick = {
                    backupDraft = values.numberOfBackups.toString()
                    showBackupDialog = true
                },
                trailing = {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Text(
                            text = "${values.numberOfBackups} 份",
                            style = MaterialTheme.typography.bodyMedium,
                            color = palette.textSecondary,
                        )
                        TrailingChevron()
                    }
                },
            )
        }

        GlassPrimaryButton(
            text = if (saving) "正在保存…" else "保存配置",
            enabled = loaded && !saving && !restarting,
            onClick = ::saveStructured,
            modifier = Modifier.fillMaxWidth(),
        )

        SetupDetails("高级：查看 / 编辑原始 config.yaml") {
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
                            .height(220.dp),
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
                        GlassSecondaryButton(
                            text = if (saving) "保存中…" else "保存原始 YAML",
                            enabled = loaded && !saving && !restarting,
                            onClick = ::saveRawYaml,
                            modifier = Modifier.weight(1f),
                        )
                        GlassTextButton(
                            text = "重新加载",
                            enabled = !saving && !restarting,
                            onClick = ::reloadConfig,
                        )
                    }
                }
            }
        }
        Spacer(Modifier.height(8.dp))
    }

    if (showPortDialog) {
        val parsed = portDraft.trim().toIntOrNull()
        val valid = parsed != null && parsed in 1..65535
        AlertDialog(
            onDismissRequest = { showPortDialog = false },
            title = { Text("修改服务端口") },
            text = {
                OutlinedTextField(
                    value = portDraft,
                    onValueChange = { portDraft = it.filter(Char::isDigit).take(5) },
                    label = { Text("端口号（1 - 65535）") },
                    singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    modifier = Modifier.fillMaxWidth(),
                )
            },
            confirmButton = {
                Button(
                    enabled = valid,
                    onClick = {
                        if (parsed != null) values = values.copy(port = parsed)
                        showPortDialog = false
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("确定") }
            },
            dismissButton = {
                TextButton(onClick = { showPortDialog = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    if (showBackupDialog) {
        val parsed = backupDraft.trim().toIntOrNull()
        val valid = parsed != null && parsed in 0..9999
        AlertDialog(
            onDismissRequest = { showBackupDialog = false },
            title = { Text("自动备份保留份数") },
            text = {
                OutlinedTextField(
                    value = backupDraft,
                    onValueChange = { backupDraft = it.filter(Char::isDigit).take(4) },
                    label = { Text("保留份数（0 - 9999）") },
                    singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    modifier = Modifier.fillMaxWidth(),
                )
            },
            confirmButton = {
                Button(
                    enabled = valid,
                    onClick = {
                        if (parsed != null) values = values.copy(numberOfBackups = parsed)
                        showBackupDialog = false
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("确定") }
            },
            dismissButton = {
                TextButton(onClick = { showBackupDialog = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}
