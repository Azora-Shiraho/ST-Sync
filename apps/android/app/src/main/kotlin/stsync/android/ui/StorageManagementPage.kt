package stsync.android.ui

import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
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
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import stsync.android.NativeInbox
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

private data class TavernRecoveryPoint(
    val id: String,
    val directory: File,
    val version: String,
    val modifiedAt: Long,
    val sizeBytes: Long,
    val hasPendingSwitch: Boolean,
)

private fun hasPendingSwitchMarker(dir: File): Boolean =
    dir.listFiles()?.any { it.name.startsWith("pending.json") } == true

private fun directorySizeBytes(file: File): Long {
    if (!file.exists()) return 0L
    if (file.isFile) return file.length()
    var total = 0L
    val stack = ArrayDeque<File>()
    stack.add(file)
    while (stack.isNotEmpty()) {
        val current = stack.removeLast()
        current.listFiles()?.forEach { child ->
            if (child.isFile) total += child.length()
            else if (child.isDirectory) stack.add(child)
        }
    }
    return total
}

private fun loadRecoveryPoints(filesDir: File): List<TavernRecoveryPoint> {
    val recoveryRoot = File(filesDir, "embedded/recovery")
    if (!recoveryRoot.isDirectory) return emptyList()
    return recoveryRoot.listFiles()
        ?.filter { it.isDirectory && (File(it, "tavern").exists() || File(it, "runtime.json").isFile) }
        ?.map { dir ->
            val version = runCatching {
                val metaFile = File(dir, "runtime.json")
                if (metaFile.isFile) JSONObject(metaFile.readText()).optString("version") else ""
            }.getOrDefault("")
            TavernRecoveryPoint(
                id = dir.name,
                directory = dir,
                version = version,
                modifiedAt = dir.lastModified(),
                sizeBytes = directorySizeBytes(dir),
                hasPendingSwitch = hasPendingSwitchMarker(dir),
            )
        }
        ?.sortedByDescending { it.modifiedAt }
        .orEmpty()
}

