package stsync.android

import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.json.JSONArray
import org.json.JSONObject
import stsync.bridge.StsyncBridge
import java.util.UUID
import java.util.concurrent.LinkedBlockingQueue

// Computer-to-phone receive engine (protocol section 14).
//
// The desktop is the authenticated session initiator and the provider; this
// engine is the requester. All protocol work (manifest batches, one chunk in
// flight with a task_status receipt per chunk, terminal file_end verification
// and task queries) runs on one worker thread so the staging area is only
// touched by a single writer. Public methods only post events to that worker.
class NativePush(private val inbox: NativeInbox, private val peerNameOf: (String) -> String) {
    interface Transport {
        val peerId: String
        fun sendControl(type: Int, taskId: String, extra: JSONObject)
    }

    data class FileView(
        val path: String,
        val sizeBytes: Long,
        val digest: String,
        val state: String,
        val transferredBytes: Long,
        val taskId: String,
    )

    data class TaskView(
        val taskId: String,
        val peerName: String,
        val path: String,
        val state: String,
        val sizeBytes: Long,
        val transferredBytes: Long,
        val updatedUtc: String,
        val remote: Boolean,
        val peerId: String = "",
    )

    data class State(
        val attached: Boolean = false,
        val peerName: String = "",
        val manifestAvailable: Boolean = false,
        val queryAvailable: Boolean = false,
        val manifestState: String = "尚未获取清单",
        val scopeReady: Boolean = false,
        val entries: List<FileView> = emptyList(),
        val receiving: Boolean = false,
        val paused: Boolean = false,
        val currentPath: String = "",
        val currentTaskId: String = "",
        val currentTransferred: Long = 0L,
        val currentTotal: Long = 0L,
        val results: List<FileView> = emptyList(),
        val localTasks: List<TaskView> = emptyList(),
        val remoteTasks: List<TaskView> = emptyList(),
        val taskQuery: String = "尚未查询电脑任务",
        val message: String = "",
        val lastError: String = "",
        val diagnosticError: String = "",
        val stagedCount: Int = 0,
        val stagedBytes: Long = 0L,
    )

    private sealed interface Event {
        data class Attached(
            val transport: Transport,
            val peerId: String,
            val peerName: String,
            val capabilities: Set<String>,
        ) : Event

        object Detached : Event
        data class Caps(val capabilities: Set<String>) : Event
        data class ManifestBatch(val body: JSONObject) : Event
        data class Chunk(val streamId: Int, val sequence: Int, val bytes: ByteArray) : Event
        data class FileEnd(val body: JSONObject) : Event
        data class TaskResult(val body: JSONObject) : Event
        data class Failure(val body: JSONObject) : Event
        object Refresh : Event
        data class Receive(val paths: List<String>) : Event
        data class PairedManifest(val transport: Transport) : Event
        data class PairedStage(
            val transport: Transport, val mapping: String, val root: String, val path: String,
            val size: Long, val digest: String,
        ) : Event
        object Pause : Event
        object Cancel : Event
        object Resume : Event
        object RetryFailed : Event
        object QueryRemote : Event
        object LoadLocal : Event
        object Shutdown : Event
    }

    private enum class Mode { IDLE, MANIFEST, QUERY }

    private class Transfer(
        val entry: NativeInbox.Entry,
        val writer: NativeInbox.Writer,
        val streamId: Int,
    ) {
        var expectedSequence: Int = 0
        var written: Long = 0L
    }

    private val state = MutableStateFlow(State())
    val stateFlow: StateFlow<State> = state.asStateFlow()

    private val queue = LinkedBlockingQueue<Event>()
    private val worker = Thread({ run() }, "stsync-push")
    private var transport: Transport? = null
    private var peerId = ""
    private var peerName = ""
    private var capabilities: Set<String> = emptySet()
    private var mode = Mode.IDLE
    private var current: Transfer? = null
    private val pending = ArrayDeque<NativeInbox.Entry>()
    // Remember selected but not yet started files across pause/failure. This
    // authority belongs only to the current manifest/session.
    private val selectedPaths = mutableSetOf<String>()
    internal data class PairedSource(val mapping: String, val root: String)
    private data class ObservedPairedSource(
        val transport: Transport, val source: PairedSource, val files: List<NativeInbox.Entry>,
    )
    @Volatile private var observedPairedSource: ObservedPairedSource? = null

    internal fun pairedSource(link: Transport): PairedSource? =
        observedPairedSource?.takeIf { it.transport === link }?.source

    internal fun authorizesPairedFile(link: Transport, b: PairedSyncDestination.Binding): Boolean =
        observedPairedSource?.let { it.transport === link && it.source == PairedSource(b.mappingId, b.sourceRootId) &&
            it.files.any { file -> file.path == b.path && file.sizeBytes == b.desired.size && file.digest == b.desired.digest }
        } == true

