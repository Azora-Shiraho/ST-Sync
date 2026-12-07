package stsync.android.ui

import android.net.Uri
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import stsync.android.AndroidSetupManager
import stsync.android.ArchiveInspection
import stsync.android.ArchivePackageManager
import stsync.android.AttachedExtraEntry
import stsync.android.AttachedExtrasStore
import stsync.android.InstanceBootstrapStore
import stsync.android.NativeInbox
import stsync.android.NativeNode
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

private data class TavernRecoveryPoint(
    val id: String,
    val directory: File,
    val tavernDir: File,
    val version: String,
    val source: String,
    val dataRoot: String,
    val modifiedAt: Long,
    val sizeBytes: Long,
    val hasPendingSwitch: Boolean,
)

private data class ManagedTransferItem(
    val id: String,
    val title: String,
    val category: String,
    val sourceDevice: String,
    val statusText: String,
    val file: File,
    val modifiedAt: Long,
    val fileCount: Int,
    val sizeBytes: Long,
)

private data class ManagedLogItem(
    val id: String,
    val title: String,
    val category: String,
    val file: File,
    val modifiedAt: Long,
    val sizeBytes: Long,
)

private sealed interface StorageRoute {
    data object Overview : StorageRoute
    data object ExtrasList : StorageRoute
    data class ExtraDetail(val entry: AttachedExtraEntry) : StorageRoute
    data object RecoveryList : StorageRoute
    data class RecoveryDetail(val point: TavernRecoveryPoint) : StorageRoute
    data object TransferList : StorageRoute
    data class TransferDetail(val item: ManagedTransferItem) : StorageRoute
    data object LocalBackupsList : StorageRoute
}

private fun hasPendingSwitchMarker(directory: File): Boolean =
    directory.listFiles()?.any { it.name.startsWith("pending.json") } == true

private fun dirStats(file: File): Pair<Int, Long> {
    if (!file.exists()) return 0 to 0L
    if (file.isFile) return 1 to file.length()
    var count = 0
    var total = 0L
    val stack = ArrayDeque<File>()
    stack.add(file)
    while (stack.isNotEmpty()) {
        val current = stack.removeLast()
        current.listFiles()?.forEach { child ->
            if (child.isFile) {
                count++
                total += child.length()
            } else if (child.isDirectory) {
                stack.add(child)
            }
        }
    }
    return count to total
}

private fun friendlySourceName(source: String): String = when (source) {
    "github" -> "在线下载"
    "bootstrap", "computer" -> "电脑迁移"
    "folder" -> "本地目录导入"
    "bundled" -> "随包内置"
    "archive" -> "备份包导入"
    else -> if (source.isBlank()) "本地酒馆" else source
}

private sealed interface ArchiveExportTarget {
    data object CurrentTavern : ArchiveExportTarget
    data class RecoveryPoint(val point: TavernRecoveryPoint) : ArchiveExportTarget
}

private fun loadRecoveryPoints(filesDir: File): List<TavernRecoveryPoint> {
    val recoveryRoot = File(filesDir, "embedded/recovery")
    if (!recoveryRoot.isDirectory) return emptyList()
    return recoveryRoot.listFiles()
        ?.filter { it.isDirectory && (File(it, "tavern").exists() || File(it, "runtime.json").isFile) }
        ?.map { dir ->
            val metaObj = runCatching {
                val metaFile = File(dir, "runtime.json")
                if (metaFile.isFile) JSONObject(metaFile.readText()) else JSONObject()
            }.getOrDefault(JSONObject())
            val (_, bytes) = dirStats(dir)
            TavernRecoveryPoint(
                id = dir.name,
                directory = dir,
                tavernDir = File(dir, "tavern"),
                version = metaObj.optString("version"),
                source = metaObj.optString("source"),
                dataRoot = metaObj.optString("dataRoot"),
                modifiedAt = dir.lastModified(),
                sizeBytes = bytes,
                hasPendingSwitch = hasPendingSwitchMarker(dir),
            )
        }
        ?.sortedByDescending { it.modifiedAt }
        .orEmpty()
}