@Composable
fun StorageManagementPage(
    onBack: () -> Unit,
    onDeleteTavernInstance: (suspend () -> String)? = null,
    onDeleteAllSyncFiles: (suspend () -> String)? = null,
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val scope = rememberCoroutineScope()
    var reloadEpoch by remember { mutableIntStateOf(0) }
    var loading by remember { mutableStateOf(true) }
    var busy by remember { mutableStateOf(false) }
    var recoveryPoints by remember { mutableStateOf<List<TavernRecoveryPoint>>(emptyList()) }
    var confirmAction by remember { mutableStateOf<String?>(null) }
    var confirmDeletePoint by remember { mutableStateOf<TavernRecoveryPoint?>(null) }
    var actionNoticeTitle by remember { mutableStateOf("已完成") }
    var actionNotice by remember { mutableStateOf("") }

    LaunchedEffect(reloadEpoch) {
        loading = true
        recoveryPoints = withContext(Dispatchers.IO) {
            loadRecoveryPoints(context.filesDir)
        }
        loading = false
    }

    val dateFormat = remember { SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.getDefault()) }

    GlassScaffold(title = "数据与存储管理", onBack = onBack) {
        SectionHeader("酒馆还原点")
        ListGroup {
            if (loading) {
                ListRow(
                    title = "正在扫描还原点…",
                    subtitle = "正在读取本地备份与占用空间",
                )
            } else if (recoveryPoints.isEmpty()) {
                ListRow(
                    title = "暂无还原点",
                    subtitle = "更换或更新酒馆时会自动在此保留旧版备份",
                )
            } else {
                recoveryPoints.forEachIndexed { index, point ->
                    if (index > 0) RowDivider()
                    val title = if (point.version.isNotBlank()) "酒馆 ${point.version}" else "旧版备份"
                    val timeStr = if (point.modifiedAt > 0L) dateFormat.format(Date(point.modifiedAt)) else ""
                    val sizeStr = NativeInbox.formatBytes(point.sizeBytes)
                    val baseSubtitle = if (timeStr.isNotEmpty()) "$timeStr  $sizeStr" else sizeStr
                    val subtitle = if (point.hasPendingSwitch) "$baseSubtitle（未完成切换保护中）" else baseSubtitle
                    ListRow(
                        title = title,
                        subtitle = subtitle,
                        danger = !point.hasPendingSwitch,
                        onClick = if (busy) null else ({
                            if (point.hasPendingSwitch) {
                                actionNoticeTitle = "无法删除"
                                actionNotice = "该还原点关联未完成的版本切换，请先在安装任务中完成恢复后再删除。"
                            } else {
                                confirmDeletePoint = point
                            }
                        }),
                        trailing = {
                            Text(
                                text = if (point.hasPendingSwitch) "保护中" else "删除",
                                color = if (point.hasPendingSwitch || busy) palette.textSecondary else palette.danger,
                            )
                        },
                    )
                }
            }
        }

        if (onDeleteTavernInstance != null || onDeleteAllSyncFiles != null) {
            SectionHeader("清理数据")
            ListGroup {
                if (onDeleteAllSyncFiles != null) {
                    ListRow(
                        title = "清除所有同步文件",
                        subtitle = if (busy) "正在清理，请稍候…" else "删除迁移暂存包、同步缓存与传输记录",
                        danger = true,
                        onClick = if (busy) null else ({ confirmAction = "sync" }),
                    )
                }
                if (onDeleteTavernInstance != null && onDeleteAllSyncFiles != null) {
                    RowDivider()
                }
                if (onDeleteTavernInstance != null) {
                    ListRow(
                        title = "删除手机酒馆",
                        subtitle = if (busy) "正在清理，请稍候…" else "移除手机上的酒馆程序与本地资料",
                        danger = true,
                        onClick = if (busy) null else ({ confirmAction = "tavern" }),
                    )
                }
            }
        }

        if (actionNotice.isNotBlank()) {
            SetupNotice(actionNoticeTitle, actionNotice, onDismiss = { actionNotice = "" })
        }
    }

    confirmDeletePoint?.let { point ->
        AlertDialog(
            onDismissRequest = { if (!busy) confirmDeletePoint = null },
            title = { Text("删除此还原点？") },
            text = {
                Text(
                    "将删除这份旧版酒馆备份并释放 ${NativeInbox.formatBytes(point.sizeBytes)} 空间，无法恢复。",
                    color = palette.textSecondary,
                )
            },
            confirmButton = {
                Button(
                    enabled = !busy,
                    onClick = {
                        if (busy) return@Button
                        confirmDeletePoint = null
                        busy = true
                        scope.launch {
                            val result = withContext(Dispatchers.IO) {
                                if (hasPendingSwitchMarker(point.directory)) {
                                    "无法删除" to "该还原点关联未完成的版本切换，请先在安装任务中完成恢复后再删除。"
                                } else {
                                    val deleted = runCatching { point.directory.deleteRecursively() }.getOrDefault(false)
                                    if (deleted || !point.directory.exists()) "已完成" to "已删除所选还原点。"
                                    else "清理未完成" to "部分文件未能删除，请稍后重试。"
                                }
                            }
                            actionNoticeTitle = result.first
                            actionNotice = result.second
                            busy = false
                            reloadEpoch++
                        }
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.danger,
                        contentColor = Color.White,
                    ),
                ) { Text("确认删除") }
            },
            dismissButton = {
                TextButton(enabled = !busy, onClick = { confirmDeletePoint = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    confirmAction?.let { action ->
        val isTavern = action == "tavern"
        AlertDialog(
            onDismissRequest = { if (!busy) confirmAction = null },
            title = { Text(if (isTavern) "删除手机酒馆？" else "清除所有同步文件？") },
            text = {
                Text(
                    if (isTavern) "将停止运行中的酒馆并永久删除手机上的酒馆程序、角色卡与配置，无法恢复。"
                    else "将永久删除手机上所有未导入的迁移文件、同步暂存与传输记录，无法恢复。",
                    color = palette.textSecondary,
                )
            },
            confirmButton = {
                Button(
                    enabled = !busy,
                    onClick = {
                        if (busy) return@Button
                        confirmAction = null
                        busy = true
                        scope.launch {
                            val notice = withContext(Dispatchers.IO) {
                                runCatching {
                                    if (isTavern) onDeleteTavernInstance?.invoke().orEmpty()
                                    else onDeleteAllSyncFiles?.invoke().orEmpty()
                                }.getOrElse { err ->
                                    "清理失败：${err.message ?: "请稍后重试"}"
                                }
                            }
                            actionNoticeTitle = if (notice.contains("未能") || notice.contains("失败") || notice.contains("暂未")) "提示" else "已完成"
                            actionNotice = notice
                            busy = false
                            reloadEpoch++
                        }
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.danger,
                        contentColor = Color.White,
                    ),
                ) { Text("确认删除") }
            },
            dismissButton = {
                TextButton(enabled = !busy, onClick = { confirmAction = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}