    private var manifestEntries: List<NativeInbox.Entry> = emptyList()
    private var manifestMapping = ""
    private var manifestRoot = ""
    private var expectedSequence = 0L
    private var manifestBytes = 0L
    private var manifestAttempts = 0
    private var streamCounter = 0
    private var queryId = ""
    private var queryAttempts = 0

    init {
        worker.start()
    }

    fun attach(transport: Transport, peerName: String, capabilities: Set<String>) =
        post(Event.Attached(transport, transport.peerId, peerName, capabilities))

    fun detach() = post(Event.Detached)
    fun updateCapabilities(capabilities: Set<String>) = post(Event.Caps(capabilities))
    fun onManifestResponse(body: JSONObject) = post(Event.ManifestBatch(body))
    fun onChunk(streamId: Int, sequence: Int, bytes: ByteArray) = post(Event.Chunk(streamId, sequence, bytes))
    fun onFileEnd(body: JSONObject) = post(Event.FileEnd(body))
    fun onTaskResult(body: JSONObject) = post(Event.TaskResult(body))
    fun onError(body: JSONObject) = post(Event.Failure(body))
    fun refresh() = post(Event.Refresh)
    fun receive(paths: List<String>) = post(Event.Receive(paths))
    internal fun requestPairedManifest(link: Transport) = post(Event.PairedManifest(link))
    internal fun requestPairedStage(link: Transport, b: PairedSyncDestination.Binding) =
        post(Event.PairedStage(link, b.mappingId, b.sourceRootId, b.path, b.desired.size, b.desired.digest))
    fun pause() = post(Event.Pause)
    fun cancel() = post(Event.Cancel)
    fun resume() = post(Event.Resume)
    fun retryFailed() = post(Event.RetryFailed)
    fun queryRemoteTasks() = post(Event.QueryRemote)
    fun loadLocalTasks() = post(Event.LoadLocal)
    fun shutdown() = post(Event.Shutdown)

    private fun post(event: Event) {
        queue.put(event)
    }

    private fun run() {
        while (true) {
            val event = try {
                queue.take()
            } catch (error: InterruptedException) {
                return
            }
            if (event === Event.Shutdown) return
            try {
                handle(event)
            } catch (error: Exception) {
                current?.writer?.abort("failed")
                current = null
                mode = Mode.IDLE
                publish {
                    it.copy(
                        receiving = false,
                        paused = true,
                        lastError = "接收过程出现问题，请检查任务状态后重试",
                        diagnosticError = error.message ?: error.javaClass.simpleName,
                    )
                }
                loadLocal()
            }
        }
    }

    private fun handle(event: Event) {
        when (event) {
            is Event.Attached -> attachSession(event)
            Event.Detached -> detachSession()
            is Event.Caps -> refreshCapabilities(event.capabilities)
            is Event.ManifestBatch -> handleManifestBatch(event.body)
            is Event.Chunk -> handleChunk(event)
            is Event.FileEnd -> handleFileEnd(event.body)
            is Event.TaskResult -> handleTaskResult(event.body)
            is Event.Failure -> handleFailure(event.body)
            Event.Refresh -> beginManifest()
            is Event.Receive -> beginReceive(event.paths)
            is Event.PairedManifest -> {
                if (transport === event.transport && mode == Mode.IDLE && current == null && pending.isEmpty())
                    beginManifest()
            }
            is Event.PairedStage -> {
                if (transport === event.transport && mode == Mode.IDLE && current == null && pending.isEmpty() &&
                    manifestMapping == event.mapping && manifestRoot == event.root &&
                    manifestEntries.any { it.path == event.path && it.sizeBytes == event.size && it.digest == event.digest }) {
                    beginReceive(listOf(event.path))
                } else if (transport === event.transport && mode == Mode.IDLE && current == null && pending.isEmpty() &&
                    !state.value.scopeReady) {
                    beginManifest()
                }
            }
            Event.Pause -> pauseReceive()
            Event.Cancel -> cancelReceive()
            Event.Resume -> resumeReceive()
            Event.RetryFailed -> resumeReceive()
            Event.QueryRemote -> beginTaskQuery()
            Event.LoadLocal -> loadLocal()
            Event.Shutdown -> Unit
        }
    }

    // ---------------------------------------------------------------- session ---

