package stsync.android

import android.content.ContextWrapper
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.SQLiteMode
import java.io.File
import java.nio.file.Files
import java.util.UUID
import java.util.concurrent.atomic.AtomicInteger

/** Real Receiver, recovery coordinator, native SQLite, and private files. No device/process-death claim. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class BootstrapCandidateRecoveryTest {
    private class Fixture(permitted: Boolean = false, jobId: String = "original-job") : AutoCloseable {
        val root = Files.createTempDirectory("stsync-candidate-recovery-").toFile()
        val context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
            override fun getFilesDir() = File(root, "files").apply { mkdirs() }
            override fun getDatabasePath(name: String) = File(root, "databases/$name").apply { parentFile!!.mkdirs() }
            override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?) =
                SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name), factory)
            override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?, errorHandler: DatabaseErrorHandler?) =
                SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).path, factory, errorHandler)
        }
        val id = jobId
        val originalAttempt = "00000000-0000-4000-8000-000000000091"
        val payloads = listOf("{\"name\":\"candidate\"}".toByteArray(), ByteArray(320 * 1024 + 3) { (it % 251).toByte() })
        val entries = payloads.mapIndexed { index, bytes -> BootstrapProtocol.Entry(index.toLong(),
            if (index == 0) "data/card.json" else "server.js", if (index == 0) "user_data" else "source",
            "object-$index", bytes.size.toLong(), BootstrapFiles.digest(bytes)) }
        val scope = BootstrapProtocol.Scope("peer", id, "mapping", "root", "instance", setOf("source", "user_data"),
            8L * 1024 * 1024, 4L * 1024 * 1024, 1)
        val index = BootstrapFiles.digest(entries.joinToString("") { it.canonical() + "\n" }.toByteArray())
        private val old = mapOf("existing-source/server.js" to "original source", "existing-data/card.json" to "original data",
            "active-target.json" to "original active identity")
        val expected: InstanceBootstrapStore.RecoveryRecord
        val factories = AtomicInteger()
        val inspections = AtomicInteger()
        val verifications = AtomicInteger()
        val authorizations = AtomicInteger()
        val recoveryCloses = AtomicInteger()
        val normalCloses = AtomicInteger()
        val normalLookups = AtomicInteger()
        val recoveryInstances = mutableListOf<InstanceBootstrapStore>()
        private val receivers = mutableListOf<InstanceBootstrapReceiver>()
        private val barriers = mutableListOf<AuthorityRendezvous>()
        @Volatile var enabled = true
        @Volatile var failNormalClose = false
        @Volatile var failRecoveryClose = false
        @Volatile var loseAuthorizeReturn = false
        @Volatile var loseReadbackReturn = false
        @Volatile var beforeNormalClose: (() -> Unit)? = null
        @Volatile var beforeVerify: ((Int) -> Unit)? = null
        @Volatile var duringVerify: ((Int, Int) -> Unit)? = null
        @Volatile var afterVerify: ((Int) -> Unit)? = null
        @Volatile var afterAuthorize: (() -> Unit)? = null
        @Volatile var afterInspect: ((Int) -> Unit)? = null
        var transport = AuthorityTransport()
        lateinit var token: BootstrapAuthority.Connection
        val receiver: InstanceBootstrapReceiver
        init {
            assertFalse("Production recovery must remain disabled", BootstrapProtocol.RELEASE_ENABLED)
            old.forEach { (path, value) -> File(context.filesDir, path).apply { parentFile!!.mkdirs(); writeText(value) } }
            expected = InstanceBootstrapStore(context).use { seed ->
                seed.create(scope); seed.ready(id, "snapshot", entries.size.toLong(), entries.sumOf { it.size }, index)
                seed.page(id, 0, entries, false)
                entries.forEachIndexed { index, entry -> seed.content(id, entry.id).writeBytes(payloads[index]); seed.markVerified(id, entry.id) }
                val job = requireNotNull(seed.job(id))
                seed.finish(id, originalAttempt)
                if (permitted) seed.authorize(id, job, originalAttempt)
                seed.inspectRecovery(id)
            }
            receiver = newReceiver()
            connect(); idle()
        }
        fun newReceiver(): InstanceBootstrapReceiver {
            val normal = BootstrapReceiveDatabase(InstanceBootstrapStore(context))
            val observed = object : BootstrapReceiveStore by normal {
                override fun job(id: String): InstanceBootstrapStore.Job? { normalLookups.incrementAndGet(); return normal.job(id) }
                override fun create(scope: BootstrapProtocol.Scope) { normalLookups.incrementAndGet(); normal.create(scope) }
                override fun close() {
                    assertEquals("Normal Store closes on its owning worker", "stsync-bootstrap", Thread.currentThread().name)
                    beforeNormalClose?.invoke()
                    normal.close(); normalCloses.incrementAndGet()
                    if (failNormalClose) throw IllegalStateException("Lost normal close result")
                }
            }
            return InstanceBootstrapReceiver(context, observed, {
                assertTrue("A new recovery Store must follow old Store close", normalCloses.get() > 0)
                factories.incrementAndGet()
                val real = InstanceBootstrapStore(context)
                synchronized(recoveryInstances) { assertFalse(recoveryInstances.any { it === real }); recoveryInstances.add(real) }
                val database = BootstrapRecoveryDatabase(real)
                object : BootstrapRecoveryStore by database {
                    override fun inspect(id: String): InstanceBootstrapStore.RecoveryRecord {
                        val result = database.inspect(id)
                        val count = inspections.incrementAndGet()
                        afterInspect?.invoke(count)
                        if (loseReadbackReturn && count > 1) throw IllegalStateException("Lost independent read result")
                        return result
                    }
                    override fun verify(expected: InstanceBootstrapStore.RecoveryRecord, check: () -> Unit) {
                        val count = verifications.incrementAndGet()
                        beforeVerify?.invoke(count)
                        var checks = 0
                        database.verify(expected) { duringVerify?.invoke(count, ++checks); check() }
                        afterVerify?.invoke(count)
                    }
                    override fun authorize(expected: InstanceBootstrapStore.RecoveryRecord) {
                        authorizations.incrementAndGet()
                        assertEquals(originalAttempt, expected.job.completionAttempt)
                        database.authorize(expected)
                        afterAuthorize?.invoke()
                        if (loseAuthorizeReturn) throw IllegalStateException("Lost successful T2 return")
                    }
                    override fun close() {
                        database.close(); recoveryCloses.incrementAndGet()
                        if (failRecoveryClose) throw IllegalStateException("Lost recovery close result")
                    }
                }
            }, { enabled }).also { receivers.add(it) }
        }
        fun connect(peer: String = "peer") {
            transport = AuthorityTransport(peer)
            token = receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY))
        }
        fun idle(target: InstanceBootstrapReceiver = receiver) = assertTrue("Worker did not consume barrier: ${target.stateFlow.value}", target.awaitIdle())
        fun phase(value: String) { idle(); assertEquals(value, receiver.stateFlow.value.phase) }
        fun start(record: InstanceBootstrapStore.RecoveryRecord = expected, confirmed: Boolean = true) {
            receiver.recoverCandidate(record, confirmed); idle()
        }
        fun resumeSent() {
            val sent = transport.take("resume")
            assertEquals(11, sent.type); assertEquals(id, sent.job)
            assertEquals("snapshot", sent.bootstrap.getString("snapshot_id"))
            assertEquals(scope.sourceRelative, sent.bootstrap.getString("source_relative"))
            assertEquals(scope.maxBytes.toString(), sent.bootstrap.getString("max_bytes"))
        }
        fun message(op: String = "ready"): JSONObject = JSONObject().put("task_id", id).put("bootstrap", JSONObject()
            .put("version", 1).put("op", op).put("job_id", id).put("mapping_id", scope.mapping).put("root_id", scope.root)
            .put("snapshot_id", "snapshot").put("scope_digest", scope.digest()).put("index_digest", index)
            .put("total_files", entries.size.toString()).put("total_bytes", entries.sumOf { it.size }.toString()))
        fun receipt(op: String, type: Int = 13, body: JSONObject = message(op)) = receiver.onControl(token, type, body)
        fun ready() { receipt("ready"); idle(); assertEquals(12, transport.take("finish").type) }
        fun complete() { receipt("complete"); idle() }
        fun barrier() = AuthorityRendezvous().also { barriers.add(it) }
        fun revoke(kind: AuthorityRevocation) = when (kind) {
            AuthorityRevocation.CANCEL -> receiver.cancel()
            AuthorityRevocation.DETACH -> receiver.detach(token)
            AuthorityRevocation.CAPABILITY_LOSS -> receiver.updateCapabilities(token, emptySet())
            AuthorityRevocation.REPLACE -> connect()
        }
        fun blob(index: Int = 0) = File(context.filesDir, "instance-bootstrap/${BootstrapFiles.isolatedJobName(scope.peer, id)}/$index.blob")
        fun mutate(action: (SQLiteDatabase) -> Unit) = SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path,
            null, SQLiteDatabase.OPEN_READWRITE).use(action)
        fun rows(): List<String> = SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path,
            null, SQLiteDatabase.OPEN_READONLY).use { database ->
            listOf("jobs", "entries", "paths", "pages", "completion_permits").flatMap { table ->
                database.rawQuery("SELECT * FROM $table ORDER BY 1,2", null).use { cursor ->
                    val rows = mutableListOf<String>()
                    while (cursor.moveToNext()) rows.add(table + ":" + (0 until cursor.columnCount).joinToString("|") {
                        if (cursor.isNull(it)) "<null>" else cursor.getString(it)
                    })
                    rows
                }
            }
        }
        fun permitCount(): Long = SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path,
            null, SQLiteDatabase.OPEN_READONLY).use { db -> db.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(id)).use {
                assertTrue(it.moveToFirst()); it.getLong(0)
            } }
        fun inspect() = InstanceBootstrapStore(context).use { it.inspectRecovery(id) }
        fun assertCandidate() {
            assertEquals(expected, inspect()); assertFalse(inspect().permitted)
            assertEquals(originalAttempt, inspect().job.completionAttempt); assertEquals(0L, permitCount())
            payloads.forEachIndexed { index, bytes -> assertArrayEquals(bytes, blob(index).readBytes()) }
            assertOldUnchanged()
        }
        fun assertExportDenied() = InstanceBootstrapStore(context).use { fresh ->
            val source = File(context.filesDir, "rejected-source-${UUID.randomUUID()}")
            val data = File(context.filesDir, "rejected-data-${UUID.randomUUID()}")
            assertTrue(runCatching { fresh.verifiedDescriptor(id) }.isFailure)
            assertTrue(runCatching { fresh.materializeVerified(id, source) }.isFailure)
            assertTrue(runCatching { fresh.materializeData(id, data) }.isFailure)
            assertFalse(source.exists()); assertFalse(data.exists())
        }
        fun assertSuccess() {
            phase("ready_for_import"); assertFalse(receiver.isActive())
            val result = inspect(); assertTrue(result.permitted)
            assertEquals(expected.job.copy(state = "ready_for_import"), result.job)
            assertEquals(originalAttempt, result.job.completionAttempt); assertEquals(1L, permitCount())
            assertOldUnchanged()
        }
        private fun assertOldUnchanged() = old.forEach { (path, value) -> assertEquals(value, File(context.filesDir, path).readText()) }
        override fun close() {
            barriers.forEach { it.release() }
            receivers.forEach { it.shutdown(); assertTrue("Worker did not terminate", it.awaitStopped()) }
            assertOldUnchanged(); root.deleteRecursively()
        }
    }

    @Test fun originalCandidateAndAttemptRecoverWithTwoRealHashPassesAndOnePermit() {
        Fixture().use { f ->
            f.start(); f.resumeSent(); f.assertCandidate()
            f.ready(); assertEquals(1, f.verifications.get()); assertEquals(0, f.authorizations.get()); f.assertCandidate()
            f.complete(); f.assertSuccess()
            assertEquals(2, f.verifications.get()); assertEquals(1, f.authorizations.get()); assertEquals(2, f.inspections.get())
            assertEquals(1, f.factories.get()); assertEquals(1, f.normalCloses.get()); assertEquals(1, f.recoveryCloses.get())
            assertEquals(0, f.normalLookups.get())
            InstanceBootstrapStore(f.context).use { store ->
                val exported = store.materializeVerified(f.id, File(f.context.filesDir, "recovered-export"))
                store.verifyMaterialized(f.id, exported)
                f.entries.forEachIndexed { index, entry -> assertArrayEquals(f.payloads[index], File(exported, entry.path).readBytes()) }
            }
        }
    }

    @Test fun existingPermitIsObservedWithoutResumeFinishOrSecondAuthorization() {
        Fixture(permitted = true).use { f ->
            val before = f.rows(); f.start(); f.assertSuccess()
            assertTrue(f.transport.sent.isEmpty()); assertEquals(0, f.authorizations.get()); assertEquals(1, f.verifications.get())
            assertEquals(before, f.rows()); assertEquals(1, f.factories.get())
        }
    }

    @Test fun closedGateAndMissingScopeConfirmationRejectBeforeAnyStoreLookup() {
        for (gate in listOf(false, true)) Fixture().use { f ->
            val before = f.rows(); f.enabled = gate; f.start(confirmed = !gate)
            assertFalse(f.receiver.isActive()); assertEquals(0, f.factories.get()); assertEquals(0, f.inspections.get())
            assertEquals(0, f.normalLookups.get()); assertEquals(0, f.normalCloses.get())
            assertTrue(f.transport.sent.isEmpty()); assertEquals(before, f.rows()); f.assertCandidate()
        }
    }

    @Test fun wrongAuthenticatedPeerRejectsBeforeRetiringOrOpeningStores() {
        Fixture().use { f ->
            f.connect("wrong-peer"); f.idle(); f.start()
            assertFalse(f.receiver.isActive()); assertEquals(0, f.factories.get()); assertEquals(0, f.normalCloses.get())
            assertEquals(0, f.normalLookups.get()); assertTrue(f.transport.sent.isEmpty()); f.assertCandidate()
        }
    }

    @Test fun selectedScopeSnapshotIndexTotalsOrAttemptCannotSelectAnotherCandidate() {
        Fixture().use { f ->
            val job = f.expected.job
            val alternatives = listOf(job.copy(scope = job.scope.copy(root = "other-root")),
                job.copy(scope = job.scope.copy(sourceRelative = "other-source")), job.copy(snapshot = "other-snapshot"),
                job.copy(indexDigest = "0".repeat(64)), job.copy(files = job.files + 1), job.copy(bytes = job.bytes + 1),
                job.copy(completionAttempt = "00000000-0000-4000-8000-000000000092"))
            alternatives.forEach { altered ->
                f.connect(); f.idle(); val before = f.rows()
                f.start(InstanceBootstrapStore.RecoveryRecord(altered, false)); f.phase("recovery_refused")
                assertEquals(before, f.rows()); assertTrue(f.transport.sent.isEmpty()); f.assertCandidate()
            }
            assertEquals(alternatives.size, f.factories.get()); assertEquals(0, f.authorizations.get())
        }
    }

    @Test fun malformedReadyAndCompleteReceiptsNeverMutateCandidateOrExistingInstance() {
        val mutations: List<Pair<String, (JSONObject) -> Unit>> = listOf(
            "task" to { it.put("task_id", "wrong-job"); Unit },
            "job" to { it.getJSONObject("bootstrap").put("job_id", "wrong-job"); Unit },
            "mapping" to { it.getJSONObject("bootstrap").put("mapping_id", "wrong-mapping"); Unit },
            "root" to { it.getJSONObject("bootstrap").put("root_id", "wrong-root"); Unit },
            "snapshot" to { it.getJSONObject("bootstrap").put("snapshot_id", "wrong-snapshot"); Unit },
            "scope" to { it.getJSONObject("bootstrap").put("scope_digest", "0".repeat(64)); Unit },
            "index" to { it.getJSONObject("bootstrap").put("index_digest", "0".repeat(64)); Unit },
            "files" to { it.getJSONObject("bootstrap").put("total_files", "3"); Unit },
            "bytes" to { it.getJSONObject("bootstrap").put("total_bytes", "1"); Unit },
            "numeric-total" to { it.getJSONObject("bootstrap").put("total_files", 2); Unit },
            "version-type" to { it.getJSONObject("bootstrap").put("version", "1"); Unit },
            "version" to { it.getJSONObject("bootstrap").put("version", 2); Unit },
            "operation" to { it.getJSONObject("bootstrap").put("op", "page"); Unit })
        for (stage in listOf("ready", "complete")) for ((name, mutate) in mutations) Fixture().use { f ->
            f.start(); f.resumeSent(); if (stage == "complete") f.ready()
            val before = f.rows(); val body = f.message(stage); mutate(body)
            f.receipt(stage, body = body); f.phase("recovery_refused")
            assertEquals("$stage/$name", before, f.rows()); assertEquals(0, f.authorizations.get())
            assertTrue(f.transport.sent.isEmpty()); f.assertCandidate()
        }
    }

    @Test fun numericTaskAndJobFieldsCannotCoerceToOtherwiseMatchingStringBindings() {
        for (stage in listOf("ready", "complete")) for (field in listOf("task_id", "job_id")) Fixture(jobId = "123").use { f ->
            f.start(); f.resumeSent(); if (stage == "complete") f.ready()
            val before = f.rows()
            val body = f.message(stage)
            if (field == "task_id") body.put(field, 123) else body.getJSONObject("bootstrap").put(field, 123)
            f.receipt(stage, body = body); f.phase("recovery_refused")
            assertEquals("$stage/$field must remain a string", before, f.rows())
            assertEquals(0, f.authorizations.get()); assertTrue(f.transport.sent.isEmpty()); f.assertCandidate()
        }
    }

    @Test fun wrongFrameTypeRemoteFailureOutOfOrderAndDuplicateReadyFailClosed() {
        for (stage in listOf("ready", "complete")) for (type in listOf(7, 11, 12, 14, 15)) Fixture().use { f ->
            f.start(); f.resumeSent(); if (stage == "complete") f.ready()
            f.receipt(stage, type); f.phase("recovery_refused"); f.assertCandidate(); assertEquals(0, f.authorizations.get())
        }
        for (duplicate in listOf(false, true)) Fixture().use { f ->
            f.start(); f.resumeSent(); if (duplicate) f.ready()
            f.receipt(if (duplicate) "ready" else "complete"); f.phase("recovery_refused"); f.assertCandidate()
            assertEquals(0, f.authorizations.get())
        }
    }

    @Test fun duplicateCompletionAfterTerminalSuccessCannotPublishAgain() {
        Fixture().use { f ->
            f.start(); f.resumeSent(); f.ready(); f.complete(); f.assertSuccess()
            val before = f.rows(); val state = f.receiver.stateFlow.value
            f.receipt("complete"); f.idle(); assertEquals(before, f.rows()); assertEquals(state, f.receiver.stateFlow.value)
            assertEquals(1, f.authorizations.get()); assertEquals(1L, f.permitCount()); assertTrue(f.transport.sent.isEmpty())
        }
    }

    @Test fun missingTruncatedAndSameLengthTamperedBlobRefuseWithoutRepair() {
        for (damage in listOf("missing", "truncated", "changed")) Fixture().use { f ->
            when (damage) {
                "missing" -> assertTrue(f.blob().delete())
                "truncated" -> f.blob().writeBytes(byteArrayOf(1))
                else -> f.blob().writeBytes(ByteArray(f.payloads[0].size) { 42 })
            }
            val before = f.rows(); val changed = f.blob().takeIf { it.exists() }?.readBytes()
            f.start(); f.resumeSent(); f.receipt("ready"); f.phase("recovery_refused")
            assertEquals(before, f.rows()); assertEquals(0L, f.permitCount()); assertEquals(0, f.authorizations.get())
            if (changed == null) assertFalse(f.blob().exists()) else assertArrayEquals(changed, f.blob().readBytes())
            f.assertExportDenied()
        }
    }

    @Test fun malformedMetadataPageAndPathsArePreservedRatherThanRepaired() {
        val statements = listOf("UPDATE jobs SET received_bytes=received_bytes+1", "UPDATE jobs SET sealed=0",
            "UPDATE entries SET verified=0 WHERE ordinal=0", "DELETE FROM pages", "DELETE FROM paths",
            "UPDATE jobs SET completion_attempt='invalid'", "UPDATE jobs SET index_digest='invalid'")
        for (statement in statements) Fixture().use { f ->
            f.mutate { it.execSQL(statement) }; val before = f.rows()
            f.start(); f.phase("recovery_refused")
            assertEquals(before, f.rows()); assertEquals(0, f.authorizations.get()); assertTrue(f.transport.sent.isEmpty())
            assertEquals(0L, f.permitCount()); f.assertExportDenied()
        }
    }

    @Test fun readyHashDoesNotAuthorizeBlobTamperedBeforeComplete() {
        Fixture().use { f ->
            f.start(); f.resumeSent(); f.ready()
            val changed = ByteArray(f.payloads[1].size) { 43 }; f.blob(1).writeBytes(changed)
            val before = f.rows(); f.complete(); f.phase("recovery_refused")
            assertEquals(before, f.rows()); assertEquals(2, f.verifications.get()); assertEquals(0, f.authorizations.get())
            assertArrayEquals(changed, f.blob(1).readBytes()); f.assertExportDenied()
        }
    }

    private fun invalidationBeforePublication(point: String) {
        for (kind in AuthorityRevocation.values()) Fixture().use { f ->
            f.start(); f.resumeSent(); val barrier = f.barrier()
            when (point) {
                "before-hash" -> f.beforeVerify = { if (it == 1) barrier.hold() }
                "during-hash" -> f.duringVerify = { pass, check -> if (pass == 1 && check == 5) barrier.hold() }
                "after-ready-hash" -> f.afterVerify = { if (it == 1) barrier.hold() }
                "before-T2" -> { f.ready(); f.afterVerify = { if (it == 2) barrier.hold() } }
            }
            f.receipt(if (point == "before-T2") "complete" else "ready")
            barrier.awaitEntered(); f.revoke(kind); barrier.release(); f.phase("recovery_refused")
            assertEquals("$point/$kind", 0, f.authorizations.get()); f.assertCandidate(); f.assertExportDenied()
        }
    }
    @Test fun cancellationDisconnectionCapabilityLossAndGenerationChangeBeforeHashRefuse() = invalidationBeforePublication("before-hash")
    @Test fun cancellationDisconnectionCapabilityLossAndGenerationChangeDuringHashRefuse() = invalidationBeforePublication("during-hash")
    @Test fun cancellationDisconnectionCapabilityLossAndGenerationChangeAfterReadyHashRefuse() = invalidationBeforePublication("after-ready-hash")
    @Test fun cancellationDisconnectionCapabilityLossAndGenerationChangeBeforeT2Refuse() = invalidationBeforePublication("before-T2")

    private fun invalidationAfterPublication(readback: Boolean) {
        for (kind in AuthorityRevocation.values()) Fixture().use { f ->
            f.start(); f.resumeSent(); f.ready(); val barrier = f.barrier()
            if (readback) f.afterInspect = { if (it == 2) barrier.hold() } else f.afterAuthorize = { barrier.hold() }
            f.receipt("complete"); barrier.awaitEntered()
            assertTrue(f.inspect().permitted); assertEquals(1L, f.permitCount())
            val contender = AuthorityCall { f.revoke(kind) }
            try { barrier.assertMonitorBlocks(contender.thread); contender.assertPending() } finally { barrier.release() }
            contender.await(); f.assertSuccess(); assertEquals(1, f.authorizations.get())
            assertFalse(f.receiver.stateFlow.value.detail.contains("取消"))
        }
    }
    @Test fun committedT2FencesEveryLocalInvalidationAndCannotBeReportedCancelled() = invalidationAfterPublication(false)
    @Test fun independentReadbackRemainsWithinSameT2AuthorityFence() = invalidationAfterPublication(true)

    @Test fun genuineT2TriggerRollbackLeavesOriginalCandidateWithoutPermit() {
        Fixture().use { f ->
            f.mutate { it.execSQL("CREATE TRIGGER reject_recovery_permit BEFORE INSERT ON completion_permits BEGIN SELECT RAISE(ABORT, 'fixture rollback'); END") }
            val before = f.rows(); f.start(); f.resumeSent(); f.ready(); f.complete()
            f.phase("permission_unknown"); assertEquals(1, f.authorizations.get()); assertEquals(before, f.rows())
            f.assertCandidate(); f.assertExportDenied()
        }
    }

    @Test fun thrownReturnAfterRealT2CommitUsesIndependentReadRatherThanRetrying() {
        Fixture().use { f ->
            f.loseAuthorizeReturn = true; f.start(); f.resumeSent(); f.ready(); f.complete(); f.assertSuccess()
            assertEquals(1, f.authorizations.get()); assertEquals(2, f.inspections.get()); assertEquals(1L, f.permitCount())
        }
    }

    @Test fun lostIndependentReadResultReportsUnknownEvenWhenRealPermitCommitted() {
        Fixture().use { f ->
            f.loseReadbackReturn = true; f.start(); f.resumeSent(); f.ready(); f.complete(); f.phase("permission_unknown")
            assertTrue(f.inspect().permitted); assertEquals(1L, f.permitCount()); assertEquals(1, f.authorizations.get())
            assertFalse(f.receiver.isActive()); assertFalse(f.receiver.stateFlow.value.detail.contains("已取消"))
        }
    }

    @Test fun uncertainRecoveryCloseRetainsLeaseAndBlocksOtherReceiverEvenAfterShutdown() {
        Fixture().use { f ->
            f.failRecoveryClose = true; f.start(); f.resumeSent(); f.ready(); f.complete(); f.phase("permission_unknown")
            assertTrue(f.inspect().permitted); assertEquals(1L, f.permitCount())
            f.receiver.shutdown(); assertTrue(f.receiver.awaitStopped()); f.failRecoveryClose = false
            val second = f.newReceiver(); val transport = AuthorityTransport()
            second.attach(transport, setOf(BootstrapProtocol.CAPABILITY)); f.idle(second)
            second.recoverCandidate(f.inspect(), true); f.idle(second)
            assertEquals("recovery_refused", second.stateFlow.value.phase); assertEquals(1, f.factories.get())
            assertTrue(transport.sent.isEmpty()); assertEquals(1L, f.permitCount())
        }
    }

    @Test fun failedNormalStoreCloseBlocksRecoveryFactoryAndPermanentlyRetiresNormalEntryPoints() {
        Fixture().use { f ->
            f.failNormalClose = true; f.start(); f.phase("permission_unknown")
            assertEquals(0, f.factories.get()); assertEquals(0, f.inspections.get()); assertEquals(0, f.normalLookups.get())
            f.connect(); f.idle(); f.receiver.start("mapping", "root", "instance", setOf("source"), 1, true)
            f.receiver.resume(f.id); f.idle(); assertEquals(0, f.normalLookups.get()); f.assertCandidate()
            f.start(); assertEquals(0, f.factories.get()); assertTrue(f.transport.sent.isEmpty())
            val before = f.rows()
            // Only the original close result is uncertain. A competing receiver's
            // real close would succeed, so its refusal must come from ownership.
            f.failNormalClose = false
            fun assertCompetingReceiverCannotTakeLease() {
                val contender = f.newReceiver()
                val transport = AuthorityTransport()
                contender.attach(transport, setOf(BootstrapProtocol.CAPABILITY)); f.idle(contender)
                contender.recoverCandidate(f.expected, true); f.idle(contender)
                assertFalse(contender.isActive())
                assertEquals("Uncertain original close must block the recovery factory", 0, f.factories.get())
                assertEquals(0, f.inspections.get()); assertTrue(transport.sent.isEmpty())
                assertEquals(before, f.rows()); f.assertCandidate(); f.assertExportDenied()
                contender.shutdown(); assertTrue(contender.awaitStopped())
            }
            assertCompetingReceiverCannotTakeLease()
            f.receiver.shutdown(); assertTrue(f.receiver.awaitStopped())
            assertCompetingReceiverCannotTakeLease()
            assertEquals(before, f.rows()); f.assertCandidate()
        }
    }

    @Test fun closedNormalStoreNeverServesStartOrResumeAndEachNewSessionGetsFreshRecoveryStore() {
        Fixture().use { f ->
            f.start(); f.resumeSent(); f.receipt("complete"); f.phase("recovery_refused"); f.assertCandidate()
            f.connect(); f.idle()
            val rejectedId = f.receiver.start("mapping", "root", "instance", setOf("source"), 1, true)
            f.receiver.resume(f.id); f.idle(); assertEquals(0, f.normalLookups.get()); assertTrue(f.transport.sent.isEmpty())
            InstanceBootstrapStore(f.context).use { assertNull(it.job(rejectedId)) }
            f.start(); f.resumeSent(); f.ready(); f.complete(); f.assertSuccess()
            assertEquals(2, f.factories.get()); assertEquals(2, f.recoveryInstances.size); assertEquals(1, f.normalCloses.get())
        }
    }

    @Test fun targetLeaseIsHeldWhileOriginalNormalStoreCloseIsStillBlocked() {
        Fixture().use { f ->
            val closing = f.barrier()
            val closeEntries = AtomicInteger()
            f.beforeNormalClose = { if (closeEntries.incrementAndGet() == 1) closing.hold() }
            f.receiver.recoverCandidate(f.expected, true); closing.awaitEntered()
            assertEquals(0, f.normalCloses.get()); assertEquals(0, f.factories.get())
            val before = f.rows()
            val contender = f.newReceiver(); val transport = AuthorityTransport()
            contender.attach(transport, setOf(BootstrapProtocol.CAPABILITY)); f.idle(contender)
            contender.recoverCandidate(f.expected, true); f.idle(contender)
            assertFalse(contender.isActive()); assertTrue(transport.sent.isEmpty())
            assertEquals("A competing recovery must fail before closing its normal Store", 0, f.normalCloses.get())
            assertEquals(1, closeEntries.get()); assertEquals(0, f.factories.get()); assertEquals(0, f.inspections.get())
            assertEquals(before, f.rows()); f.assertCandidate()
            closing.release(); f.idle(); f.resumeSent(); f.ready(); f.complete(); f.assertSuccess()
            assertEquals(1, f.factories.get()); assertEquals(1, f.authorizations.get()); assertEquals(1, f.normalCloses.get())
        }
    }

    @Test fun concurrentSecondReceiverCannotStealCandidateLeaseOrInterfereWithFirstRecovery() {
        Fixture().use { f ->
            f.start(); f.resumeSent(); val before = f.rows()
            val second = f.newReceiver(); val transport = AuthorityTransport()
            second.attach(transport, setOf(BootstrapProtocol.CAPABILITY)); f.idle(second)
            second.recoverCandidate(f.expected, true); f.idle(second)
            assertEquals("recovery_refused", second.stateFlow.value.phase); assertEquals(1, f.factories.get())
            assertTrue(transport.sent.isEmpty()); assertEquals(before, f.rows()); assertTrue(f.receiver.isActive())
            f.ready(); f.complete(); f.assertSuccess()
        }
    }

    @Test fun oldSessionControlChunkCapabilityAndDetachCannotPolluteNewRecovery() {
        Fixture().use { f ->
            f.start(); f.resumeSent(); val oldToken = f.token
            f.connect(); f.idle(); f.phase("recovery_refused"); f.assertCandidate()
            f.start(); f.resumeSent(); val state = f.receiver.stateFlow.value; val before = f.rows()
            f.receiver.onControl(oldToken, 13, f.message("ready"))
            f.receiver.onControl(oldToken, 13, f.message("complete"))
            f.receiver.onChunk(oldToken, 1, 0, byteArrayOf(1, 2, 3))
            f.receiver.updateCapabilities(oldToken, emptySet()); f.receiver.detach(oldToken); f.idle()
            assertEquals(state, f.receiver.stateFlow.value); assertEquals(before, f.rows()); assertTrue(f.transport.sent.isEmpty())
            assertEquals(0, f.verifications.get()); assertEquals(0, f.authorizations.get())
            f.ready(); f.complete(); f.assertSuccess()
        }
    }

    @Test fun consumedSessionCannotRetryAndRetainedCandidateSurvivesNewStoreAndReceiverReconstruction() {
        Fixture().use { f ->
            f.start(); f.resumeSent(); f.receipt("complete"); f.phase("recovery_refused")
            val before = f.rows(); f.start(); assertEquals(1, f.factories.get()); assertTrue(f.transport.sent.isEmpty())
            f.receiver.updateCapabilities(f.token, emptySet())
            f.receiver.updateCapabilities(f.token, setOf(BootstrapProtocol.CAPABILITY)); f.idle(); f.start()
            assertEquals(1, f.factories.get()); assertEquals(before, f.rows()); f.assertCandidate(); f.assertExportDenied()
            f.receiver.shutdown(); assertTrue(f.receiver.awaitStopped())
            val rebuilt = f.newReceiver(); val transport = AuthorityTransport()
            rebuilt.attach(transport, setOf(BootstrapProtocol.CAPABILITY)); f.idle(rebuilt)
            rebuilt.resume(f.id); f.idle(rebuilt)
            assertFalse(rebuilt.isActive()); assertTrue(transport.sent.isEmpty()); assertEquals(before, f.rows())
            f.assertCandidate(); f.assertExportDenied()
        }
    }
}
