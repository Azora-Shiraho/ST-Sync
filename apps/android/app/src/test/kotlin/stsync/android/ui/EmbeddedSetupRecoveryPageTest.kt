package stsync.android.ui

import android.app.Activity
import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.ServiceConnection
import android.net.Uri
import androidx.activity.ComponentActivity
import androidx.activity.compose.LocalActivityResultRegistryOwner
import androidx.activity.result.ActivityResultRegistry
import androidx.activity.result.ActivityResultRegistryOwner
import androidx.activity.result.contract.ActivityResultContract
import androidx.core.app.ActivityOptionsCompat
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.StateRestorationTester
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import kotlinx.coroutines.cancel
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.annotation.LooperMode
import stsync.android.AppPreferences
import stsync.android.AndroidSetupManager
import stsync.android.NativeNode
import stsync.android.RuntimeInstance
import stsync.android.HostAtomicFileShadow
import stsync.android.SafTavernCandidate
import stsync.android.SetupTask
import java.io.File
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/** Execute the unmodified outer page with real Store/Manager and narrow fault injection. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h740dp", shadows = [HostAtomicFileShadow::class])
@LooperMode(LooperMode.Mode.PAUSED)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class EmbeddedSetupRecoveryPageTest {
    @get:Rule val rule = createAndroidComposeRule<ComponentActivity>()
    private lateinit var directory: File
    private lateinit var context: Context
    private lateinit var manager: AndroidSetupManager
    private lateinit var node: NativeNode
    private lateinit var access: FaultAccess
    private lateinit var operations: TavernOperationModel
    private val uri = Uri.parse("content://stsync-test/tree/source")
    private lateinit var registry: PickerRegistry
    private lateinit var originalHistory: ByteArray
    private lateinit var protectedFile: File
    private var expectedTaskIds = listOf("existing")
    private var wizardVisible = false

    private class PickerRegistry : ActivityResultRegistry(), ActivityResultRegistryOwner {
        override val activityResultRegistry: ActivityResultRegistry get() = this
        var requestCode: Int? = null
        override fun <I, O> onLaunch(code: Int, contract: ActivityResultContract<I, O>, input: I, options: ActivityOptionsCompat?) {
            requestCode = code
        }
        fun choose(uri: Uri) {
            dispatchResult(requireNotNull(requestCode), Activity.RESULT_OK, Intent().setData(uri))
            requestCode = null
        }
    }

    private class FaultAccess(context: Context, private val manager: AndroidSetupManager) : EmbeddedSetupAccess(context, manager) {
        val recoverCalls = AtomicInteger()
        val historyReads = AtomicInteger()
        val scanCalls = AtomicInteger()
        val acquireCalls = AtomicInteger()
        var recoveryFailures = 0
        var recoveryFailureMessage = "临时恢复写入失败"
        var recoveryGate: CountDownLatch? = null
        var permissionThrows = false
        var grantReadThrows = false
        var grantPresent = true
        var recordedSource = ""
        var instanceReadFailures = 0
        var failAfterCompletedRecovery = false
        var managedInstance = false
        override fun recoverInterrupted() {
            recoverCalls.incrementAndGet()
            recoveryGate?.let { check(it.await(10, TimeUnit.SECONDS)) { "test recovery gate timed out" } }
            if (recoveryFailures > 0) { recoveryFailures--; error(recoveryFailureMessage) }
            super.recoverInterrupted()
        }
        override fun readHistory() = super.readHistory().also { historyReads.incrementAndGet() }
        // Host process observation is a fixture; no service or network can start.
        override fun readInstance(): RuntimeInstance {
            if (failAfterCompletedRecovery && manager.store.get("safe-recovery")?.state == "succeeded") error("完成后实例读取失败")
            if (instanceReadFailures > 0) { instanceReadFailures--; error("实例记录暂不可读") }
            return RuntimeInstance(managed = managedInstance, accessUri = recordedSource)
        }
        override fun readRuntimeTasks() = emptyList<stsync.android.RuntimeTask>()
        override fun acquireReadPermission(uri: Uri) {
            acquireCalls.incrementAndGet()
            if (permissionThrows) throw SecurityException("提供者拒绝持久读取授权")
        }
        override fun hasPersistedReadPermission(uri: Uri): Boolean {
            if (grantReadThrows) error("授权列表暂不可读取")
            return grantPresent
        }
        override suspend fun scanSaf(uri: Uri): List<SafTavernCandidate> {
            scanCalls.incrementAndGet()
            return listOf(SafTavernCandidate("酒馆来源", uri))
        }
    }

    @Before fun prepare() {
        directory = Files.createTempDirectory("stsync-outer-setup-").toFile()
        context = object : ContextWrapper(rule.activity) {
            override fun getApplicationContext(): Context = this
            override fun getFilesDir() = File(directory, "files").apply { mkdirs() }
            override fun getCacheDir() = File(directory, "cache").apply { mkdirs() }
            override fun startService(service: Intent): ComponentName? = error("No service may start in page tests")
            override fun startForegroundService(service: Intent): ComponentName? = error("No service may start in page tests")
            override fun bindService(service: Intent, connection: ServiceConnection, flags: Int): Boolean = error("No service may bind in page tests")
        }
        AppPreferences(context).apply { githubMirror = "https://mirror.example.test"; npmRegistry = "https://npm.example.test" }
        manager = AndroidSetupManager(context)
        manager.store.create(SetupTask("existing", "folder", "install", "succeeded", "complete", "原记录"))
        originalHistory = File(context.filesDir, "setup/tasks.json").readBytes()
        protectedFile = File(context.filesDir, "existing-user-data/keep.txt").apply { parentFile!!.mkdirs(); writeText("用户资料保持不变") }
        node = NativeNode(context)
        access = FaultAccess(context, manager)
        operations = TavernOperationModel()
        registry = PickerRegistry()
    }

    @After fun finish() {
        access.recoveryGate?.countDown()
        rule.runOnIdle { operations.scope.cancel() }
        node.close()
        directory.deleteRecursively()
    }

    private fun content() {
        rule.setContent {
            CompositionLocalProvider(LocalContext provides context, LocalEmbeddedSetupAccess provides access,
                LocalActivityResultRegistryOwner provides registry) {
                GlassTheme(UiMaterial.Classic) {
                    CompositionLocalProvider(LocalReducedMotion provides true) {
                        EmbeddedSettingsPage(node, operations, onOpenDevices = {},
                            onWizardVisibilityChanged = { wizardVisible = it })
                    }
                }
            }
        }
    }
    private fun ready() {
        // Paused Robolectric loopers need explicit main-thread synchronization
        // for IO continuations, not only Compose frame advancement.
        rule.waitUntil(10_000) { rule.runOnIdle { operations.recoveryChecked && !operations.busy } }
    }

    @Test fun wizardNavigationHidesGlobalTabsUntilReturningHome() {
        content(); ready()
        rule.runOnIdle { assertFalse(wizardVisible) }
        add()
        rule.runOnIdle { assertTrue(wizardVisible) }
        rule.onNodeWithText("从网络获取").performScrollTo().performClick()
        rule.runOnIdle { assertTrue(wizardVisible); rule.activity.onBackPressedDispatcher.onBackPressed() }
        rule.runOnIdle { assertTrue(wizardVisible); rule.activity.onBackPressedDispatcher.onBackPressed() }
        rule.runOnIdle { assertFalse(wizardVisible) }
        assertProtected()
    }

    @Test fun existingInstanceCanReviewReplacementWithoutStartingOrLosingOldData() {
        access.managedInstance = true
        content(); ready()
        rule.onNodeWithText("管理本机酒馆").performScrollTo().performClick()
        rule.onNodeWithText("更换酒馆来源").performScrollTo().assertIsEnabled().performClick()
        rule.runOnIdle { assertTrue(wizardVisible) }
        rule.onNodeWithText("从网络获取").performScrollTo().performClick()
        rule.onNodeWithTag("setup-replace-warning").assertIsDisplayed()
        rule.runOnIdle { rule.activity.onBackPressedDispatcher.onBackPressed() }
        rule.runOnIdle { rule.activity.onBackPressedDispatcher.onBackPressed() }
        rule.runOnIdle { assertFalse(wizardVisible) }
        assertProtected()
    }
    private fun add() { rule.onNodeWithText("添加我的酒馆").performScrollTo().performClick() }
    private fun folder() {
        add()
        rule.onNodeWithText("从已有文件夹导入").performScrollTo().performClick()
        rule.runOnIdle { registry.choose(uri) }
    }
    private fun assertProtected() {
        assertEquals("用户资料保持不变", protectedFile.readText())
        assertEquals("https://mirror.example.test", AppPreferences(context).githubMirror)
        assertEquals("https://npm.example.test", AppPreferences(context).npmRegistry)
        assertEquals(expectedTaskIds.sorted(), manager.store.tasks().map { it.id }.sorted())
        assertArrayEquals(originalHistory, File(context.filesDir, "setup/tasks.json").readBytes())
    }

    @Test fun recoveryFailureSurvivesSuccessfulPollingAndExplicitRetryReopensRealFlow() {
        access.recoveryFailures = 1
        content()
        rule.waitUntil(10_000) { operations.recoveryError.isNotEmpty() && access.historyReads.get() > 0 }
        rule.onNodeWithText("安装记录核对失败").assertExists()
        assertFalse(operations.recoveryChecked)
        val reads = access.historyReads.get()
        rule.mainClock.advanceTimeBy(2_100)
        rule.waitUntil(10_000) { access.historyReads.get() > reads }
        assertEquals(1, access.recoverCalls.get())
        assertFalse(operations.recoveryChecked)
        rule.onNodeWithText("添加我的酒馆").assertIsNotEnabled()
        rule.onNodeWithText("重新核对安装记录").performScrollTo().performClick()
        ready()
        add()
        rule.onNodeWithText("从网络获取").performScrollTo().performClick()
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        assertEquals(2, access.recoverCalls.get())
        assertProtected()
    }

    @Test fun restoredRealConfirmationRemainsDisabledAfterFailureUntilRetryFinishes() {
        operations.recoveryChecked = true
        val restoration = StateRestorationTester(rule)
        restoration.setContent {
            CompositionLocalProvider(LocalContext provides context, LocalEmbeddedSetupAccess provides access,
                LocalActivityResultRegistryOwner provides registry) {
                GlassTheme(UiMaterial.Classic) { EmbeddedSettingsPage(node, operations, onOpenDevices = {}) }
            }
        }
        rule.waitUntil(10_000) { access.historyReads.get() > 0 }
        add()
        rule.onNodeWithText("从网络获取").performScrollTo().performClick()
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        rule.runOnIdle { operations.recoveryChecked = false; access.recoveryFailures = 1 }
        restoration.emulateSavedInstanceStateRestore()
        rule.waitUntil(10_000) { operations.recoveryError.isNotBlank() }
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        val gate = CountDownLatch(1)
        rule.runOnIdle { access.recoveryGate = gate }
        rule.onNodeWithText("重新核对安装记录").performScrollTo().performClick()
        rule.waitUntil(10_000) { access.recoverCalls.get() == 2 }
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        rule.onNodeWithText("正在核对安装记录").assertExists()
        assertTrue(operations.busy)
        assertProtected()
        gate.countDown()
        ready()
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        assertProtected()
    }

    @Test fun explicitRetryIsDisabledDuringLiveWorkAndDoesNotRelabelItsRecord() {
        operations.busy = true
        operations.activeTaskId = "live"
        operations.recoveryError = "上次核对失败"
        manager.store.create(SetupTask("live", "github", "install", "downloading", "download", "正在下载"))
        assertNotNull("Synthetic live task must persist before composing UI; uncommitted new file=" +
            File(context.filesDir, "setup/tasks.json.new").exists(), manager.store.get("live"))
        content()
        rule.waitUntil(10_000) { access.historyReads.get() > 0 }
        rule.onNodeWithText("重新核对安装记录").performScrollTo().assertIsNotEnabled()
        assertEquals(0, access.recoverCalls.get())
        assertEquals("downloading", manager.store.get("live")!!.state)
        assertEquals("用户资料保持不变", protectedFile.readText())
    }

    @Test fun realTaskCompletionWithFailedInstanceReadKeepsPageAndOriginalData() {
        val original = manager.store.get("existing")
        manager.store.create(SetupTask("safe-recovery", "recovery", "recover_pending", "failed", "recovery", "等待核对"))
        access.failAfterCompletedRecovery = true
        content(); ready()
        rule.onNodeWithText("安装与运行记录").performScrollTo().performClick()
        rule.onNodeWithText("继续此任务").performScrollTo().performClick()
        rule.waitUntil(10_000) { rule.runOnIdle { manager.store.get("safe-recovery")?.state == "succeeded" && !operations.busy } }
        rule.waitUntil(10_000) { rule.onAllNodesWithText("完成后实例读取失败").fetchSemanticsNodes().isNotEmpty() }
        rule.onNodeWithText("完成后实例读取失败").performScrollTo().assertIsDisplayed()
        assertEquals(original, manager.store.get("existing"))
        assertEquals("用户资料保持不变", protectedFile.readText())
        assertEquals("https://mirror.example.test", AppPreferences(context).githubMirror)
        assertEquals("https://npm.example.test", AppPreferences(context).npmRegistry)
        assertEquals(2, manager.store.tasks().size)
    }

    @Test fun observationReadFailureDoesNotCrashPollingOrClearStartupFailure() {
        access.instanceReadFailures = 2
        content()
        rule.waitUntil(10_000) { rule.runOnIdle { operations.recoveryError.isNotBlank() && access.historyReads.get() > 0 } }
        rule.onNodeWithText("安装记录核对失败").assertExists()
        assertFalse(operations.recoveryChecked)
        assertEquals(1, access.recoverCalls.get())
        rule.onNodeWithText("重新核对安装记录").performScrollTo().performClick()
        ready()
        assertProtected()
    }

    @Test fun blankRecoveryFailureStillRequiresExplicitRetryAndDoubleTapDoesNotRepeat() {
        access.recoveryFailures = 1
        access.recoveryFailureMessage = ""
        content()
        rule.waitUntil(10_000) { rule.runOnIdle { operations.recoveryError.isNotBlank() } }
        rule.onNodeWithText("安装记录核对失败").assertExists()
        rule.mainClock.advanceTimeBy(2_100)
        assertEquals(1, access.recoverCalls.get())
        rule.onNodeWithText("重新核对安装记录").performScrollTo().performTouchInput { doubleClick() }
        ready()
        assertEquals(2, access.recoverCalls.get())
        assertProtected()
    }

    @Test fun failedStartupRecoveryAlsoBlocksHistoryResumeConfirmationAndRestore() {
        manager.store.create(SetupTask("failed", "github", "install", "failed", "download", "失败记录",
            recoveryPath = File(context.filesDir, "recovery/kept").path))
        manager.store.create(SetupTask("confirmation", "github", "update", "needs_confirmation", "local_changes", "确认记录"))
        expectedTaskIds = listOf("existing", "failed", "confirmation")
        originalHistory = File(context.filesDir, "setup/tasks.json").readBytes()
        access.recoveryFailures = 1
        content()
        rule.waitUntil(10_000) { rule.runOnIdle { operations.recoveryError.isNotBlank() && access.historyReads.get() > 0 } }
        rule.onNodeWithText("安装与运行记录").performScrollTo().performClick()
        rule.onNodeWithText("继续此任务").performScrollTo().assertIsNotEnabled()
        rule.onNodeWithText("保存恢复点并继续更新").performScrollTo().assertIsNotEnabled()
        rule.onNodeWithText("恢复更新前版本").performScrollTo().assertIsNotEnabled()
        assertProtected()
    }

    @Test fun persistedGrantReadFailureStopsBeforeScanAndPreservesOriginalFiles() {
        access.grantReadThrows = true
        content(); ready(); folder()
        rule.onNodeWithText("授权列表暂不可读取", substring = true).performScrollTo().assertIsDisplayed()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        assertEquals(1, access.acquireCalls.get())
        assertEquals(0, access.scanCalls.get())
        assertProtected()
    }

    @Test fun persistPermissionExceptionStopsBeforeScanAndTaskCreation() {
        access.permissionThrows = true
        content(); ready(); folder()
        rule.onNodeWithText("无法保留来源文件夹的读取授权", substring = true).performScrollTo().assertIsDisplayed()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        assertEquals(1, access.acquireCalls.get())
        assertEquals(0, access.scanCalls.get())
        assertNull(operations.safSelection.tree)
        assertFalse(operations.busy)
        assertProtected()
    }

    @Test fun successfulPermissionCallWithoutPersistedGrantStillStopsBeforeScan() {
        access.grantPresent = false
        content(); ready(); folder()
        rule.onNodeWithText("系统未保存来源文件夹的持久读取授权", substring = true).performScrollTo().assertIsDisplayed()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        assertEquals(1, access.acquireCalls.get())
        assertEquals(0, access.scanCalls.get())
        assertProtected()
    }

    @Test fun revokingPermissionAfterScanRefusesRealOuterSubmitWithoutCreatingTask() {
        content(); ready(); folder()
        rule.waitUntil(10_000) { access.scanCalls.get() == 1 && !operations.busy }
        rule.onNodeWithText("酒馆来源").performScrollTo().performClick()
        rule.onNodeWithTag("setup-start").assertIsEnabled()
        rule.runOnIdle { access.grantPresent = false }
        rule.onNodeWithTag("setup-start").performClick()
        rule.onNodeWithText("来源文件夹读取授权已失效或无法核对", substring = true).performScrollTo().assertIsDisplayed()
        rule.onNodeWithTag("setup-start").assertIsNotEnabled()
        assertNull(operations.safSelection.tree)
        assertProtected()
    }

    @Test fun savedSourceUriDoesNotClaimPersistedPermissionWhenGrantIsMissing() {
        access.recordedSource = uri.toString()
        access.grantPresent = false
        content(); ready()
        rule.onNodeWithText("来源文件夹读取授权已失效", substring = true).performScrollTo().assertIsDisplayed()
        rule.onNodeWithText("已保存所选目录授权", substring = true).assertDoesNotExist()
        assertProtected()
    }
}