    private fun attachSession(event: Event.Attached) {
        observedPairedSource = null
        abortCurrent("interrupted")
        pending.clear()
        transport = event.transport
        peerId = event.peerId
        peerName = event.peerName
        capabilities = event.capabilities
        selectedPaths.clear()
        manifestEntries = emptyList()
        manifestMapping = ""
        manifestRoot = ""
        expectedSequence = 0
        manifestBytes = 0
        manifestAttempts = 0
        mode = Mode.IDLE
        queryId = ""
        queryAttempts = 0
        publish {
            it.copy(
                attached = true,
                peerName = peerName,
                manifestAvailable = hasManifest(),
                queryAvailable = hasQuery(),
                manifestState = "尚未获取清单",
                scopeReady = false,
                entries = emptyList(),
                receiving = false,
                paused = false,
                currentPath = "",
                currentTransferred = 0L,
                currentTotal = 0L,
                results = emptyList(),
                remoteTasks = emptyList(),
                taskQuery = "尚未查询电脑任务",
                message = "",
                lastError = "",
            )
        }
        refreshViews()
        loadLocal()
        // Complete-instance selection uses a bounded scope query, not the
        // daily file list (which intentionally has a 4096-entry limit).
        if (hasManifest() && BootstrapProtocol.SCOPE_CAPABILITY !in capabilities) beginManifest()
    }

    private fun detachSession() {
        observedPairedSource = null
        abortCurrent("interrupted")
        pending.clear()
        transport = null
        selectedPaths.clear()
        queryId = ""
        mode = Mode.IDLE
        publish {
            it.copy(
                attached = false,
                receiving = false,
                paused = false,
                currentPath = "",
                currentTransferred = 0L,
                currentTotal = 0L,
                message = "连接已断开，已校验的内容保留在暂存区，可重新连接后继续",
            )
        }
        loadLocal()
    }

    private fun refreshCapabilities(capabilities: Set<String>) {
        this.capabilities = capabilities
        val manifestAvailable = hasManifest()
        val queryAvailable = hasQuery()
        publish { it.copy(manifestAvailable = manifestAvailable, queryAvailable = queryAvailable) }
        if (manifestAvailable && state.value.entries.isEmpty() && mode == Mode.IDLE &&
            BootstrapProtocol.SCOPE_CAPABILITY !in capabilities) beginManifest()
    }

    private fun hasManifest(): Boolean =
        capabilities.contains(CAPABILITY_READ_MANIFEST) && capabilities.contains(CAPABILITY_READ_CONTENT)

    private fun hasQuery(): Boolean = capabilities.contains(CAPABILITY_TASK_QUERY)

    // --------------------------------------------------------------- manifest ---

    private fun beginManifest() {
        val link = transport
        if (link == null) {
            publish { it.copy(manifestState = "连接已断开，请重新连接后查看清单") }
            return
        }
        if (!hasManifest()) {
            publish {
                it.copy(
                    manifestAvailable = false,
                    manifestState = "电脑尚未配置共享目录，或对方版本暂不支持",
                    message = "电脑尚未配置共享目录，或对方版本暂不支持",
                )
            }
            return
        }
        if (mode != Mode.IDLE || current != null || state.value.receiving) {
            publish { it.copy(message = "请等待当前操作结束后刷新清单") }
            return
        }
        pending.clear()
        selectedPaths.clear()
        manifestEntries = emptyList()
        manifestMapping = ""
        manifestRoot = ""
        expectedSequence = 0
        manifestBytes = 0
        observedPairedSource = null
        mode = Mode.MANIFEST
        publish {
            it.copy(
                manifestState = "正在获取清单",
                scopeReady = false,
                entries = emptyList(),
                message = "",
                lastError = "",
            )
        }
        link.sendControl(TYPE_MANIFEST_REQUEST, "", JSONObject().put("mapping_id", "").put("root_id", ""))
    }

    private fun handleManifestBatch(body: JSONObject) {
        if (mode != Mode.MANIFEST) return
        val mapping = body.optString("mapping_id")
        val root = body.optString("root_id")
        if (mapping.isEmpty() || root.isEmpty() || mapping.length > 128 || root.length > 128) {
            failManifest("电脑返回的共享范围无效")
            return
        }
        if (manifestMapping.isEmpty()) {
            manifestMapping = mapping
            manifestRoot = root
        } else if (mapping != manifestMapping || root != manifestRoot) {
            failManifest("共享范围在获取清单过程中发生变化")
            return
        }
        val sequence = NativeInbox.longValue(body, "sequence")
        if (sequence != expectedSequence) {
            failManifest("清单批次序号不连续")
            return
        }
        val array = body.optJSONArray("entries")
        val more = body.opt("more") as? Boolean
        if (array == null || more == null) {
            failManifest("清单批次格式错误")
            return
        }
        if (array.length() > MAX_ENTRIES_PER_BATCH) {
            failManifest("清单批次超过上限")
            return
        }
        val batch = mutableListOf<NativeInbox.Entry>()
        for (index in 0 until array.length()) {
            val item = array.optJSONObject(index) ?: run { failManifest("清单条目格式错误"); return }
            val entry = parseEntry(item) ?: return
            batch += entry
        }
        val nextSize = manifestEntries.size + batch.size
        if (nextSize > MAX_MANIFEST_ENTRIES) {
            failManifest("共享清单超过 4096 项上限")
            return
        }
        for (entry in batch) manifestBytes += entry.sizeBytes
        if (manifestBytes > MAX_TOTAL_BYTES) {
            failManifest("共享内容超过 64 GiB 上限")
            return
        }
        manifestEntries = manifestEntries + batch
        expectedSequence += 1
        publish {
            it.copy(
                manifestState = "正在获取清单（第 " + expectedSequence + " 批，已取得 " +
                    manifestEntries.size + " 项）",
            )
        }
        if (!more) finalizeManifest()
    }

