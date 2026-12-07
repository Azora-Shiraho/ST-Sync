package stsync.android.ui

import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Stable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.paneTitle
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex

enum class InfoSheetVariant {
    CloseOnly,
    Acknowledge,
}

enum class TaskSheetVariant {
    Wizard,
    CloseOnly,
    ApplyOkCancel,
}

enum class ModalSheetResult {
    Accepted,
    Rejected,
    Closed,
    DontShowAgain,
    Applied,
}

data class InfoSheetSpec(
    val id: String = "",
    val variant: InfoSheetVariant = InfoSheetVariant.Acknowledge,
    val title: String = "",
    val guideKey: String = "",
    val dontShowText: String = "不再显示",
    val confirmText: String = "确认",
    val dismissOnScrimClick: Boolean = false,
)

data class TaskSheetSpec(
    val id: String = "",
    val variant: TaskSheetVariant = TaskSheetVariant.Wizard,
    val title: String = "",
    val cancelText: String = "取消",
    val backText: String = "上一步",
    val nextText: String = "下一步",
    val okText: String = "确定",
    val applyText: String = "应用",
    val stepText: String = "",
    val canGoBack: Boolean = false,
    val nextEnabled: Boolean = true,
    val okEnabled: Boolean = true,
    val dirty: Boolean = false,
    val busy: Boolean = false,
)

internal class InfoSheetEntry(
    val spec: InfoSheetSpec,
    val content: @Composable () -> Unit,
    val onFinished: (ModalSheetResult) -> Unit,
)

@Stable
class TaskSheetController(initialSpec: TaskSheetSpec) {
    var spec by mutableStateOf(initialSpec)
    internal var onDismissRequest: ((ModalSheetResult) -> Unit)? = null
    var onCancel: (() -> Unit)? = null
    var onBack: (() -> Unit)? = null
    var onNext: (() -> Unit)? = null
    var onApply: (() -> Boolean)? = null
    var onOk: (() -> Boolean)? = null

    fun close(result: ModalSheetResult = ModalSheetResult.Closed) {
        onDismissRequest?.invoke(result)
    }
}

internal class TaskSheetEntry(
    val controller: TaskSheetController,
    val content: @Composable (TaskSheetController) -> Unit,
    val onFinished: (ModalSheetResult) -> Unit,
)

/**
 * Activity-scoped modal overlay host guaranteeing strict Z-Order:
 *   Window Content < Scrim (10f) < TaskLayer (20f) < InfoLayer (30f).
 * InfoModalSheet ALWAYS renders above TaskModalSheet with a single coordinated scrim.
 */
@Stable
class OverlayHostState {
    internal val taskStack = mutableStateListOf<TaskSheetEntry>()
    internal var activeInfo by mutableStateOf<InfoSheetEntry?>(null)
    private val infoQueue = ArrayDeque<InfoSheetEntry>()

    val hasActiveSheet: Boolean
        get() = activeInfo != null || taskStack.isNotEmpty()

    val hasInfoSheet: Boolean
        get() = activeInfo != null

    fun showInfo(
        spec: InfoSheetSpec,
        onFinished: (ModalSheetResult) -> Unit = {},
        content: @Composable () -> Unit,
    ) {
        if (spec.id.isNotEmpty()) {
            if (activeInfo?.spec?.id == spec.id || infoQueue.any { it.spec.id == spec.id }) return
        }
        val entry = InfoSheetEntry(spec, content, onFinished)
        if (activeInfo == null) {
            activeInfo = entry
        } else {
            infoQueue.addLast(entry)
        }
    }

    fun showInfoOnce(
        context: Context,
        spec: InfoSheetSpec,
        onFinished: (ModalSheetResult) -> Unit = {},
        content: @Composable () -> Unit,
    ): Boolean {
        if (spec.guideKey.isNotEmpty() && SetupGuideStore.isDismissed(context.applicationContext, spec.guideKey)) {
            return false
        }
        showInfo(spec, onFinished, content)
        return true
    }

