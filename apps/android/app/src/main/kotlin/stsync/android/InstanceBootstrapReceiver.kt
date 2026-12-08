package stsync.android

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.security.MessageDigest
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Semaphore
import java.util.concurrent.TimeUnit
import java.util.concurrent.ArrayBlockingQueue

// Independent receive pipeline; no NativeInbox records or all-files UI lists.
class InstanceBootstrapReceiver internal constructor(
    private val root: File,
    private val store: BootstrapReceiveStore,
    private val localCapabilities: Set<String>,
    private val enabled: () -> Boolean,
) {
    internal constructor(root: File, store: BootstrapReceiveStore, enabled: () -> Boolean) :
        this(root, store, setOf(BootstrapProtocol.CAPABILITY), enabled)
    // Only the module-internal test seam can inject a gate. All app callers keep
    // the release gate, SQLite store, and application-private files directory.
    constructor(context: Context, store: InstanceBootstrapStore = InstanceBootstrapStore(context)) :
        this(context.filesDir, BootstrapReceiveDatabase(store), BootstrapProtocol.SUPPORTED_CAPABILITIES,
            { BootstrapProtocol.ENABLED }) {
        appContext = context.applicationContext
        recoveryStores = { BootstrapRecoveryDatabase(InstanceBootstrapStore(context)) }
    }
    internal constructor(context: Context, store: BootstrapReceiveStore,
        recoveryStores: () -> BootstrapRecoveryStore, enabled: () -> Boolean) : this(context.filesDir, store, enabled) {
        this.recoveryStores = recoveryStores
    }
    interface Transport {
        val peerId: String
        fun sendControl(type: Int, taskId: String, extra: JSONObject)
    }
    data class State(val available: Boolean = false, val jobId: String = "", val phase: String = "idle",
        val totalFiles: Long = 0, val totalBytes: Long = 0, val verifiedFiles: Long = 0,
        val verifiedBytes: Long = 0, val currentPath: String = "", val detail: String = "",
        val diagnosticError: String = "", val indexedEntries: Long = 0, val totalEntries: Long = 0,
        val currentWrittenBytes: Long = 0, val bytesPerSecond: Long = 0,
        val desktopApproved: Boolean = false, val connectionUsed: Boolean = false) {
        val waitingDesktopApproval: Boolean
            get() = listOf(phase, detail, diagnosticError).any { it == "waiting_desktop_approval" }
        val waitingDesktopStop: Boolean
            get() = listOf(phase, detail, diagnosticError).any {
                it == "waiting_desktop_stop" || it == "desktop_not_stopped"
            }
    }
    private val state = MutableStateFlow(State())
    val stateFlow: StateFlow<State> = state.asStateFlow()
    private val queue = ArrayBlockingQueue<() -> Unit>(64)
    private val lifecycle = linkedMapOf<String, () -> Unit>()
    private val wakeup = Semaphore(0)
    @Volatile private var streamOwner = 0
    @Volatile private var active = false
    @Volatile private var stopped = false
    private var link: Transport? = null
    @Volatile private var peerCapabilities: Set<String> = emptySet()
    @Volatile private var selectedVersion = 1
    private fun supports(version: Int) = BootstrapProtocol.negotiated(localCapabilities, peerCapabilities, version)
    private fun anySupported() = supports(1) || supports(2)
    private val authority = BootstrapAuthority()
    private val ownedJobs = linkedMapOf<String, BootstrapJobOwnership.Lease>()
    private var normalRetired = false
    private var normalClosed = false
    private var closeUncertain = false
    private var appContext: Context? = null
    private var recoveryStores: (() -> BootstrapRecoveryStore)? = null

    private fun logBootstrap(level: AppLogLevel, message: String) {
        val ctx = appContext ?: return
        val id = jobId
        if (id.isNotBlank()) AppLogStore.record(ctx, "bootstrap:$id", level, message)
    }
    private var recovery: BootstrapRecoveryCoordinator? = null
    private var recoveryMode = false
    private var connection: BootstrapAuthority.Connection? = null
    private var attempt: BootstrapAuthority.Attempt? = null
    private var jobId = ""
    private var current: BootstrapProtocol.Entry? = null
    private var output: java.io.BufferedOutputStream? = null
    private var hasher: MessageDigest? = null
    private var written = 0L
    private var sequence = 0
    private var nextEntry = 0L
    private var pagePending = false
    private var streamCounter = 0
    private val pendingVerified = ArrayList<Long>(64)
    private var lastVerifiedFlushMs = 0L
    private var speedWindowStartMs = 0L
    private var speedWindowBytes = 0L
    private var smoothedBps = 0L
    private var lastUiUpdateMs = 0L
    private var verifiedFilesCount = 0L
    private var verifiedBytesCount = 0L

    private fun flushVerified() {
        if (pendingVerified.isEmpty() || jobId.isEmpty()) return
        store.markVerifiedBatch(jobId, pendingVerified)
        pendingVerified.clear()
        lastVerifiedFlushMs = System.currentTimeMillis()
    }

    private fun updateSpeedSample(deltaBytes: Long, nowMs: Long) {
        if (speedWindowStartMs == 0L) speedWindowStartMs = nowMs
        speedWindowBytes += deltaBytes
        val elapsed = nowMs - speedWindowStartMs
        if (elapsed >= 350L) {
            val instant = (speedWindowBytes * 1000L) / elapsed
            smoothedBps = if (smoothedBps > 0L) (instant * 65L + smoothedBps * 35L) / 100L else instant
            speedWindowStartMs = nowMs
            speedWindowBytes = 0L
        }
    }
    private val worker = Thread({
        try {
            while (!stopped) {
                try {
                    wakeup.acquire()
                    (takeLifecycle() ?: queue.poll())?.invoke()
                } catch (_: InterruptedException) { return@Thread }
                catch (error: Exception) { fail(error.message ?: "初始化接收失败") }
            }
        } finally {
            runCatching { closeOutput() }
            recovery?.let { runCatching { it.close() }.onFailure { closeUncertain = true } }
            recovery = null
            if (!normalClosed) runCatching { store.close(); normalClosed = true }.onFailure { closeUncertain = true }
            if (!closeUncertain && normalClosed) releaseOwnership()
        }
    }, "stsync-bootstrap").apply { isDaemon = true; start() }
    private fun post(action: () -> Unit) {
        while (!stopped) {
            if (queue.offer(action, 100, TimeUnit.MILLISECONDS)) { wakeup.release(); return }
        }
    }
    // Invalidation cleanup cannot be dropped by a full bounded data queue, or
    // block NativeNode from closing a socket whose writer is stalled.
    private fun postLifecycle(kind: String, action: () -> Unit) = synchronized(lifecycle) {
        if (!stopped) {
            val wasPending = lifecycle.put(kind, action) != null
            if (!wasPending) wakeup.release()
        }
    }
    private fun takeLifecycle(): (() -> Unit)? = synchronized(lifecycle) {
        lifecycle.entries.iterator().let { iterator ->
            if (!iterator.hasNext()) null else iterator.next().value.also { iterator.remove() }
        }
    }
    private fun postCommand(action: () -> Unit) {
        if (!stopped) {
            if (queue.offer(action)) wakeup.release()
            else state.value = state.value.copy(detail = "正在处理接收数据，请稍后重试")
        }
    }
    fun ownsStream(stream: Int): Boolean = stream != 0 && streamOwner == stream
    fun isActive(): Boolean = active
    internal fun attach(transport: Transport, caps: Set<String>): BootstrapAuthority.Connection = authority.change {
        peerCapabilities = caps.toSet()
        val token = authority.attach(transport.peerId, anySupported())
        postLifecycle("connection") {
            if (!authority.current(token)) return@postLifecycle
            interrupt("interrupted", "连接已变更，请核对原作业后继续")
            link = transport; connection = token
            val isAvailable = enabled() && link != null && authority.available(connection)
            val cur = state.value
            if (!active && cur.phase in setOf("failed", "interrupted", "cancelled")) {
                if (isResumableForPeer(cur, transport.peerId)) {
                    state.value = cur.copy(
                        available = isAvailable,
                        connectionUsed = false,
                        detail = "已重新连接电脑，可继续接收",
                    )
                } else {
                    state.value = State(available = isAvailable, connectionUsed = false)
                }
            } else {
                publishAvailability()
            }
        }
        token
    }
    internal fun updateCapabilities(token: BootstrapAuthority.Connection, caps: Set<String>) = authority.change {
        if (!authority.current(token)) return@change
        peerCapabilities = caps.toSet()
        if (!authority.updateCapabilities(token, if (active) supports(selectedVersion) else anySupported())) return@change
        postLifecycle("capabilities") {
            if (connection !== token || !authority.current(token)) return@postLifecycle
            if (active && attempt?.reason != null) interrupt("interrupted", "对端初始化授权或能力已失效")
            publishAvailability()
        }
    }
    // Invalidate before queued cleanup. Closing a socket alone does not fence T2.
    internal fun detach(token: BootstrapAuthority.Connection) = authority.change {
        if (!authority.detach(token)) return@change
        postLifecycle("connection") {
            if (!authority.selected(token)) return@postLifecycle
            interrupt("interrupted", "连接已断开，已校验内容保留")
            link = null; connection = null; publishAvailability()
        }
    }
    private fun publishAvailability() { state.value = state.value.copy(available = enabled() &&
        link != null && authority.available(connection), connectionUsed = authority.isUsed(connection)) }
    private fun isResumableForPeer(cur: State, peerId: String): Boolean {
        if (cur.jobId.isEmpty() || cur.verifiedBytes <= 0L) return false
        val persistedJob = try {
            store.job(cur.jobId)
        } catch (err: Exception) {
            logBootstrap(AppLogLevel.WARNING, "检查作业可续传状态失败：${err.javaClass.simpleName}: ${err.message}")
            return false
        } ?: return false
        return persistedJob.scope.peer == peerId &&
            persistedJob.completionAttempt.isEmpty() &&
            persistedJob.state !in setOf("ready_for_import", "completion_pending")
    }
    private fun checkRunning() { authority.check(attempt); require(supports(selectedVersion)) { "初始化所选版本能力已失效" } }

    // Categories/exclusions must have been explained and explicitly accepted by UI.
    // Budgets include the eventual independent import copy and leave caller's reserve.
    fun start(mappingId: String, rootId: String, sourceRelative: String, categories: Set<String>,
        reservedBytes: Long, scopeConfirmed: Boolean, version: Int = 1): String {
        val id = UUID.randomUUID().toString()
        val request = authority.request()
        postCommand {
            require(enabled()) { "大实例初始化尚未通过跨端验收" }
            require(!normalRetired && !closeUncertain) { "原接收存储已退出或关闭结果未知，请重建接收器" }
            if (active) { state.value = state.value.copy(detail = "已有初始化正在进行，请先完成或取消"); return@postCommand }
            require(scopeConfirmed) { "请先确认初始化范围及排除说明" }
            val transport = requireNotNull(link) { "请先连接电脑" }
            require(authority.available(connection))
            require(supports(version)) { "双方未协商所选初始化版本" }
            selectedVersion = version
            BootstrapProtocol.id(mappingId); BootstrapProtocol.id(rootId)
            if (sourceRelative.isNotEmpty()) { if (version == 2) BootstrapProtocol.pathV2(sourceRelative) else BootstrapProtocol.path(sourceRelative) }
            require("source" in categories && categories.all { it in BootstrapProtocol.categories })
            require(reservedBytes > 0 && reservedBytes < root.usableSpace)
            // v2 also creates a full native-runtime copy beside receipt, source and data.
            val copies = if (version == 2) 4 else 3
            val budget = (root.usableSpace - reservedBytes) / copies
            require(budget > 0) { "没有足够空间准备独立实例" }
            val scope = BootstrapProtocol.Scope(transport.peerId, id, mappingId, rootId, sourceRelative,
                categories.toSet(), budget, budget, reservedBytes, version, if (version == 2) BootstrapProtocol.TREE_POLICY_V2 else "")
            require(request?.connection === connection) { "连接已变更，请重新连接电脑" }
            attempt = authority.begin(request)
            own(id)
            store.create(scope); jobId = id; active = true
            appContext?.let { AppLogStore.begin(it, "bootstrap:$id") }
            logBootstrap(AppLogLevel.INFO, "开始向电脑请求初始化：version=$version budget=${NativeInbox.formatBytes(budget)}")
            state.value = State(available = true, jobId = id, phase = "preparing",
                detail = "正在准备已批准范围的完整快照", desktopApproved = false, connectionUsed = true)
            prepare(scope, "")
        }
        return id
    }
    fun resume(id: String) {
        val request = authority.request()
        postCommand {
            require(enabled())
            require(!normalRetired && !closeUncertain) { "原接收存储已退出或关闭结果未知，请重建接收器" }
            if (active) { state.value = state.value.copy(detail = "已有初始化正在进行"); return@postCommand }
            val job = requireNotNull(store.job(id))
            require(supports(job.scope.version))
            selectedVersion = job.scope.version
            require(link?.peerId == job.scope.peer && authority.available(connection))
            require(job.completionAttempt.isEmpty() && job.state !in setOf("ready_for_import", "completion_pending")) { "完成结果待核对，不能直接恢复接收" }
            require(request?.connection === connection) { "连接已变更，请重新连接电脑" }
            own(id)
            attempt = authority.begin(request)
            jobId = id; active = true; nextEntry = 0
            state.value = State(available = true, jobId = id, phase = "preparing",
                detail = "正在重新核对原快照", desktopApproved = false, connectionUsed = true)
            prepare(job.scope, job.snapshot)
        }
    }
    private fun own(id: String) {
        if (id !in ownedJobs) ownedJobs[id] = BootstrapJobOwnership.acquire(root, id, this)
    }
    private fun releaseOwnership(keep: String? = null) {
        val iterator = ownedJobs.entries.iterator()
        while (iterator.hasNext()) {
            val entry = iterator.next()
            if (entry.key != keep) {
                BootstrapJobOwnership.release(entry.value)
                iterator.remove()
            }
        }
    }
    private fun closeOutput() {
        try { output?.close(); output = null }
        catch (error: Exception) { closeUncertain = true; throw error }
    }
    // Explicit selection includes the original scope, snapshot and completion
    // attempt. A boolean alone cannot select or authorize a different candidate.
    internal fun recoverCandidate(expected: InstanceBootstrapStore.RecoveryRecord, scopeConfirmed: Boolean) {
        val request = authority.request()
        postCommand {
            if (active) { state.value = state.value.copy(detail = "已有初始化正在进行，不能并行恢复"); return@postCommand }
            try {
                require(enabled()) { "大实例初始化尚未通过跨端验收" }
                require(scopeConfirmed) { "请先确认原候选的完整范围" }
                require(!closeUncertain) { "旧文件或存储关闭结果未知，请先独立核对" }
                val factory = requireNotNull(recoveryStores) { "当前接收器没有独立恢复存储" }
                require(request?.connection === connection && link?.peerId == expected.job.scope.peer)
                require(supports(expected.job.scope.version))
                selectedVersion = expected.job.scope.version
                attempt = authority.begin(request)
                recoveryMode = true; active = true; jobId = expected.job.scope.job
                state.value = State(available = true, jobId = jobId, phase = "recovery_checking", detail = "正在核对原完成候选")
                normalRetired = true
                // Reserve the selected job before retiring old handles. A close
                // failure must also isolate a previously unowned selection.
                own(jobId)
                closeOutput()
                if (!normalClosed) {
                    try { store.close(); normalClosed = true }
                    catch (error: Exception) { closeUncertain = true; throw error }
                }
                // Closing old handles is a prerequisite, not a best-effort hint.
                // Release old leases only after their writer has actually exited.
                releaseOwnership(keep = jobId)
                checkRunning()
                val coordinator = BootstrapRecoveryCoordinator(factory(), expected, authority,
                    requireNotNull(attempt), requireNotNull(link))
                recovery = coordinator
                val outcome = coordinator.start()
                if (outcome != null) finishRecovery(outcome)
                else state.value = state.value.copy(phase = "recovery_waiting", detail = "正在重新核对电脑的原快照")
            } catch (_: Exception) {
                if (recoveryMode && active) finishRecovery(recovery?.failed() ?: recoveryRefused())
                else state.value = state.value.copy(
                    detail = UserErrors.message("恢复条件未满足，未开始恢复；请核对原候选、连接和范围确认。"),
                    diagnosticError = UserErrors.diagnostic("恢复条件未满足，未开始恢复；请核对原候选、连接和范围确认。"))
            }
        }
    }
    private fun recoveryRefused() = BootstrapRecoveryCoordinator.Outcome("recovery_refused",
        "恢复核对未通过，未确认导入资格；原记录和文件已保留。")
    private fun finishRecovery(outcome: BootstrapRecoveryCoordinator.Outcome) {
        var result = outcome
        try { recovery?.close() }
        catch (_: Exception) { closeUncertain = true }
        recovery = null
        if (closeUncertain) result = BootstrapRecoveryCoordinator.Outcome("permission_unknown",
            "恢复存储或文件关闭结果未知，不能确认取消或导入资格；本进程保留作业隔离。")
        else if (normalClosed) releaseOwnership()
        active = false; streamOwner = 0
        state.value = if (result.phase == "ready_for_import")
            state.value.copy(phase = result.phase, currentPath = "", detail = result.detail, diagnosticError = "")
        else failureState(result.phase, result.detail)
    }
    private fun prepare(scope: BootstrapProtocol.Scope, snapshot: String) {
        send(11, if (snapshot.isEmpty()) "prepare" else "resume", snapshot, JSONObject().put("source_relative", scope.sourceRelative)
            .put("categories", JSONArray(scope.categories.sorted())).put("max_bytes", scope.maxBytes.toString())
            .put("max_file_bytes", scope.maxFileBytes.toString()))
    }
    fun cancel() = stopAttempt("cancelled", "初始化已取消，已核验内容保留")
    fun pause() = stopAttempt("interrupted", "初始化已暂停，可重新核对后继续")
    private fun stopAttempt(phase: String, detail: String) = authority.change {
        val target = authority.cancel(phase)
        postLifecycle("stop") {
            if (active && attempt === target) {
                if (!recoveryMode) runCatching { send(14, "cancel") }
                interrupt(phase, detail)
            }
        }
    }
    internal fun onControl(token: BootstrapAuthority.Connection, type: Int, body: JSONObject) = post {
        if (connection !== token || !authority.current(token) || !active) return@post
        checkRunning()
        if (recoveryMode) {
            val outcome = requireNotNull(recovery).onControl(type, body)
            if (outcome != null) finishRecovery(outcome)
            return@post
        }
        check(!normalRetired)
        val b = body.getJSONObject("bootstrap")
        val job = requireNotNull(store.job(jobId))
        require(body.getString("task_id") == jobId && b.getString("job_id") == jobId &&
            BootstrapProtocol.wireVersion(b) == job.scope.version && b.getString("mapping_id") == job.scope.mapping &&
            b.getString("root_id") == job.scope.root && link?.peerId == job.scope.peer) { "初始化消息绑定不一致" }
        val op = b.getString("op")
        if (job.snapshot.isNotEmpty()) require(b.getString("snapshot_id") == job.snapshot) { "初始化快照身份变化" }
        if (type == 15) {
            logBootstrap(AppLogLevel.ERROR, "收到电脑端错误帧：category=${body.optString("category_name")} detail=${body.optString("detail")}")
            fail(body.optString("category_name") + ": " + body.optString("detail", "请查看电脑任务"))
            return@post
        }
        val snapshot = BootstrapProtocol.id(b.getString("snapshot_id"))
        if (job.snapshot.isNotEmpty()) require(snapshot == job.snapshot) { "初始化快照身份变化" }
        when (op) {
            "progress" -> {
                if (state.value.phase == "preparing") {
                    val packedBytes = b.optString("transferred_bytes", "0").toLongOrNull() ?: 0L
                    val text = if (packedBytes > 0L) {
                        "电脑正在打包酒馆资料：${NativeInbox.formatBytes(packedBytes)}"
                    } else {
                        "电脑正在扫描与打包酒馆资料…"
                    }
                    state.value = state.value.copy(detail = text, desktopApproved = true)
                }
            }
            "ready" -> {
                require(type == 13 && state.value.phase == "preparing")
                require(b.getString("scope_digest") == job.scope.digest()) { "初始化范围不匹配" }
                val totals = BootstrapProtocol.totals(b, job.scope.version)
                val files = totals.files; val bytes = totals.bytes
                val index = BootstrapProtocol.digest(b.getString("index_digest"))
                if (job.scope.version == 2) store.readyV2State(jobId, snapshot, files, bytes, index, totals.entries, totals.directories, BootstrapProtocol.browserState(b, job.scope.version, jobId))
                else { require(BootstrapProtocol.browserState(b, job.scope.version, jobId) == null); store.ready(jobId, snapshot, files, bytes, index) }
                pendingVerified.clear(); lastVerifiedFlushMs = System.currentTimeMillis()
                speedWindowStartMs = System.currentTimeMillis(); speedWindowBytes = 0L; smoothedBps = 0L; lastUiUpdateMs = 0L
                verifiedFilesCount = 0L; verifiedBytesCount = 0L
                state.value = state.value.copy(totalFiles = files, totalBytes = bytes, totalEntries = totals.entries,
                    indexedEntries = 0L, verifiedFiles = 0L, verifiedBytes = 0L, currentWrittenBytes = 0L,
                    bytesPerSecond = 0L, phase = "indexing", detail = "正在同步目录索引", desktopApproved = true)
                logBootstrap(AppLogLevel.INFO, "电脑打包完成：snapshot=${snapshot.take(12)} files=$files dirs=${totals.directories} entries=${totals.entries} total=${NativeInbox.formatBytes(bytes)}")
                if (requireNotNull(store.job(jobId)).sealed) { nextEntry = 0; requestNextFile() } else requestPage()
            }
            "page" -> {
                require(type == 7 && pagePending && state.value.phase == "indexing")
                val entries = b.getJSONArray("entries"); require(entries.length() in 1..32)
                val more = b.get("more"); require(more is Boolean)
                val pageSeq = BootstrapProtocol.decimal(b, "sequence")
                store.page(jobId, pageSeq, (0 until entries.length()).map {
                    BootstrapProtocol.entry(entries.getJSONObject(it), job.scope.version)
                }, more)
                pagePending = false
                val updatedJob = requireNotNull(store.job(jobId))
                val indexed = minOf(updatedJob.entries, (pageSeq + 1L) * 32L)
                val now = System.currentTimeMillis()
                if (!more || lastUiUpdateMs == 0L || now - lastUiUpdateMs >= 120L) {
                    lastUiUpdateMs = now
                    state.value = state.value.copy(indexedEntries = indexed, totalEntries = updatedJob.entries,
                        detail = "正在同步目录索引")
                }
                if (updatedJob.sealed) { nextEntry = 0; requestNextFile() } else requestPage()
            }
            "file_end" -> finishFile(type, b)
            "complete" -> {
                require(BootstrapProtocol.browserState(b, job.scope.version, jobId) == job.browserState)
                require(type == 13 && current == null && nextEntry == job.entries)
                require(b.getString("scope_digest") == job.scope.digest() && b.getString("index_digest") == job.indexDigest &&
                    BootstrapProtocol.totals(b, job.scope.version) == BootstrapProtocol.Totals(job.entries, job.files, job.directories, job.bytes))
                checkRunning()
                val completionAttempt = UUID.randomUUID().toString()
                try {
                    store.finish(jobId, completionAttempt) { checkRunning() }
                } catch (error: Exception) {
                    when (runCatching { store.completion(jobId, job, completionAttempt) }.getOrDefault(BootstrapCompletionState.UNKNOWN)) {
                        BootstrapCompletionState.READY -> Unit // Independently confirmed successful commit.
                        BootstrapCompletionState.NOT_READY -> throw error
                        BootstrapCompletionState.UNKNOWN -> {
                            // No best-effort downgrade: it could overwrite a completed job.
                            active = false; streamOwner = 0
                            state.value = failureState("completion_unknown",
                                "完成提交结果无法确认，接收已停止；不能确认完成、失败或取消，请重新核对作业。")
                            return@post
                        }
                    }
                }
                // T1 is durable content, not import authority. Local revocation
                // that wins the fence preserves T1 but must prevent a new T2.
                var authorizationError: Throwable? = null
                var authorized = false
                val published = authority.publish(requireNotNull(attempt)) {
                    authorizationError = runCatching { store.authorize(jobId, job, completionAttempt) }.exceptionOrNull()
                    authorized = runCatching { store.authorized(jobId, completionAttempt) }.getOrDefault(false)
                }
                if (!published) {
                    active = false; streamOwner = 0
                    state.value = failureState("completion_pending",
                        "内容完成记录已保留，但本地授权已失效，未发布导入许可；请重新核对作业。")
                    return@post
                }
                if (!authorized) {
                    active = false; streamOwner = 0
                    state.value = failureState("permission_unknown",
                        "导入许可发布结果无法确认；接收已停止，请核对作业后再决定导入。" + (authorizationError?.message ?: ""))
                    return@post
                }
                active = false; streamOwner = 0
                logBootstrap(AppLogLevel.INFO, "接收校验完成并获得导入许可：files=${job.files} total=${NativeInbox.formatBytes(job.bytes)}")
                state.value = state.value.copy(phase = "ready_for_import", currentPath = "", detail = "全部文件已完整核验，可导入独立实例")
            }
            else -> error("未预期的初始化消息")
        }
    }
    private fun requestPage() {
        pagePending = true
        send(6, "page_request", extra = JSONObject().put("sequence", requireNotNull(store.job(jobId)).nextPage.toString()))
    }
    private fun requestNextFile() {
        val job = requireNotNull(store.job(jobId))
        while (nextEntry < job.entries) {
            val entry = requireNotNull(store.entry(jobId, nextEntry))
            if (entry.kind == "directory") { require(store.verified(jobId, nextEntry)); nextEntry++; continue }
            if (!store.verified(jobId, nextEntry)) break
            val file = store.content(jobId, entry.id)
            require(file.length() == entry.size && BootstrapFiles.hash(file) { checkRunning() } == entry.digest) {
                "已校验暂存内容发生变化，原文件已保留"
            }
            nextEntry++
            verifiedFilesCount++; verifiedBytesCount += entry.size
            state.value = state.value.copy(verifiedFiles = verifiedFilesCount, verifiedBytes = verifiedBytesCount)
        }
        checkRunning()
        if (nextEntry == job.entries) {
            flushVerified()
            logBootstrap(AppLogLevel.INFO, "文件接收完毕，请求终结校验：verifiedFiles=$verifiedFilesCount verifiedBytes=${NativeInbox.formatBytes(verifiedBytesCount)}")
            state.value = state.value.copy(phase = "verifying", currentPath = "", currentWrittenBytes = 0L,
                bytesPerSecond = 0L, verifiedFiles = verifiedFilesCount, verifiedBytes = verifiedBytesCount,
                detail = "正在等待完整作业终结校验")
            val summary = JSONObject().put("scope_digest", job.scope.digest()).put("index_digest", job.indexDigest)
                .put("total_files", job.files.toString()).put("total_bytes", job.bytes.toString())
            if (job.scope.version == 2) summary.put("total_entries", job.entries.toString()).put("total_directories", job.directories.toString())
            job.browserState?.let { summary.put("browser_state", it.json()) }
            send(12, "finish", extra = summary)
            return
        }
        val entry = requireNotNull(store.entry(jobId, nextEntry))
        current = entry; written = 0; sequence = 0
        val partial = store.content(jobId, entry.id, true)
        require(root.usableSpace - job.scope.reserveBytes > entry.size) { "暂存剩余空间不足" }
        output = java.io.BufferedOutputStream(FileOutputStream(partial, false), 64 * 1024); hasher = MessageDigest.getInstance("SHA-256")
        streamCounter = streamCounter % 4096 + 1; streamOwner = streamCounter
        val now = System.currentTimeMillis()
        if (state.value.phase != "receiving" || now - lastUiUpdateMs >= 150L) {
            lastUiUpdateMs = now
            state.value = state.value.copy(phase = "receiving", detail = "正在接收酒馆资料",
                currentPath = entry.path, currentWrittenBytes = 0L,
                verifiedFiles = verifiedFilesCount, verifiedBytes = verifiedBytesCount,
                bytesPerSecond = smoothedBps)
        }
        send(8, "file_request", extra = JSONObject().put("entry", entry.json(requireNotNull(store.job(jobId)).scope.version)).put("stream_id", streamOwner))
    }
    internal fun onChunk(token: BootstrapAuthority.Connection, stream: Int, frameSequence: Int, bytes: ByteArray) = post {
        if (connection !== token || !authority.current(token) || !active) return@post
        checkRunning()
        require(!recoveryMode && !normalRetired) { "恢复流程不接受文件块" }
        require(active && ownsStream(stream))
        val entry = requireNotNull(current)
        require(frameSequence == sequence && bytes.size in 1..65536 && bytes.size.toLong() <= entry.size - written) {
            "初始化文件块序号或长度无效"
        }
        require(authority.available(connection))
        output!!.write(bytes); hasher!!.update(bytes); written += bytes.size; sequence++
        val now = System.currentTimeMillis()
        updateSpeedSample(bytes.size.toLong(), now)
        if (now - lastUiUpdateMs >= 150L) {
            lastUiUpdateMs = now
            state.value = state.value.copy(phase = "receiving", detail = "正在接收酒馆资料",
                currentWrittenBytes = written, verifiedFiles = verifiedFilesCount,
                verifiedBytes = verifiedBytesCount, bytesPerSecond = smoothedBps)
        }
        if (sequence % 8 == 0) {
            send(12, "file_ack", extra = JSONObject().put("entry", entry.json(requireNotNull(store.job(jobId)).scope.version)).put("stream_id", stream)
                .put("transferred_bytes", written.toString()))
        }
    }
    private fun finishFile(type: Int, b: JSONObject) {
        checkRunning()
        require(type == 10)
        val entry = requireNotNull(current)
        require(BootstrapProtocol.entry(b.getJSONObject("entry"), requireNotNull(store.job(jobId)).scope.version) == entry && b.get("stream_id") is Int && b.getInt("stream_id") == streamOwner)
        output!!.flush(); closeOutput()
        require(written == entry.size && BootstrapProtocol.hex(requireNotNull(hasher)) == entry.digest) { "初始化文件摘要或长度不匹配" }
        val complete = store.content(jobId, entry.id)
        if (complete.exists()) {
            // Never overwrite another completed blob, even for a failed old job.
            require(complete.length() == entry.size && BootstrapFiles.hash(complete) == entry.digest) { "既有暂存内容冲突，已保留原文件" }
            require(store.content(jobId, entry.id, true).delete())
        } else Files.move(store.content(jobId, entry.id, true).toPath(), complete.toPath())
        checkRunning()
        pendingVerified.add(entry.id)
        val now = System.currentTimeMillis()
        if (pendingVerified.size >= 64 || now - lastVerifiedFlushMs >= 500L) {
            flushVerified()
        }
        send(13, "file_verified", extra = JSONObject().put("entry", entry.json(requireNotNull(store.job(jobId)).scope.version)).put("stream_id", streamOwner)
            .put("transferred_bytes", written.toString()))
        current = null; streamOwner = 0; nextEntry++
        verifiedFilesCount++; verifiedBytesCount += entry.size
        if (now - lastUiUpdateMs >= 150L) {
            lastUiUpdateMs = now
            state.value = state.value.copy(phase = "receiving", detail = "正在接收酒馆资料",
                verifiedFiles = verifiedFilesCount, verifiedBytes = verifiedBytesCount,
                currentWrittenBytes = 0L, bytesPerSecond = smoothedBps)
        }
        requestNextFile()
    }
    private fun send(type: Int, op: String, snapshot: String? = null, extra: JSONObject = JSONObject()) {
        check(!normalRetired && !recoveryMode)
        if (type == 14) require(authority.current(connection)) else checkRunning()
        val job = requireNotNull(store.job(jobId))
        val b = JSONObject().put("version", job.scope.version).put("op", op).put("job_id", jobId).put("mapping_id", job.scope.mapping)
            .put("root_id", job.scope.root).put("snapshot_id", snapshot ?: job.snapshot)
        if (job.scope.version == 2) b.put("tree_policy", job.scope.treePolicy)
        val keys = extra.keys(); while (keys.hasNext()) { val key = keys.next(); b.put(key, extra.get(key)) }
        requireNotNull(link).sendControl(type, jobId, JSONObject().put("bootstrap", b))
    }
    private fun failureState(phase: String, detail: String): State {
        val reason = "$phase: $detail"
        val safeDiagnostic = UserErrors.diagnostic(reason)
        if (safeDiagnostic != state.value.diagnosticError) android.util.Log.w("STSync", safeDiagnostic)
        val level = if (phase == "cancelled" || phase == "interrupted") AppLogLevel.WARNING else AppLogLevel.ERROR
        val progress = "verifiedFiles=$verifiedFilesCount verifiedBytes=${NativeInbox.formatBytes(verifiedBytesCount)}" +
            (current?.let { " current=${it.path} written=$written/${it.size}" } ?: "")
        logBootstrap(level, "[$phase] $detail ($progress)")
        return state.value.copy(phase = phase, currentPath = "", detail = UserErrors.message(reason),
            diagnosticError = safeDiagnostic)
    }
    private fun interrupt(phase: String, detail: String) {
        if (recoveryMode && active) { finishRecovery(recovery?.failed() ?: recoveryRefused()); return }
        if (normalRetired) { active = false; return }
        runCatching { closeOutput() }; hasher = null; current = null; streamOwner = 0; pagePending = false
        if (active && jobId.isNotEmpty()) {
            try {
                runCatching { flushVerified() }.onFailure { flushErr ->
                    logBootstrap(AppLogLevel.ERROR, "[$phase] 刷新已校验批次失败：${flushErr.javaClass.simpleName}: ${flushErr.message}")
                }
                store.state(jobId, phase)
                state.value = if (!closeUncertain) failureState(phase, detail)
                else failureState("persistence_failed", "接收已停止，但文件关闭结果未知；本进程保留作业隔离。")
            } catch (error: Exception) {
                val outcome = when (phase) {
                    "cancelled" -> "不能确认取消成功"
                    "interrupted" -> "不能确认暂停或中断状态"
                    else -> "不能确认失败状态已保存"
                }
                state.value = failureState("persistence_failed",
                    "接收已停止，但状态保存失败；$outcome，请重新核对作业。" + (error.message ?: ""))
            }
        }
        active = false
    }
    private fun fail(detail: String) {
        if (recoveryMode && active) { finishRecovery(recovery?.failed() ?: recoveryRefused()); return }
        val wasActive = active
        if (active) runCatching { send(14, "cancel") }
        interrupt(attempt?.reason ?: "failed", detail)
        if (jobId.isEmpty()) state.value = failureState("failed", detail)
        else if (!wasActive) state.value = state.value.copy(detail = UserErrors.message(detail),
            diagnosticError = UserErrors.diagnostic(detail))
    }
    internal fun awaitIdle(timeoutMillis: Long = 10000): Boolean {
        check(Thread.currentThread() !== worker)
        if (stopped) return false
        val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeoutMillis)
        val done = CountDownLatch(1)
        if (!queue.offer({ done.countDown() }, timeoutMillis, TimeUnit.MILLISECONDS)) return false
        wakeup.release()
        return done.await((deadline - System.nanoTime()).coerceAtLeast(0L), TimeUnit.NANOSECONDS)
    }
    internal fun awaitStopped(timeoutMillis: Long = 10000): Boolean {
        check(Thread.currentThread() !== worker)
        worker.join(timeoutMillis)
        return !worker.isAlive
    }
    fun shutdown() { authority.cancel("interrupted"); stopped = true; worker.interrupt() }
}