private fun loadTransferItems(context: android.content.Context, node: NativeNode?): List<ManagedTransferItem> {
    val filesDir = context.filesDir
    val results = mutableListOf<ManagedTransferItem>()

    // 1) Instance bootstrap packages (every dir under instance-bootstrap/, never hidden)
    val summariesByKey = runCatching {
        InstanceBootstrapStore(context).use { store ->
            store.readRecentJobsPreserving(128).associateBy { job ->
                stsync.android.BootstrapFiles.isolatedJobName(job.peerId, job.jobId)
            }
        }
    }.getOrDefault(emptyMap())

    val bootstrapRoot = File(filesDir, "instance-bootstrap")
    if (bootstrapRoot.isDirectory) {
        bootstrapRoot.listFiles()
            ?.filter { it.name != ".nomedia" }
            ?.forEach { entry ->
                val summary = summariesByKey[entry.name]
                val (count, bytes) = dirStats(entry)
                val peerName = summary?.peerId?.takeIf { it.isNotBlank() }?.let { pid ->
                    node?.peerName(pid) ?: pid.take(12)
                } ?: "未知电脑"
                val statusLabel = when (summary?.state) {
                    "ready_for_import" -> "已校验，可导入"
                    "imported", "completed" -> "已导入"
                    "failed" -> "未完成"
                    "cancelled" -> "已取消"
                    "interrupted" -> "已中断"
                    else -> "电脑迁移包"
                }
                results += ManagedTransferItem(
                    id = "bootstrap:${entry.name}",
                    title = if (summary != null) "电脑迁移包" else entry.name,
                    category = "电脑整包迁移",
                    sourceDevice = peerName,
                    statusText = statusLabel,
                    file = entry,
                    modifiedAt = entry.lastModified(),
                    fileCount = count,
                    sizeBytes = bytes,
                )
            }
    }

    // 2) Direct received files under receive/
    val receiveRoot = File(filesDir, "receive")
    if (receiveRoot.isDirectory) {
        receiveRoot.listFiles()
            ?.filter { it.name != ".nomedia" }
            ?.forEach { entry ->
                val (count, bytes) = dirStats(entry)
                results += ManagedTransferItem(
                    id = "receive:${entry.name}",
                    title = entry.name,
                    category = "单向接收文件",
                    sourceDevice = "已配对设备",
                    statusText = "已接收",
                    file = entry,
                    modifiedAt = entry.lastModified(),
                    fileCount = count,
                    sizeBytes = bytes,
                )
            }
    }

    // 3) Paired whole-files sync staging under paired-whole-files-v1/
    val pairedRoot = File(filesDir, "paired-whole-files-v1")
    if (pairedRoot.isDirectory) {
        pairedRoot.listFiles()
            ?.filter { it.name != ".nomedia" }
            ?.forEach { entry ->
                val (count, bytes) = dirStats(entry)
                results += ManagedTransferItem(
                    id = "paired:${entry.name}",
                    title = entry.name,
                    category = "双向同步暂存",
                    sourceDevice = "已配对设备",
                    statusText = "同步缓存",
                    file = entry,
                    modifiedAt = entry.lastModified(),
                    fileCount = count,
                    sizeBytes = bytes,
                )
            }
    }

    return results.sortedByDescending { it.modifiedAt }
}

private fun loadLogItems(filesDir: File): List<ManagedLogItem> {
    val items = mutableListOf<ManagedLogItem>()
    val candidates = listOf(
        Triple(File(filesDir, "embedded/runtime.log"), "酒馆运行日志", "运行日志"),
        Triple(File(filesDir, "setup/tasks.json"), "安装与更新记录", "安装记录"),
        Triple(File(filesDir, "embedded/runtime-tasks.json"), "运行状态记录", "运行记录"),
    )
    candidates.forEach { (file, title, category) ->
        if (file.isFile) {
            items += ManagedLogItem(
                id = file.absolutePath,
                title = title,
                category = category,
                file = file,
                modifiedAt = file.lastModified(),
                sizeBytes = file.length(),
            )
        }
    }
    val logsDir = File(filesDir, "logs")
    if (logsDir.isDirectory) {
        logsDir.listFiles()?.filter { it.isFile }?.forEach { file ->
            items += ManagedLogItem(
                id = file.absolutePath,
                title = file.name,
                category = "应用日志",
                file = file,
                modifiedAt = file.lastModified(),
                sizeBytes = file.length(),
            )
        }
    }
    return items.sortedByDescending { it.modifiedAt }
}

private fun readLogPreview(file: File, maxBytes: Int = 4096): String = runCatching {
    if (!file.isFile) return ""
    val len = file.length()
    if (len <= 0L) return "（文件为空）"
    file.inputStream().use { input ->
        if (len > maxBytes) input.skip(len - maxBytes)
        val text = input.readBytes().toString(Charsets.UTF_8).trim()
        if (len > maxBytes) "…（仅显示末尾内容）\n\n$text" else text
    }
}.getOrDefault("无法读取日志内容")