    fun pushTask(
        spec: TaskSheetSpec,
        onFinished: (ModalSheetResult) -> Unit = {},
        content: @Composable (TaskSheetController) -> Unit,
    ): TaskSheetController {
        if (spec.id.isNotEmpty()) {
            taskStack.firstOrNull { it.controller.spec.id == spec.id }?.let { return it.controller }
        }
        val controller = TaskSheetController(spec)
        lateinit var entry: TaskSheetEntry
        controller.onDismissRequest = { result -> dismissTask(entry, result) }
        entry = TaskSheetEntry(controller, content, onFinished)
        taskStack.add(entry)
        return controller
    }

    internal fun dismissInfo(result: ModalSheetResult) {
        val finished = activeInfo ?: return
        activeInfo = infoQueue.removeFirstOrNull()
        finished.onFinished(result)
    }

    internal fun dismissTask(entry: TaskSheetEntry, result: ModalSheetResult) {
        if (taskStack.remove(entry)) {
            entry.onFinished(result)
        }
    }

    internal fun handleBack() {
        val info = activeInfo
        if (info != null) {
            dismissInfo(ModalSheetResult.Closed)
            return
        }
        val task = taskStack.lastOrNull() ?: return
        if (task.controller.spec.busy) return
        val onCancel = task.controller.onCancel
        if (onCancel != null) {
            onCancel()
        } else {
            dismissTask(task, ModalSheetResult.Rejected)
        }
    }
}

val LocalOverlayHost = staticCompositionLocalOf<OverlayHostState?> { null }

@Composable
fun OverlayHost(
    hostState: OverlayHostState,
    modifier: Modifier = Modifier,
) {
    val reducedMotion = LocalReducedMotion.current
    val hasAny = hostState.hasActiveSheet
    val hasInfo = hostState.hasInfoSheet

    BackHandler(enabled = hasAny) {
        hostState.handleBack()
    }

    val scrimAlpha by animateFloatAsState(
        targetValue = if (hasAny) 0.42f else 0f,
        animationSpec = tween(if (reducedMotion) 0 else 180),
        label = "overlayScrimAlpha",
    )

    if (scrimAlpha > 0.005f) {
        Box(
            modifier = modifier
                .fillMaxSize()
                .zIndex(10f)
                .background(Color.Black.copy(alpha = scrimAlpha))
                .clickable(
                    interactionSource = remember { MutableInteractionSource() },
                    indication = null,
                    onClick = {
                        val info = hostState.activeInfo
                        if (info != null && info.spec.dismissOnScrimClick) {
                            hostState.dismissInfo(ModalSheetResult.Closed)
                        }
                    },
                ),
        )
    }

    // Category 2: TaskLayer (strictly below InfoLayer)
    val topTask = hostState.taskStack.lastOrNull()
    Box(
        modifier = modifier
            .fillMaxSize()
            .zIndex(20f),
        contentAlignment = Alignment.BottomCenter,
    ) {
        AnimatedVisibility(
            visible = topTask != null,
            enter = if (reducedMotion) fadeIn(tween(0)) else fadeIn(tween(180)) + slideInVertically(
                initialOffsetY = { it / 5 },
                animationSpec = spring(dampingRatio = 0.88f, stiffness = Spring.StiffnessMediumLow),
            ),
            exit = if (reducedMotion) fadeOut(tween(0)) else fadeOut(tween(140)) + slideOutVertically(
                targetOffsetY = { it / 6 },
                animationSpec = tween(140),
            ),
        ) {
            if (topTask != null) {
                Box(modifier = Modifier.fillMaxWidth(), contentAlignment = Alignment.BottomCenter) {
                    TaskModalSheetFrame(entry = topTask, dimmed = hasInfo)
                }
            }
        }
    }

    // Category 1: InfoLayer (ALWAYS above TaskLayer)
    val info = hostState.activeInfo
    Box(
        modifier = modifier
            .fillMaxSize()
            .zIndex(30f),
        contentAlignment = Alignment.BottomCenter,
    ) {
        AnimatedVisibility(
            visible = info != null,
            enter = if (reducedMotion) fadeIn(tween(0)) else fadeIn(tween(180)) + slideInVertically(
                initialOffsetY = { it / 4 },
                animationSpec = spring(dampingRatio = 0.88f, stiffness = Spring.StiffnessMediumLow),
            ),
            exit = if (reducedMotion) fadeOut(tween(0)) else fadeOut(tween(140)) + slideOutVertically(
                targetOffsetY = { it / 5 },
                animationSpec = tween(140),
            ),
        ) {
            if (info != null) {
                InfoModalSheetFrame(
                    entry = info,
                    onDismiss = { res -> hostState.dismissInfo(res) },
                )
            }
        }
    }
}

