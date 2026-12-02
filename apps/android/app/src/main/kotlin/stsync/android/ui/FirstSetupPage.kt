package stsync.android.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.key
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp

internal enum class FirstSetupStep { Source, Confirm, Progress }
internal enum class FirstSetupSource { Network, Folder }

/** UI choices are saveable, but restored SAF choices never replace a live scan. */
@Immutable
internal data class FirstSetupState(
    val step: FirstSetupStep = FirstSetupStep.Source,
    val source: FirstSetupSource = FirstSetupSource.Network,
    val candidatePath: String? = null,
    val candidateGeneration: Long = -1,
    val taskId: String = "",
) {
    fun choose(source: FirstSetupSource) = copy(
        step = FirstSetupStep.Confirm,
        source = source,
        candidatePath = null,
        candidateGeneration = -1,
        taskId = "",
    )

    fun canStart(
        busy: Boolean,
        recoveryNeeded: Boolean,
        generation: Long,
        candidates: List<String>,
        contextReady: Boolean,
    ): Boolean = step == FirstSetupStep.Confirm &&
        contextReady &&
        !busy &&
        !recoveryNeeded &&
        (source == FirstSetupSource.Network ||
            (candidateGeneration == generation && candidatePath != null && candidatePath in candidates))

    companion object {
        val Saver = listSaver<FirstSetupState, Any>(
            save = {
                listOf(
                    it.step.name,
                    it.source.name,
                    it.candidatePath.orEmpty(),
                    it.candidatePath != null,
                    it.candidateGeneration,
                    it.taskId,
                )
            },
            restore = {
                FirstSetupState(
                    FirstSetupStep.valueOf(it[0] as String),
                    FirstSetupSource.valueOf(it[1] as String),
                    (it[2] as String).takeIf { _ -> it[3] as Boolean },
                    it[4] as Long,
                    it[5] as String,
                )
            },
        )
    }
}

/** This is a projection of one durable task, never inferred from host/busy state. */
@Immutable
internal data class FirstSetupProgress(
    val state: String,
    val stage: String,
    val detail: String,
    val cancelRequested: Boolean = false,
)

internal fun firstSetupStageLabel(stage: String): String = when (stage) {
    "queued" -> "等待开始"
    "checking", "stopping", "stop" -> "检查当前状态"
    "download", "download_source", "source", "downloading" -> "正在下载酒馆"
    "scan", "copy", "copy_source", "import", "importing" -> "正在导入文件"
    "dependencies", "npm", "npm_ci" -> "正在安装运行依赖"
    "verify", "validate", "baseline" -> "正在校验文件"
    "activate", "switch", "install" -> "正在启用酒馆"
    "recovery" -> "正在恢复状态"
    "extract" -> "正在解压文件"
    "version" -> "读取版本信息"
    "data" -> "准备数据目录"
    "complete" -> "安装完成"
    else -> "正在准备酒馆"
}

internal fun friendlySetupDetail(raw: String): String {
    val trimmed = raw.trim()
    if (trimmed.isEmpty()) return ""
    return trimmed
        .replace("（原文件保留）", "")
        .replace("，原文件保留", "")
        .replace("，原实例保持不变", "")
        .replace("；已有运行副本保留", "")
        .replace("运行使用应用专属副本", "已授权读取")
        .replace("正在准备运行副本", "正在准备酒馆")
        .replace("完成前不会创建任务", "请稍候")
        .trim()
}