@Composable
fun StorageManagementPage(
    node: NativeNode? = null,
    onBack: () -> Unit,
    onDeleteTavernInstance: (suspend () -> String)? = null,
    onDeleteAllSyncFiles: (suspend () -> String)? = null,
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val scope = rememberCoroutineScope()
    val dateFormat = remember { SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.getDefault()) }

    val routeStack = remember { mutableStateListOf<StorageRoute>(StorageRoute.Overview) }
    val currentRoute = routeStack.lastOrNull() ?: StorageRoute.Overview

    var reloadEpoch by remember { mutableIntStateOf(0) }
    var loading by remember { mutableStateOf(true) }
    var busy by remember { mutableStateOf(false) }
    var recoveryPoints by remember { mutableStateOf<List<TavernRecoveryPoint>>(emptyList()) }
    var transferItems by remember { mutableStateOf<List<ManagedTransferItem>>(emptyList()) }
    var attachedExtras by remember { mutableStateOf<List<AttachedExtraEntry>>(emptyList()) }
    var localBackups by remember { mutableStateOf<List<File>>(emptyList()) }
    var pendingCopyLocalBackup by remember { mutableStateOf<File?>(null) }
    var actionNotice by remember { mutableStateOf("") }
    var progressNotice by remember { mutableStateOf("") }

    var exportDialogTarget by remember { mutableStateOf<ArchiveExportTarget?>(null) }
    var exportLayout by remember { mutableStateOf(ArchivePackageManager.LAYOUT_FULL) }
    var pendingSaveRequest by remember { mutableStateOf<Pair<ArchiveExportTarget, String>?>(null) }

    var pendingImportUri by remember { mutableStateOf<Uri?>(null) }
    var pendingImportInfo by remember { mutableStateOf<ArchiveInspection?>(null) }
    var importKeepRecovery by remember { mutableStateOf(true) }

    var confirmDialog by remember { mutableStateOf<Pair<String, String>?>(null) }
    var confirmDanger by remember { mutableStateOf(true) }
    var confirmActionLabel by remember { mutableStateOf("确认删除") }
    var pendingConfirmBlock by remember { mutableStateOf<(() -> Unit)?>(null) }

    val copyLocalBackupLauncher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.CreateDocument("application/zip"),
    ) { uri ->
        val src = pendingCopyLocalBackup
        pendingCopyLocalBackup = null
        if (uri == null || src == null || !src.isFile) return@rememberLauncherForActivityResult
        busy = true
        progressNotice = "正在导出备份包…"
        scope.launch {
            val res = runCatching {
                withContext(Dispatchers.IO) {
                    context.contentResolver.openOutputStream(uri)?.use { out ->
                        src.inputStream().buffered().use { it.copyTo(out) }
                    } ?: error("无法写入目标位置")
                }
            }
            busy = false
            progressNotice = ""
            actionNotice = res.fold(
                onSuccess = { "已导出备份包：${src.name}" },
                onFailure = { "导出失败：${it.message ?: "请重试"}" },
            )
        }
    }

    val saveArchiveLauncher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.CreateDocument("application/zip"),
    ) { uri ->
        val req = pendingSaveRequest
        pendingSaveRequest = null
        if (uri == null || req == null) return@rememberLauncherForActivityResult
        val (target, layout) = req
        busy = true
        progressNotice = "正在打包备份文件…"
        scope.launch {
            val result = runCatching {
                withContext(Dispatchers.IO) {
                    context.contentResolver.openOutputStream(uri)?.use { out ->
                        when (target) {
                            ArchiveExportTarget.CurrentTavern ->
                                ArchivePackageManager.exportCurrentTavern(context.applicationContext, layout, out) {
                                    progressNotice = it.label
                                }
                            is ArchiveExportTarget.RecoveryPoint ->
                                ArchivePackageManager.exportRecoveryPoint(target.point.directory, layout, out) {
                                    progressNotice = it.label
                                }
                        }
                    } ?: error("无法写入所选文件位置")
                }
            }
            busy = false
            progressNotice = ""
            actionNotice = result.fold(
                onSuccess = { "备份文件已保存到所选位置。" },
                onFailure = { it.message ?: "导出备份失败，请重试。" },
            )
        }
    }

    val openArchiveLauncher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.OpenDocument(),
    ) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        busy = true
        progressNotice = "正在读取备份包信息…"
        scope.launch {
            val inspected = runCatching {
                withContext(Dispatchers.IO) {
                    ArchivePackageManager.inspectUri(context.applicationContext, uri)
                }
            }
            busy = false
            progressNotice = ""
            inspected.onSuccess { info ->
                pendingImportUri = uri
                pendingImportInfo = info
                importKeepRecovery = true
            }.onFailure { err ->
                actionNotice = err.message ?: "无法识别所选文件，请确认它是 ST-Sync 备份包（.stsync.zip）。"
            }
        }
    }

    fun startShareExport(target: ArchiveExportTarget, layout: String) {
        busy = true
        progressNotice = "正在打包备份文件…"
        scope.launch {
            val result = runCatching {
                withContext(Dispatchers.IO) {
                    val fileName = when (target) {
                        ArchiveExportTarget.CurrentTavern -> {
                            val (_, _, rt) = ArchivePackageManager.currentTavernDirs(context.applicationContext)
                            ArchivePackageManager.suggestedFileName(ArchivePackageManager.KIND_BACKUP, layout, rt.version)
                        }
                        is ArchiveExportTarget.RecoveryPoint ->
                            ArchivePackageManager.suggestedFileName(ArchivePackageManager.KIND_RECOVERY, layout, target.point.version)
                    }
                    ArchivePackageManager.exportToShareCache(context.applicationContext, fileName) { out ->
                        when (target) {
                            ArchiveExportTarget.CurrentTavern ->
                                ArchivePackageManager.exportCurrentTavern(context.applicationContext, layout, out) {
                                    progressNotice = it.label
                                }
                            is ArchiveExportTarget.RecoveryPoint ->
                                ArchivePackageManager.exportRecoveryPoint(target.point.directory, layout, out) {
                                    progressNotice = it.label
                                }
                        }
                    }
                }
            }
            busy = false
            progressNotice = ""
            result.onSuccess { file ->
                val shareIntent = ArchivePackageManager.buildShareIntent(context, file)
                runCatching { context.startActivity(shareIntent) }.onFailure { err ->
                    actionNotice = "无法打开系统分享菜单：${err.message ?: "请尝试保存到手机目录"}"
                }
            }.onFailure { err ->
                actionNotice = err.message ?: "打包备份失败，请重试。"
            }
        }
    }

    fun startSaveExport(target: ArchiveExportTarget, layout: String) {
        val suggested = when (target) {
            ArchiveExportTarget.CurrentTavern -> {
                val (_, _, rt) = ArchivePackageManager.currentTavernDirs(context.applicationContext)
                ArchivePackageManager.suggestedFileName(ArchivePackageManager.KIND_BACKUP, layout, rt.version)
            }
            is ArchiveExportTarget.RecoveryPoint ->
                ArchivePackageManager.suggestedFileName(ArchivePackageManager.KIND_RECOVERY, layout, target.point.version)
        }
        pendingSaveRequest = target to layout
        saveArchiveLauncher.launch(suggested)
    }

    fun popRoute() {
        actionNotice = ""
        if (routeStack.size > 1) {
            routeStack.removeAt(routeStack.lastIndex)
        } else {
            onBack()
        }
    }

    BackHandler(enabled = routeStack.size > 1) { popRoute() }

    LaunchedEffect(reloadEpoch) {
        loading = true
        val (rec, transfers, extras) = withContext(Dispatchers.IO) {
            Triple(
                loadRecoveryPoints(context.filesDir),
                loadTransferItems(context.applicationContext, node),
                AttachedExtrasStore.listEntries(context.applicationContext),
            )
        }
        recoveryPoints = rec
        transferItems = transfers
        attachedExtras = extras
        localBackups = withContext(Dispatchers.IO) { ArchivePackageManager.listLocalBackups(context.applicationContext) }
        loading = false
    }

    fun askConfirm(
        title: String,
        message: String,
        actionLabel: String = "确认删除",
        danger: Boolean = true,
        onConfirm: () -> Unit,
    ) {
        confirmDialog = title to message
        confirmActionLabel = actionLabel
        confirmDanger = danger
        pendingConfirmBlock = onConfirm
    }

    when (val route = currentRoute) {
        StorageRoute.Overview -> {
            val recoveryTotal = recoveryPoints.sumOf { it.sizeBytes }
            val transferTotal = transferItems.sumOf { it.sizeBytes }

            GlassScaffold(title = "数据与存储管理", onBack = onBack) {
                SectionHeader("备份")
                ListGroup {
                    ListRow(
                        title = "导出当前酒馆备份",
                        onClick = if (busy) null else ({
                            exportLayout = ArchivePackageManager.LAYOUT_FULL
                            exportDialogTarget = ArchiveExportTarget.CurrentTavern
                        }),
                        trailing = { TrailingChevron() },
                    )
                    RowDivider()
                    ListRow(
                        title = "从备份包导入",
                        onClick = if (busy) null else ({
                            openArchiveLauncher.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
                        }),
                        trailing = { TrailingChevron() },
                    )
                }

                if (progressNotice.isNotBlank()) {
                    SetupNotice("正在处理", progressNotice)
                }

                SectionHeader("分类管理")
                ListGroup {
                    val extrasTotal = attachedExtras.sumOf { it.sizeBytes }
                    ListRow(
                        title = "附加目录",
                        onClick = { routeStack.add(StorageRoute.ExtrasList) },
                        trailing = {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                if (!loading && attachedExtras.isNotEmpty()) {
                                    Text(
                                        text = NativeInbox.formatBytes(extrasTotal),
                                        style = MaterialTheme.typography.bodyMedium,
                                        color = palette.textSecondary,
                                    )
                                }
                                TrailingChevron()
                            }
                        },
                    )
                    RowDivider()
                    ListRow(
                        title = "酒馆还原点",
                        onClick = { routeStack.add(StorageRoute.RecoveryList) },
                        trailing = {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                if (!loading && recoveryPoints.isNotEmpty()) {
                                    Text(
                                        text = NativeInbox.formatBytes(recoveryTotal),
                                        style = MaterialTheme.typography.bodyMedium,
                                        color = palette.textSecondary,
                                    )
                                }
                                TrailingChevron()
                            }
                        },
                    )
                    RowDivider()
                    ListRow(
                        title = "本地备份包",
                        onClick = { routeStack.add(StorageRoute.LocalBackupsList) },
                        trailing = {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                if (!loading && localBackups.isNotEmpty()) {
                                    Text(
                                        text = NativeInbox.formatBytes(localBackups.sumOf { it.length() }),
                                        style = MaterialTheme.typography.bodyMedium,
                                        color = palette.textSecondary,
                                    )
                                }
                                TrailingChevron()
                            }
                        },
                    )
                    RowDivider()
                    ListRow(
                        title = "电脑传输的文件",
                        onClick = { routeStack.add(StorageRoute.TransferList) },
                        trailing = {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                if (!loading && transferItems.isNotEmpty()) {
                                    Text(
                                        text = NativeInbox.formatBytes(transferTotal),
                                        style = MaterialTheme.typography.bodyMedium,
                                        color = palette.textSecondary,
                                    )
                                }
                                TrailingChevron()
                            }
                        },
                    )
                }

                if (onDeleteTavernInstance != null) {
                    SectionHeader("高危操作")
                    ListGroup {
                        ListRow(
                            title = "删除手机酒馆",
                            danger = true,
                            onClick = if (busy) null else ({
                                askConfirm(
                                    title = "删除手机酒馆？",
                                    message = "将停止运行中的酒馆并永久删除手机上的酒馆程序、角色卡与配置，无法恢复。",
                                ) {
                                    busy = true
                                    scope.launch {
                                        val msg = runCatching {
                                            withContext(Dispatchers.IO) { onDeleteTavernInstance.invoke() }
                                        }.getOrElse { it.message ?: "删除失败，请重试。" }
                                        busy = false
                                        actionNotice = msg
                                        reloadEpoch++
                                    }
                                }
                            }),
                        )
                    }
                }

                if (actionNotice.isNotBlank()) {
                    SetupNotice("提示", actionNotice, onDismiss = { actionNotice = "" })
                }
            }
        }

        StorageRoute.LocalBackupsList -> {
            GlassScaffold(title = "本地备份包", onBack = ::popRoute) {
                if (localBackups.isEmpty()) {
                    ListGroup {
                        ListRow(
                            title = "暂无本地备份包",
                            subtitle = "可在「管理 › 酒馆维护 › 创建备份」中随时创建",
                        )
                    }
                } else {
                    ListGroup {
                        localBackups.forEachIndexed { idx, file ->
                            if (idx > 0) RowDivider()
                            ListRow(
                                title = file.name,
                                subtitle = "${NativeInbox.formatBytes(file.length())}  ${dateFormat.format(Date(file.lastModified()))}",
                                trailing = {
                                    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                        GlassTextButton(
                                            text = "导出",
                                            enabled = !busy,
                                            onClick = {
                                                pendingCopyLocalBackup = file
                                                copyLocalBackupLauncher.launch(file.name)
                                            },
                                        )
                                        GlassTextButton(
                                            text = "删除",
                                            enabled = !busy,
                                            onClick = {
                                                askConfirm(
                                                    title = "删除备份包？",
                                                    message = "确定删除本地备份包「${file.name}」吗？此操作不可撤销。",
                                                ) {
                                                    busy = true
                                                    scope.launch {
                                                        val ok = withContext(Dispatchers.IO) { file.delete() }
                                                        busy = false
                                                        actionNotice = if (ok) "已删除备份包：${file.name}" else "删除失败，请重试。"
                                                        reloadEpoch++
                                                    }
                                                }
                                            },
                                        )
                                    }
                                },
                            )
                        }
                    }
                }
                if (actionNotice.isNotBlank()) {
                    SetupNotice("提示", actionNotice, onDismiss = { actionNotice = "" })
                }
            }
        }

        StorageRoute.ExtrasList -> {
            GlassScaffold(title = "附加目录", onBack = ::popRoute) {
                GlassPrimaryButton(
                    text = "在文件管理器中查看",
                    enabled = !busy,
                    onClick = {
                        val opened = AttachedExtrasStore.openInFileManager(context)
                        if (!opened) {
                            actionNotice = "请在系统「文件」或 MT 管理器的侧边栏中选择「ST-Sync 附加目录」查看。"
                        }
                    },
                    modifier = Modifier.fillMaxWidth(),
                )

                SectionHeader("已保存的附加文件夹")
                ListGroup {
                    if (loading) {
                        ListRow(title = "正在加载附加目录…")
                    } else if (attachedExtras.isEmpty()) {
                        ListRow(
                            title = "暂无附加目录",
                            subtitle = "导入包含外围素材（如角色卡、预设、世界书）的备份包后，会保存在这里。",
                        )
                    } else {
                        attachedExtras.forEachIndexed { index, entry ->
                            if (index > 0) RowDivider()
                            val countText = if (entry.isDirectory) "${entry.fileCount} 个文件" else "文件"
                            ListRow(
                                title = entry.name,
                                subtitle = "$countText  ${NativeInbox.formatBytes(entry.sizeBytes)}",
                                onClick = { routeStack.add(StorageRoute.ExtraDetail(entry)) },
                                trailing = { TrailingChevron() },
                            )
                        }
                    }
                }

                if (actionNotice.isNotBlank()) {
                    SetupNotice("提示", actionNotice, onDismiss = { actionNotice = "" })
                }

                if (attachedExtras.isNotEmpty()) {
                    Spacer(Modifier.height(12.dp))
                    ListGroup {
                        ListRow(
                            title = "清空全部附加目录",
                            danger = true,
                            onClick = if (busy) null else ({
                                val totalBytes = attachedExtras.sumOf { it.sizeBytes }
                                askConfirm(
                                    title = "清空全部附加目录？",
                                    message = "将永久删除全部 ${attachedExtras.size} 项附加目录与文件（释放约 ${NativeInbox.formatBytes(totalBytes)}），不影响当前酒馆运行，但无法恢复。",
                                ) {
                                    busy = true
                                    scope.launch {
                                        val deleted = withContext(Dispatchers.IO) {
                                            AttachedExtrasStore.clearAll(context.applicationContext)
                                        }
                                        busy = false
                                        actionNotice = "已清空 $deleted 项附加目录。"
                                        reloadEpoch++
                                    }
                                }
                            }),
                        )
                    }
                }
            }
        }

        is StorageRoute.ExtraDetail -> {
            val entry = route.entry
            GlassScaffold(title = entry.name, onBack = ::popRoute) {
                SectionHeader("详细信息")
                ListGroup {
                    ListRow(title = "类型", subtitle = if (entry.isDirectory) "文件夹" else "文件")
                    RowDivider()
                    ListRow(title = "包含文件", subtitle = "${entry.fileCount} 个")
                    RowDivider()
                    ListRow(title = "占用空间", subtitle = NativeInbox.formatBytes(entry.sizeBytes))
                    RowDivider()
                    ListRow(
                        title = "更新时间",
                        subtitle = if (entry.modifiedAt > 0L) dateFormat.format(Date(entry.modifiedAt)) else "未知",
                    )
                }

                GlassSecondaryButton(
                    text = "在文件管理器中查看",
                    enabled = !busy,
                    onClick = {
                        val opened = AttachedExtrasStore.openInFileManager(context)
                        if (!opened) {
                            actionNotice = "请在系统「文件」或 MT 管理器的侧边栏中选择「ST-Sync 附加目录」查看。"
                        }
                    },
                    modifier = Modifier.fillMaxWidth(),
                )

                ListGroup {
                    ListRow(
                        title = "删除此项",
                        danger = true,
                        onClick = if (busy) null else ({
                            askConfirm(
                                title = "删除「${entry.name}」？",
                                message = "将永久删除此附加目录并释放 ${NativeInbox.formatBytes(entry.sizeBytes)} 空间，无法恢复。",
                            ) {
                                busy = true
                                scope.launch {
                                    val ok = withContext(Dispatchers.IO) {
                                        runCatching { entry.file.deleteRecursively() }.getOrDefault(false)
                                    }
                                    busy = false
                                    reloadEpoch++
                                    popRoute()
                                    actionNotice = if (ok) "已删除「${entry.name}」。" else "未能删除该项，请稍后重试。"
                                }
                            }
                        }),
                    )
                }

                if (actionNotice.isNotBlank()) {
                    SetupNotice("提示", actionNotice, onDismiss = { actionNotice = "" })
                }
            }
        }

        StorageRoute.RecoveryList -> {
            GlassScaffold(title = "酒馆还原点", onBack = ::popRoute) {
                SectionHeader("已保存的还原点")
                ListGroup {
                    if (loading) {
                        ListRow(title = "正在加载还原点…")
                    } else if (recoveryPoints.isEmpty()) {
                        ListRow(title = "暂无还原点")
                    } else {
                        recoveryPoints.forEachIndexed { index, point ->
                            if (index > 0) RowDivider()
                            val title = if (point.version.isNotBlank()) "酒馆 ${point.version}" else "旧版酒馆"
                            val timeStr = if (point.modifiedAt > 0L) dateFormat.format(Date(point.modifiedAt)) else ""
                            val sizeStr = NativeInbox.formatBytes(point.sizeBytes)
                            ListRow(
                                title = title,
                                subtitle = if (timeStr.isNotEmpty()) "$timeStr  $sizeStr" else sizeStr,
                                onClick = { routeStack.add(StorageRoute.RecoveryDetail(point)) },
                                trailing = { TrailingChevron() },
                            )
                        }
                    }
                }

                if (actionNotice.isNotBlank()) {
                    SetupNotice("提示", actionNotice, onDismiss = { actionNotice = "" })
                }

                if (recoveryPoints.isNotEmpty()) {
                    Spacer(Modifier.height(12.dp))
                    ListGroup {
                        ListRow(
                            title = "删除全部还原点",
                            danger = true,
                            onClick = if (busy) null else ({
                                val totalBytes = recoveryPoints.sumOf { it.sizeBytes }
                                askConfirm(
                                    title = "删除全部还原点？",
                                    message = "将永久删除全部 ${recoveryPoints.size} 个旧版酒馆还原点（释放约 ${NativeInbox.formatBytes(totalBytes)}），删除后无法再通过还原点回退。",
                                ) {
                                    busy = true
                                    scope.launch {
                                        val (deleted, skipped) = withContext(Dispatchers.IO) {
                                            var del = 0
                                            var skip = 0
                                            recoveryPoints.forEach { p ->
                                                if (hasPendingSwitchMarker(p.directory)) {
                                                    skip++
                                                } else if (runCatching { p.directory.deleteRecursively() }.getOrDefault(false)) {
                                                    del++
                                                }
                                            }
                                            del to skip
                                        }
                                        busy = false
                                        actionNotice = if (skipped > 0) {
                                            "已删除 $deleted 个还原点，保留了 $skipped 个切换中的保护记录。"
                                        } else {
                                            "已删除全部 $deleted 个还原点。"
                                        }
                                        reloadEpoch++
                                    }
                                }
                            }),
                        )
                    }
                }
            }
        }

        is StorageRoute.RecoveryDetail -> {
            val point = route.point
            val canRestore = !busy && !point.hasPendingSwitch && File(point.tavernDir, "server.js").isFile
            GlassScaffold(title = "还原点详情", onBack = ::popRoute) {
                SectionHeader("详细信息")
                ListGroup {
                    ListRow(
                        title = "酒馆版本",
                        subtitle = point.version.ifBlank { "未知版本" },
                    )
                    RowDivider()
                    ListRow(
                        title = "原安装来源",
                        subtitle = friendlySourceName(point.source),
                    )
                    RowDivider()
                    ListRow(
                        title = "创建时间",
                        subtitle = if (point.modifiedAt > 0L) dateFormat.format(Date(point.modifiedAt)) else "未知",
                    )
                    RowDivider()
                    ListRow(
                        title = "备份内容",
                        subtitle = "完整备份（程序与用户资料）",
                    )
                    RowDivider()
                    ListRow(
                        title = "还原点体积",
                        subtitle = NativeInbox.formatBytes(point.sizeBytes),
                    )
                    if (point.hasPendingSwitch) {
                        RowDivider()
                        ListRow(
                            title = "状态",
                            subtitle = "切换恢复保护中，暂不可操作",
                        )
                    }
                }

                GlassPrimaryButton(
                    text = if (busy) "正在还原…" else "还原到此版本",
                    enabled = canRestore,
                    onClick = {
                        askConfirm(
                            title = "还原到此版本？",
                            message = "将停止当前酒馆并切换回「${point.version.ifBlank { "此旧版酒馆" }}」，当前版本会自动保存为新的还原点。",
                            actionLabel = "确认还原",
                            danger = false,
                        ) {
                            busy = true
                            scope.launch {
                                val result = runCatching {
                                    AndroidSetupManager(context.applicationContext)
                                        .restoreRecovery(point.tavernDir.absolutePath)
                                }
                                busy = false
                                result.onSuccess { task ->
                                    actionNotice = if (task.state == "succeeded") {
                                        "已成功还原到所选酒馆版本。"
                                    } else {
                                        task.detail.ifBlank { "还原未完成，请稍后重试。" }
                                    }
                                    reloadEpoch++
                                }.onFailure { err ->
                                    actionNotice = err.message ?: "无法还原此版本，请重试。"
                                }
                            }
                        }
                    },
                    modifier = Modifier.fillMaxWidth(),
                )

                ListGroup {
                    ListRow(
                        title = "导出或分享备份包",
                        onClick = if (busy || point.hasPendingSwitch) null else ({
                            exportLayout = ArchivePackageManager.LAYOUT_FULL
                            exportDialogTarget = ArchiveExportTarget.RecoveryPoint(point)
                        }),
                        trailing = { TrailingChevron() },
                    )
                    RowDivider()
                    ListRow(
                        title = "删除此还原点",
                        danger = true,
                        onClick = if (busy || point.hasPendingSwitch) null else ({
                            askConfirm(
                                title = "删除此还原点？",
                                message = "将永久删除这份旧版酒馆备份并释放 ${NativeInbox.formatBytes(point.sizeBytes)} 空间，无法恢复。",
                            ) {
                                busy = true
                                scope.launch {
                                    val msg = withContext(Dispatchers.IO) {
                                        if (hasPendingSwitchMarker(point.directory)) {
                                            "此还原点包含未完成的切换记录，暂不可删除。"
                                        } else if (runCatching { point.directory.deleteRecursively() }.getOrDefault(false)) {
                                            "已删除所选还原点。"
                                        } else {
                                            "未能删除还原点，请稍后重试。"
                                        }
                                    }
                                    busy = false
                                    reloadEpoch++
                                    popRoute()
                                    actionNotice = msg
                                }
                            }
                        }),
                    )
                }

                if (progressNotice.isNotBlank()) {
                    SetupNotice("正在处理", progressNotice)
                }
                if (actionNotice.isNotBlank()) {
                    SetupNotice("提示", actionNotice, onDismiss = { actionNotice = "" })
                }
            }
        }

        StorageRoute.TransferList -> {
            GlassScaffold(title = "电脑传输的文件", onBack = ::popRoute) {
                SectionHeader("本地已接收文件")
                ListGroup {
                    if (loading) {
                        ListRow(title = "正在加载文件列表…")
                    } else if (transferItems.isEmpty()) {
                        ListRow(title = "暂无电脑传输的文件")
                    } else {
                        transferItems.forEachIndexed { index, item ->
                            if (index > 0) RowDivider()
                            val timeStr = if (item.modifiedAt > 0L) dateFormat.format(Date(item.modifiedAt)) else ""
                            val sizeStr = NativeInbox.formatBytes(item.sizeBytes)
                            ListRow(
                                title = item.title,
                                subtitle = "${item.sourceDevice}  $timeStr  $sizeStr",
                                onClick = { routeStack.add(StorageRoute.TransferDetail(item)) },
                                trailing = { TrailingChevron() },
                            )
                        }
                    }
                }

                if (actionNotice.isNotBlank()) {
                    SetupNotice("提示", actionNotice, onDismiss = { actionNotice = "" })
                }

                if (transferItems.isNotEmpty() && onDeleteAllSyncFiles != null) {
                    Spacer(Modifier.height(12.dp))
                    ListGroup {
                        ListRow(
                            title = "删除全部传输文件",
                            danger = true,
                            onClick = if (busy) null else ({
                                val totalBytes = transferItems.sumOf { it.sizeBytes }
                                askConfirm(
                                    title = "删除全部传输文件？",
                                    message = "将永久删除全部 ${transferItems.size} 项电脑传输包、接收文件与同步缓存（释放约 ${NativeInbox.formatBytes(totalBytes)}），无法恢复。",
                                ) {
                                    busy = true
                                    scope.launch {
                                        val msg = runCatching {
                                            withContext(Dispatchers.IO) { onDeleteAllSyncFiles.invoke() }
                                        }.getOrElse { it.message ?: "清除失败，请重试。" }
                                        busy = false
                                        actionNotice = msg
                                        reloadEpoch++
                                    }
                                }
                            }),
                        )
                    }
                }
            }
        }

        is StorageRoute.TransferDetail -> {
            val item = route.item
            GlassScaffold(title = "传输文件详情", onBack = ::popRoute) {
                SectionHeader("详细信息")
                ListGroup {
                    ListRow(title = "文件类型", subtitle = item.category)
                    RowDivider()
                    ListRow(title = "来源设备", subtitle = item.sourceDevice)
                    RowDivider()
                    ListRow(title = "当前状态", subtitle = item.statusText)
                    RowDivider()
                    ListRow(
                        title = "接收时间",
                        subtitle = if (item.modifiedAt > 0L) dateFormat.format(Date(item.modifiedAt)) else "未知",
                    )
                    RowDivider()
                    ListRow(
                        title = "占用空间",
                        subtitle = "${NativeInbox.formatBytes(item.sizeBytes)}（共 ${item.fileCount} 个文件）",
                    )
                }

                ListGroup {
                    ListRow(
                        title = "删除此文件",
                        danger = true,
                        onClick = if (busy) null else ({
                            askConfirm(
                                title = "删除此传输文件？",
                                message = "将永久删除「${item.title}」并释放 ${NativeInbox.formatBytes(item.sizeBytes)} 空间，无法恢复。",
                            ) {
                                busy = true
                                scope.launch {
                                    val ok = withContext(Dispatchers.IO) {
                                        runCatching { item.file.deleteRecursively() }.getOrDefault(false)
                                    }
                                    busy = false
                                    reloadEpoch++
                                    popRoute()
                                    actionNotice = if (ok) "已删除所选传输文件。" else "未能删除该文件，请稍后重试。"
                                }
                            }
                        }),
                    )
                }
            }
        }
    }

    exportDialogTarget?.let { target ->
        val titleText = when (target) {
            ArchiveExportTarget.CurrentTavern -> "导出当前酒馆备份"
            is ArchiveExportTarget.RecoveryPoint -> "导出还原点备份包"
        }
        AlertDialog(
            onDismissRequest = { exportDialogTarget = null },
            title = { Text(titleText) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        text = "选择要打包的内容范围（标准 .stsync.zip 格式）：",
                        style = MaterialTheme.typography.bodyMedium,
                        color = palette.textSecondary,
                    )
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { exportLayout = ArchivePackageManager.LAYOUT_FULL }
                            .padding(vertical = 4.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        RadioButton(
                            selected = exportLayout == ArchivePackageManager.LAYOUT_FULL,
                            onClick = { exportLayout = ArchivePackageManager.LAYOUT_FULL },
                        )
                        Column(modifier = Modifier.padding(start = 6.dp)) {
                            Text("完整备份", style = MaterialTheme.typography.bodyLarge, color = palette.textPrimary)
                            Text(
                                "包含酒馆程序与全部用户资料，可直接迁移到新设备",
                                style = MaterialTheme.typography.bodySmall,
                                color = palette.textSecondary,
                            )
                        }
                    }
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { exportLayout = ArchivePackageManager.LAYOUT_DATA_ONLY }
                            .padding(vertical = 4.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        RadioButton(
                            selected = exportLayout == ArchivePackageManager.LAYOUT_DATA_ONLY,
                            onClick = { exportLayout = ArchivePackageManager.LAYOUT_DATA_ONLY },
                        )
                        Column(modifier = Modifier.padding(start = 6.dp)) {
                            Text("仅用户资料", style = MaterialTheme.typography.bodyLarge, color = palette.textPrimary)
                            Text(
                                "仅打包角色卡、聊天记录、世界书与预设，体积更小",
                                style = MaterialTheme.typography.bodySmall,
                                color = palette.textSecondary,
                            )
                        }
                    }
                    Spacer(Modifier.height(4.dp))
                    OutlinedButton(
                        onClick = {
                            val chosenLayout = exportLayout
                            exportDialogTarget = null
                            startSaveExport(target, chosenLayout)
                        },
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Text("保存到手机目录")
                    }
                }
            },
            confirmButton = {
                Button(
                    onClick = {
                        val chosenLayout = exportLayout
                        exportDialogTarget = null
                        startShareExport(target, chosenLayout)
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("分享给其他应用") }
            },
            dismissButton = {
                TextButton(onClick = { exportDialogTarget = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    val importUri = pendingImportUri
    val importInfo = pendingImportInfo
    if (importUri != null && importInfo != null) {
        val m = importInfo.manifest
        AlertDialog(
            onDismissRequest = {
                pendingImportUri = null
                pendingImportInfo = null
            },
            title = { Text("确认导入备份包") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("文件：${importInfo.displayName}", style = MaterialTheme.typography.bodyMedium, color = palette.textPrimary)
                    if (importInfo.fileSizeBytes > 0L) {
                        Text("大小：${NativeInbox.formatBytes(importInfo.fileSizeBytes)}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    }
                    Text("用途：${m.kindDisplayName()}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    Text("内容：${m.layoutDisplayName()}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    if (m.sourceDevice.isNotBlank()) {
                        Text("来源设备：${m.sourceDevice}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    }
                    if (m.tavernVersion.isNotBlank()) {
                        Text("酒馆版本：${m.tavernVersion}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    }
                    if (m.createdAt.isNotBlank()) {
                        Text("创建时间：${m.createdAt}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    }
                    Spacer(Modifier.height(4.dp))
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { importKeepRecovery = !importKeepRecovery },
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Checkbox(
                            checked = importKeepRecovery,
                            onCheckedChange = { importKeepRecovery = it },
                        )
                        Text(
                            text = "导入前将当前酒馆保存为还原点",
                            style = MaterialTheme.typography.bodyMedium,
                            color = palette.textPrimary,
                        )
                    }
                }
            },
            confirmButton = {
                Button(
                    onClick = {
                        val uriToImport = importUri
                        val keepRec = importKeepRecovery
                        pendingImportUri = null
                        pendingImportInfo = null
                        busy = true
                        progressNotice = "正在准备导入备份包…"
                        scope.launch {
                            val result = runCatching {
                                AndroidSetupManager(context.applicationContext).importArchivePackage(
                                    uri = uriToImport,
                                    keepRecoveryPoint = keepRec,
                                ) { stepMsg ->
                                    progressNotice = stepMsg
                                }
                            }
                            busy = false
                            progressNotice = ""
                            actionNotice = result.fold(
                                onSuccess = { it },
                                onFailure = { it.message ?: "导入备份包失败，请重试。" },
                            )
                            reloadEpoch++
                        }
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("开始导入") }
            },
            dismissButton = {
                TextButton(
                    onClick = {
                        pendingImportUri = null
                        pendingImportInfo = null
                    },
                ) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    confirmDialog?.let { (title, message) ->
        AlertDialog(
            onDismissRequest = { confirmDialog = null },
            title = { Text(title) },
            text = { Text(message, color = palette.textSecondary) },
            confirmButton = {
                Button(
                    onClick = {
                        confirmDialog = null
                        pendingConfirmBlock?.invoke()
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = if (confirmDanger) palette.danger else palette.accent,
                        contentColor = if (confirmDanger) Color.White else palette.onAccent,
                    ),
                ) { Text(confirmActionLabel) }
            },
            dismissButton = {
                TextButton(onClick = { confirmDialog = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}
