package stsync.android.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.key
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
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
    fun choose(source: FirstSetupSource) = copy(step = FirstSetupStep.Confirm, source = source,
        candidatePath = null, candidateGeneration = -1, taskId = "")
    fun canStart(busy: Boolean, recoveryNeeded: Boolean, generation: Long, candidates: List<String>, contextReady: Boolean): Boolean =
        step == FirstSetupStep.Confirm && contextReady && !busy && !recoveryNeeded && (source == FirstSetupSource.Network ||
            (candidateGeneration == generation && candidatePath != null && candidatePath in candidates))

    companion object {
        val Saver = listSaver<FirstSetupState, Any>(
            save = { listOf(it.step.name, it.source.name, it.candidatePath.orEmpty(),
                it.candidatePath != null, it.candidateGeneration, it.taskId) },
            restore = { FirstSetupState(FirstSetupStep.valueOf(it[0] as String),
                FirstSetupSource.valueOf(it[1] as String), (it[2] as String).takeIf { _ -> it[3] as Boolean },
                it[4] as Long, it[5] as String) },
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
    "checking", "stopping", "stop" -> "检查本机与运行状态"
    "download", "download_source", "source", "downloading" -> "获取酒馆程序"
    "scan", "copy", "copy_source", "import", "importing" -> "读取并复制来源"
    "dependencies", "npm", "npm_ci" -> "准备手机依赖"
    "verify", "validate", "baseline" -> "核对运行副本"
    "activate", "switch", "install" -> "切换运行副本"
    "recovery" -> "等待恢复核对"
    "extract" -> "校验并解压程序"
    "version" -> "读取官方版本信息"
    "data" -> "准备独立资料目录"
    "complete" -> "准备完成"
    else -> "准备运行副本"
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
        FirstSetupStep.Source -> "第 1 步，共 3 步 · 选择来源"
        FirstSetupStep.Confirm -> "第 2 步，共 3 步 · 确认安装"
        FirstSetupStep.Progress -> "第 3 步，共 3 步 · 进度与结果"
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
                        Text("将停止当前酒馆；旧资料保留，切换前保存恢复点。",
                            style = MaterialTheme.typography.bodySmall, color = palette.warning,
                            modifier = Modifier.fillMaxWidth().padding(bottom = 8.dp).testTag("setup-replace-warning"))
                    }
                    GlassPrimaryButton(
                        text = if (state.source == FirstSetupSource.Network) "确认并开始下载" else "确认并导入",
                        enabled = state.canStart(busy, recoveryNeeded, selectionGeneration, candidates, contextReady),
                        onClick = onStart,
                        modifier = Modifier.fillMaxWidth().testTag("setup-start"),
                    )
                } else {
                    GlassPrimaryButton(
                        text = if (successful) "前往运行与更新" else if (running) "查看安装记录" else "查看安装记录与恢复",
                        enabled = !successful || !busy,
                        onClick = if (successful) onManage else onHistory,
                        modifier = Modifier.fillMaxWidth().testTag("setup-result-action"),
                    )
                }
            }),
        ) {
            Text(stepLabel, style = MaterialTheme.typography.labelMedium, color = palette.textSecondary,
                modifier = Modifier.testTag("setup-step").semantics { heading() })
            if (!contextReady) {
                if (contextRecovery != null) contextRecovery()
                else SectionCaption("正在核对本机实例与安装记录。读取完成前不会创建任务。")
            }
            when (state.step) {
                FirstSetupStep.Source -> {
                    Text("选择添加方式", style = MaterialTheme.typography.titleLarge, color = palette.textPrimary)
                    Text("先选来源，再确认运行位置。确认前不会下载或导入。",
                        style = MaterialTheme.typography.bodyMedium, color = palette.textSecondary)
                    val enabled = !busy && !recoveryNeeded && contextReady
                    SetupChoice("从网络获取", "下载酒馆程序，并准备这台手机需要的依赖。", SetupGlyph.Download,
                        enabled, { onStateChange(state.choose(FirstSetupSource.Network)) }, recommended = true)
                    SetupChoice("从已有文件夹导入", "导入手机上的已有目录，原文件保留。", SetupGlyph.Folder,
                        enabled, {
                            onStateChange(state.choose(FirstSetupSource.Folder))
                            onChooseFolder()
                        })
                    SetupNotice("从电脑完整初始化", "尚未开放。当前不会通过旧版文件接收安装酒馆。")
                    GlassTextButton("查看电脑初始化说明", onComputerInfo)
                    Text("自选运行目标尚未支持。文件夹是读取来源，运行使用应用专属副本。",
                        style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                }
                FirstSetupStep.Confirm -> {
                    if (state.source == FirstSetupSource.Network) {
                        SetupFact("添加方式", "从网络获取")
                        Text("获取已验证版本的酒馆程序，再准备手机依赖。需要联网和可用空间。",
                            style = MaterialTheme.typography.bodyMedium, color = palette.textSecondary)
                    } else {
                        SetupFact("添加方式", "从已有文件夹导入")
                        Text(if (scanning) "正在检查来源文件夹，不会开始安装。" else if (candidates.isEmpty())
                            "尚无可确认的目录。请选择包含 server.js 和锁文件的酒馆目录，或其父目录。"
                            else "找到 ${candidates.size} 个候选。选择一个目录后再确认导入。",
                            style = MaterialTheme.typography.bodyMedium, color = palette.textSecondary)
                        if (candidates.isNotEmpty()) {
                            ListGroup {
                                Column(Modifier.selectableGroup()) {
                                    candidates.forEachIndexed { index, path ->
                                        if (index > 0) RowDivider()
                                        val selected = state.candidateGeneration == selectionGeneration && state.candidatePath == path
                                        Row(Modifier.fillMaxWidth().heightIn(min = 56.dp)
                                            .selectable(selected = selected, enabled = !busy, role = Role.RadioButton,
                                                onClick = { onStateChange(state.copy(candidatePath = path, candidateGeneration = selectionGeneration)) })
                                            .padding(horizontal = 12.dp, vertical = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                                            RadioButton(selected = selected, onClick = null, enabled = !busy)
                                            Text(path.ifEmpty { "所选目录" }, Modifier.weight(1f).padding(start = 8.dp),
                                                style = MaterialTheme.typography.bodyLarge, color = palette.textPrimary)
                                        }
                                    }
                                }
                            }
                        }
                        if (scanning && !LocalReducedMotion.current) LinearProgressIndicator(Modifier.fillMaxWidth())
                        GlassTextButton(if (scanning) "重新选择来源" else "选择其他来源文件夹", onChooseFolder,
                            enabled = !busy || scanning)
                    }
                    SetupFact("运行位置", "应用专属运行副本")
                    Text("自选目标暂不可用；不会在所选来源文件夹中直接运行，也不会修改来源文件。",
                        style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    SetupNotice("原文件与资料", if (replacingInstance)
                        "将停止当前酒馆，保留源码恢复点并切换运行副本。旧资料保持保留；来源目录中的资料不会自动合并。"
                        else "原文件保留，用户资料与程序分开存放。准备完成后仍需手动启动酒馆。")
                    if (state.source == FirstSetupSource.Folder) Text(
                        "导入会核对目录和可取得的文件长度，但不代表来源快照一致性或全部插件兼容性已经验证。",
                        style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    SetupDetails("查看路径与下载详情") {
                        SetupFact("运行目录", installPath)
                        if (state.source == FirstSetupSource.Network) {
                            SetupFact("程序下载源", downloadSource)
                            SetupFact("依赖下载源", dependencySource)
                            GlassTextButton("修改下载设置", onDownloadSettings, enabled = !busy)
                        } else SetupFact("来源目录", state.candidatePath?.ifEmpty { "所选目录" } ?: "未确认来源")
                    }
                }
                FirstSetupStep.Progress -> {
                    Text(if (state.source == FirstSetupSource.Network) "来源：网络获取"
                        else "来源：文件夹 · ${state.candidatePath?.ifEmpty { "所选目录" } ?: "未确认来源"}",
                        style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    val title = when {
                        progress == null -> if (contextReady) "未找到本次安装记录" else "正在读取安装记录"
                        successful -> "运行副本已准备好"
                        progress.cancelRequested && running -> "正在取消任务"
                        running -> firstSetupStageLabel(progress.stage)
                        progress.state == "failed" -> "安装未完成"
                        progress.state == "cancelled" -> "任务已取消"
                        progress.state == "interrupted" -> "任务已中断"
                        progress.state == "needs_confirmation" -> "需要确认后继续"
                        else -> "请核对安装状态"
                    }
                    SetupNotice(title, progress?.detail ?: "记录无法读取，请到安装记录检查。不会按当前酒馆状态推断本次任务成功。",
                        warning = progress?.state in setOf("failed", "interrupted", "needs_confirmation"),
                        modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite }.testTag("setup-progress"))
                    if (running && !LocalReducedMotion.current) LinearProgressIndicator(Modifier.fillMaxWidth().testTag("setup-animation"))
                    Text(if (successful) "准备已完成，酒馆尚未自动启动。"
                        else if (running) "返回不会取消任务。请保持应用在前台，中断后可到安装记录检查。"
                        else "原文件与记录保留。请到安装记录核对原因、继续或恢复。不会自动重放失败任务。",
                        style = MaterialTheme.typography.bodyMedium, color = palette.textSecondary)
                    if (running) GlassSecondaryButton(
                        if (progress?.cancelRequested == true) "正在等待取消" else "取消安装", onCancel,
                        enabled = progress?.cancelRequested != true, modifier = Modifier.fillMaxWidth())
                    if (successful) SetupDetails("查看运行位置") { SetupFact("运行目录", installPath) }
                }
            }
            if (recoveryNeeded) {
                SetupNotice("先核对上次切换", "有未完成或无法读取的恢复记录，原文件保留，暂不创建新安装任务。", warning = true)
                GlassTextButton("前往核对恢复记录", onHistory)
            }
            // The terminal detail is already visible above; never repeat it in a second card.
            if (notice.isNotBlank() && (state.step != FirstSetupStep.Progress || notice != progress?.detail)) {
                SetupNotice("提示", notice, modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite })
            }
        }
    }
}