    private fun parseEntry(item: JSONObject): NativeInbox.Entry? {
        val path = item.optString("path")
        if (path.isEmpty() || path.length > 4096 || !StsyncBridge.nativePathAllowed(path)) {
            failManifest("电脑共享清单包含越界路径")
            return null
        }
        if (item.opt("present") != true) {
            failManifest("电脑共享清单包含无效条目")
            return null
        }
        val size = NativeInbox.longValue(item, "size_bytes")
        val digest = item.optString("digest")
        if (size < 0 || size > NativeInbox.MAX_FILE_BYTES || !NativeInbox.isSha256Digest(digest)) {
            failManifest("电脑共享清单包含不支持的条目")
            return null
        }
        val mtime = NativeInbox.longValue(item, "mtime_ns")
        return NativeInbox.Entry(path, size, digest, mtime)
    }

    private fun finalizeManifest() {
        val distinct = manifestEntries.map { it.path }.toSet()
        if (distinct.size != manifestEntries.size) {
            failManifest("电脑共享清单包含重复路径")
            return
        }
        manifestEntries = manifestEntries.sortedBy { it.path }
        if (!inbox.rememberManifest(peerId, manifestMapping, manifestRoot, manifestEntries)) {
            failManifest("无法保存共享清单")
            return
        }
        // Only a fresh authenticated manifest can authorize reuse after a
        // reconnect. This runs on the receive worker, with no active writer.
        try {
            inbox.reconcile(peerId, manifestMapping, manifestRoot, manifestEntries)
        } catch (error: Exception) {
            failManifest("无法复核已暂存内容或保存恢复记录，请检查存储空间和应用权限后重试")
            return
        }
        observedPairedSource = transport?.let {
            ObservedPairedSource(it, PairedSource(manifestMapping, manifestRoot), manifestEntries)
        }
        manifestAttempts = 0
        mode = Mode.IDLE
        publish {
            it.copy(
                scopeReady = true,
                manifestState = "清单已就绪：共 " + manifestEntries.size + " 项，" +
                    NativeInbox.formatBytes(manifestBytes),
                manifestAvailable = true,
            )
        }
        refreshViews()
        loadLocal()
    }

    private fun failManifest(detail: String) {
        observedPairedSource = null
        mode = Mode.IDLE
        if (manifestAttempts < 1 && transport != null) {
            manifestAttempts += 1
            beginManifest()
            return
        }
        manifestAttempts = 0
        publish {
            it.copy(
                manifestState = "获取清单失败：" + detail,
                message = "获取共享清单失败。已暂存的内容仍保留，请检查连接后重试。",
                lastError = "共享清单获取失败",
                diagnosticError = detail,
            )
        }
    }

    // ---------------------------------------------------------------- receive ---

    private fun beginReceive(paths: List<String>) {
        if (mode != Mode.IDLE) {
            publish { it.copy(message = "请等待清单或任务查询完成后接收") }
            return
        }
        val link = transport
        if (link == null) {
            publish { it.copy(message = "连接已断开，请重新连接后继续接收") }
            return
        }
        if (!hasManifest()) {
            publish { it.copy(message = "对方版本暂不支持从电脑接收文件") }
            return
        }
        if (!state.value.scopeReady) {
            publish { it.copy(message = "请先查看清单") }
            return
        }
        val wanted = paths.toSet()
        val verified = state.value.entries.filter { it.state == "verified" }.map { it.path }.toSet()
        val selected = manifestEntries.filter { it.path in wanted && it.path !in verified }
        if (selected.isEmpty()) {
            publish {
                it.copy(
                    message = if (wanted.isEmpty()) "请选择要接收的文件" else "选中的内容已校验暂存，无需重复接收",
                )
            }
            return
        }
        pending.clear()
        selectedPaths.clear()
        current?.entry?.path?.let { selectedPaths.add(it) }
        selected.forEach { selectedPaths.add(it.path); pending.addLast(it) }
        publish { it.copy(paused = false, receiving = true, message = "", lastError = "") }
        startNext()
    }