@Composable
internal fun FirstSetupPage(
    state: FirstSetupState,
    busy: Boolean,
    scanning: Boolean,
    candidates: List<String>,
    selectionGeneration: Long,
    progress: FirstSetupProgress?,
    recoveryNeeded: Boolean,
    contextReady: Boolean,
    notice: String,
    installPath: String,
    replacingInstance: Boolean,
    downloadSource: String,
    dependencySource: String,
    onStateChange: (FirstSetupState) -> Unit,
    onChooseFolder: () -> Unit,
    onStart: () -> Unit,
    onCancel: () -> Unit,
    onBack: () -> Unit,
    onHistory: () -> Unit,
    onManage: () -> Unit,
    onDownloadSettings: () -> Unit,
    onComputerInfo: () -> Unit,
    contextRecovery: (@Composable () -> Unit)? = null,
) {
    BackHandler(onBack = onBack)
    val palette = LocalGlassPalette.current
    val successful = progress?.state == "succeeded"
    val running = busy && progress?.state in setOf("queued", "running", "downloading", "importing", "dependencies", "switching")
    val stepLabel = when (state.step) {
        FirstSetupStep.Source -> "第 1/3 步 · 选择来源"
        FirstSetupStep.Confirm -> "第 2/3 步 · 确认安装"
        FirstSetupStep.Progress -> "第 3/3 步 · 安装进度"
    }

    key(state.step) {
        GlassScaffold(
            title = when (state.step) {
                FirstSetupStep.Source -> "添加酒馆"
                FirstSetupStep.Confirm -> "确认安装"
                FirstSetupStep.Progress -> if (progress?.state in setOf("succeeded", "failed", "cancelled", "interrupted", "needs_confirmation")) "安装结果" else "安装进度"
            },
            onBack = onBack,
            pageActions = if (state.step == FirstSetupStep.Source) null else ({
                if (state.step == FirstSetupStep.Confirm) {
                    if (replacingInstance && contextReady) {
                        Text(
                            text = "将保留旧资料并创建恢复点后切换。",
                            style = MaterialTheme.typography.bodySmall,
                            color = palette.warning,
                            modifier = Modifier.fillMaxWidth().padding(bottom = 8.dp).testTag("setup-replace-warning"),
                        )
                    }
                    GlassPrimaryButton(
                        text = if (state.source == FirstSetupSource.Network) "开始下载" else "开始导入",
                        enabled = state.canStart(busy, recoveryNeeded, selectionGeneration, candidates, contextReady),
                        onClick = onStart,
                        modifier = Modifier.fillMaxWidth().testTag("setup-start"),
                    )
                } else if (successful) {
                    GlassPrimaryButton(
                        text = "前往管理",
                        enabled = !busy,
                        onClick = onManage,
                        modifier = Modifier.fillMaxWidth().testTag("setup-result-action"),
                    )
                } else {
                    GlassSecondaryButton(
                        text = "查看安装记录",
                        enabled = true,
                        onClick = onHistory,
                        modifier = Modifier.fillMaxWidth().testTag("setup-result-action"),
                    )
                }
            }),
        ) {
            Text(
                text = stepLabel,
                style = MaterialTheme.typography.labelMedium,
                color = palette.textSecondary,
                modifier = Modifier.padding(horizontal = 4.dp).testTag("setup-step").semantics { heading() },
            )
            if (!contextReady) {
                if (contextRecovery != null) contextRecovery()
                else SectionCaption("正在核对本机实例与记录…")
            }

            when (state.step) {
                FirstSetupStep.Source -> {
                    val enabled = !busy && !recoveryNeeded && contextReady
                    SetupChoice(
                        title = "从电脑迁移",
                        description = "",
                        glyph = SetupGlyph.Sync,
                        enabled = enabled,
                        onClick = onComputerInfo,
                        recommended = true,
                    )
                    SetupChoice(
                        title = "在线下载",
                        description = "",
                        glyph = SetupGlyph.Download,
                        enabled = enabled,
                        onClick = { onStateChange(state.choose(FirstSetupSource.Network)) },
                    )
                    SetupChoice(
                        title = "导入本地目录",
                        description = "",
                        glyph = SetupGlyph.Folder,
                        enabled = enabled,
                        onClick = {
                            onStateChange(state.choose(FirstSetupSource.Folder))
                            onChooseFolder()
                        },
                    )
                }

                FirstSetupStep.Confirm -> {
                    ListGroup {
                        ListRow(
                            title = "安装方式",
                            subtitle = if (state.source == FirstSetupSource.Network) "在线下载" else "导入本地目录",
                        )
                    }

                    if (state.source == FirstSetupSource.Folder) {
                        SectionHeader(
                            title = if (scanning) "正在扫描目录" else "选择酒馆目录",
                            actionText = if (scanning) "重选" else "更换目录",
                            onAction = if (!busy || scanning) onChooseFolder else null,
                        )
                        if (scanning && !LocalReducedMotion.current) {
                            LinearProgressIndicator(Modifier.fillMaxWidth())
                        }
                        if (candidates.isEmpty()) {
                            ListGroup {
                                EmptyState(
                                    if (scanning) "正在检查所选目录…"
                                    else "未找到包含 server.js 的酒馆目录，请重新选择。",
                                )
                            }
                        } else {
                            ListGroup {
                                candidates.forEachIndexed { index, path ->
                                    if (index > 0) RowDivider()
                                    val selected = state.candidateGeneration == selectionGeneration && state.candidatePath == path
                                    ListRow(
                                        title = path.ifEmpty { "所选目录" },
                                        onClick = if (!busy) ({
                                            onStateChange(state.copy(candidatePath = path, candidateGeneration = selectionGeneration))
                                        }) else null,
                                        trailing = if (selected) ({ SelectionCheckmark(palette.accent) }) else null,
                                    )
                                }
                            }
                        }
                    }

                    SetupDetails("路径与下载源") {
                        ListGroup {
                            ListRow(title = "运行目录", subtitle = installPath)
                            if (state.source == FirstSetupSource.Network) {
                                RowDivider()
                                ListRow(title = "程序源", subtitle = downloadSource)
                                RowDivider()
                                ListRow(title = "依赖源", subtitle = dependencySource)
                                RowDivider()
                                ListRow(
                                    title = "修改下载源与镜像",
                                    onClick = if (!busy) onDownloadSettings else null,
                                    trailing = { TrailingChevron() },
                                )
                            } else {
                                RowDivider()
                                ListRow(
                                    title = "来源目录",
                                    subtitle = state.candidatePath?.ifEmpty { "所选目录" } ?: "未选择",
                                )
                            }
                        }
                    }
                }

                FirstSetupStep.Progress -> {
                    val title = when {
                        progress == null -> if (contextReady) "未找到安装记录" else "正在读取记录"
                        successful -> "准备完成"
                        progress.cancelRequested && running -> "正在取消"
                        running -> firstSetupStageLabel(progress.stage)
                        progress.state == "failed" -> "安装未完成"
                        progress.state == "cancelled" -> "已取消"
                        progress.state == "interrupted" -> "已中断"
                        progress.state == "needs_confirmation" -> "需要确认"
                        else -> "请核对状态"
                    }
                    SetupNotice(
                        title = title,
                        detail = friendlySetupDetail(progress?.detail ?: "").ifEmpty { "可在安装记录中查看详情。" },
                        warning = progress?.state in setOf("failed", "interrupted", "needs_confirmation"),
                        modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite }.testTag("setup-progress"),
                    )
                    if (running && !LocalReducedMotion.current) {
                        LinearProgressIndicator(Modifier.fillMaxWidth().testTag("setup-animation"))
                    }
                    if (running) {
                        GlassSecondaryButton(
                            text = if (progress?.cancelRequested == true) "正在取消…" else "取消安装",
                            onClick = onCancel,
                            enabled = progress?.cancelRequested != true,
                            modifier = Modifier.fillMaxWidth(),
                        )
                    }
                    if (successful) {
                        SetupDetails("运行位置") {
                            ListGroup {
                                ListRow(title = "运行目录", subtitle = installPath)
                            }
                        }
                    }
                }
            }
            if (notice.isNotBlank()) {
                SetupNotice("提示", notice, warning = true)
            }
        }
    }
}
