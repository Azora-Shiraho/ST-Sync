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
    val successful = progress?.state == "succeeded"
    val running = busy && progress?.state in setOf("queued", "running", "downloading", "importing", "dependencies", "switching")
    val stepLabel = when (state.step) {
        FirstSetupStep.Source -> "第 1 步，共 3 步 · 选择来源"
        FirstSetupStep.Confirm -> "第 2 步，共 3 步 · 确认安装"
        FirstSetupStep.Progress -> "第 3 步，共 3 步 · 进度与结果"
    }
    // Every step starts at its own top, including after returning from a long list.
    key(state.step) {
        GlassScaffold(
            title = when (state.step) {
                FirstSetupStep.Source -> "添加酒馆"
                FirstSetupStep.Confirm -> "确认安装"
                FirstSetupStep.Progress -> if (progress?.state in setOf("succeeded", "failed", "cancelled", "interrupted", "needs_confirmation")) "安装结果" else "安装进度"
            },
            onBack = onBack,
            bottomActions = if (state.step == FirstSetupStep.Source) null else ({
                if (state.step == FirstSetupStep.Confirm) {
                    if (replacingInstance && contextReady) {
                        Text("将停止当前酒馆；旧资料保留，程序切换前保存恢复点。",
                            style = MaterialTheme.typography.bodySmall, color = LocalGlassPalette.current.warning,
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
            Text(stepLabel, style = MaterialTheme.typography.labelLarge,
                color = LocalGlassPalette.current.textSecondary,
                modifier = Modifier.testTag("setup-step").semantics { heading() })
            if (!contextReady) {
                if (contextRecovery != null) contextRecovery()
                else SectionCaption("正在核对本机实例与安装记录。读取完成前不会创建任务。")
            }
            when (state.step) {
                FirstSetupStep.Source -> {
                    ListGroup {
                        ListRow("从哪里添加？", "先选来源，下一步确认运行位置。确认前不会下载或导入。")
                    }
                    ListGroup {
                        ListRow("从网络获取", "推荐首次使用 · 下载酒馆程序与手机依赖",
                            onClick = if (busy || recoveryNeeded || !contextReady) null else ({ onStateChange(state.choose(FirstSetupSource.Network)) }),
                            trailing = { TrailingChevron() })
                        RowDivider()
                        ListRow("从已有文件夹导入", "选择手机上已有的酒馆目录；原文件保留",
                            onClick = if (busy || recoveryNeeded || !contextReady) null else ({
                                onStateChange(state.choose(FirstSetupSource.Folder))
                                onChooseFolder()
                            }), trailing = { TrailingChevron() })
                    }
                    SectionHeader("尚未开放")
                    ListGroup {
                        ListRow("从电脑完整初始化", "尚未接通，连接电脑不会自动传输或安装。")
                        RowDivider()
                        ListRow("自选运行目标", "尚未支持。当前仅使用应用专属运行副本。")
                    }
                    GlassSecondaryButton("查看电脑初始化说明", onComputerInfo, modifier = Modifier.fillMaxWidth())
                    SectionCaption("手机文件夹是读取来源，不是安装目标。通用文件接收不能代替完整初始化。")
                }
                FirstSetupStep.Confirm -> {
                    SectionHeader("来源")
                    if (state.source == FirstSetupSource.Network) {
                        ListGroup {
                            ListRow("从网络获取", "下载酒馆程序，并为这台手机准备依赖。需要联网和可用空间。")
                            RowDivider()
                            ListRow("程序下载源", downloadSource)
                            RowDivider()
                            ListRow("依赖下载源", dependencySource)
                        }
                        GlassSecondaryButton("修改下载设置", onDownloadSettings, enabled = !busy, modifier = Modifier.fillMaxWidth())
                    } else {
                        ListGroup {
                            ListRow(if (scanning) "正在检查来源文件夹" else "选择要导入的酒馆",
                                if (scanning) "只读取目录信息，不会开始安装。" else if (candidates.isEmpty())
                                    "尚无可确认的目录。请选择包含 server.js 和锁文件的酒馆目录，或其父目录。"
                                else "找到 ${candidates.size} 个候选。选中一个，再点击底部确认导入。")
                            if (candidates.isNotEmpty()) {
                                Column(Modifier.selectableGroup()) {
                                    candidates.forEach { path ->
                                        RowDivider()
                                        val selected = state.candidateGeneration == selectionGeneration && state.candidatePath == path
                                        Row(Modifier.fillMaxWidth().heightIn(min = 56.dp)
                                            .selectable(selected = selected, enabled = !busy, role = Role.RadioButton,
                                                onClick = { onStateChange(state.copy(candidatePath = path, candidateGeneration = selectionGeneration)) })
                                            .padding(horizontal = 16.dp, vertical = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                                            RadioButton(selected = selected, onClick = null, enabled = !busy)
                                            Text(path.ifEmpty { "所选目录" }, Modifier.weight(1f).padding(start = 12.dp),
                                                color = LocalGlassPalette.current.textPrimary)
                                        }
                                    }
                                }
                            }
                        }
                        if (scanning && !LocalReducedMotion.current) LinearProgressIndicator(Modifier.fillMaxWidth())
                        GlassSecondaryButton(if (scanning) "重新选择来源" else "选择其他来源文件夹", onChooseFolder,
                            enabled = !busy || scanning, modifier = Modifier.fillMaxWidth())
                    }
                    SectionHeader("运行位置")
                    ListGroup {
                        ListRow("应用专属运行副本", installPath)
                        RowDivider()
                        ListRow("自选目标暂不可用", "不会在所选来源文件夹中直接运行，也不会修改来源文件。")
                        RowDivider()
                        ListRow("资料保留", if (replacingInstance)
                            "将停止当前酒馆，保留源码恢复点并切换运行副本。旧资料保持保留；来源资料与旧资料不会自动合并。"
                            else "用户资料与程序分开保留。安装后仍需到运行页启动酒馆。")
                    }
                    if (state.source == FirstSetupSource.Folder) SectionCaption("导入会核对目录和可取得的文件长度，但不代表来源快照一致性或全部插件兼容性已经验证。")
                }
                FirstSetupStep.Progress -> {
                    SectionCaption(if (state.source == FirstSetupSource.Network) "来源：网络获取"
                        else "来源：文件夹 · ${state.candidatePath?.ifEmpty { "所选目录" } ?: "已确认的来源"}")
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
                    ListGroup(Modifier.semantics { liveRegion = LiveRegionMode.Polite }.testTag("setup-progress")) {
                        ListRow(title, progress?.detail ?: "若记录无法读取，请到安装记录检查。不会按当前酒馆状态推断这次任务成功。")
                    }
                    if (running && !LocalReducedMotion.current) LinearProgressIndicator(Modifier.fillMaxWidth().testTag("setup-animation"))
                    SectionCaption(if (successful) "安装完成不等于已经运行。下一步到运行与更新页启动酒馆。"
                        else if (running) "返回或切换页面不会取消任务。请尽量保持应用在前台；应用关闭后的中断可到安装记录检查。"
                        else "请到安装记录核对原因与下一步。不会自动创建新任务、采用未核验暂存或替换资料。")
                    if (running) GlassSecondaryButton(
                        if (progress?.cancelRequested == true) "正在等待取消" else "取消安装", onCancel,
                        enabled = progress?.cancelRequested != true, modifier = Modifier.fillMaxWidth())
                    if (successful) ListGroup { ListRow("运行位置", installPath) }
                }
            }
            if (recoveryNeeded) {
                ListGroup { ListRow("先核对上次切换", "有未完成或无法读取的恢复记录。原文件保留，暂不创建新安装任务。") }
                GlassSecondaryButton("前往核对恢复记录", onHistory, modifier = Modifier.fillMaxWidth())
            }
            if (notice.isNotBlank()) {
                ListGroup(Modifier.semantics { liveRegion = LiveRegionMode.Polite }) { ListRow("提示", notice) }
            }
        }
    }
}