    private fun startNext() {
        if (current != null) return
        val link = transport
        if (link == null) {
            pending.clear()
            publish { it.copy(receiving = false) }
            return
        }
        if (state.value.paused) {
            publish { it.copy(receiving = pending.isNotEmpty()) }
            return
        }
        val entry = pending.removeFirstOrNull()
        if (entry == null) {
            publish {
                it.copy(
                    receiving = false,
                    currentPath = "",
                    currentTransferred = 0L,
                    currentTotal = 0L,
                    message = if (it.results.any { row -> row.state == "verified" }) "接收完成" else it.message,
                )
            }
            refreshViews()
            loadLocal()
            return
        }
        streamCounter = (streamCounter % 4096) + 1
        val writer = try {
            inbox.begin(peerId, manifestMapping, manifestRoot, entry, streamCounter)
        } catch (error: Exception) {
            pending.clear()
            publish {
                it.copy(
                    receiving = false,
                    paused = true,
                    message = "无法写入隔离暂存区。已校验的内容仍保留，请检查存储空间和应用权限后重试。",
                    lastError = "暂存位置不可用",
                    diagnosticError = error.message ?: error.javaClass.simpleName,
                )
            }
            return
        }
        val transfer = Transfer(entry, writer, streamCounter)
        current = transfer
        publish {
            it.copy(
                receiving = true,
                currentPath = entry.path,
                currentTaskId = writer.record.taskId,
                currentTransferred = 0L,
                currentTotal = entry.sizeBytes,
                message = "",
            )
        }
        try {
            link.sendControl(
                TYPE_FILE_REQUEST,
                writer.record.taskId,
                JSONObject()
                    .put("mapping_id", manifestMapping)
                    .put("root_id", manifestRoot)
                    .put("path", entry.path)
                    .put("size_bytes", entry.sizeBytes.toString())
                    .put("digest", entry.digest)
                    .put("stream_id", transfer.streamId),
            )
        } catch (error: Exception) {
            writer.abort("interrupted")
            current = null
            pending.clear()
            publish {
                it.copy(
                    receiving = false,
                    paused = true,
                    message = "发送接收请求失败，请重试",
                    lastError = "接收请求未发出，请检查连接后重试",
                    diagnosticError = error.message ?: error.javaClass.simpleName,
                )
            }
        }
    }

    private fun handleChunk(event: Event.Chunk) {
        val transfer = current ?: return
        val link = transport ?: return
        if (event.streamId != transfer.streamId) return
        if (event.sequence != transfer.expectedSequence) {
            failCurrent("接收中断，可重试")
            return
        }
        if (event.bytes.size > MAX_FILE_CHUNK || transfer.written + event.bytes.size > transfer.entry.sizeBytes) {
            failCurrent("校验失败：接收内容与清单大小不一致")
            return
        }
        transfer.writer.append(event.bytes)
        transfer.written += event.bytes.size
        transfer.expectedSequence += 1
        val taskId = transfer.writer.record.taskId
        val total = transfer.entry.sizeBytes
        val percent = if (total <= 0) 100 else ((transfer.written * 100) / total).toInt()
        try {
            link.sendControl(
                TYPE_TASK_STATUS,
                taskId,
                JSONObject()
                    .put("mapping_id", manifestMapping)
                    .put("state", TASK_STATE_PRE_TRANSFER)
                    .put("state_name", "pre_transfer")
                    .put("progress_percent", percent)
                    .put("transferred_bytes", transfer.written.toString())
                    .put("total_bytes", total.toString())
                    .put("generation", "0"),
            )
        } catch (error: Exception) {
            failCurrent("接收中断，可重试")
            return
        }
        val path = transfer.entry.path
        val written = transfer.written
        publish { view ->
            view.copy(
                currentTransferred = written,
                currentTotal = total,
                entries = view.entries.map {
                    if (it.path == path) it.copy(transferredBytes = written, state = "receiving") else it
                },
            )
        }
    }

