package stsync.android.ui

import android.graphics.Bitmap
import java.io.File
import android.graphics.Canvas
import androidx.activity.ComponentActivity
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.input.InputMode
import androidx.compose.ui.input.InputModeManager
import androidx.compose.ui.platform.LocalInputModeManager
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.StateRestorationTester
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.unit.Density
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.annotation.LooperMode

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h740dp")
@LooperMode(LooperMode.Mode.PAUSED)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class FirstSetupComposeTest {
    @get:Rule val rule = createAndroidComposeRule<ComponentActivity>()
    private var state by mutableStateOf(FirstSetupState())
    private var busy by mutableStateOf(false)
    private var scanning by mutableStateOf(false)
    private var candidates by mutableStateOf(emptyList<String>())
    private var generation by mutableStateOf(1L)
    private var progress by mutableStateOf<FirstSetupProgress?>(null)
    private var recovery by mutableStateOf(false)
    private var contextReady by mutableStateOf(true)
    private var notice by mutableStateOf("")
    private var visible by mutableStateOf(true)
    private var starts = 0
    private var folders = 0
    private var cancels = 0
    private var history = 0
    private var manage = 0
    private var computer = 0
    private lateinit var inputModeManager: InputModeManager

    @Composable private fun Content(reduced: Boolean = true, fontScale: Float = 1f, saveState: Boolean = false) {
        val input = LocalInputModeManager.current
        SideEffect { inputModeManager = input }
        var saved by rememberSaveable(stateSaver = FirstSetupState.Saver) { mutableStateOf(state) }
        if (saveState) SideEffect { state = saved }
        GlassTheme(material = UiMaterial.Classic) {
            CompositionLocalProvider(LocalReducedMotion provides reduced,
                LocalDensity provides Density(LocalDensity.current.density, fontScale)) {
                val current = if (saveState) saved else state
                NavigationMotion(NavigationLocation("tavern", if (visible) current.step.name else "home", current.step.ordinal + 1)) {
                    if (visible) FirstSetupPage(
                        state = current, busy = busy, scanning = scanning, candidates = candidates,
                        selectionGeneration = generation, progress = progress, recoveryNeeded = recovery,
                        contextReady = contextReady, notice = notice, installPath = "/data/user/0/stsync.android/files/embedded/tavern",
                        replacingInstance = true, downloadSource = "GitHub 官方源（应用已验证的版本）", dependencySource = "https://registry.npmjs.org",
                        onStateChange = { if (saveState) saved = it else state = it },
                        onChooseFolder = { folders++ },
                        onStart = {
                            if (current.canStart(busy, recovery, generation, candidates, contextReady)) {
                                starts++
                                busy = true
                                progress = FirstSetupProgress("queued", "queued", "等待开始")
                                val next = current.copy(step = FirstSetupStep.Progress, taskId = "task-$starts")
                                if (saveState) saved = next else state = next
                            }
                        },
                        onCancel = { cancels++; progress = progress?.copy(cancelRequested = true, detail = "正在取消") },
                        onBack = {
                            if (current.step == FirstSetupStep.Confirm) {
                                generation++
                                candidates = emptyList()
                                scanning = false
                                busy = false
                                if (saveState) saved = FirstSetupState() else state = FirstSetupState()
                            } else visible = false
                        },
                        onHistory = { history++ }, onManage = { manage++ },
                        onDownloadSettings = {}, onComputerInfo = { computer++ },
                    ) else Box(Modifier.fillMaxSize().testTag("home")) { Text("我的酒馆") }
                }
            }
        }
    }
    private fun show(reduced: Boolean = true, fontScale: Float = 1f) { rule.setContent { Content(reduced, fontScale) } }
    private fun chooseNetwork() = rule.onNodeWithText("从网络获取").performClick()

    @Test fun choosingNetworkOnlyOpensConfirmationAndSubmissionCreatesOneTask() {
        show()
        chooseNetwork()
        rule.onNodeWithTag("setup-step").assertTextContains("第 2 步", substring = true)
        assertEquals(0, starts)
        rule.onNodeWithTag("setup-replace-warning").performScrollTo().assertIsDisplayed()
        rule.onNodeWithTag("setup-start").performScrollTo().assertIsDisplayed().assertIsEnabled().performClick()
        rule.onNodeWithTag("setup-step").assertTextContains("第 3 步", substring = true)
        rule.onNodeWithTag("setup-start").assertDoesNotExist()
        rule.runOnIdle { assertEquals(1, starts); assertEquals("task-1", state.taskId) }
    }

    @Test fun confirmationKeepsFilePromiseVisibleAndLetsUserExpandFullPaths() {
        show(); chooseNetwork()
        rule.onNodeWithText("原文件与资料").assertExists()
        rule.onNodeWithText("旧资料保持保留", substring = true).assertExists()
        rule.onNodeWithText("/data/user/0/stsync.android/files/embedded/tavern").assertDoesNotExist()
        rule.onNodeWithTag("setup-details").performScrollTo().performClick()
        rule.onNodeWithText("/data/user/0/stsync.android/files/embedded/tavern").performScrollTo().assertIsDisplayed()
        rule.onNodeWithText("https://registry.npmjs.org").performScrollTo().assertIsDisplayed()
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        assertEquals(0, starts)
    }

    @Test fun terminalDetailIsVisibleExactlyOnceWhenNoticeRepeatsIt() {
        state = FirstSetupState(step = FirstSetupStep.Progress, source = FirstSetupSource.Folder, taskId = "task")
        val evidenceLimit = "来源未提供内容快照证明，未知长度无法排除截断"
        progress = FirstSetupProgress("succeeded", "complete", evidenceLimit)
        notice = evidenceLimit
        show()
        rule.onAllNodesWithText(evidenceLimit).assertCountEquals(1)
        rule.onNodeWithTag("setup-result-action").assertIsEnabled()
        assertEquals(0, starts)
    }

    @OptIn(ExperimentalTestApi::class, androidx.compose.ui.ExperimentalComposeUiApi::class)
    @Test fun keyboardFocusCanOpenSourceAndConfirm() {
        show()
        rule.runOnIdle { assertTrue(inputModeManager.requestInputMode(InputMode.Keyboard)) }
        rule.onNodeWithText("从网络获取").performSemanticsAction(SemanticsActions.RequestFocus) { it() }
        rule.onNodeWithText("从网络获取").assertIsFocused().performKeyInput { pressKey(Key.Enter) }
        rule.onNodeWithTag("setup-step").assertTextContains("第 2 步", substring = true)
        rule.onNodeWithTag("setup-start").performScrollTo().performSemanticsAction(SemanticsActions.RequestFocus) { it() }
        rule.onNodeWithTag("setup-start").assertIsFocused().performKeyInput { pressKey(Key.Enter) }
        rule.onNodeWithTag("setup-step").assertTextContains("第 3 步", substring = true)
        assertEquals(1, starts)
    }

    @Test fun rapidDoubleTapNeverCreatesASecondTask() {
        show(); chooseNetwork()
        rule.onNodeWithTag("setup-start").performTouchInput { doubleClick() }
        rule.runOnIdle { assertEquals(1, starts); assertEquals("task-1", state.taskId); assertTrue(busy) }
        rule.onNodeWithTag("setup-start").assertDoesNotExist()
    }

    @Test fun sourceScreenDoesNotOfferUnavailableComputerOrTargetActions() {
        show()
        rule.onNodeWithText("从电脑完整初始化").performScrollTo().assertHasNoClickAction()
        rule.onNodeWithText("自选运行目标尚未支持", substring = true).performScrollTo().assertHasNoClickAction()
        rule.onNodeWithText("查看电脑初始化说明").performScrollTo().performClick()
        assertEquals(1, computer)
        assertEquals(0, starts)
    }

    @Test fun systemBackFromConfirmationCreatesNoTaskAndReturnsToSource() {
        show(); chooseNetwork()
        rule.runOnIdle { rule.activity.onBackPressedDispatcher.onBackPressed() }
        rule.onNodeWithTag("setup-step").assertTextContains("第 1 步", substring = true)
        assertEquals(0, starts)
    }

    @Test fun savedConfirmationRestoresWithoutSubmittingAndWaitsForFreshContext() {
        state = FirstSetupState().choose(FirstSetupSource.Network)
        val restoration = StateRestorationTester(rule)
        restoration.setContent { Content(saveState = true) }
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        rule.runOnIdle { contextReady = false }
        restoration.emulateSavedInstanceStateRestore()
        rule.onNodeWithTag("setup-step").assertTextContains("第 2 步", substring = true)
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        assertEquals(0, starts)
        rule.runOnIdle { contextReady = true; recovery = true }
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.runOnIdle { recovery = false }
        rule.onNodeWithTag("setup-start").assertIsEnabled()
    }

    @Test fun savedProgressKeepsTaskIdentityAndDoesNotStartAgain() {
        state = FirstSetupState(step = FirstSetupStep.Progress, taskId = "durable-install-9")
        progress = FirstSetupProgress("interrupted", "recovery", "需要恢复核对")
        val restoration = StateRestorationTester(rule)
        restoration.setContent { Content(saveState = true) }
        restoration.emulateSavedInstanceStateRestore()
        rule.runOnIdle { assertEquals("durable-install-9", state.taskId); assertEquals(0, starts) }
        rule.onNodeWithText("任务已中断").assertExists()
        rule.onNodeWithTag("setup-result-action").performClick()
        assertEquals(1, history)
    }

    @Test fun singleSafCandidateStillRequiresSelectionAndExplicitConfirmation() {
        state = FirstSetupState().choose(FirstSetupSource.Folder)
        candidates = listOf("")
        show()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.onNodeWithText("所选目录").performScrollTo().performClick()
        rule.onNodeWithText("所选目录").assertIsSelected()
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        assertEquals(0, starts)
        rule.onNodeWithTag("setup-start").performScrollTo().performClick()
        assertEquals(1, starts)
    }

    @Test fun multiSafSelectionHasRadioSemanticsAndChangingGenerationInvalidatesIt() {
        state = FirstSetupState().choose(FirstSetupSource.Folder)
        candidates = listOf("酒馆甲", "备份/酒馆乙")
        show()
        rule.onNodeWithText("备份/酒馆乙").performScrollTo().performClick()
        rule.onNodeWithText("备份/酒馆乙").assertIsSelected()
            .assert(SemanticsMatcher.expectValue(SemanticsProperties.Role, Role.RadioButton))
        rule.onNodeWithText("酒馆甲").assertIsNotSelected()
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        rule.runOnIdle { generation++ }
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        assertEquals(0, starts)
    }

    @Test fun restoredSafChoiceCannotConfirmWithoutLiveCandidates() {
        state = FirstSetupState().choose(FirstSetupSource.Folder).copy(candidatePath = "酒馆", candidateGeneration = 1L)
        val restoration = StateRestorationTester(rule)
        restoration.setContent { Content(saveState = true) }
        restoration.emulateSavedInstanceStateRestore()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        assertEquals(0, starts)
    }

    @Test fun scanningAndCancelledPickerNeverEnableImport() {
        state = FirstSetupState().choose(FirstSetupSource.Folder)
        scanning = true; busy = true
        show()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.onNodeWithText("重新选择来源").performScrollTo().assertIsEnabled().performClick()
        assertEquals(1, folders)
        rule.runOnIdle { scanning = false; busy = false; notice = "未选择来源文件夹。可以重新选择，或返回改用网络获取。" }
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.onNodeWithText("选择其他来源文件夹").performScrollTo().assertIsEnabled()
    }

    @Test fun everyActiveTaskStateOffersCancellationWithoutClaimingCompletion() {
        state = FirstSetupState(step = FirstSetupStep.Progress, taskId = "task")
        busy = true
        show()
        listOf("queued", "running", "downloading", "importing", "dependencies", "switching").forEach { status ->
            rule.runOnIdle { progress = FirstSetupProgress(status, "dependencies", "正在准备") }
            rule.onNodeWithText("取消安装").performScrollTo().assertIsEnabled()
            rule.onNodeWithText("运行副本已准备好").assertDoesNotExist()
        }
    }

    @Test fun cancellationWaitsForDurableTerminalStateAndDoesNotRepeatRequest() {
        state = FirstSetupState(step = FirstSetupStep.Progress, taskId = "task")
        busy = true; progress = FirstSetupProgress("downloading", "download", "正在下载")
        show()
        rule.onNodeWithText("取消安装").performScrollTo().performClick()
        rule.onNodeWithText("正在等待取消").assertIsNotEnabled()
        rule.onNodeWithText("正在取消任务").assertExists()
        rule.onNodeWithText("任务已取消").assertDoesNotExist()
        assertEquals(1, cancels)
        rule.runOnIdle { busy = false; progress = FirstSetupProgress("cancelled", "cancelled", "已完成文件保留") }
        rule.onNodeWithText("任务已取消").assertExists()
        rule.onNodeWithText("正在等待取消").assertDoesNotExist()
    }

    @Test fun failureInterruptionConfirmationAndUnknownStateNeverBecomeSuccess() {
        state = FirstSetupState(step = FirstSetupStep.Progress, taskId = "task")
        show()
        mapOf("failed" to "安装未完成", "interrupted" to "任务已中断", "needs_confirmation" to "需要确认后继续", "future-state" to "请核对安装状态").forEach { (status, label) ->
            rule.runOnIdle { progress = FirstSetupProgress(status, "checking", "原文件保留") }
            rule.onNodeWithText(label).assertExists()
            rule.onNodeWithTag("setup-result-action").assertTextEquals("查看安装记录与恢复")
            rule.onNodeWithText("运行副本已准备好").assertDoesNotExist()
        }
    }

    @Test fun successOnlyOffersManagementAndPreservesSafEvidenceLimit() {
        state = FirstSetupState(step = FirstSetupStep.Progress, source = FirstSetupSource.Folder, taskId = "task")
        progress = FirstSetupProgress("succeeded", "complete", "酒馆运行副本已准备；来源未提供内容快照证明，未知长度无法排除截断")
        show()
        rule.onNodeWithText("运行副本已准备好").assertExists()
        rule.onNodeWithText("来源未提供内容快照证明", substring = true).assertExists()
        rule.onNodeWithTag("setup-result-action").performScrollTo().assertTextEquals("前往运行与更新").performClick()
        assertEquals(1, manage)
        assertEquals(0, starts)
    }

    @Test fun returningFromProgressLeavesTaskRunningAndReopensSameTask() {
        state = FirstSetupState(step = FirstSetupStep.Progress, taskId = "same-task")
        busy = true; progress = FirstSetupProgress("dependencies", "dependencies", "正在准备依赖")
        show()
        rule.runOnIdle { rule.activity.onBackPressedDispatcher.onBackPressed() }
        rule.onNodeWithTag("home").assertExists()
        rule.runOnIdle { assertTrue(busy); assertEquals("same-task", state.taskId); visible = true }
        rule.onNodeWithTag("setup-step").assertTextContains("第 3 步", substring = true)
        rule.onAllNodesWithTag("setup-progress").assertCountEquals(1)
        assertEquals(0, cancels)
    }

    @Test fun missingHistoryAndRecoveryDisableConfirmationWithoutHidingRecoveryLink() {
        state = FirstSetupState().choose(FirstSetupSource.Network)
        contextReady = false; recovery = true; notice = "无法读取安装记录，原文件已保留。"
        show()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.onNodeWithText("前往核对恢复记录").performScrollTo().performClick()
        assertEquals(1, history)
        rule.onNodeWithText("无法读取安装记录，原文件已保留。").performScrollTo().assertIsDisplayed()
    }

    @Test fun reducedMotionHasStaticReadableProgress() {
        state = FirstSetupState(step = FirstSetupStep.Progress, taskId = "task")
        busy = true; progress = FirstSetupProgress("dependencies", "dependencies", "正在准备依赖")
        show(reduced = true)
        rule.onNodeWithTag("setup-animation").assertDoesNotExist()
        rule.onNodeWithText("准备手机依赖").assertExists()
    }

    @Test @Config(qualifiers = "w320dp-h568dp-night")
    fun largeTextOnNarrowDarkScreenKeepsPageActionsAndLongChoicesScrollable() {
        state = FirstSetupState().choose(FirstSetupSource.Folder)
        candidates = listOf("很长的来源目录/另一个层级/备份资料/我的酒馆实例")
        show(fontScale = 2f)
        rule.onNodeWithTag("setup-start").performScrollTo().assertIsDisplayed().assertIsNotEnabled()
        rule.onNodeWithTag("setup-replace-warning").performScrollTo().assertIsDisplayed()
        rule.onNodeWithText(candidates.single()).performScrollTo().assertIsDisplayed().performClick()
        rule.onNodeWithTag("setup-start").performScrollTo().assertIsDisplayed().assertIsEnabled()
        rule.onNodeWithText("旧资料保持保留", substring = true).performScrollTo().assertIsDisplayed()
        rule.onNodeWithTag("setup-step").performScrollTo()
        capture("07-dark-large-text.png")
    }

    private fun capture(name: String) {
        val directory = File(requireNotNull(System.getProperty("stsync.setup.screenshots"))).apply { mkdirs() }
        rule.waitForIdle()
        rule.runOnUiThread {
            // PixelCopy's redraw callback is unavailable in this headless runner.
            // Draw the actual Android view into Skia; this is host evidence, not a device screenshot.
            val view = rule.activity.window.decorView
            val image = Bitmap.createBitmap(view.width, view.height, Bitmap.Config.ARGB_8888)
            view.draw(Canvas(image))
            File(directory, name).outputStream().use { assertTrue(image.compress(Bitmap.CompressFormat.PNG, 100, it)) }
        }
    }

    @Test fun captureHostRenderedStepsForVisualInspection() {
        show()
        capture("01-source.png")
        chooseNetwork()
        capture("02-network-confirm.png")
        rule.runOnIdle {
            state = FirstSetupState().choose(FirstSetupSource.Folder).copy(candidatePath = "我的酒馆", candidateGeneration = generation)
            candidates = listOf("我的酒馆", "旧备份/酒馆")
        }
        capture("03-folder-confirm.png")
        rule.runOnIdle {
            state = state.copy(step = FirstSetupStep.Progress, taskId = "example-task")
            busy = true
            progress = FirstSetupProgress("dependencies", "dependencies", "正在为本机架构准备酒馆依赖")
        }
        capture("04-progress.png")
        rule.runOnIdle { busy = false; progress = FirstSetupProgress("failed", "download", "网络连接未完成。原文件和已下载内容保留，请检查网络后从安装记录重试。") }
        capture("05-failed.png")
        rule.runOnIdle { progress = FirstSetupProgress("succeeded", "complete", "酒馆运行副本已准备；来源未提供内容快照证明，未知长度无法排除截断") }
        capture("06-completed.png")
    }

    @Test fun stateGateRejectsStaleSubmissionAfterProgressAndWhileBusy() {
        val confirm = FirstSetupState().choose(FirstSetupSource.Network)
        assertTrue(confirm.canStart(false, false, 1, emptyList(), true))
        assertFalse(confirm.canStart(true, false, 1, emptyList(), true))
        assertFalse(confirm.canStart(false, false, 1, emptyList(), false))
        assertFalse(confirm.copy(step = FirstSetupStep.Progress).canStart(false, false, 1, emptyList(), true))
    }
}
