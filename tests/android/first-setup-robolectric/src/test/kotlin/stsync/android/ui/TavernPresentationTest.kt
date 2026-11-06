package stsync.android.ui

import androidx.activity.ComponentActivity
import androidx.compose.material3.Text
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import org.junit.Assert.assertEquals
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
class TavernPresentationTest {
    @get:Rule val rule = createAndroidComposeRule<ComponentActivity>()

    @Test fun receiveActionStaysBeforeThousandsOfFileRows() {
        var selected by mutableStateOf(0)
        var received = 0
        rule.setContent {
            GlassTheme(UiMaterial.Classic) {
                GlassScaffold("共享文件") {
                    GlassTextButton("全选测试文件", { selected = 2000 })
                    ReceiveSelectionActions(selected, 0, false, false, true, { received++ })
                    repeat(2000) { Text("合成文件 $it") }
                }
            }
        }
        rule.onNodeWithText("全选测试文件").performClick()
        rule.onNodeWithText("已选 2000 项").assertIsDisplayed()
        rule.onNodeWithText("接收").assertIsDisplayed().performClick()
        rule.onNodeWithText("合成文件 1999").assertIsNotDisplayed()
        assertEquals(1, received)
    }

    @Test fun pageActionsScrollWithContentInsteadOfOccupyingAFixedBottomBar() {
        var clicks = 0
        rule.setContent {
            GlassTheme(UiMaterial.Classic) {
                GlassScaffold("滚动页面", pageActions = {
                    GlassPrimaryButton("确认测试操作", { clicks++ })
                }) {
                    repeat(40) { Text("正文段落 $it") }
                }
            }
        }
        rule.onNodeWithText("确认测试操作").assertIsNotDisplayed()
        rule.onNodeWithText("确认测试操作").performScrollTo().assertIsDisplayed().performClick()
        rule.onNodeWithText("正文段落 0").assertIsNotDisplayed()
        assertEquals(1, clicks)
    }

    @Test fun emptyHomeHasOnePrimaryActionWithoutRepeatedOnboardingCard() {
        var starts = 0
        rule.setContent {
            GlassTheme(UiMaterial.Classic) {
                GlassScaffold("我的酒馆") {
                    TavernHomeSummary("尚未准备", false, "", "", "添加我的酒馆", true, { starts++ })
                }
            }
        }
        rule.onAllNodesWithText("添加我的酒馆").assertCountEquals(1)
        rule.onNodeWithText("开始使用").assertDoesNotExist()
        rule.onNodeWithText("尚未准备").assertExists()
        rule.onNodeWithText("添加我的酒馆").performClick()
        assertEquals(1, starts)
    }

    @Test fun advertisedCapabilityDoesNotTurnUnavailableInformationIntoAnInstallForm() {
        var devices = 0
        var jobs = 0
        rule.setContent {
            GlassTheme(UiMaterial.Classic) {
                CompositionLocalProvider(LocalReducedMotion provides true) {
                    GlassScaffold("从电脑初始化") {
                        ComputerInitializationOverview("电脑已连接", "电脑已声明能力，正式流程仍未开放。", false,
                            { devices++ }, { jobs++ })
                    }
                }
            }
        }
        rule.onNodeWithText("完整初始化暂不可用").assertHasNoClickAction()
        rule.onNodeWithText("确认并导入").assertDoesNotExist()
        rule.onNodeWithText("确认并开始下载").assertDoesNotExist()
        rule.onNodeWithText("管理电脑连接").performScrollTo().performClick()
        rule.onNodeWithText("查看已有作业与恢复状态").performScrollTo().performClick()
        assertEquals(1, devices)
        assertEquals(1, jobs)
    }
}