    private fun handleFileEnd(body: JSONObject) {
        val transfer = current ?: return
        val link = transport
        if (link == null) {
            transfer.writer.abort("interrupted")
            current = null
            return
        }
        val taskId = transfer.writer.record.taskId
        val streamMatches = body.optInt("stream_id", 0) == transfer.streamId
        val pathMatches = body.optString("path") == transfer.entry.path
        val sizeMatches = NativeInbox.longValue(body, "size_bytes") == transfer.entry.sizeBytes
        val digestMatches = body.optString("digest") == transfer.entry.digest
        val mappingMatches = body.optString("mapping_id") == manifestMapping &&
            body.optString("root_id") == manifestRoot
        if (body.optString("task_id", taskId) != taskId || !streamMatches || !pathMatches ||
            !sizeMatches || !digestMatches || !mappingMatches
        ) {
            transfer.writer.abort("failed")
            current = null
            pending.clear()
            sendError(link, taskId, 13, "content_mismatch", true, "接收结束消息与请求不一致，已保留暂存，可重试")
            publish {
                it.copy(
                    receiving = false,
                    paused = true,
                    currentPath = "",
                    currentTransferred = 0L,
                    currentTotal = 0L,
                    message = "校验失败：接收结束消息与请求不一致，可重试",
                    lastError = "接收内容与请求不匹配，可重试",
                    diagnosticError = "content_mismatch",
                )
            }
            refreshViews()
            loadLocal()
            return
        }
        val record = transfer.writer.finish(transfer.entry.digest)
        current = null
        if (record.received) {
            try {
                link.sendControl(
                    TYPE_TASK_RESULT,
                    taskId,
                    JSONObject()
                        .put("mapping_id", manifestMapping)
                        .put("outcome", "verified")
                        .put("state", TASK_STATE_COMPLETED)
                        .put("state_name", "completed")
                        .put("size_bytes", record.sizeBytes.toString())
                        .put("digest", record.digest)
                        .put("transferred_bytes", record.transferredBytes.toString())
                        .put("generation", "0"),
                )
            } catch (error: Exception) {
                publish(preserveMessage = true) {
                    it.copy(
                        message = "文件已安全暂存并通过校验；电脑端回执未送达，可刷新任务。",
                        lastError = "回执未送达",
                        diagnosticError = error.message ?: error.javaClass.simpleName,
                    )
                }
            }
            publish {
                it.copy(
                    receiving = pending.isNotEmpty() && !it.paused,
                    currentPath = "",
                    currentTransferred = 0L,
                    currentTotal = 0L,
                    message = "已校验暂存：" + record.path + "（未部署）",
                    lastError = "",
                )
            }
            refreshViews()
            loadLocal()
            startNext()
        } else {
            sendError(link, taskId, 13, "content_mismatch", true, "接收内容与清单摘要不一致，已保留暂存，可重试")
            publish {
                it.copy(
                    receiving = false,
                    paused = true,
                    currentPath = "",
                    currentTransferred = 0L,
                    currentTotal = 0L,
                    message = "校验失败：接收内容与清单摘要不一致，已保留暂存，可重试",
                    lastError = "接收内容校验失败，可重试",
                    diagnosticError = "content_mismatch",
                )
            }
            refreshViews()
            loadLocal()
        }
    }

    private fun failCurrent(detail: String) {
        current?.writer?.abort("failed")
        current = null
        pending.clear()
        publish {
            it.copy(
                receiving = false,
                paused = true,
                currentPath = "",
                currentTransferred = 0L,
                currentTotal = 0L,
                message = detail,
                lastError = detail,
                diagnosticError = detail,
            )
        }
        refreshViews()
        loadLocal()
    }

    private fun pauseReceive() {
        pending.clear()
        cancelCurrentTransfer("已暂停接收。当前文件可从头重试，已校验的其他内容仍保留在暂存区。")
    }

    private fun cancelReceive() {
        pending.clear()
        cancelCurrentTransfer("本次接收已取消。已校验的内容仍保留在暂存区，未完成文件可重试。")
    }

    private fun cancelCurrentTransfer(message: String) {
        val transfer = current
        if (transfer == null) {
            publish { it.copy(paused = true, receiving = false, message = "没有正在传输的文件。") }
            return
        }
        val taskId = transfer.writer.record.taskId
        val link = transport
        if (link != null) {
            runCatching {
                link.sendControl(TYPE_TASK_CANCEL, taskId, JSONObject().put("mapping_id", manifestMapping))
            }.onFailure { error ->
                publish {
                    it.copy(diagnosticError = error.message ?: error.javaClass.simpleName)
                }
            }
        }
        runCatching { transfer.writer.abort("interrupted") }
        current = null
        mode = Mode.IDLE
        publish {
            it.copy(
                receiving = false,
                paused = true,
                currentPath = "",
                currentTransferred = 0L,
                currentTotal = 0L,
                message = message,
                lastError = "",
            )
        }
        refreshViews()
        loadLocal()
    }

    private fun resumeReceive() {
        if (mode != Mode.IDLE || !state.value.scopeReady || transport == null) {
            publish { it.copy(message = "请先连接电脑并等待清单或任务查询完成") }
            return
        }
        if (current != null) {
            publish { it.copy(paused = false) }
            return
        }
        val candidates = state.value.entries.filter {
            nativeResumeCandidate(it.state, it.path in selectedPaths)
        }.map { it.path }.toSet()
        if (candidates.isEmpty()) {
            publish { it.copy(paused = false, message = "没有需要继续接收的内容") }
            return
        }
        beginReceive(candidates.toList())
    }

    // ------------------------------------------------------------ task query ---