@Composable
private fun InfoModalSheetFrame(
    entry: InfoSheetEntry,
    onDismiss: (ModalSheetResult) -> Unit,
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val spec = entry.spec

    Column(
        modifier = Modifier
            .widthIn(max = 540.dp)
            .fillMaxWidth()
            .statusBarsPadding()
            .padding(top = 24.dp)
            .clip(RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp))
            .background(palette.solidSurface)
            .semantics { if (spec.title.isNotBlank()) paneTitle = spec.title }
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
                onClick = {},
            ),
    ) {
        if (spec.variant == InfoSheetVariant.CloseOnly || spec.title.isNotBlank()) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(start = 24.dp, end = 16.dp, top = 18.dp, bottom = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = spec.title,
                    style = MaterialTheme.typography.titleLarge.copy(fontWeight = FontWeight.Bold),
                    color = palette.textPrimary,
                    modifier = Modifier.weight(1f),
                )
                if (spec.variant == InfoSheetVariant.CloseOnly) {
                    Box(
                        modifier = Modifier
                            .size(36.dp)
                            .clip(RoundedCornerShape(10.dp))
                            .clickable { onDismiss(ModalSheetResult.Closed) },
                        contentAlignment = Alignment.Center,
                    ) {
                        SharedIcon(
                            id = SharedIconId.Close,
                            tint = palette.textSecondary,
                            modifier = Modifier.size(18.dp),
                        )
                    }
                }
            }
        }

        Box(
            modifier = Modifier
                .weight(1f, fill = false)
                .fillMaxWidth()
                .verticalScroll(rememberScrollState())
                .padding(horizontal = 24.dp, vertical = 14.dp),
        ) {
            entry.content()
        }

        if (spec.variant == InfoSheetVariant.Acknowledge) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .navigationBarsPadding()
                    .padding(start = 24.dp, end = 24.dp, top = 8.dp, bottom = 20.dp),
                horizontalArrangement = Arrangement.spacedBy(12.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                OutlinedButton(
                    onClick = {
                        if (spec.guideKey.isNotEmpty()) {
                            SetupGuideStore.setDismissed(context.applicationContext, spec.guideKey, true)
                        }
                        onDismiss(ModalSheetResult.DontShowAgain)
                    },
                    modifier = Modifier.weight(1f),
                ) {
                    Text(spec.dontShowText, color = palette.textSecondary)
                }
                Button(
                    onClick = { onDismiss(ModalSheetResult.Accepted) },
                    modifier = Modifier.weight(1f),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) {
                    Text(spec.confirmText)
                }
            }
        } else {
            Spacer(Modifier.navigationBarsPadding().height(12.dp))
        }
    }
}

