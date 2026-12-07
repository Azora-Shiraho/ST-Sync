package stsync.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp

internal enum class FirstSetupStep { Source, Confirm, Progress }
internal enum class FirstSetupSource(val guideKey: String) {
    Network("network"),
    Folder("folder"),
    Bundled("bundled"),
}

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
            source == FirstSetupSource.Bundled ||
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
    "bundled" -> "正在准备随包酒馆"
    "complete" -> "安装完成"
    else -> "正在准备酒馆"
}

internal fun friendlySetupDetail(raw: String): String {
    val trimmed = raw.trim()
    if (trimmed.contains("初始化快照") || trimmed.contains("独立副本")) {
        return "正在校验并准备酒馆文件…"
    }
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
    onFinish: () -> Unit,
    onDownloadSettings: () -> Unit,
    onComputerInfo: () -> Unit,
    hasBundledTavern: Boolean = false,
    onPrepareBundled: (() -> Unit)? = null,
    onImportArchive: (() -> Unit)? = null,
    onDismissNotice: (() -> Unit)? = null,
    contextRecovery: (@Composable () -> Unit)? = null,
) {
    val palette = LocalGlassPalette.current
    val successful = progress?.state == "succeeded"
    val running = busy && progress?.state in setOf("queued", "running", "downloading", "importing", "dependencies", "switching")

    key(state.step, state.source) {
        GlassScaffold(
            title = when (state.step) {
                FirstSetupStep.Source -> if (replacingInstance) "更换酒馆" else "添加酒馆"
                FirstSetupStep.Confirm -> when (state.source) {
                    FirstSetupSource.Network -> "在线下载"
                    FirstSetupSource.Folder -> "导入本地目录"
                    FirstSetupSource.Bundled -> "使用随包酒馆"
                }
                FirstSetupStep.Progress -> if (progress?.state in setOf("succeeded", "failed", "cancelled", "interrupted", "needs_confirmation")) "安装结果" else "安装进度"
            },
            onBack = onBack,
            pageActions = if (state.step == FirstSetupStep.Source) null else ({
                if (state.step == FirstSetupStep.Confirm) {
                    GlassPrimaryButton(
                        text = when (state.source) {
                            FirstSetupSource.Network -> "开始下载"
                            FirstSetupSource.Folder -> "开始导入"
                            FirstSetupSource.Bundled -> if (replacingInstance) "开始替换" else "开始准备"
                        },
                        enabled = state.canStart(busy, recoveryNeeded, selectionGeneration, candidates, contextReady),
                        onClick = onStart,
                        modifier = Modifier.fillMaxWidth().testTag("setup-start"),
                    )
                } else if (successful) {
                    GlassPrimaryButton(
                        text = "完成",
                        enabled = !busy,
                        onClick = onFinish,
                        modifier = Modifier.fillMaxWidth().testTag("setup-result-action"),
                    )
                } else if (running) {
                    GlassSecondaryButton(
                        text = if (progress?.cancelRequested == true) "正在取消…" else "取消安装",
                        enabled = progress?.cancelRequested != true,
                        onClick = onCancel,
                        modifier = Modifier.fillMaxWidth().testTag("setup-result-action"),
                    )
                } else {
                    GlassSecondaryButton(
                        text = "返回",
                        enabled = true,
                        onClick = onBack,
                        modifier = Modifier.fillMaxWidth().testTag("setup-result-action"),
                    )
                }
            }),
        ) {
            if (!contextReady) {
                if (contextRecovery != null) contextRecovery()
                else SectionCaption("正在检查酒馆状态…")
            }

            when (state.step) {
                FirstSetupStep.Source -> {
                    val enabled = !busy && !recoveryNeeded && contextReady
                    fun selectSource(src: FirstSetupSource) {
                        onStateChange(state.choose(src))
                    }
                    if (replacingInstance) {
                        SectionHeader("仅更换程序")
                        SetupChoice(
                            title = "在线下载",
                            description = "",
                            glyph = SetupGlyph.Download,
                            enabled = enabled,
                            onClick = { selectSource(FirstSetupSource.Network) },
                        )
                        SectionHeader("替换完整酒馆")
                        SetupChoice(
                            title = "从电脑迁移",
                            description = "",
                            glyph = SetupGlyph.Sync,
                            enabled = enabled,
                            onClick = onComputerInfo,
                        )
                        SetupChoice(
                            title = "导入本地目录",
                            description = "",
                            glyph = SetupGlyph.Folder,
                            enabled = enabled,
                            onClick = { selectSource(FirstSetupSource.Folder) },
                        )
                        if (onImportArchive != null) {
                            SetupChoice(
                                title = "从备份包导入",
                                description = "",
                                glyph = SetupGlyph.Package,
                                enabled = enabled,
                                onClick = onImportArchive,
                            )
                        }
                        if (hasBundledTavern && onPrepareBundled != null) {
                            SetupChoice(
                                title = "使用随包酒馆",
                                description = "",
                                glyph = SetupGlyph.Package,
                                enabled = enabled,
                                onClick = { selectSource(FirstSetupSource.Bundled) },
                            )
                        }
                    } else {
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
                            onClick = { selectSource(FirstSetupSource.Network) },
                        )
                        SetupChoice(
                            title = "导入本地目录",
                            description = "",
                            glyph = SetupGlyph.Folder,
                            enabled = enabled,
                            onClick = { selectSource(FirstSetupSource.Folder) },
                        )
                        if (onImportArchive != null) {
                            SetupChoice(
                                title = "从备份包导入",
                                description = "",
                                glyph = SetupGlyph.Package,
                                enabled = enabled,
                                onClick = onImportArchive,
                            )
                        }
                        if (hasBundledTavern && onPrepareBundled != null) {
                            SetupChoice(
                                title = "使用随包酒馆",
                                description = "",
                                glyph = SetupGlyph.Package,
                                enabled = enabled,
                                onClick = { selectSource(FirstSetupSource.Bundled) },
                            )
                        }
                    }
                }

                FirstSetupStep.Confirm -> {
                    when (state.source) {
                        FirstSetupSource.Network -> {
                            SectionHeader("下载配置")
                            ListGroup {
                                ListRow(
                                    title = "程序源",
                                    subtitle = downloadSource,
                                    onClick = if (!busy) onDownloadSettings else null,
                                    trailing = { TrailingChevron() },
                                )
                                RowDivider()
                                ListRow(
                                    title = "依赖源",
                                    subtitle = dependencySource,
                                    onClick = if (!busy) onDownloadSettings else null,
                                    trailing = { TrailingChevron() },
                                )
                            }
                        }
                        FirstSetupSource.Folder -> {
                            SectionHeader(
                                title = if (scanning) "正在扫描目录" else "来源目录",
                                actionText = if (candidates.isNotEmpty() || scanning) "更换目录" else null,
                                onAction = if (!busy || scanning) onChooseFolder else null,
                            )
                            if (scanning && !LocalReducedMotion.current) {
                                LinearProgressIndicator(Modifier.fillMaxWidth())
                            }
                            if (candidates.isEmpty()) {
                                ListGroup {
                                    ListRow(
                                        title = if (scanning) "正在检查所选目录…" else "选择酒馆目录",
                                        subtitle = if (scanning) null else "请选择包含 server.js 的文件夹",
                                        onClick = if (!busy && !scanning) onChooseFolder else null,
                                        trailing = if (!scanning) ({ TrailingChevron() }) else null,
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
                        FirstSetupSource.Bundled -> {
                            SectionHeader("内置酒馆")
                            ListGroup {
                                ListRow(
                                    title = "安装来源",
                                    subtitle = "安装包内置 SillyTavern",
                                )
                                RowDivider()
                                ListRow(
                                    title = "安装方式",
                                    subtitle = "纯离线解压安装包内置酒馆，无需联网",
                                )
                            }
                        }
                    }
                }

                FirstSetupStep.Progress -> {
                    val isWarning = progress?.state in setOf("failed", "interrupted", "needs_confirmation")
                    val title = when {
                        progress == null -> if (contextReady) "未找到安装记录" else "正在读取记录"
                        successful -> "安装完成"
                        progress.cancelRequested && running -> "正在取消"
                        running -> firstSetupStageLabel(progress.stage)
                        progress.state == "failed" -> "安装未完成"
                        progress.state == "cancelled" -> "已取消"
                        progress.state == "interrupted" -> "已中断"
                        progress.state == "needs_confirmation" -> "需要确认"
                        else -> "请核对状态"
                    }
                    val detailText = when {
                        successful -> "酒馆已准备就绪，点击完成即可开始使用"
                        else -> friendlySetupDetail(progress?.detail ?: "").ifEmpty { "可在安装记录中查看详情。" }
                    }
                    val badgeColor = when {
                        successful -> palette.success
                        isWarning -> palette.warning
                        else -> palette.accent
                    }
                    val badgeIcon = when {
                        successful -> SharedIconId.Check
                        isWarning -> SharedIconId.Alert
                        running -> SharedIconId.Download
                        else -> SharedIconId.Info
                    }

                    ListGroup(
                        modifier = Modifier
                            .fillMaxWidth()
                            .semantics { liveRegion = LiveRegionMode.Polite }
                            .testTag("setup-progress"),
                    ) {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(horizontal = 20.dp, vertical = 28.dp),
                            horizontalAlignment = Alignment.CenterHorizontally,
                            verticalArrangement = Arrangement.spacedBy(12.dp),
                        ) {
                            Box(
                                modifier = Modifier
                                    .size(56.dp)
                                    .clip(CircleShape)
                                    .background(badgeColor.copy(alpha = 0.14f)),
                                contentAlignment = Alignment.Center,
                            ) {
                                SharedIcon(
                                    id = badgeIcon,
                                    tint = badgeColor,
                                    modifier = Modifier.size(26.dp),
                                )
                            }
                            Text(
                                text = title,
                                style = MaterialTheme.typography.headlineSmall,
                                fontWeight = FontWeight.SemiBold,
                                color = palette.textPrimary,
                                textAlign = TextAlign.Center,
                            )
                            Text(
                                text = detailText,
                                style = MaterialTheme.typography.bodyMedium,
                                color = palette.textSecondary,
                                textAlign = TextAlign.Center,
                            )
                            if (running && !LocalReducedMotion.current) {
                                Spacer(Modifier.height(4.dp))
                                val parsedPct = remember(detailText) {
                                    Regex("""[（(](\d{1,3})%""").find(detailText)?.groupValues?.getOrNull(1)
                                        ?.toIntOrNull()?.coerceIn(0, 100)
                                }
                                if (parsedPct != null) {
                                    val animatedFraction by androidx.compose.animation.core.animateFloatAsState(
                                        targetValue = parsedPct / 100f,
                                        animationSpec = androidx.compose.animation.core.tween(durationMillis = 220),
                                        label = "setup_progress_fraction",
                                    )
                                    LinearProgressIndicator(
                                        progress = { animatedFraction },
                                        modifier = Modifier
                                            .fillMaxWidth()
                                            .testTag("setup-animation"),
                                        color = palette.accent,
                                        trackColor = palette.accent.copy(alpha = 0.16f),
                                    )
                                } else {
                                    LinearProgressIndicator(
                                        modifier = Modifier
                                            .fillMaxWidth()
                                            .testTag("setup-animation"),
                                        color = palette.accent,
                                        trackColor = palette.accent.copy(alpha = 0.16f),
                                    )
                                }
                            }
                        }
                    }
                }
            }

            // Avoid showing redundant notices on Progress/Result or unselected folder state.
            val suppressRedundantNotice = state.step == FirstSetupStep.Progress || (
                state.step == FirstSetupStep.Confirm &&
                state.source == FirstSetupSource.Folder &&
                candidates.isEmpty() &&
                notice.contains("未选择来源文件夹")
            )
            if (notice.isNotBlank() && !suppressRedundantNotice) {
                SetupNotice("提示", notice, warning = true, onDismiss = onDismissNotice)
            }
        }
    }
}