    private fun beginTaskQuery() {
        val link = transport
        if (link == null) {
            publish { it.copy(taskQuery = "连接已断开，无法查询电脑任务") }
            return
        }
        if (!hasQuery()) {
            publish { it.copy(queryAvailable = false, taskQuery = "对方版本暂不支持任务查询") }
            return
        }
        if (mode != Mode.IDLE || current != null || state.value.receiving) {
            publish { it.copy(taskQuery = "请等待清单或文件接收完成后查询电脑任务") }
            return
        }
        queryId = UUID.randomUUID().toString()
        queryAttempts = 0
        sendQuery(link)
    }

    private fun sendQuery(link: Transport) {
        mode = Mode.QUERY
        publish {
            it.copy(
                taskQuery = if (queryAttempts == 0) "正在查询电脑任务" else
                    "正在重试查询电脑任务（" + (queryAttempts + 1) + "/" + QUERY_ATTEMPTS + "）",
            )
        }
        link.sendControl(
            TYPE_TASK_STATUS,
            "",
            JSONObject()
                .put("request", "query")
                .put("query_id", queryId)
                .put("task_ids", JSONArray())
                .put("direction", "serve"),
        )
    }

    private fun handleTaskResult(body: JSONObject) {
        val returned = body.optString("query_id")
        if (mode != Mode.QUERY || returned.isEmpty() || returned != queryId) return
        val array = body.optJSONArray("tasks") ?: JSONArray()
        val views = mutableListOf<TaskView>()
        for (index in 0 until array.length()) {
            val item = array.optJSONObject(index) ?: continue
            views += TaskView(
                taskId = item.optString("task_id"),
                peerName = peerName,
                path = item.optString("path"),
                state = item.optString("state", "pending"),
                sizeBytes = NativeInbox.longValue(item, "size_bytes"),
                transferredBytes = NativeInbox.longValue(item, "transferred_bytes"),
                updatedUtc = item.optString("updated_utc"),
                remote = true,
                peerId = peerId,
            )
        }
        mode = Mode.IDLE
        queryId = ""
        queryAttempts = 0
        publish {
            it.copy(
                remoteTasks = views.take(MAX_TASK_ROWS),
                taskQuery = if (views.isEmpty()) "电脑端暂无任务记录" else "电脑任务 " + views.size + " 项",
            )
        }
    }

    // ----------------------------------------------------------------- errors ---

    private fun handleFailure(body: JSONObject) {
        val categoryName = body.optString("category_name")
        val retryable = body.optBoolean("retryable", false)
        val detail = body.optString("detail")
        val requestingManifest = mode == Mode.MANIFEST
        val friendly = nativeRemoteFailureMessage(categoryName, requestingManifest, detail)
        if (mode == Mode.QUERY) {
            if (retryable && queryAttempts + 1 < QUERY_ATTEMPTS) {
                queryAttempts += 1
                Thread.sleep(400L * queryAttempts)
                val link = transport
                if (link != null) {
                    sendQuery(link)
                    return
                }
            }
            mode = Mode.IDLE
            publish {
                it.copy(
                    taskQuery = "查询电脑任务失败：" + friendly,
                    diagnosticError = "$categoryName: $detail",
                )
            }
            return
        }
        if (current != null) {
            current?.writer?.abort("failed")
            current = null
        }
        pending.clear()
        mode = Mode.IDLE
        publish {
            it.copy(
                receiving = false,
                paused = true,
                currentPath = "",
                currentTransferred = 0L,
                currentTotal = 0L,
                lastError = friendly,
                diagnosticError = "$categoryName: $detail",
                message = friendly,
                manifestState = if (requestingManifest) "获取清单失败：" + friendly else it.manifestState,
            )
        }
        refreshViews()
        loadLocal()
    }

    // ------------------------------------------------------------------ views ---

    private fun refreshViews() {
        val records = inbox.records().filter {
            it.peerId == peerId && it.mappingId == manifestMapping && it.rootId == manifestRoot
        }.associateBy { it.path }
        val entryViews = manifestEntries.map { entry ->
            val record = records[entry.path]?.takeIf {
                it.sizeBytes == entry.sizeBytes && it.digest == entry.digest
            }
            FileView(
                path = entry.path,
                sizeBytes = entry.sizeBytes,
                digest = entry.digest,
                state = recordState(record),
                transferredBytes = record?.transferredBytes ?: 0L,
                taskId = record?.taskId ?: "",
            )
        }
        val resultViews = inbox.records()
            .filter { it.peerId == peerId }
            .sortedByDescending { it.updatedUtc }
            .take(MAX_TASK_ROWS)
            .map {
                FileView(it.path, it.sizeBytes, it.digest, recordState(it), it.transferredBytes, it.taskId)
            }
        val summary = inbox.summary()
        publish {
            it.copy(
                entries = entryViews,
                results = resultViews,
                stagedCount = summary.first,
                stagedBytes = summary.second,
            )
        }
    }

    private fun recordState(record: NativeInbox.Record?): String = when {
        record == null -> "none"
        record.received -> "verified"
        record.state == "failed" -> "failed"
        record.state == "interrupted" -> "interrupted"
        else -> "pending"
    }

