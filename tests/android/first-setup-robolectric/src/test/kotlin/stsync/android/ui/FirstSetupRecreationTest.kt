package stsync.android.ui

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.lifecycle.ViewModelProvider
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.awaitCancellation
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.annotation.LooperMode

class SetupRecreationActivity : ComponentActivity() {
    lateinit var operations: TavernOperationModel
    var currentTaskId = ""
    var creates = 0
    var contextReady by mutableStateOf(false)
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        operations = ViewModelProvider(this)[TavernOperationModel::class.java]
        setContent {
            var state by rememberSaveable(stateSaver = FirstSetupState.Saver) {
                mutableStateOf(FirstSetupState().choose(FirstSetupSource.Network))
            }
            SideEffect { currentTaskId = state.taskId }
            GlassTheme(UiMaterial.Classic) {
                CompositionLocalProvider(LocalReducedMotion provides true) {
                    FirstSetupPage(state, operations.busy, false, emptyList(), 0,
                        if (operations.busy) FirstSetupProgress("dependencies", "dependencies", "正在准备手机依赖") else null,
                        false, contextReady, "", "/isolated-test/embedded/tavern", false, "GitHub", "npm",
                        onStateChange = { state = it }, onChooseFolder = {},
                        onStart = {
                            if (state.canStart(operations.busy, false, 0, emptyList(), contextReady)) {
                                creates++
                                operations.busy = true
                                operations.activeTaskId = "retained-task"
                                state = state.copy(step = FirstSetupStep.Progress, taskId = "retained-task")
                            }
                        },
                        onCancel = {}, onBack = {}, onHistory = {}, onManage = {},
                        onDownloadSettings = {}, onComputerInfo = {})
                }
            }
        }
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h740dp")
@LooperMode(LooperMode.Mode.PAUSED)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class FirstSetupRecreationTest {
    @get:Rule val rule = createAndroidComposeRule<SetupRecreationActivity>()

    @Test fun activityRecreationKeepsConfirmedTaskAndViewModelWithoutResubmitting() {
        val before = rule.activity.operations
        lateinit var work: Job
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.runOnIdle { rule.activity.contextReady = true; work = before.scope.launch { awaitCancellation() } }
        rule.onNodeWithTag("setup-start").performClick()
        rule.runOnIdle { assertEquals(1, rule.activity.creates); assertTrue(before.busy) }
        rule.activityRule.scenario.recreate()
        rule.onNodeWithTag("setup-step").assertTextContains("第 3 步", substring = true)
        rule.runOnIdle {
            assertSame(before, rule.activity.operations)
            assertEquals("retained-task", rule.activity.currentTaskId)
            assertTrue(rule.activity.operations.busy)
            assertTrue(work.isActive)
            assertEquals(0, rule.activity.creates)
            work.cancel()
        }
        rule.onNodeWithTag("setup-start").assertDoesNotExist()
    }

    @Test fun activityRecreationKeepsUnsubmittedConfirmationWithoutStartingWork() {
        rule.activityRule.scenario.recreate()
        rule.onNodeWithTag("setup-step").assertTextContains("第 2 步", substring = true)
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.runOnIdle { assertEquals(0, rule.activity.creates); assertFalse(rule.activity.operations.busy); rule.activity.contextReady = true }
        rule.onNodeWithTag("setup-start").assertIsEnabled()
    }
}
