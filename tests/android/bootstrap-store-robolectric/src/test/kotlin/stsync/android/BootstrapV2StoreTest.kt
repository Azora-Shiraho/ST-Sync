package stsync.android

import android.content.Context
import android.content.ContextWrapper
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.SQLiteMode
import java.io.File
import java.nio.file.Files
import java.util.UUID

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class BootstrapV2StoreTest {
    private lateinit var root: File
    private lateinit var context: Context
    private lateinit var store: InstanceBootstrapStore
    private val payloads = mutableMapOf(".git/HEAD" to "ref: refs/heads/test", "data/card.json" to "card", "node_modules/pkg/index.js" to "module", "package-lock.json" to "{}", "package.json" to "{}", "server.js" to "server")
    private val dirs = setOf(".git", "data", "data/empty", "empty", "node_modules", "node_modules/pkg")
    private val entries get() = (payloads.keys + dirs).sortedWith { a, b -> BootstrapProtocol.compare(BootstrapProtocol.key(a), BootstrapProtocol.key(b)) }.mapIndexed { id, path ->
        if (path in dirs) BootstrapProtocol.Entry(id.toLong(), path, if (path.startsWith("data")) "user_data" else "source", "", 0, "", "directory")
        else BootstrapProtocol.Entry(id.toLong(), path, if (path.startsWith("data/")) "user_data" else "source", "obj-$id", payloads.getValue(path).toByteArray().size.toLong(), BootstrapFiles.digest(payloads.getValue(path).toByteArray()))
    }
    private fun rejects(action: () -> Unit) { assertTrue("Expected rejection", runCatching(action).isFailure) }
    @Before fun setup() {
        root = Files.createTempDirectory("stsync-bootstrap-v2-").toFile()
        context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
            override fun getFilesDir() = File(root, "files").apply { mkdirs() }
            override fun getDatabasePath(name: String) = File(root, "databases/$name").apply { parentFile!!.mkdirs() }
            override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?) = SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name), factory)
            override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?, handler: DatabaseErrorHandler?) = SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).path, factory, handler)
        }
        store = InstanceBootstrapStore(context)
    }
    @After fun cleanup() { store.close(); root.deleteRecursively() }
    private fun prepare(items: List<BootstrapProtocol.Entry> = entries) {
        store.create(BootstrapProtocol.Scope("peer", "v2-job", "mapping", "root", "", setOf("source", "user_data"), 1_000_000, 1_000_000, 1, 2, BootstrapProtocol.TREE_POLICY_V2))
        val index = BootstrapFiles.digest(items.joinToString("") { it.canonical(2) + "\n" }.toByteArray())
        val metadata = payloads[BootstrapBrowserState.PATH]?.let { raw ->
            val envelope = org.json.JSONObject(raw)
            BootstrapProtocol.browserState(org.json.JSONObject().put("browser_state", org.json.JSONObject()
                .put("binding", envelope.getJSONObject("binding")).put("sha256", BootstrapFiles.digest(raw.toByteArray()))), 2, "v2-job")
        }
        store.ready("v2-job", "snapshot", items.count { it.kind == "file" }.toLong(), items.sumOf { it.size }, index, items.size.toLong(), items.count { it.kind == "directory" }.toLong(), metadata)
    }
    private fun complete() {
        prepare(); store.page("v2-job", 0, entries, false)
        entries.filter { it.kind == "file" }.forEach { store.content("v2-job", it.id).writeText(payloads.getValue(it.path)); store.markVerified("v2-job", it.id) }
        val job = store.job("v2-job")!!; val attempt = UUID.randomUUID().toString()
        store.finish("v2-job", attempt); store.authorize("v2-job", job, attempt)
    }
    @Test fun browserSidecarIsIndexVerifiedBoundAndStagedWithoutOverwritingOrReplay() {
        val binding = BootstrapBrowserState.Binding("boot", "v2-job", "alice", "chat", "instance", "document", "nonce")
        val raw = org.json.JSONObject().put("composerDraft", "draft").put("tokenCounts", org.json.JSONObject())
            .put("itemizedPrompts", org.json.JSONArray()).toString()
        val envelope = org.json.JSONObject().put("schema", 1).put("kind", "stsync-browser-state-v1")
            .put("binding", org.json.JSONObject(binding.fields())).put("payloadJson", raw)
            .put("payloadBytes", raw.toByteArray().size).put("sha256", BootstrapFiles.digest(raw.toByteArray()).removePrefix("sha256:")).toString()
        payloads[BootstrapBrowserState.PATH] = envelope
        complete()
        store.close(); store = InstanceBootstrapStore(context)
        val recovered = store.inspectRecovery("v2-job")
        assertEquals(binding.fields(), recovered.job.browserState!!.binding)
        assertEquals(BootstrapFiles.digest(envelope.toByteArray()), recovered.job.browserState!!.sha256)
        store.verifyRecoveryFiles(recovered)
        val adapter = BootstrapImportAdapter(context); val prepared = adapter.prepare("v2-job")
        rejects { adapter.stageBrowserState("v2-job", prepared.attemptId, binding.copy(user = "bob")) }
        val staged = adapter.stageBrowserState("v2-job", prepared.attemptId, binding)
        val firstHost = BootstrapBrowserStateHost.resolve(context, "computer_bootstrap", prepared.dataDirectory, staged)
        val restartedHost = BootstrapBrowserStateHost.resolve(context, "computer_bootstrap", prepared.dataDirectory)
        assertEquals(firstHost.toString(), restartedHost.toString())
        assertEquals("alice", restartedHost!!.getString("user"))
        assertNull(BootstrapBrowserStateHost.resolve(context, "github", prepared.dataDirectory))
        rejects { BootstrapBrowserStateHost.resolve(context, "github", prepared.dataDirectory, staged) }
        assertEquals(envelope, File(staged, "sidecar.json").readText())
        assertEquals(envelope, File(prepared.sourceDirectory, BootstrapBrowserState.PATH).readText())
        assertEquals("snapshot", org.json.JSONObject(File(staged, "receipt.json").readText()).getString("snapshot_id"))
        rejects { adapter.stageBrowserState("v2-job", prepared.attemptId, binding) }
        File(prepared.sourceDirectory, BootstrapBrowserState.PATH).appendText(" ")
        rejects { adapter.stageBrowserState("v2-job", prepared.attemptId, binding) }
    }
    @Test fun preservesDependenciesEmptyDirectoriesAndReopensWithExactVerification() {
        complete(); store.close(); store = InstanceBootstrapStore(context)
        val descriptor = store.verifiedDescriptor("v2-job")
        assertEquals(2, descriptor.version); assertEquals(payloads.size.toLong(), descriptor.files); assertEquals(dirs.size.toLong(), descriptor.directories)
        val adapter = BootstrapImportAdapter(context)
        val imported = adapter.prepare("v2-job")
        payloads.forEach { (path, text) -> assertEquals(text, File(imported.sourceDirectory, path).readText()) }
        dirs.forEach { assertTrue(File(imported.sourceDirectory, it).isDirectory) }
        assertTrue(File(imported.dataDirectory, "empty").isDirectory)
        adapter.reopen("v2-job", imported.attemptId, true)
        File(imported.sourceDirectory, "node_modules/pkg/index.js").writeText("tampered")
        rejects { adapter.reopen("v2-job", imported.attemptId, true) }
    }
    @Test fun additionalAndMissingDirectoriesAreNotSilentlyIgnored() {
        complete(); val target = store.materializeVerified("v2-job", File(context.filesDir, "target"))
        File(target, "unlisted-empty").mkdir()
        rejects { store.verifyMaterialized("v2-job", target, true) }
        File(target, "unlisted-empty").delete(); File(target, "empty").delete()
        rejects { store.verifyMaterialized("v2-job", target, true) }
    }
    @Test fun missingExplicitParentRejectsWholePage() {
        val items = listOf(entries.first { it.path == ".git/HEAD" }.copy(id = 0))
        prepare(items); rejects { store.page("v2-job", 0, items, false) }
        assertFalse(store.job("v2-job")!!.sealed); assertNull(store.entry("v2-job", 0))
    }
    @Test fun recoveryVerifiesFileBlobsButDoesNotRequireDirectoryBlobs() {
        complete(); val record = store.inspectRecovery("v2-job")
        assertEquals(dirs.size.toLong(), record.job.directories)
        store.verifyRecoveryFiles(record)
        assertTrue(store.authorized("v2-job", record.job.completionAttempt))
    }
    @Test fun wrongPolicyAndUnknownVersionCannotCreateJob() {
        val base = BootstrapProtocol.Scope("peer", "bad", "mapping", "root", "", setOf("source"), 1000, 1000, 1)
        rejects { store.create(base.copy(version = 2, treePolicy = "unknown")) }
        rejects { store.create(base.copy(version = 3)) }
        assertNull(store.job("bad"))
    }
    @Test fun genuineSchemaTwoPermitSurvivesMigrationWithoutNewAuthorization() {
        val entry = BootstrapProtocol.Entry(0, "server.js", "source", "legacy-object", 6, BootstrapFiles.digest("server".toByteArray()))
        store.create(BootstrapProtocol.Scope("peer", "old", "mapping", "root", "", setOf("source"), 1000, 1000, 1))
        store.ready("old", "snapshot", 1, 6, BootstrapFiles.digest((entry.canonical() + "\n").toByteArray()))
        store.page("old", 0, listOf(entry), false)
        store.content("old", 0).writeText("server"); store.markVerified("old", 0)
        val before = store.job("old")!!; val token = UUID.randomUUID().toString()
        store.finish("old", token); store.authorize("old", before, token); store.close()
        val columns = "id,scope,snapshot,state,files,bytes,index_digest,next_page,received_files,received_bytes,sealed,completion_attempt"
        SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path, null, SQLiteDatabase.OPEN_READWRITE).use { db ->
            db.execSQL("CREATE TABLE jobs_v2 (id TEXT PRIMARY KEY, scope TEXT NOT NULL, snapshot TEXT NOT NULL DEFAULT '', state TEXT NOT NULL, files INTEGER NOT NULL DEFAULT 0, bytes INTEGER NOT NULL DEFAULT 0, index_digest TEXT NOT NULL DEFAULT '', next_page INTEGER NOT NULL DEFAULT 0, received_files INTEGER NOT NULL DEFAULT 0, received_bytes INTEGER NOT NULL DEFAULT 0, sealed INTEGER NOT NULL DEFAULT 0, completion_attempt TEXT NOT NULL DEFAULT '')")
            db.execSQL("INSERT INTO jobs_v2 ($columns) SELECT $columns FROM jobs")
            db.execSQL("DROP TABLE jobs"); db.execSQL("ALTER TABLE jobs_v2 RENAME TO jobs"); db.version = 2
        }
        store = InstanceBootstrapStore(context)
        val legacy = store.inspectRecovery("old")
        assertTrue(legacy.permitted); store.verifyRecoveryFiles(legacy)
        assertEquals(1L, store.job("old")!!.entries)
        assertTrue(store.authorized("old", token))
        assertEquals(token, store.inspectRecovery("old").job.completionAttempt)
    }

    @Test fun receiverNegotiatesV2AndNeverRequestsDirectoryPayloads() {
        val sent = java.util.concurrent.LinkedBlockingQueue<org.json.JSONObject>()
        val transport = object : InstanceBootstrapReceiver.Transport {
            override val peerId = "peer"
            override fun sendControl(type: Int, taskId: String, extra: org.json.JSONObject) { sent.put(extra.getJSONObject("bootstrap")) }
        }
        val receiver = InstanceBootstrapReceiver(context.filesDir, BootstrapReceiveDatabase(store), setOf(BootstrapProtocol.CAPABILITY_V2)) { true }
        fun take(op: String): org.json.JSONObject {
            val message = sent.poll(10, java.util.concurrent.TimeUnit.SECONDS) ?: error("No $op; ${receiver.stateFlow.value}")
            assertEquals(op, message.getString("op")); assertEquals(2, BootstrapProtocol.wireVersion(message)); return message
        }
        try {
            val token = receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY_V2))
            assertTrue(receiver.awaitIdle())
            val id = receiver.start("mapping", "root", "", setOf("source", "user_data"), 1, true, 2)
            take("prepare")
            val summary = org.json.JSONObject().put("scope_digest", store.job(id)!!.scope.digest())
                .put("index_digest", BootstrapFiles.digest(entries.joinToString("") { it.canonical(2) + "\n" }.toByteArray()))
                .put("total_entries", entries.size.toString()).put("total_files", payloads.size.toString())
                .put("total_directories", dirs.size.toString()).put("total_bytes", entries.sumOf { it.size }.toString())
            fun message(op: String, extra: org.json.JSONObject) = org.json.JSONObject().put("task_id", id).put("bootstrap",
                org.json.JSONObject().put("version", 2).put("tree_policy", BootstrapProtocol.TREE_POLICY_V2).put("op", op)
                    .put("job_id", id).put("mapping_id", "mapping").put("root_id", "root").put("snapshot_id", "snapshot")
                    .also { b -> extra.keys().forEach { b.put(it, extra.get(it)) } })
            receiver.onControl(token, 13, message("ready", summary)); take("page_request")
            receiver.onControl(token, 7, message("page", org.json.JSONObject().put("sequence", "0").put("more", false)
                .put("entries", org.json.JSONArray(entries.map { it.json(2) }))))
            entries.filter { it.kind == "file" }.forEach { entry ->
                val request = take("file_request")
                assertEquals(entry, BootstrapProtocol.entry(request.getJSONObject("entry"), 2))
                val stream = request.getInt("stream_id")
                receiver.onChunk(token, stream, 0, payloads.getValue(entry.path).toByteArray()); take("file_ack")
                receiver.onControl(token, 10, message("file_end", org.json.JSONObject().put("entry", entry.json(2)).put("stream_id", stream)))
                take("file_verified")
            }
            val finish = take("finish")
            assertEquals(entries.size.toLong(), BootstrapProtocol.decimal(finish, "total_entries"))
            receiver.onControl(token, 13, message("complete", summary)); assertTrue(receiver.awaitIdle())
            assertEquals("ready_for_import", receiver.stateFlow.value.phase)
            assertEquals(payloads.size.toLong(), receiver.stateFlow.value.verifiedFiles)
            assertEquals(dirs.size.toLong(), store.verifiedDescriptor(id).directories)
        } finally { receiver.shutdown(); assertTrue(receiver.awaitStopped()) }
    }

    @Test fun receiverRejectsV2WithoutExplicitLocalCapability() {
        val receiver = InstanceBootstrapReceiver(context.filesDir, BootstrapReceiveDatabase(store)) { true }
        try {
            val transport = object : InstanceBootstrapReceiver.Transport {
                override val peerId = "peer"
                override fun sendControl(type: Int, taskId: String, extra: org.json.JSONObject) { error("Unnegotiated message sent") }
            }
            receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY, BootstrapProtocol.CAPABILITY_V2)); assertTrue(receiver.awaitIdle())
            receiver.start("mapping", "root", "", setOf("source"), 1, true, 2); assertTrue(receiver.awaitIdle())
            assertEquals("failed", receiver.stateFlow.value.phase)
            assertTrue(store.recentJobs().isEmpty())
        } finally { receiver.shutdown(); assertTrue(receiver.awaitStopped()) }
    }

}