    private fun loadLocal() {
        val summary = inbox.summary()
        val views = inbox.records()
            .sortedByDescending { it.updatedUtc }
            .take(MAX_TASK_ROWS)
            .map {
                TaskView(
                    taskId = it.taskId,
                    peerName = peerNameOf(it.peerId),
                    path = it.path,
                    state = recordState(it),
                    sizeBytes = it.sizeBytes,
                    transferredBytes = it.transferredBytes,
                    updatedUtc = it.updatedUtc,
                    remote = false,
                    peerId = it.peerId,
                )
            }
        publish { it.copy(localTasks = views, stagedCount = summary.first, stagedBytes = summary.second) }
    }

    private fun abortCurrent(state: String) {
        val transfer = current ?: return
        runCatching { transfer.writer.abort(state) }
        current = null
        publish { it.copy(receiving = false, currentPath = "", currentTransferred = 0L, currentTotal = 0L) }
    }

    private fun sendError(
        link: Transport,
        taskId: String,
        category: Int,
        name: String,
        retryable: Boolean,
        detail: String,
    ) {
        runCatching {
            link.sendControl(
                TYPE_ERROR,
                taskId,
                JSONObject()
                    .put("category", category)
                    .put("category_name", name)
                    .put("retryable", retryable)
                    .put("detail", detail),
            )
        }
    }

    private fun publish(preserveMessage: Boolean = false, block: (State) -> State) {
        val previous = state.value
        val next = block(previous)
        // Error text is presentation only. Never feed it back into transfer,
        // retry, authority, or persistence decisions.
        val freshFailure = next.lastError.isNotEmpty() && next.lastError != previous.lastError
        val reason = if (next.diagnosticError.isNotEmpty() && next.diagnosticError != previous.diagnosticError)
            next.diagnosticError else next.lastError
        val failure = if (next.lastError.isEmpty()) "" else UserErrors.message(reason)
        val safeDiagnostic = when {
            freshFailure -> UserErrors.diagnostic(reason)
            next.diagnosticError.isEmpty() -> ""
            next.diagnosticError == previous.diagnosticError -> previous.diagnosticError
            else -> UserErrors.diagnostic(next.diagnosticError)
        }
        if (safeDiagnostic.isNotEmpty() && (freshFailure || safeDiagnostic != previous.diagnosticError))
            android.util.Log.w("STSync", safeDiagnostic)
        state.value = next.copy(
            lastError = if (freshFailure) failure else next.lastError,
            message = if (!preserveMessage && freshFailure && next.message != previous.message) failure else next.message,
            manifestState = if (next.manifestState.startsWith("获取清单失败"))
                UserErrors.message(next.manifestState) else next.manifestState,
            taskQuery = if (next.taskQuery.startsWith("查询电脑任务失败"))
                UserErrors.message(next.taskQuery) else next.taskQuery,
            diagnosticError = safeDiagnostic,
        )
    }

    companion object {
        const val CAPABILITY_READ_MANIFEST = "file.read.manifest"
        const val CAPABILITY_READ_CONTENT = "file.read.content"
        const val CAPABILITY_RECEIVE_STAGE = "file.receive.stage"
        const val CAPABILITY_TASK_QUERY = "task.query"

        private const val TYPE_MANIFEST_REQUEST = 6
        private const val TYPE_FILE_REQUEST = 8
        private const val TYPE_TASK_CANCEL = 14
        private const val TYPE_TASK_STATUS = 12
        private const val TYPE_TASK_RESULT = 13
        private const val TYPE_ERROR = 15

        private const val TASK_STATE_PRE_TRANSFER = 3
        private const val TASK_STATE_COMPLETED = 9
        private const val MAX_ENTRIES_PER_BATCH = 32
        private const val MAX_MANIFEST_ENTRIES = 4096
        private const val MAX_TOTAL_BYTES = 64L * 1024 * 1024 * 1024
        private const val MAX_FILE_CHUNK = 1024 * 1024
        private const val MAX_TASK_ROWS = 64
        private const val QUERY_ATTEMPTS = 3
    }
}

// Remote errors describe the computer, not the phone's local staging storage.
// Keep this formatter independent of Android so its stable coded wording can
// be checked without a device or a live transport.
@Suppress("UNUSED_PARAMETER")
internal fun nativeRemoteFailureMessage(categoryName: String, requestingManifest: Boolean, detail: String): String =
    UserErrors.message("$categoryName: $detail")

// A never-started file needs explicit selection in the current manifest. A
// persisted unfinished record is evidence of a previously requested transfer.
internal fun nativeResumeCandidate(state: String, selected: Boolean): Boolean =
    state == "failed" || state == "interrupted" || state == "pending" ||
        (state == "none" && selected)
