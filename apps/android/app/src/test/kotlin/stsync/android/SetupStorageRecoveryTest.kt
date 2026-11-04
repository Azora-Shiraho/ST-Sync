package stsync.android

import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.ServiceConnection
import android.util.AtomicFile
import java.io.File
import java.nio.file.Files
import java.time.Instant
import java.util.concurrent.Executors
import kotlinx.coroutines.runBlocking
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** Real production storage/coordinator code with Android API 34 and isolated host files. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
class SetupStorageRecoveryTest {
    private lateinit var directory: File
    private lateinit var context: Context
    private val root get() = File(context.filesDir, "embedded")
    private val history get() = File(context.filesDir, "setup/tasks.json")

    @Before fun setUp() {
        directory = Files.createTempDirectory("stsync-setup-storage-").toFile()
        context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
            override fun getFilesDir() = File(directory, "files").apply { mkdirs() }
            override fun getCacheDir() = File(directory, "cache").apply { mkdirs() }
            override fun getApplicationContext(): Context = this
            override fun startService(service: Intent): ComponentName? = error("No service may start in storage tests")
            override fun startForegroundService(service: Intent): ComponentName? = error("No service may start in storage tests")
            override fun bindService(service: Intent, connection: ServiceConnection, flags: Int): Boolean =
                error("No service may bind in storage tests")
        }
    }

    @After fun tearDown() { directory.deleteRecursively() }

    private fun task(id: String, state: String = "succeeded", version: Int = 2) = SetupTask(
        id = id, source = "folder", operation = "install", state = state, stage = state, detail = "fixture",
        stagingPath = File(root, "prepare-$id").absolutePath, safEnumerationVersion = version,
        updatedAt = Instant.EPOCH.toString(),
    )

    private fun writeAtomic(file: File, text: String) {
        requireNotNull(file.parentFile).mkdirs()
        val atomic = AtomicFile(file)
        val output = atomic.startWrite()
        try { output.write(text.toByteArray()); atomic.finishWrite(output) }
        catch (error: Exception) { atomic.failWrite(output); throw error }
    }

    private fun interruptAtomic(file: File, text: String) {
        AtomicFile(file).startWrite().use { it.write(text.toByteArray()); it.flush() }
        assertEquals(text, File(file.path + ".new").readText())
    }

    private fun put(file: File, text: String): File = file.apply { requireNotNull(parentFile).mkdirs(); writeText(text) }
    private fun assertRejected(message: String, action: () -> Unit) {
        val error = runCatching(action).exceptionOrNull()
        assertNotNull("Expected refusal containing: $message", error)
        assertTrue("Unexpected refusal: $error", error!!.message.orEmpty().contains(message))
    }
    private fun runRecovery(manager: AndroidSetupManager, id: String) = runBlocking { manager.run(id) }

    @Test fun committedTasksSurviveStoreReconstructionAndInterruptedStateTransition() {
        val first = SetupTaskStore(context)
        first.create(task("copy", "importing"))
        first.update("copy") { it.copy(detail = "copied", cancelRequested = true) }
        assertTrue(history.isFile)
        assertFalse(File(history.path + ".new").exists())
        val rebuilt = SetupTaskStore(context)
        assertEquals("copied", rebuilt.get("copy")!!.detail)
        rebuilt.recoverInterrupted()
        val recovered = SetupTaskStore(context).get("copy")!!
        assertEquals("interrupted", recovered.state)
        assertEquals("recovery", recovered.stage)
        assertEquals(2, recovered.safEnumerationVersion)
        assertFalse(recovered.cancelRequested)
    }

    @Test fun unfinishedAtomicWriteIsNotAdoptedAndNextStoreCommitRetainsKnownTask() {
        SetupTaskStore(context).create(task("known"))
        val committed = history.readBytes()
        interruptAtomic(history, "partial uncommitted history")
        assertEquals(listOf("known"), SetupTaskStore(context).tasks().map { it.id })
        assertArrayEquals(committed, history.readBytes())
        assertTrue(File(history.path + ".new").exists())
        SetupTaskStore(context).create(task("later"))
        assertEquals(setOf("known", "later"), SetupTaskStore(context).tasks().map { it.id }.toSet())
        assertFalse(File(history.path + ".new").exists())
    }

    @Test fun legacyBackupIsAuthoritativeAndFreshCommitSurvivesReconstruction() {
        SetupTaskStore(context).create(task("known"))
        val committed = history.readBytes()
        interruptAtomic(history, "unfinished history")
        File(history.path + ".bak").writeBytes(committed)
        history.writeText("torn newer history")
        assertEquals("known", SetupTaskStore(context).tasks().single().id)
        assertArrayEquals(committed, File(history.path + ".bak").readBytes())
        SetupTaskStore(context).create(task("later"))
        assertEquals(setOf("known", "later"), SetupTaskStore(context).tasks().map { it.id }.toSet())
        assertFalse(File(history.path + ".bak").exists())
        assertFalse(File(history.path + ".new").exists())
    }

    @Test fun newOnlyHistoryAndCorruptCommittedHistoryRefuseWritesWithoutLoss() {
        requireNotNull(history.parentFile).mkdirs()
        interruptAtomic(history, "only unfinished")
        assertRejected("尚未提交") { SetupTaskStore(context).create(task("new")) }
        assertFalse(history.exists())
        assertEquals("only unfinished", File(history.path + ".new").readText())
        history.writeText("corrupt committed")
        assertRejected("JSONObject") { SetupTaskStore(context).create(task("new")) }
        assertEquals("corrupt committed", history.readText())
        assertEquals("only unfinished", File(history.path + ".new").readText())
    }

    @Test fun boundary128PinsCompletedOwnerDuringRecoveryTaskCreationAndRecovery() {
        val store = SetupTaskStore(context)
        store.create(task("owner"))
        val scene = setupSwitchScene("owner", "activated", managed = true)
        val committedRuntime = RuntimeStore(context, "embedded").instance()
        for (index in 1..127) store.create(task("ordinary-$index").copy(updatedAt = Instant.EPOCH.plusSeconds(index.toLong()).toString()))
        assertEquals(128, SetupTaskStore(context).tasks().size)
        val rebuilt = AndroidSetupManager(context)
        val recovery = rebuilt.createSourceSwitchRecovery()
        val afterCreation = SetupTaskStore(context)
        assertEquals(128, afterCreation.tasks().size)
        assertEquals("succeeded", afterCreation.get("owner")!!.state)
        assertNotNull(afterCreation.get(recovery.id))
        assertNull(afterCreation.get("ordinary-1"))
        runRecovery(rebuilt, recovery.id)
        assertEquals("succeeded", SetupTaskStore(context).get(recovery.id)!!.state)
        assertEquals("succeeded", SetupTaskStore(context).get("owner")!!.state)
        assertCompletedRuntimePreserved(committedRuntime)
        assertEquals("new source", scene.active.readText())
        assertEquals("old source", scene.old.readText())
        assertFalse(scene.staged.exists())
        assertFalse(AndroidSetupManager(context).needsSourceSwitchRecovery())
        assertPreserved(scene)
    }

    @Test fun boundary128KeepsReimportTaskAfterRollbackRemovesItsPendingPin() {
        val store = SetupTaskStore(context)
        store.create(task("owner", "switching", version = 1))
        val scene = setupSwitchScene("owner", "activated", managed = true)
        for (index in 1..127) store.create(task("ordinary-$index").copy(updatedAt = Instant.EPOCH.plusSeconds(index.toLong()).toString()))
        val manager = AndroidSetupManager(context)
        val recovery = manager.createSourceSwitchRecovery()
        assertNotNull(SetupTaskStore(context).get("owner"))
        runRecovery(manager, recovery.id)
        val later = AndroidSetupManager(context).createSourceSwitchRecovery()
        val reopened = SetupTaskStore(context)
        assertEquals(128, reopened.tasks().size)
        assertNotNull(reopened.get(later.id))
        assertEquals("interrupted", reopened.get("owner")!!.state)
        assertTrue(reopened.get("owner")!!.detail.contains("重新选择"))
        assertEquals(1, reopened.get("owner")!!.safEnumerationVersion)
        assertTrue(Instant.parse(reopened.get("owner")!!.updatedAt).isAfter(Instant.EPOCH.plusSeconds(127)))
        assertFalse(manager.needsSourceSwitchRecovery())
        assertEquals("old source", scene.active.readText())
        assertEquals("new source", File(scene.staged, "server.js").readText())
        assertPreserved(scene)
    }

    @Test fun softLimitKeeps128PendingOwnersAndNewRecoveryTask() {
        val store = SetupTaskStore(context)
        for (index in 0..127) {
            val id = "owner-$index"
            store.create(task(id))
            writeAtomic(File(root, "recovery/$id/pending.json"), "committed marker")
        }
        val recovery = AndroidSetupManager(context).createSourceSwitchRecovery()
        val rebuilt = SetupTaskStore(context)
        assertEquals(129, rebuilt.tasks().size)
        assertNotNull(rebuilt.get(recovery.id))
        for (index in 0..127) assertEquals("succeeded", rebuilt.get("owner-$index")!!.state)
    }

    @Test fun concurrentStoreObjectsSerializeDurableWrites() {
        val executor = Executors.newFixedThreadPool(4)
        try {
            val writes = (0..31).map { index -> executor.submit { SetupTaskStore(context).create(task("concurrent-$index")) } }
            writes.forEach { it.get() }
            assertEquals((0..31).map { "concurrent-$it" }.toSet(), SetupTaskStore(context).tasks().map { it.id }.toSet())
        } finally { executor.shutdownNow() }
    }

    private data class Scene(val active: File, val old: File, val staged: File, val original: File, val data: File, val journal: File)

    private fun setupSwitchScene(id: String, layout: String, managed: Boolean): Scene {
        val active = File(root, "tavern/server.js")
        val old = File(root, "recovery/$id/tavern/server.js")
        val staged = File(root, "prepare-$id")
        val original = put(File(context.filesDir, "original/server.js"), "untouched original")
        val data = put(File(root, "data/card.json"), "untouched user data")
        val journal = File(root, "recovery/$id/pending.json")
        val info = JSONObject().put("stagingPath", staged.absolutePath).put("hadOld", managed)
            .put("managed", managed).put("version", "old version").put("source", "folder").put("commit", "old commit")
            .put("dataRoot", requireNotNull(data.parentFile).absolutePath).put("accessUri", "content://source/old")
            .put("installPath", requireNotNull(active.parentFile).absolutePath).put("recoveryPath", "old recovery")
        writeAtomic(journal, info.toString())
        when (layout) {
            "before_renames" -> { put(active, "old source"); put(File(staged, "server.js"), "new source") }
            "old_moved" -> { put(old, "old source"); put(File(staged, "server.js"), "new source") }
            "activated" -> { if (managed) put(old, "old source"); put(active, "new source") }
            "new_retained" -> { put(old, "old source"); put(File(staged, "server.js"), "new source") }
            "old_restored" -> { put(active, "old source"); put(File(staged, "server.js"), "new source") }
            else -> error("Unknown fixture layout")
        }
        RuntimeStore(context, "embedded").update { it.copy(managed = managed, state = "stopped", desiredState = "stopped",
            version = "new version", source = "folder", commit = "new commit", installPath = requireNotNull(active.parentFile).absolutePath,
            dataRoot = requireNotNull(data.parentFile).absolutePath, accessUri = "content://source/new") }
        return Scene(active, old, staged, original, data, journal)
    }

    private fun assertCompletedRuntimePreserved(previous: RuntimeInstance) {
        val current = RuntimeStore(context, "embedded").instance()
        assertEquals("Completed recovery must preserve the running version", previous.version, current.version)
        assertEquals("Completed recovery must preserve the running commit", previous.commit, current.commit)
        assertEquals("Completed recovery must preserve the user data location", previous.dataRoot, current.dataRoot)
    }

    private fun assertPreserved(scene: Scene) {
        assertEquals("untouched original", scene.original.readText())
        assertEquals("untouched user data", scene.data.readText())
    }

    private fun checkRollback(layout: String, managed: Boolean = true) {
        val store = SetupTaskStore(context)
        store.create(task("owner", "switching", version = 1))
        val scene = setupSwitchScene("owner", layout, managed)
        // Reconstruct both production objects from disk, rather than calling a pure helper.
        val rebuilt = AndroidSetupManager(context)
        rebuilt.store.recoverInterrupted()
        val recovery = rebuilt.createSourceSwitchRecovery()
        runRecovery(rebuilt, recovery.id)
        val after = AndroidSetupManager(context)
        assertEquals("succeeded", after.store.get(recovery.id)!!.state)
        assertEquals("interrupted", after.store.get("owner")!!.state)
        assertEquals(1, after.store.get("owner")!!.safEnumerationVersion)
        assertTrue(after.store.get("owner")!!.detail.contains("重新选择"))
        assertEquals("new source", File(scene.staged, "server.js").readText())
        if (managed) assertEquals("old source", scene.active.readText()) else assertFalse(scene.active.exists())
        assertFalse(scene.old.exists())
        assertFalse(after.needsSourceSwitchRecovery())
        assertEquals("old version", RuntimeStore(context, "embedded").instance().version)
        assertEquals("old commit", RuntimeStore(context, "embedded").instance().commit)
        assertEquals(managed, RuntimeStore(context, "embedded").instance().managed)
        assertPreserved(scene)
        // The recovered v1 staged copy remains ineligible for automatic import.
        assertRejected("旧导入暂存未经过完整目录核验") { runRecovery(after, "owner") }
        assertEquals("new source", File(scene.staged, "server.js").readText())
        assertPreserved(scene)
        val runtimeBefore = File(context.filesDir, "runtimes/embedded.json").readBytes()
        val noOp = after.createSourceSwitchRecovery()
        runRecovery(after, noOp.id)
        assertEquals("succeeded", SetupTaskStore(context).get(noOp.id)!!.state)
        assertArrayEquals(runtimeBefore, File(context.filesDir, "runtimes/embedded.json").readBytes())
        assertPreserved(scene)
    }

    @Test fun rollbackBeforeRenames() = checkRollback("before_renames")
    @Test fun rollbackAfterOldMoved() = checkRollback("old_moved")
    @Test fun rollbackAfterNewActivated() = checkRollback("activated")
    @Test fun rollbackAfterNewRetained() = checkRollback("new_retained")
    @Test fun rollbackAfterOldAlreadyRestored() = checkRollback("old_restored")
    @Test fun rollbackFirstInstallPreservesNewStaging() = checkRollback("activated", managed = false)

    @Test fun completedJournalWithBackupAndInterruptedWriteKeepsActiveVersion() {
        SetupTaskStore(context).create(task("owner"))
        val scene = setupSwitchScene("owner", "activated", managed = true)
        val committedRuntime = RuntimeStore(context, "embedded").instance()
        val committed = scene.journal.readBytes()
        interruptAtomic(scene.journal, "unfinished journal")
        File(scene.journal.path + ".bak").writeBytes(committed)
        val manager = AndroidSetupManager(context)
        val recovery = manager.createSourceSwitchRecovery()
        runRecovery(manager, recovery.id)
        assertCompletedRuntimePreserved(committedRuntime)
        assertEquals("new source", scene.active.readText())
        assertEquals("old source", scene.old.readText())
        assertFalse(scene.staged.exists())
        assertFalse(manager.needsSourceSwitchRecovery())
        assertPreserved(scene)
    }

    @Test fun rollbackReadsCommittedBackupRatherThanTornJournal() {
        SetupTaskStore(context).create(task("owner", "switching", version = 1))
        val scene = setupSwitchScene("owner", "activated", managed = true)
        val committed = scene.journal.readBytes()
        interruptAtomic(scene.journal, "unfinished journal")
        File(scene.journal.path + ".bak").writeBytes(committed)
        scene.journal.writeText("torn journal")
        val manager = AndroidSetupManager(context)
        val recovery = manager.createSourceSwitchRecovery()
        runRecovery(manager, recovery.id)
        assertEquals("succeeded", SetupTaskStore(context).get(recovery.id)!!.state)
        assertEquals("old source", scene.active.readText())
        assertEquals("new source", File(scene.staged, "server.js").readText())
        assertFalse(manager.needsSourceSwitchRecovery())
        assertPreserved(scene)
    }

    @Test fun unknownOwnerStateRefusesRecoveryBeforeSourceMoves() {
        SetupTaskStore(context).create(task("owner", "unknown"))
        val scene = setupSwitchScene("owner", "activated", managed = true)
        val journal = scene.journal.readBytes()
        val manager = AndroidSetupManager(context)
        val recovery = manager.createSourceSwitchRecovery()
        assertRejected("状态不明") { runRecovery(manager, recovery.id) }
        assertEquals("failed", SetupTaskStore(context).get(recovery.id)!!.state)
        assertEquals("unknown", SetupTaskStore(context).get("owner")!!.state)
        assertEquals("new source", scene.active.readText())
        assertEquals("old source", scene.old.readText())
        assertFalse(scene.staged.exists())
        assertArrayEquals(journal, scene.journal.readBytes())
        assertTrue(manager.needsSourceSwitchRecovery())
        assertPreserved(scene)
    }

    @Test fun missingOwnerRefusesHistoryMutationAndRecoveryWithoutGuessing() {
        val manager = AndroidSetupManager(context)
        val recovery = manager.createSourceSwitchRecovery()
        val scene = setupSwitchScene("missing", "activated", managed = true)
        val before = history.readBytes()
        assertRejected("缺少关联任务") { manager.createSourceSwitchRecovery() }
        assertRejected("缺少关联任务") { runRecovery(manager, recovery.id) }
        assertArrayEquals(before, history.readBytes())
        assertEquals("new source", scene.active.readText())
        assertEquals("old source", scene.old.readText())
        assertFalse(scene.staged.exists())
        assertTrue(scene.journal.isFile)
        assertPreserved(scene)
    }

    @Test fun uncommittedOnlyJournalRefusesRecoveryAndPreservesFiles() {
        SetupTaskStore(context).create(task("owner", "switching", version = 1))
        val scene = setupSwitchScene("owner", "activated", managed = true)
        assertTrue(scene.journal.delete())
        interruptAtomic(scene.journal, "uncommitted only")
        val manager = AndroidSetupManager(context)
        val recovery = manager.createSourceSwitchRecovery()
        assertRejected("尚未提交") { runRecovery(manager, recovery.id) }
        assertEquals("failed", SetupTaskStore(context).get(recovery.id)!!.state)
        assertEquals("new source", scene.active.readText())
        assertEquals("old source", scene.old.readText())
        assertEquals("uncommitted only", File(scene.journal.path + ".new").readText())
        assertPreserved(scene)
    }
}