@Composable
private fun TaskModalSheetFrame(
    entry: TaskSheetEntry,
    dimmed: Boolean,
) {
    val palette = LocalGlassPalette.current
    val controller = entry.controller
    val spec = controller.spec

    Box(
        modifier = Modifier
            .widthIn(max = 560.dp)
            .fillMaxWidth()
            .statusBarsPadding()
            .padding(top = 24.dp)
            .clip(RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp))
            .background(palette.solidSurface)
            .semantics { if (spec.title.isNotBlank()) paneTitle = spec.title }
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
                onClick = {},
            ),
    ) {
        Column(modifier = Modifier.fillMaxWidth()) {
            // Header
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(start = 24.dp, end = 16.dp, top = 20.dp, bottom = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = spec.title,
                    style = MaterialTheme.typography.titleLarge.copy(fontWeight = FontWeight.Bold),
                    color = palette.textPrimary,
                    modifier = Modifier.weight(1f),
                )
                if (spec.variant == TaskSheetVariant.CloseOnly) {
                    Box(
                        modifier = Modifier
                            .size(36.dp)
                            .clip(RoundedCornerShape(10.dp))
                            .clickable(enabled = !spec.busy) {
                                controller.onCancel?.invoke() ?: controller.close(ModalSheetResult.Closed)
                            },
                        contentAlignment = Alignment.Center,
                    ) {
                        SharedIcon(
                            id = SharedIconId.Close,
                            tint = palette.textSecondary,
                            modifier = Modifier.size(18.dp),
                        )
                    }
                }
            }

            // Custom interactive body
            Box(
                modifier = Modifier
                    .weight(1f, fill = false)
                    .fillMaxWidth()
                    .verticalScroll(rememberScrollState())
                    .padding(horizontal = 24.dp, vertical = 10.dp),
            ) {
                entry.content(controller)
            }

            // Footer by variant
            when (spec.variant) {
                TaskSheetVariant.Wizard -> {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .navigationBarsPadding()
                            .padding(start = 20.dp, end = 24.dp, top = 10.dp, bottom = 20.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        TextButton(
                            enabled = !spec.busy,
                            onClick = {
                                controller.onCancel?.invoke() ?: controller.close(ModalSheetResult.Rejected)
                            },
                        ) {
                            Text(spec.cancelText, color = palette.textSecondary)
                        }
                        if (spec.stepText.isNotBlank()) {
                            Text(
                                text = spec.stepText,
                                style = MaterialTheme.typography.bodySmall,
                                color = palette.textSecondary,
                            )
                        }
                        Spacer(Modifier.weight(1f))
                        if (spec.canGoBack) {
                            OutlinedButton(
                                enabled = !spec.busy,
                                onClick = { controller.onBack?.invoke() },
                            ) {
                                Text(spec.backText, color = palette.textPrimary)
                            }
                        }
                        Button(
                            enabled = spec.nextEnabled && !spec.busy,
                            onClick = {
                                controller.onNext?.invoke() ?: controller.close(ModalSheetResult.Accepted)
                            },
                            colors = ButtonDefaults.buttonColors(
                                containerColor = palette.accent,
                                contentColor = palette.onAccent,
                            ),
                        ) {
                            Text(spec.nextText)
                        }
                    }
                }
                TaskSheetVariant.ApplyOkCancel -> {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .navigationBarsPadding()
                            .padding(start = 24.dp, end = 24.dp, top = 10.dp, bottom = 20.dp),
                        horizontalArrangement = Arrangement.spacedBy(8.dp, Alignment.End),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Button(
                            enabled = spec.okEnabled && !spec.busy,
                            onClick = {
                                val ok = controller.onOk?.invoke() ?: true
                                if (ok) controller.close(ModalSheetResult.Accepted)
                            },
                            colors = ButtonDefaults.buttonColors(
                                containerColor = palette.accent,
                                contentColor = palette.onAccent,
                            ),
                        ) {
                            Text(spec.okText)
                        }
                        OutlinedButton(
                            enabled = !spec.busy,
                            onClick = {
                                controller.onCancel?.invoke() ?: controller.close(ModalSheetResult.Rejected)
                            },
                        ) {
                            Text(spec.cancelText, color = palette.textSecondary)
                        }
                        OutlinedButton(
                            enabled = spec.dirty && !spec.busy,
                            onClick = {
                                val applied = controller.onApply?.invoke() ?: false
                                if (applied) {
                                    controller.spec = controller.spec.copy(dirty = false)
                                }
                            },
                        ) {
                            Text(spec.applyText, color = if (spec.dirty) palette.accent else palette.textSecondary)
                        }
                    }
                }
                TaskSheetVariant.CloseOnly -> {
                    Spacer(Modifier.navigationBarsPadding().height(12.dp))
                }
            }
        }

        // Soft dim overlay when InfoModalSheet sits above this TaskModalSheet
        if (dimmed) {
            Box(
                modifier = Modifier
                    .matchParentSize()
                    .background(Color.Black.copy(alpha = 0.14f))
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = {},
                    ),
            )
        }
    }
}
