package stsync.android

import android.content.Context
import android.net.Uri
import android.util.AtomicFile
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.time.Instant
import java.util.UUID
import java.util.zip.ZipInputStream
import kotlin.coroutines.coroutineContext

internal data class NpmProxyConfig(
    val httpProxy: String = "",
    val httpsProxy: String = "",
    val noProxy: String = "",
)

internal fun resolveNpmRegistry(taskRegistry: String, preferredRegistry: String): String =
    taskRegistry.trim().ifBlank { preferredRegistry.trim() }.ifBlank { "https://registry.npmjs.org" }

internal fun buildProxyConfigFromHostPort(
    host: String?,
    port: Int,
    exclusionList: Array<String>? = null,
): NpmProxyConfig {
    val cleanHost = host?.trim().orEmpty()
    if (cleanHost.isBlank() || port !in 1..65535) return NpmProxyConfig()
    val formattedHost = if (cleanHost.contains(':') && !cleanHost.startsWith('[')) "[$cleanHost]" else cleanHost
    val proxyUrl = "http://$formattedHost:$port"
    val noProxy = exclusionList.orEmpty().map { it.trim() }.filter { it.isNotEmpty() }.joinToString(",")
    return NpmProxyConfig(httpProxy = proxyUrl, httpsProxy = proxyUrl, noProxy = noProxy)
}

internal fun npmCiArguments(cachePath: String, cpu: String, registry: String, noBinLinks: Boolean): List<String> =
    buildList {
        addAll(listOf(
            "ci", "--omit=dev", "--ignore-scripts", "--no-audit", "--no-fund",
            "--no-update-notifier", "--prefer-offline",
            "--cache=$cachePath",
            "--os=android", "--cpu=$cpu", "--registry=$registry",
            "--replace-registry-host=always",
            "--fetch-retries=5",
            "--fetch-retry-mintimeout=2000",
            "--fetch-retry-maxtimeout=15000",
            "--fetch-timeout=30000",
            "--maxsockets=8",
        ))
        if (noBinLinks) add("--no-bin-links")
    }

private fun jsStringLiteral(value: String): String = buildString(value.length + 2) {
    append('"')
    for (ch in value) {
        when (ch) {
            '\\' -> append("\\\\")
            '"' -> append("\\\"")
            '\n' -> append("\\n")
            '\r' -> append("\\r")
            '\t' -> append("\\t")
            '\u2028' -> append("\\u2028")
            '\u2029' -> append("\\u2029")
            else -> append(ch)
        }
    }
    append('"')
}

internal fun buildNpmRunnerScript(
    npmHomePath: String,
    npmTmpPath: String,
    npmCachePath: String,
    npmCliPath: String,
    npmArgsPath: String,
    proxy: NpmProxyConfig = NpmProxyConfig(),
): String = buildString {
    appendLine("const fs=require('node:fs'),path=require('node:path'),dns=require('node:dns'),net=require('node:net');")
    appendLine("try{dns.setDefaultResultOrder('ipv4first');}catch(_){}")
    appendLine("try{if(typeof net.setDefaultAutoSelectFamilyAttemptTimeout==='function')net.setDefaultAutoSelectFamilyAttemptTimeout(1000);}catch(_){}")
    appendLine("process.env.HOME=${jsStringLiteral(npmHomePath)};")
    appendLine("process.env.TMPDIR=${jsStringLiteral(npmTmpPath)};")
    appendLine("process.env.XDG_CACHE_HOME=${jsStringLiteral(npmCachePath)};")
    appendLine("process.env.XDG_CONFIG_HOME=${jsStringLiteral(npmHomePath)};")
    appendLine("process.env.npm_config_cache=${jsStringLiteral(npmCachePath)};")
    if (proxy.httpProxy.isNotBlank()) {
        appendLine("process.env.HTTP_PROXY=${jsStringLiteral(proxy.httpProxy)};")
        appendLine("process.env.http_proxy=${jsStringLiteral(proxy.httpProxy)};")
    }
    if (proxy.httpsProxy.isNotBlank()) {
        appendLine("process.env.HTTPS_PROXY=${jsStringLiteral(proxy.httpsProxy)};")
        appendLine("process.env.https_proxy=${jsStringLiteral(proxy.httpsProxy)};")
    }
    if (proxy.noProxy.isNotBlank()) {
        appendLine("process.env.NO_PROXY=${jsStringLiteral(proxy.noProxy)};")
        appendLine("process.env.no_proxy=${jsStringLiteral(proxy.noProxy)};")
    }
    appendLine("const cli=path.join(${jsStringLiteral(npmCliPath)});")
    appendLine("const args=JSON.parse(fs.readFileSync(path.join(${jsStringLiteral(npmArgsPath)}),'utf8'));")
    appendLine("process.argv=['node',cli,...args];")
    appendLine("process.exit=(code)=>{process.exitCode=Number.isInteger(code)?code:0};")
    append("require(cli);")
}

internal fun formatNpmTimeoutHint(resolvedRegistry: String): String =
    if (resolvedRegistry.contains("npmmirror.com", ignoreCase = true)) {
        "下载依赖超时（ETIMEDOUT），无法顺畅访问 $resolvedRegistry，建议检查网络/代理或在设置中切换其他 npm 镜像源（如 https://mirrors.cloud.tencent.com/npm/ 或官方源）后重试。"
    } else {
        "下载依赖超时（ETIMEDOUT），无法顺畅访问 $resolvedRegistry，建议检查网络/代理或在设置中切换 npm 镜像源（如 https://registry.npmmirror.com ）后重试。"
    }

data class SetupTask(
    val id: String,
    val source: String,
    val operation: String,
    val state: String,
    val stage: String,
    val detail: String,
    val sourceUri: String = "",
    val sourcePath: String = "",
    val peerId: String = "",
    val mappingId: String = "",
    val rootId: String = "",
    val mirror: String = "",
    val npmRegistry: String = "",
    val commit: String = "",
    val verifiedSourceDigest: String = "",
    val stagingPath: String = "",
    val recoveryPath: String = "",
    val localChanges: Int = 0,
    val allowLocalChanges: Boolean = false,
    val cancelRequested: Boolean = false,
    val updatedAt: String = Instant.now().toString(),
    val bootstrapJobId: String = "",
    val bootstrapAttemptId: String = "",
    val bootstrapTargetToken: String = "",
    val safEnumerationVersion: Int = 0,
    val keepRecoveryPoint: Boolean = true,
)

/** Durable setup/update requests. Interrupted work remains visible and can be resumed. */
class SetupTaskStore(context: Context) {
    private val directory = File(context.filesDir, "setup").apply { mkdirs() }
    private val file = File(directory, "tasks.json")
    private val atomic = AtomicFile(file)
    private val instanceRoot = File(context.filesDir, "embedded")

    fun tasks(): List<SetupTask> = synchronized(historyMonitor) {
        val rows = read().getJSONArray("tasks")
        List(rows.length()) { index -> decode(rows.getJSONObject(index)) }.also { tasks ->
            val ids = tasks.map { it.id }
            require(ids.all { it.isNotBlank() } && ids.toSet().size == ids.size) { "安装任务标识缺失或重复，原记录已保留" }
            tasks.forEach { setupTaskHistoryTime(it.updatedAt) }
        }.sortedByDescending { setupTaskHistoryTime(it.updatedAt) }
    }

    fun get(id: String): SetupTask? = tasks().firstOrNull { it.id == id }

    fun create(task: SetupTask): SetupTask = mutate { rows ->
        val previous = rows.firstOrNull { it.id == task.id }
        require(previous == null || previous == task || task.id !in pendingSetupTaskIds(instanceRoot)) {
            "任务已关联未完成切换，不能用新任务覆盖原状态"
        }
        rows.removeAll { it.id == task.id }
        rows += task
        task
    }

    fun update(id: String, transform: (SetupTask) -> SetupTask): SetupTask? = mutate { rows ->
        val index = rows.indexOfFirst { it.id == id }
        if (index < 0) null else transform(rows[index]).copy(updatedAt = Instant.now().toString()).also { rows[index] = it }
    }

    fun delete(id: String): Boolean = mutate { rows ->
        if (id in pendingSetupTaskIds(instanceRoot)) return@mutate false
        rows.removeAll { it.id == id }
    }

    fun clearAll(): Int = mutate { rows ->
        val protectedIds = pendingSetupTaskIds(instanceRoot)
        val before = rows.size
        rows.removeAll { it.id !in protectedIds }
        before - rows.size
    }

    fun recoverInterrupted() {
        mutate { rows ->
            rows.indices.forEach { index ->
                val task = rows[index]
                if (task.state in ACTIVE_STATES) {
                    rows[index] = task.copy(
                        state = "interrupted",
                        stage = "recovery",
                        detail = "应用已重新启动。已保存的文件仍可继续准备。",
                        cancelRequested = false,
                        updatedAt = Instant.now().toString(),
                    )
                }
            }
            Unit
        }
    }

    private fun read(): JSONObject {
        val committed = readCommittedSetupTaskHistory(file)
            ?: return JSONObject().put("schema", 1).put("tasks", JSONArray())
        return JSONObject(committed.toString(Charsets.UTF_8)).also {
            require(it.getInt("schema") == 1) { "安装任务记录格式无效，原记录已保留" }
            it.getJSONArray("tasks")
        }
    }

    private fun <T> mutate(action: (MutableList<SetupTask>) -> T): T = synchronized(historyMonitor) {
        val before = tasks().associateBy { it.id }
        val rows = before.values.toMutableList()
        val result = action(rows)
        val changed = rows.filter { before[it.id] != it }.mapTo(mutableSetOf()) { it.id }
        val retained = retainedSetupTaskIds(rows.map { SetupTaskHistoryStamp(it.id, it.updatedAt) },
            pendingSetupTaskIds(instanceRoot), changed)
        val encoded = JSONObject().put("schema", 1).put("tasks", JSONArray().apply {
            rows.filter { it.id in retained }.sortedByDescending { setupTaskHistoryTime(it.updatedAt) }
                .forEach { put(encode(it)) }
        }).toString().toByteArray(Charsets.UTF_8)
        var output: FileOutputStream? = null
        try {
            output = atomic.startWrite()
            output.write(encoded)
            atomic.finishWrite(output)
        } catch (error: Exception) {
            if (output != null) atomic.failWrite(output)
            throw error
        }
        result
    }

    internal fun encode(task: SetupTask) = JSONObject()
        .put("id", task.id).put("source", task.source).put("operation", task.operation)
        .put("state", task.state).put("stage", task.stage).put("detail", task.detail)
        .put("sourceUri", task.sourceUri).put("sourcePath", task.sourcePath)
        .put("peerId", task.peerId).put("mappingId", task.mappingId).put("rootId", task.rootId)
        .put("mirror", task.mirror).put("npmRegistry", task.npmRegistry).put("commit", task.commit)
        .put("verifiedSourceDigest", task.verifiedSourceDigest).put("stagingPath", task.stagingPath).put("recoveryPath", task.recoveryPath)
        .put("localChanges", task.localChanges).put("allowLocalChanges", task.allowLocalChanges)
        .put("cancelRequested", task.cancelRequested).put("updatedAt", task.updatedAt)
        .put("bootstrapJobId", task.bootstrapJobId).put("bootstrapAttemptId", task.bootstrapAttemptId)
        .put("bootstrapTargetToken", task.bootstrapTargetToken)
        .put("safEnumerationVersion", task.safEnumerationVersion)
        .put("keepRecoveryPoint", task.keepRecoveryPoint)

    internal fun decode(value: JSONObject) = SetupTask(
        id = value.optString("id"), source = value.optString("source"), operation = value.optString("operation"),
        state = value.optString("state"), stage = value.optString("stage"), detail = value.optString("detail"),
        sourceUri = value.optString("sourceUri"), sourcePath = value.optString("sourcePath"),
        peerId = value.optString("peerId"), mappingId = value.optString("mappingId"), rootId = value.optString("rootId"),
        mirror = value.optString("mirror"), npmRegistry = value.optString("npmRegistry"), commit = value.optString("commit"),
        verifiedSourceDigest = value.optString("verifiedSourceDigest"), stagingPath = value.optString("stagingPath"), recoveryPath = value.optString("recoveryPath"),
        localChanges = value.optInt("localChanges"), allowLocalChanges = value.optBoolean("allowLocalChanges"),
        cancelRequested = value.optBoolean("cancelRequested"), updatedAt = value.optString("updatedAt"),
        bootstrapJobId = value.optString("bootstrapJobId"), bootstrapAttemptId = value.optString("bootstrapAttemptId"),
        bootstrapTargetToken = value.optString("bootstrapTargetToken"),
        safEnumerationVersion = value.optInt("safEnumerationVersion"),
        keepRecoveryPoint = setupKeepsRecoveryPoint(value),
    )

    companion object {
        private val historyMonitor = Any()
        private val ACTIVE_STATES = setOf("queued", "running", "downloading", "importing", "dependencies", "switching")
    }
}

data class ComputerSourceGroup(
    val peerId: String,
    val mappingId: String,
    val rootId: String,
    val files: List<NativeInbox.Record>,
) {
    val totalBytes: Long get() = files.sumOf { it.sizeBytes }
}

/** One controller owns initialization, package preparation, updates and recovery. */
class AndroidSetupManager(private val context: Context) {
    val store = SetupTaskStore(context)
    private val inbox = NativeInbox(context)
    private val runtime = RuntimeStore(context, "embedded")
    private val root = File(context.filesDir, "embedded")
    private val activeSource = File(root, "tavern")
    private val setupRoot = File(context.filesDir, "setup").apply { mkdirs() }

    fun createGithubInstall(mirror: String, npmRegistry: String) = create(
        source = "github", operation = "install", mirror = mirror.trim(), npmRegistry = npmRegistry.trim(),
    )

    fun createSafImport(treeUri: Uri, relativePath: String) = create(
        source = "folder", operation = "install", sourceUri = treeUri.toString(), sourcePath = relativePath,
        npmRegistry = AppPreferences(context).npmRegistry,
    )

    fun needsSourceSwitchRecovery(): Boolean = hasPendingSourceSwitch(root)

    fun createSourceSwitchRecovery() = create(source = "recovery", operation = "recover_pending")

    fun createComputerImport(group: ComputerSourceGroup, rootPath: String) = create(
        source = "computer", operation = "install", sourcePath = rootPath,
        peerId = group.peerId, mappingId = group.mappingId, rootId = group.rootId,
        npmRegistry = AppPreferences(context).npmRegistry,
    )

    suspend fun createBootstrapImport(jobId: String, replaceExistingConfirmed: Boolean = false, keepRecoveryPoint: Boolean = true): SetupTask = withContext(Dispatchers.IO) {
        require(BootstrapProtocol.ENABLED) { "大实例初始化尚未通过联合验收" }
        val descriptor = InstanceBootstrapStore(context).use { it.verifiedDescriptor(jobId) }
        requireBootstrapReplacementConfirmed(activeSource.exists() || runtime.instance().managed, replaceExistingConfirmed)
        store.create(SetupTask(id = UUID.randomUUID().toString(), source = BOOTSTRAP_SOURCE,
            operation = "install", state = "queued", stage = "queued", detail = "等待导入已完整核验的初始化作业",
            peerId = descriptor.peerId, mappingId = descriptor.mappingId, rootId = descriptor.rootId,
            npmRegistry = AppPreferences(context).npmRegistry,
            bootstrapJobId = jobId, bootstrapTargetToken = bootstrapTargetToken(), keepRecoveryPoint = keepRecoveryPoint))
    }

    private fun bootstrapTargetToken(): String {
        val instance = runtime.instance()
        val key = if (activeSource.exists()) java.nio.file.Files.readAttributes(activeSource.toPath(),
            java.nio.file.attribute.BasicFileAttributes::class.java).fileKey()?.toString().orEmpty() else ""
        return BootstrapFiles.digest(BootstrapProtocol.canonical(JSONObject().put("managed", instance.managed)
            .put("install_path", instance.installPath).put("data_root", instance.dataRoot).put("source", instance.source)
            .put("commit", instance.commit).put("recovery_path", instance.recoveryPath)
            .put("present", activeSource.exists()).put("file_key", key)).toByteArray(Charsets.UTF_8))
    }

    private fun checkBootstrapTarget(task: SetupTask) {
        require(task.bootstrapTargetToken.isNotBlank() && task.bootstrapTargetToken == bootstrapTargetToken()) {
            "待替换实例已变化，请重新确认并创建初始化安装任务"
        }
    }

    fun isAlreadyAtVerifiedRelease(current: RuntimeInstance?): Boolean {
        if (current == null || !current.managed) return false
        val manifest = runCatching {
            JSONObject(context.assets.open("embedded-components.json").bufferedReader().use {
                it.readText().removePrefix("\uFEFF")
            })
        }.getOrNull() ?: return false
        val pinnedCommit = manifest.optString("sourceCommit").trim()
        return pinnedCommit.isNotEmpty() && current.commit.trim().equals(pinnedCommit, ignoreCase = true)
    }

    fun createGithubUpdate(
        mirror: String,
        npmRegistry: String,
        allowLocalChanges: Boolean = false,
        keepRecoveryPoint: Boolean = runtime.instance().source in MIGRATED_SOURCES,
    ) = create(
        source = "github", operation = "update", mirror = mirror.trim(), npmRegistry = npmRegistry.trim(),
        allowLocalChanges = allowLocalChanges, keepRecoveryPoint = keepRecoveryPoint,
    )

    private fun create(
        source: String,
        operation: String,
        sourceUri: String = "",
        sourcePath: String = "",
        peerId: String = "",
        mappingId: String = "",
        rootId: String = "",
        mirror: String = "",
        npmRegistry: String = "",
        allowLocalChanges: Boolean = false,
        keepRecoveryPoint: Boolean = true,
    ): SetupTask = store.create(SetupTask(
        id = UUID.randomUUID().toString(), source = source, operation = operation, state = "queued",
        stage = "queued", detail = "等待开始", sourceUri = sourceUri, sourcePath = sourcePath,
        peerId = peerId, mappingId = mappingId, rootId = rootId, mirror = mirror, npmRegistry = npmRegistry,
        allowLocalChanges = allowLocalChanges, keepRecoveryPoint = keepRecoveryPoint,
    ))

    fun cancel(id: String) { store.update(id) { it.copy(cancelRequested = true, detail = "正在取消") } }

    fun resume(id: String, mirror: String, npmRegistry: String): SetupTask? {
        val existing = store.get(id) ?: return null
        if (existing.source == "archive") return null
        return store.update(id) { task ->
            task.copy(
                mirror = if (task.source == "github") mirror.trim() else task.mirror,
                npmRegistry = npmRegistry.trim(),
                state = "queued",
                stage = "queued",
                detail = "正在继续上次任务",
                cancelRequested = false,
            )
        }
    }

    fun requestLocalChangeConfirmation(id: String) {
        store.update(id) { it.copy(allowLocalChanges = true, state = "queued", stage = "queued", detail = "已确认建立恢复点后继续更新", cancelRequested = false) }
    }

    suspend fun run(id: String) = setupMutex.withLock { runExclusive(id) }

    private suspend fun runExclusive(id: String) = withContext(Dispatchers.IO) {
        val task = requireNotNull(store.get(id)) { "任务记录已失效" }
        if (task.state == "succeeded") return@withContext
        try {
            EmbeddedHost.requireToolExited(context)
        } catch (error: EmbeddedHost.ToolExitUnconfirmed) {
            update(id, "failed", task.stage, requireNotNull(error.message))
            throw error
        }
        AppLogStore.begin(context, "setup:$id")
        AppLogStore.record(context, "setup:$id", AppLogLevel.INFO, "开始任务：source=${task.source} operation=${task.operation}")
        if (task.source == "folder") {
            try {
                requireVerifiedSetupSafStaging(task.stagingPath, task.safEnumerationVersion)
            } catch (error: IllegalArgumentException) {
                update(id, "failed", "checking", error.message.orEmpty())
                throw error
            }
        }
        if (task.operation == "recover_pending") {
            recoverSourceSwitchOnly(id, task)
            return@withContext
        }
        try {
            if (task.source == BOOTSTRAP_SOURCE) {
                require(BootstrapProtocol.ENABLED) { "大实例初始化尚未通过联合验收" }
                require(task.operation == "install" && task.bootstrapJobId.isNotBlank())
            }
            update(id, "running", "checking", "正在检查运行状态和存储位置")
            checkCancelled(id)
            if (hasPendingSourceSwitch(root)) {
                stopRuntime(id)
                recoverPendingSwitches()
            }
            if (task.operation == "restore") {
                restore(task)
                update(id, "succeeded", "complete", "已恢复所选版本")
                File(root, "recovery/$id/pending.json").delete()
                return@withContext
            }
            if (task.operation == "update" && task.stagingPath.isBlank()) {
                val currentInstance = runtime.instance()
                require(activeSource.isDirectory) { "当前没有可更新的酒馆实例" }
                require(currentInstance.source in UPDATEABLE_SOURCES) {
                    "当前实例来源暂不支持官方版本更新"
                }
                if (!File(setupRoot, CandidateRuntimeAssets.baselineName(activeSource, currentInstance.commit)).isFile) {
                    update(id, "running", "baseline", "正在保存当前源码版本基准")
                    writeBaseline(activeSource, currentInstance.commit)
                }
                val changed = localChanges(activeSource)
                store.update(id) { it.copy(localChanges = changed, detail = "发现 $changed 处本地改动") }
                if (changed > 0 && !task.allowLocalChanges) {
                    update(id, "needs_confirmation", "local_changes", "发现 $changed 处本地改动。确认后会先保存恢复点。", changes = changed)
                    return@withContext
                }
            }
            if (task.source == BOOTSTRAP_SOURCE) checkBootstrapTarget(task) else stopRuntime(id)
            var runtimeProjection: BootstrapRuntimeProjection.Attempt? = null
            val incoming = when {
                task.source == BOOTSTRAP_SOURCE -> {
                    val original = importBootstrap(id, task)
                    val current = requireNotNull(store.get(id))
                    val adapter = BootstrapImportAdapter(context)
                    val check = bootstrapCancellation(id)
                    val prepared = adapter.reopen(current.bootstrapJobId, current.bootstrapAttemptId, false, check)
                    if (prepared.job.version == 2) {
                        val projStart = System.currentTimeMillis()
                        AppLogStore.record(context, "setup:$id", AppLogLevel.INFO, "[projection] 开始派生运行副本 job=${current.bootstrapJobId} files=${prepared.job.files} bytes=${NativeInbox.formatBytes(prepared.job.bytes)}")
                        val projection = BootstrapRuntimeProjection(context).create(adapter, current.bootstrapJobId, current.bootstrapAttemptId, check)
                        AppLogStore.record(context, "setup:$id", AppLogLevel.INFO, "[projection] 运行副本创建完成，耗时 ${System.currentTimeMillis() - projStart} ms dir=${projection.directory.name}")
                        runtimeProjection = projection
                        store.update(id) { it.copy(stagingPath = projection.directory.absolutePath) }
                        projection.directory
                    } else original
                }
                task.stagingPath.isNotBlank() && File(task.stagingPath).isDirectory &&
                    (task.source != "github" || canReuseVerifiedSource(task)) -> File(task.stagingPath)
                task.source == "github" -> downloadGithub(id, task)
                task.source == "folder" -> importSaf(id, task)
                task.source == "computer" -> importComputer(id, task)
                else -> error("不支持的初始化来源")
            }
            checkCancelled(id)
            require(File(incoming, "server.js").isFile && File(incoming, "package-lock.json").isFile) {
                "选定内容不是完整的酒馆源码目录"
            }
            val version = readVersion(incoming)
            if (runtimeProjection != null || !dependenciesPrepared(incoming)) {
                update(id, "dependencies", "dependencies", "正在为本机架构准备酒馆依赖")
                prepareNpm(id, incoming, task.npmRegistry, noBinLinks = runtimeProjection != null)
            }
            checkCancelled(id)
            require(dependenciesPrepared(incoming)) { "依赖准备未生成有效目录" }
            if (task.source == "github") CandidateRuntimeAssets.load(context).verifyInstalled(incoming)
            update(id, "switching", "verify", "正在核对入口并保存恢复点")
            var browserStateStage: File? = null
            val dataRoot = if (task.source == BOOTSTRAP_SOURCE) {
                val current = requireNotNull(store.get(id))
                val adapter = BootstrapImportAdapter(context)
                val projection = runtimeProjection
                val prepared = if (projection != null) {
                    val verified = projection.admit(adapter, ::dependenciesPrepared, bootstrapCancellation(id))
                    projection.requireReady(current.bootstrapJobId, current.bootstrapAttemptId, incoming)
                    verified
                } else adapter.reopen(current.bootstrapJobId, current.bootstrapAttemptId, true, bootstrapCancellation(id))
                if (projection == null) require(prepared.sourceDirectory.canonicalFile == incoming.canonicalFile)
                if (prepared.job.browserStateJson.isNotEmpty()) {
                    browserStateStage = BootstrapImportAdapter(context).stageBrowserState(current.bootstrapJobId, current.bootstrapAttemptId, bootstrapCancellation(id))
                } else require(!File(incoming, BootstrapBrowserState.PATH).exists()) { "Browser sidecar lacks authenticated metadata" }
                checkBootstrapTarget(task)
                stopRuntime(id)
                prepared.dataDirectory
            } else importDataIfPresent(id, incoming)
            if (task.source != BOOTSTRAP_SOURCE) findSourceRootAndBaseline(incoming, store.get(id) ?: task)
            coroutineContext.ensureActive()
            checkCancelled(id)
            if (task.source == BOOTSTRAP_SOURCE) checkBootstrapTarget(task)
            runtimeProjection?.let { projection ->
                val current = requireNotNull(store.get(id))
                projection.admit(BootstrapImportAdapter(context), ::dependenciesPrepared, bootstrapCancellation(id))
                projection.requireReady(current.bootstrapJobId, current.bootstrapAttemptId, incoming)
                checkBootstrapTarget(current)
            }
            switchSource(id, incoming, version, task)
            val port = EmbeddedHost.reserveFreshPort(context, runtime.instance().port)
            runtime.update {
                it.copy(
                    managed = true, state = "stopped", desiredState = "stopped", version = version,
                    installPath = activeSource.absolutePath, dataRoot = dataRoot.absolutePath,
                    logPath = File(root, "runtime.log").absolutePath, port = port, httpReady = false,
                    processId = null, processStartTicks = "", host = "embedded",
                    source = task.source, commit = store.get(id)?.commit.orEmpty(),
                    recoveryPath = store.get(id)?.recoveryPath.orEmpty(), accessUri = task.sourceUri,
                    detail = "源码与本机依赖已准备，可以启动酒馆",
                )
            }
            EmbeddedHost.configure(context, browserStateStage)
            val completionDetail = when {
                task.operation == "update" -> "酒馆已更新完成"
                task.source == "folder" -> "本地酒馆已导入完成"
                task.source == BOOTSTRAP_SOURCE -> "电脑酒馆已导入完成"
                task.source == "bundled" -> "随包酒馆已准备完成"
                else -> "酒馆已安装完成"
            }
            update(id, "succeeded", "complete", completionDetail)
            finishCommittedSwitch(File(root, "recovery/$id"))
            if (task.source == BOOTSTRAP_SOURCE) {
                runCatching {
                    // Release intermediate staging copies while preserving the active dataRoot
                    // and any dataRoot still referenced by saved recovery points.
                    File(root, "bootstrap-runtime").deleteRecursively()
                    val protectedRoots = buildSet {
                        add(dataRoot.canonicalFile.canonicalPath)
                        File(root, "recovery").listFiles()?.forEach { recDir ->
                            val meta = File(recDir, "runtime.json")
                            if (meta.isFile) {
                                val ref = runCatching { JSONObject(meta.readText()).optString("dataRoot") }.getOrDefault("")
                                if (ref.isNotBlank()) runCatching { add(File(ref).canonicalFile.canonicalPath) }
                            }
                        }
                    }
                    File(root, "bootstrap-imports").listFiles()?.forEach { attemptDir ->
                        val prefix = attemptDir.canonicalPath + File.separator
                        if (protectedRoots.any { it.startsWith(prefix) }) {
                            File(attemptDir, "source").deleteRecursively()
                        } else {
                            attemptDir.deleteRecursively()
                        }
                    }
                    val currentJobId = store.get(id)?.bootstrapJobId.orEmpty().ifBlank { task.bootstrapJobId }
                    if (currentJobId.isNotBlank()) {
                        val jobPeer = runCatching {
                            InstanceBootstrapStore(context.applicationContext).use { bs ->
                                bs.readRecentJobsPreserving(32).firstOrNull { it.jobId == currentJobId }?.peerId
                            }
                        }.getOrNull()
                        if (!jobPeer.isNullOrBlank()) {
                            val jobDir = File(
                                File(context.filesDir, "instance-bootstrap"),
                                BootstrapFiles.isolatedJobName(jobPeer, currentJobId),
                            )
                            if (jobDir.isDirectory) jobDir.deleteRecursively()
                        }
                    }
                }.onFailure { err ->
                    AppLogStore.record(context, "setup:$id", AppLogLevel.WARNING, "[cleanup] 清理暂存目录未完全成功：${err.message}")
                }
            }
            runtime.operation("tavern.install", "succeeded", id, "首次设置已完成")
        } catch (error: EmbeddedHost.ToolExitUnconfirmed) {
            val detail = requireNotNull(error.message)
            update(id, "failed", "dependencies", detail)
            runtime.operation("tavern.install", "failed", id, detail)
            throw error
        } catch (error: CancellationException) {
            val recovered = runCatching { recoverPendingSwitches() }
                .onFailure { err ->
                    android.util.Log.e("STSync", "recoverPendingSwitches failed on cancel: id=$id", err)
                    AppLogStore.record(context, "setup:$id", AppLogLevel.ERROR, "取消后回滚未完成切换失败：${err.message}")
                }
            if (recovered.isSuccess) {
                runCatching { File(root, "bootstrap-runtime").deleteRecursively() }
            }
            update(id, "cancelled", "cancelled", "已取消，可重新开始")
            runtime.operation("tavern.install", "cancelled", id, "初始化任务已取消")
            throw error
        } catch (error: Exception) {
            android.util.Log.e("STSync", "Setup task failed: id=$id", error)
            val traceSnippet = error.stackTraceToString().lineSequence().take(12).joinToString("\n")
            AppLogStore.record(context, "setup:$id", AppLogLevel.ERROR, "${error.javaClass.simpleName}: ${error.message}\n$traceSnippet")
            val recovered = runCatching { recoverPendingSwitches() }
                .onFailure { err ->
                    android.util.Log.e("STSync", "recoverPendingSwitches failed on error: id=$id", err)
                    AppLogStore.record(context, "setup:$id", AppLogLevel.ERROR, "失败后回滚未完成切换失败：${err.message}")
                }
            if (recovered.isSuccess) {
                runCatching { File(root, "bootstrap-runtime").deleteRecursively() }
            }
            val current = store.get(id)
            val raw = error.message?.trim().orEmpty()
            val userDetail = when {
                raw.isEmpty() || raw.equals("Failed requirement.", ignoreCase = true) ->
                    "导入校验未通过（ST-E4002），请重新尝试迁移或查看诊断日志。"
                raw.contains("ST-E") -> raw
                else -> {
                    val friendly = UserErrors.message(raw)
                    if (friendly.contains(raw)) friendly else "$raw（$friendly）"
                }
            }
            if (current?.state !in setOf("needs_confirmation", "failed")) {
                update(id, "failed", current?.stage ?: "failed", userDetail)
            }
            runtime.operation("tavern.install", "failed", id, userDetail.take(500))
            throw IllegalStateException(userDetail, error)
        }
    }

    suspend fun restoreRecovery(recoveryPath: String): SetupTask = withContext(Dispatchers.IO) {
        val task = create("recovery", "restore", sourcePath = recoveryPath)
        run(task.id)
        store.get(task.id) ?: task
    }

    suspend fun importArchivePackage(
        uri: Uri,
        keepRecoveryPoint: Boolean = true,
        onProgress: (String) -> Unit = {},
    ): String = setupMutex.withLock {
        withContext(Dispatchers.IO) {
            val id = UUID.randomUUID().toString()
            val staging = File(root, "staging/archive-$id")
            try {
                onProgress("正在停止运行中的酒馆…")
                stopRuntime(id)
                if (hasPendingSourceSwitch(root)) {
                    onProgress("正在恢复上一次未完成的切换…")
                    RuntimeLease.exclusive(context) {
                        recoverPendingSwitches()
                    }
                    require(!hasPendingSourceSwitch(root)) { "存在未完成的版本切换且未能自动恢复，已中止本次导入" }
                }
                onProgress("正在解压备份包…")
                val manifest = ArchivePackageManager.unpackContentToDirectory(
                    context = context,
                    uri = uri,
                    destination = staging,
                ) { progress ->
                    onProgress(progress.label)
                }

                if (manifest.layout == ArchivePackageManager.LAYOUT_DATA_ONLY) {
                    require(activeSource.isDirectory && File(activeSource, "server.js").isFile) {
                        "当前手机尚未安装酒馆程序，请先安装酒馆或导入完整备份包"
                    }
                    RuntimeLease.exclusive(context) {
                        val previous = runtime.instance()
                        if (keepRecoveryPoint) {
                            onProgress("正在保存当前酒馆还原点…")
                            val recoveryDir = File(root, "recovery/$id").apply { mkdirs() }
                            val recTavern = File(recoveryDir, "tavern")
                            val recData = File(recoveryDir, "data")
                            activeSource.copyRecursively(recTavern, overwrite = true)
                            val prevData = previous.dataRoot.takeIf { it.isNotBlank() }?.let(::File)
                            if (prevData != null && prevData.isDirectory) {
                                prevData.copyRecursively(recData, overwrite = true)
                            }
                            File(recoveryDir, "runtime.json").writeText(
                                JSONObject()
                                    .put("source", previous.source)
                                    .put("commit", previous.commit)
                                    .put("version", previous.version)
                                    .put("dataRoot", recData.absolutePath)
                                    .put("fullBackup", true)
                                    .put("accessUri", previous.accessUri)
                                    .put("installPath", previous.installPath)
                                    .toString(),
                            )
                        }
                        onProgress("正在导入用户资料…")
                        val dest = File(root, "data-imports/$id")
                        if (dest.exists()) dest.deleteRecursively()
                        dest.parentFile?.mkdirs()
                        if (!staging.renameTo(dest)) {
                            staging.copyRecursively(dest, overwrite = true)
                            staging.deleteRecursively()
                            require(dest.isDirectory) { "无法写入用户资料目录" }
                        }
                        File(dest, ".stsync-import-complete").writeText(id)
                        runtime.update {
                            it.copy(
                                state = "stopped",
                                desiredState = "stopped",
                                dataRoot = dest.absolutePath,
                                httpReady = false,
                                processId = null,
                                processStartTicks = "",
                                detail = "已导入备份包中的用户资料",
                            )
                        }
                        EmbeddedHost.configure(context)
                    }
                    "已导入备份包中的用户资料。"
                } else {
                    val sourceDir = ArchivePackageManager.findTavernRoot(staging, manifest.tavernSubpath)
                        ?: error("备份包缺少完整的酒馆程序（未找到 server.js）")
                    val siblingExtras = ArchivePackageManager.collectSiblingExtras(staging, sourceDir)
                    val launcherShell = ArchivePackageManager.collectLauncherShellFiles(staging, sourceDir)
                    val relativeTavernSubpath = if (sourceDir.canonicalPath != staging.canonicalPath) {
                        sourceDir.canonicalPath
                            .removePrefix(staging.canonicalPath + File.separator)
                            .replace(File.separatorChar, '/')
                    } else {
                        ""
                    }

                    val version = manifest.tavernVersion.ifBlank { readVersion(sourceDir) }
                    if (!hasDependencyTree(sourceDir) && File(sourceDir, "package-lock.json").isFile) {
                        onProgress("正在为手机准备酒馆依赖…")
                        prepareNpm(id, sourceDir, AppPreferences(context).npmRegistry, noBinLinks = false)
                    }
                    onProgress("正在导入用户资料…")
                    val dataRoot = importDataIfPresent(id, sourceDir)
                    onProgress("正在切换酒馆并保存还原点…")
                    val syntheticTask = store.create(
                        SetupTask(
                            id = id,
                            source = "archive",
                            operation = "install",
                            state = "running",
                            stage = "switching",
                            detail = "正在从备份包导入完整酒馆",
                            keepRecoveryPoint = keepRecoveryPoint,
                        ),
                    )
                    try {
                        switchSource(id, sourceDir, version, syntheticTask)
                    } catch (err: Exception) {
                        val errDetail = err.message?.takeIf { m -> m.isNotBlank() } ?: "切换酒馆失败"
                        store.update(id) {
                            it.copy(
                                state = "failed",
                                stage = "switching",
                                detail = errDetail,
                            )
                        }
                        runCatching { recoverPendingSwitches() }
                        store.update(id) {
                            it.copy(
                                state = "failed",
                                stage = "switching",
                                detail = errDetail,
                            )
                        }
                        throw err
                    }
                    var importedExtraCount = 0
                    val recoveryDir = File(root, "recovery/$id")
                    val extrasRoot = AttachedExtrasStore.rootDir(context)
                    val extrasStageDir = File(extrasRoot.parentFile, "${extrasRoot.name}.stsync-stage-$id")
                    val extrasBackupDir = File(extrasRoot.parentFile, "${extrasRoot.name}.stsync-backup-$id")
                    val shellDir = AttachedExtrasStore.launcherShellDir(context)
                    val shellTmp = File(shellDir.parentFile, "${shellDir.name}.stsync-tmp-$id")
                    val shellOld = File(shellDir.parentFile, "${shellDir.name}.stsync-old-$id")
                    val willClearShell = launcherShell == null || launcherShell.second.isEmpty()
                    val shellHadOldAtStart = shellDir.exists()
                    val previousTavernSubpath = AttachedExtrasStore.savedTavernSubpath(context)
                    val existingExtraNames = siblingExtras
                        .filter { File(extrasRoot, it.name).exists() }
                        .map { it.name }
                        .toSet()
                    val addedOnlyExtraNames = siblingExtras
                        .map { it.name }
                        .filterNot { it in existingExtraNames }
                    var extrasCommitted = false
                    try {
                        if (siblingExtras.isNotEmpty() || !willClearShell || shellHadOldAtStart || relativeTavernSubpath.isNotEmpty()) {
                            writeExtrasSwitchJournal(
                                directory = recoveryDir,
                                extrasRoot = extrasRoot,
                                extrasBackupDir = extrasBackupDir,
                                extrasStageDir = extrasStageDir,
                                replacedNames = existingExtraNames.toList(),
                                addedOnlyNames = addedOnlyExtraNames,
                                shellDir = shellDir,
                                shellOld = shellOld,
                                shellTmp = shellTmp,
                                shellHadOld = shellHadOldAtStart,
                                shellInstalling = !willClearShell,
                                previousTavernSubpath = previousTavernSubpath,
                            )
                        }
                        if (siblingExtras.isNotEmpty()) {
                            onProgress("正在保存 ${siblingExtras.size} 个附加目录…")
                            if (extrasStageDir.exists()) extrasStageDir.deleteRecursively()
                            if (extrasBackupDir.exists()) extrasBackupDir.deleteRecursively()
                            require(extrasStageDir.mkdirs()) { "无法创建附加项暂存目录" }
                            require(extrasBackupDir.mkdirs()) { "无法创建附加项备份目录" }
                            val stagedPairs = siblingExtras.map { extra ->
                                val staged = File(extrasStageDir, extra.name)
                                val copied = if (extra.isDirectory) {
                                    extra.copyRecursively(staged, overwrite = true)
                                } else {
                                    extra.copyTo(staged, overwrite = true)
                                    staged.exists()
                                }
                                require(copied) { "附加项写入失败：${extra.name}" }
                                extra to staged
                            }
                            stagedPairs.forEach { (extra, staged) ->
                                val target = File(extrasRoot, extra.name)
                                val backupSlot = File(extrasBackupDir, extra.name)
                                val hadOld = target.exists()
                                if (hadOld) {
                                    require(target.renameTo(backupSlot)) { "无法暂存旧附加项：${extra.name}" }
                                }
                                if (!staged.renameTo(target)) {
                                    if (hadOld && backupSlot.exists()) backupSlot.renameTo(target)
                                    error("无法替换附加项：${extra.name}")
                                }
                                importedExtraCount++
                            }
                        }
                        if (!willClearShell) {
                            onProgress("正在保留 SillyTavern-Launcher 外壳…")
                            if (shellTmp.exists()) shellTmp.deleteRecursively()
                            if (shellOld.exists()) shellOld.deleteRecursively()
                            require(shellTmp.mkdirs()) { "无法创建外壳暂存目录" }
                            launcherShell!!.second.forEach { item ->
                                val target = File(shellTmp, item.name)
                                val copied = if (item.isDirectory) {
                                    item.copyRecursively(target, overwrite = true)
                                } else {
                                    item.copyTo(target, overwrite = true)
                                    target.exists()
                                }
                                require(copied) { "外壳文件写入失败：${item.name}" }
                            }
                            if (shellHadOldAtStart) {
                                require(shellDir.renameTo(shellOld)) { "无法暂存旧外壳目录" }
                            }
                            if (!shellTmp.renameTo(shellDir)) {
                                if (shellHadOldAtStart && shellOld.exists()) shellOld.renameTo(shellDir)
                                error("无法启用新外壳目录")
                            }
                        } else if (shellHadOldAtStart) {
                            if (shellOld.exists()) shellOld.deleteRecursively()
                            if (!shellDir.renameTo(shellOld)) {
                                AttachedExtrasStore.clearLauncherShell(context)
                            }
                        }
                        if (relativeTavernSubpath.isNotEmpty() && (siblingExtras.isNotEmpty() || launcherShell != null)) {
                            AttachedExtrasStore.saveTavernSubpath(context, relativeTavernSubpath)
                        }
                        val port = EmbeddedHost.reserveFreshPort(context, runtime.instance().port)
                        runtime.update {
                            it.copy(
                                managed = true,
                                state = "stopped",
                                desiredState = "stopped",
                                version = version,
                                installPath = activeSource.absolutePath,
                                dataRoot = dataRoot.absolutePath,
                                logPath = File(root, "runtime.log").absolutePath,
                                port = port,
                                httpReady = false,
                                processId = null,
                                processStartTicks = "",
                                host = "embedded",
                                source = "archive",
                                commit = "",
                                recoveryPath = if (keepRecoveryPoint) File(root, "recovery/$id/tavern").absolutePath else "",
                                accessUri = uri.toString(),
                                detail = "已从备份包导入完整酒馆",
                            )
                        }
                        EmbeddedHost.configure(context)
                        store.update(id) {
                            it.copy(
                                state = "succeeded",
                                stage = "complete",
                                detail = "已从备份包导入完整酒馆（$version）",
                                recoveryPath = if (keepRecoveryPoint) File(root, "recovery/$id/tavern").absolutePath else "",
                            )
                        }
                        extrasCommitted = true
                    } catch (err: Exception) {
                        val errDetail = err.message?.takeIf { m -> m.isNotBlank() } ?: "导入附加项失败"
                        store.update(id) {
                            it.copy(
                                state = "failed",
                                stage = "switching",
                                detail = errDetail,
                            )
                        }
                        runCatching { recoverPendingSwitches() }
                        store.update(id) {
                            it.copy(
                                state = "failed",
                                stage = "switching",
                                detail = errDetail,
                            )
                        }
                        throw err
                    } finally {
                        if (extrasCommitted) {
                            runCatching { cleanupCommittedExtrasSwitchJournal(recoveryDir) }
                        } else {
                            runCatching { if (extrasStageDir.exists()) extrasStageDir.deleteRecursively() }
                            runCatching { if (shellTmp.exists()) shellTmp.deleteRecursively() }
                        }
                    }
                    finishCommittedSwitch(File(root, "recovery/$id"))
                    if (importedExtraCount > 0) {
                        "已从备份包导入完整酒馆（$version），并保存了 $importedExtraCount 项附加目录。"
                    } else {
                        "已从备份包导入完整酒馆（$version）。"
                    }
                }
            } finally {
                if (!runCatching { hasPendingSourceSwitch(root) }.getOrDefault(true)) {
                    runCatching { if (staging.exists()) staging.deleteRecursively() }
                }
            }
        }
    }

    private suspend fun recoverSourceSwitchOnly(id: String, task: SetupTask) {
        try {
            require(task.source == "recovery") { "恢复任务来源无效" }
            checkCancelled(id)
            if (!hasPendingSourceSwitch(root)) {
                update(id, "succeeded", "complete", "没有未完成的版本切换；原文件和暂存保持不变")
                return
            }
            update(id, "running", "recovery", "正在核对切换状态：保留已完成版本，回滚未完成切换")
            stopRuntime(id)
            RuntimeLease.exclusive(context) {
                checkCancelled(id)
                recoverPendingSwitches()
                require(!hasPendingSourceSwitch(root)) { "切换记录尚未恢复完成，原文件和暂存均已保留" }
            }
            update(id, "succeeded", "complete", "切换记录已处理；原文件和暂存保留，旧版 SAF 暂存仍需重新选择来源")
        } catch (error: CancellationException) {
            update(id, "cancelled", "recovery", "恢复已取消；保留切换记录和文件，可继续恢复")
            throw error
        } catch (error: Exception) {
            update(id, "failed", "recovery", error.message ?: "恢复未完成；切换记录和文件已保留")
            throw error
        }
    }

    suspend fun scanSaf(treeUri: Uri): List<SafTavernCandidate> = withContext(Dispatchers.IO) {
        val currentContext = coroutineContext
        val check = { currentContext.ensureActive() }
        scanSetupSafCandidates(treeUri, SKIP_DIRECTORIES, check) { directory -> children(treeUri, directory, check) }
    }

    fun computerGroups(): List<ComputerSourceGroup> {
        val received = inbox.records().filter { it.received }
        return received.groupBy { Triple(it.peerId, it.mappingId, it.rootId) }
            .mapNotNull { (key, _) ->
                val records = inbox.completeManifestRecords(key.first, key.second, key.third, received)
                    ?: return@mapNotNull null
                ComputerSourceGroup(key.first, key.second, key.third, records)
            }
            .filter { group -> computerRoots(group).isNotEmpty() }
    }

    fun computerRoots(group: ComputerSourceGroup): List<String> {
        val paths = group.files.map { it.path }.toSet()
        val roots = linkedSetOf<String>()
        if ("server.js" in paths && "package-lock.json" in paths && "package.json" in paths) roots += ""
        for (path in paths) {
            var parent = path.substringBeforeLast('/', "")
            while (parent.isNotEmpty()) {
                if ("$parent/server.js" in paths && "$parent/package-lock.json" in paths && "$parent/package.json" in paths) roots += parent
                parent = parent.substringBeforeLast('/', "")
            }
        }
        return roots.toList()
    }

    private suspend fun downloadGithub(id: String, task: SetupTask): File {
        // Install the exact source verified for this APK, not a moving branch.
        val manifest = JSONObject(context.assets.open("embedded-components.json").bufferedReader().use {
            it.readText().removePrefix("\uFEFF")
        })
        val commit = task.commit.ifBlank { manifest.getString("sourceCommit") }
        requireVerifiedSourceCommit(commit, manifest.getString("sourceCommit"))
        store.update(id) { it.copy(commit = commit.lowercase()) }
        checkCancelled(id)
        val official = "https://github.com/SillyTavern/SillyTavern/archive/$commit.zip"
        val url = if (task.mirror.isBlank()) {
            "https://codeload.github.com/SillyTavern/SillyTavern/zip/$commit"
        } else {
            task.mirror.trimEnd('/') + "/" + official
        }
        val archive = File(context.cacheDir, "stsync-$id.zip")
        val stage = File(root, "prepare-$id")
        try {
            update(id, "downloading", "download", "正在从 ${if (task.mirror.isBlank()) "GitHub" else "镜像"}获取酒馆源码")
            download(id, url, archive)
            checkCancelled(id)
            run {
                update(id, "downloading", "verify", "正在核对固定版本源码摘要")
                require(sha256(archive).equals(manifest.getString("sourceDigest"), true)) {
                    "源码摘要不匹配，未启用下载内容。请更换镜像或重试。"
                }
            }
            stage.apply { deleteRecursively(); mkdirs() }
            update(id, "importing", "extract", "正在校验并解压源码")
            extractArchive(id, archive, stage)
            archive.delete()
            val selected = findSourceRoot(stage)
            require(sha256(File(selected, "package-lock.json")).equals(manifest.getString("lockDigest"), true)) {
                "源码依赖锁文件校验失败，未修改现有实例"
            }
            CandidateRuntimeAssets.load(context).applyToStaging(selected)
            if (selected != stage) {
                val normalized = File(root, "source-$id")
                if (normalized.exists()) normalized.deleteRecursively()
                require(selected.renameTo(normalized)) { "无法准备源码目录" }
                stage.deleteRecursively()
                store.update(id) { it.copy(stagingPath = normalized.absolutePath, commit = commit, verifiedSourceDigest = manifest.getString("sourceDigest")) }
                return normalized
            }
            store.update(id) { it.copy(stagingPath = stage.absolutePath, commit = commit, verifiedSourceDigest = manifest.getString("sourceDigest")) }
            return stage
        } catch (err: Throwable) {
            runCatching { archive.delete() }
            runCatching { stage.deleteRecursively() }
            throw err
        } finally {
            runCatching { if (archive.exists()) archive.delete() }
        }
    }

    private fun canReuseVerifiedSource(task: SetupTask): Boolean {
        if (task.verifiedSourceDigest.isBlank()) return false
        val manifest = JSONObject(context.assets.open("embedded-components.json").bufferedReader().use {
            it.readText().removePrefix("\uFEFF")
        })
        requireVerifiedSourceCommit(task.commit, manifest.getString("sourceCommit"))
        return task.verifiedSourceDigest.isNotBlank() &&
            task.verifiedSourceDigest.equals(manifest.getString("sourceDigest"), true) &&
            runCatching { CandidateRuntimeAssets.load(context).verifyInstalled(File(task.stagingPath)) }.isSuccess
    }

    private suspend fun requestCommit(id: String): String {
        update(id, "downloading", "version", "正在读取官方 release 版本")
        val json = requestText(id, "https://api.github.com/repos/SillyTavern/SillyTavern/commits/release")
        val commit = JSONObject(json).getString("sha")
        require(commit.matches(Regex("[0-9a-fA-F]{40}"))) { "官方版本信息格式无效" }
        store.update(id) { it.copy(commit = commit.lowercase()) }
        return commit.lowercase()
    }

    private suspend fun importSaf(id: String, task: SetupTask): File {
        val tree = Uri.parse(task.sourceUri)
        val currentContext = coroutineContext
        val check = { currentContext.ensureActive(); checkCancelled(id) }
        val selected = resolveSaf(tree, task.sourcePath, check)
        val base = createSetupSafStaging(root, id)
        update(id, "importing", "import", "正在把可访问文件导入内置运行目录")
        copySafTree(id, tree, selected, base)
        val source = findSourceRoot(base)
        store.update(id) { it.copy(stagingPath = source.absolutePath, safEnumerationVersion = SETUP_SAF_ENUMERATION_VERSION) }
        return source
    }

    private suspend fun bootstrapCancellation(id: String): () -> Unit {
        val currentContext = coroutineContext
        var nextCheck = 0L
        return {
            currentContext.ensureActive()
            val now = System.nanoTime()
            if (now >= nextCheck) { checkCancelled(id); nextCheck = now + 100_000_000L }
        }
    }

    private suspend fun importBootstrap(id: String, task: SetupTask): File {
        update(id, "importing", "bootstrap", "正在逐项复核初始化快照并准备独立副本")
        val adapter = BootstrapImportAdapter(context)
        val cancellationCheck = bootstrapCancellation(id)
        val prepared = if (task.bootstrapAttemptId.isNotEmpty()) {
            adapter.reopen(task.bootstrapJobId, task.bootstrapAttemptId, true, cancellationCheck)
        } else adapter.prepare(task.bootstrapJobId, cancellationCheck)
        require(prepared.job.peerId == task.peerId && prepared.job.mappingId == task.mappingId && prepared.job.rootId == task.rootId)
        store.update(id) { it.copy(bootstrapAttemptId = prepared.attemptId, stagingPath = prepared.sourceDirectory.absolutePath,
            verifiedSourceDigest = prepared.job.indexDigest) }
        return prepared.sourceDirectory
    }

    private suspend fun importComputer(id: String, task: SetupTask): File {
        val group = inbox.completeManifestRecords(task.peerId, task.mappingId, task.rootId)
            ?: error("电脑共享目录尚未全部接收，请完成接收后重试")
        val prefix = task.sourcePath.trim('/').let { if (it.isEmpty()) "" else "$it/" }
        require(group.any { it.path == "${prefix}server.js" } && group.any { it.path == "${prefix}package-lock.json" } &&
            group.any { it.path == "${prefix}package.json" }) { "共享内容尚未包含完整的酒馆源码，请接收整个实例目录" }
        val base = File(root, "prepare-$id").apply { deleteRecursively(); mkdirs() }
        update(id, "importing", "import", "正在核对电脑接收内容并导入内置运行目录")
        val importFiles = group.filter { record ->
            if (!record.path.startsWith(prefix)) return@filter false
            val relative = record.path.removePrefix(prefix)
            relative.isNotEmpty() && relative.split('/').none { it in SKIP_DIRECTORIES || it == ".." || it.isEmpty() }
        }
        var importedBytes = 0L
        for ((index, record) in importFiles.withIndex()) {
            checkCancelled(id)
            val relative = record.path.removePrefix(prefix)
            val target = File(base, relative)
            require(target.canonicalPath.startsWith(base.canonicalPath + File.separator)) { "接收路径超出目标目录" }
            target.parentFile?.mkdirs()
            val (verified, content) = inbox.verifiedContent(record)
            require(verified.digest == record.digest)
            FileInputStream(content).use { input -> FileOutputStream(target).use { output -> input.copyTo(output) } }
            importedBytes += record.sizeBytes
            if ((index + 1) % 64 == 0 || index + 1 == importFiles.size) {
                update(id, "importing", "import", "已导入 ${index + 1} / ${importFiles.size} 个文件 · ${NativeInbox.formatBytes(importedBytes)}")
            }
        }
        val selected = findSourceRoot(base)
        store.update(id) { it.copy(stagingPath = selected.absolutePath) }
        return selected
    }

    private fun resolveSaf(tree: Uri, relativePath: String, check: () -> Unit): Uri {
        if (relativePath.isEmpty()) return tree
        var current = tree
        for (part in relativePath.split('/')) {
            check()
            current = children(tree, current, check).firstOrNull { it.name == part && it.isDirectory }?.uri
                ?: error("所选目录授权已失效，请重新选择")
        }
        return current
    }

    private fun children(tree: Uri, directory: Uri, check: () -> Unit): List<SetupSafEntry> =
        readSetupSafChildren(tree, directory, check) { uri, projection ->
            context.contentResolver.query(uri, projection, null, null, null)
        }

    private suspend fun copySafTree(id: String, tree: Uri, source: Uri, destination: File) {
        var files = 0
        var bytes = 0L
        val visited = hashSetOf<String>()
        suspend fun copy(directory: Uri, target: File, depth: Int) {
            coroutineContext.ensureActive()
            checkCancelled(id)
            require(depth <= 32) { "目录层级超过限制" }
            require(visited.size < MAX_IMPORT_FILES) { "导入目录数量超过限制" }
            require(visited.add(setupSafDocumentId(tree, directory))) { "文件夹包含重复或循环目录，无法完整导入" }
            val currentContext = coroutineContext
            for (entry in children(tree, directory) { currentContext.ensureActive(); checkCancelled(id) }) {
                coroutineContext.ensureActive()
                checkCancelled(id)
                if (entry.name in SKIP_DIRECTORIES) continue
                val out = File(target, entry.name)
                require(out.canonicalPath.startsWith(destination.canonicalPath + File.separator)) { "所选目录包含无效路径" }
                if (entry.isDirectory) {
                    require(out.isDirectory || out.mkdirs()) { "无法创建导入目录" }
                    copy(entry.uri, out, depth + 1)
                } else {
                    require(++files <= MAX_IMPORT_FILES) { "目录文件数量超过限制" }
                    out.parentFile?.mkdirs()
                    val check = { currentContext.ensureActive(); checkCancelled(id) }
                    fun currentSize() = readSetupSafSize(tree, entry.uri, check) { uri, projection ->
                        context.contentResolver.query(uri, projection, null, null, null)
                    }
                    val declaredSize = requireUnchangedSetupSafSize(entry.declaredSize, currentSize())
                    val copied = context.contentResolver.openInputStream(entry.uri)?.use { input ->
                        FileOutputStream(out).use { output ->
                            val count = copySetupSafContent(input, output, declaredSize, MAX_IMPORT_BYTES - bytes, check)
                            output.fd.sync()
                            count
                        }
                    } ?: error("无法读取所选文件：${entry.name}")
                    val afterSize = requireUnchangedSetupSafSize(declaredSize, currentSize())
                    requireSetupSafCopiedSize(copied, afterSize)
                    bytes += copied
                    if (files % 32 == 0) update(id, "importing", "import", "已导入 $files 个文件 · ${NativeInbox.formatBytes(bytes)}")
                }
            }
        }
        copy(source, destination, 0)
    }

    private suspend fun download(id: String, address: String, destination: File) {
        val parsedUrl = URL(address)
        require(parsedUrl.protocol == "https") { "下载地址必须使用 HTTPS" }
        update(id, "downloading", "download", "正在连接 ${parsedUrl.host}…")
        val connection = parsedUrl.openConnection() as HttpURLConnection
        connection.connectTimeout = 20_000
        connection.readTimeout = 45_000
        connection.instanceFollowRedirects = true
        connection.setRequestProperty("User-Agent", "ST-Sync/0.1 Android")
        connection.setRequestProperty("Accept", "application/zip, application/json")
        try {
            val statusCode = connection.responseCode
            require(statusCode == 200) { "下载失败，HTTP $statusCode" }
            val length = connection.contentLengthLong
            if (length > 2L * 1024 * 1024 * 1024) error("下载文件超过 2 GiB 限制")
            update(
                id,
                "downloading",
                "download",
                if (length > 0) "已连接，准备下载（共 ${NativeInbox.formatBytes(length)}）…" else "已连接，正在接收数据…",
            )
            connection.inputStream.use { input -> FileOutputStream(destination).use { output ->
                val buffer = ByteArray(128 * 1024)
                var received = 0L
                var lastSampleBytes = 0L
                var lastSampleNs = System.nanoTime()
                var nextUpdate = lastSampleNs
                while (true) {
                    coroutineContext.ensureActive()
                    checkCancelled(id)
                    val count = input.read(buffer)
                    if (count < 0) break
                    received += count
                    require(received <= 2L * 1024 * 1024 * 1024) { "下载文件超过 2 GiB 限制" }
                    output.write(buffer, 0, count)
                    val now = System.nanoTime()
                    if (now >= nextUpdate) {
                        val dtSec = ((now - lastSampleNs) / 1_000_000_000.0).coerceAtLeast(0.05)
                        val speedBps = ((received - lastSampleBytes) / dtSec).toLong().coerceAtLeast(0L)
                        lastSampleBytes = received
                        lastSampleNs = now
                        val speedText = if (speedBps > 0L) "，${NativeInbox.formatBytes(speedBps)}/s" else ""
                        val detail = if (length > 0) {
                            val pct = ((received * 100L) / length).toInt().coerceIn(0, 100)
                            "正在下载：${NativeInbox.formatBytes(received)} / ${NativeInbox.formatBytes(length)}（${pct}%${speedText}）"
                        } else {
                            "正在下载：${NativeInbox.formatBytes(received)}${if (speedText.isNotEmpty()) "（${NativeInbox.formatBytes(speedBps)}/s）" else ""}"
                        }
                        update(id, "downloading", "download", detail)
                        nextUpdate = now + 250_000_000L
                    }
                }
                require(length < 0 || received == length) { "下载未完成，请重试" }
                output.fd.sync()
                update(id, "downloading", "download", "下载完成（${NativeInbox.formatBytes(received)}），正在校验…")
            } }
        } finally { connection.disconnect() }
    }

    private suspend fun requestText(id: String, address: String): String {
        val connection = URL(address).openConnection() as HttpURLConnection
        connection.connectTimeout = 15_000
        connection.readTimeout = 25_000
        connection.setRequestProperty("User-Agent", "ST-Sync/0.1 Android")
        connection.setRequestProperty("Accept", "application/vnd.github+json")
        try {
            coroutineContext.ensureActive()
            checkCancelled(id)
            require(connection.responseCode == 200) { "无法读取官方版本信息，HTTP ${connection.responseCode}" }
            return connection.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
        } finally { connection.disconnect() }
    }

    private suspend fun extractArchive(id: String, archive: File, destination: File) {
        val prefix = arrayOfNulls<String>(1)
        var count = 0
        var expanded = 0L
        var nextUpdate = System.nanoTime()
        java.util.zip.ZipFile(archive).use { zip ->
            val totalEntries = zip.size().coerceAtLeast(1)
            update(id, "importing", "extract", "正在解压源码：0 / $totalEntries 个文件（0%）")
            val entries = zip.entries()
            var processed = 0
            while (entries.hasMoreElements()) {
                coroutineContext.ensureActive()
                checkCancelled(id)
                val entry = entries.nextElement()
                processed++
                val raw = entry.name.replace('\\', '/')
                require(!raw.startsWith('/') && !raw.contains('\u0000') && raw.split('/').none { it == ".." }) { "压缩包包含越界路径" }
                val components = raw.split('/').filter { it.isNotEmpty() }
                if (components.isEmpty()) continue
                if (prefix[0] == null) prefix[0] = components.first()
                if (components.first() != prefix[0] || components.size == 1) continue
                val relative = components.drop(1).joinToString("/")
                if (relative.split('/').any { it in SKIP_DIRECTORIES }) continue
                val out = File(destination, relative)
                require(out.canonicalPath.startsWith(destination.canonicalPath + File.separator)) { "压缩包包含越界路径" }
                if (entry.isDirectory) out.mkdirs() else {
                    require(++count <= MAX_IMPORT_FILES) { "源码文件数量超过限制" }
                    out.parentFile?.mkdirs()
                    zip.getInputStream(entry).use { input ->
                        FileOutputStream(out).use { output ->
                            val buffer = ByteArray(128 * 1024)
                            while (true) {
                                coroutineContext.ensureActive()
                                checkCancelled(id)
                                val read = input.read(buffer)
                                if (read < 0) break
                                expanded += read
                                require(expanded <= MAX_IMPORT_BYTES) { "解压内容超过 20 GiB 限制" }
                                output.write(buffer, 0, read)
                            }
                        }
                    }
                }
                val now = System.nanoTime()
                if (now >= nextUpdate || processed == totalEntries) {
                    val pct = ((processed * 100L) / totalEntries).toInt().coerceIn(0, 100)
                    update(
                        id,
                        "importing",
                        "extract",
                        "正在解压源码：$count / $totalEntries 个文件（${pct}%，${NativeInbox.formatBytes(expanded)}）",
                    )
                    nextUpdate = now + 250_000_000L
                }
            }
        }
        require(count > 0) { "下载内容为空" }
    }

    private fun findSourceRoot(directory: File): File {
        if (File(directory, "server.js").isFile && File(directory, "package.json").isFile &&
            File(directory, "package-lock.json").isFile) return directory
        val candidates = directory.walkTopDown().maxDepth(5).filter { it.isDirectory &&
            File(it, "server.js").isFile && File(it, "package.json").isFile &&
            File(it, "package-lock.json").isFile }.take(4).toList()
        require(candidates.size == 1) { if (candidates.isEmpty()) "所选内容中没有完整的酒馆源码" else "所选内容包含多个酒馆目录，请选择具体实例" }
        return candidates.single()
    }

    private suspend fun prepareNpm(id: String, source: File, registry: String, noBinLinks: Boolean = false) {
        val archive = File(context.filesDir, "npm/npm.zip")
        val manifest = JSONObject(context.assets.open("embedded-components.json").bufferedReader().use { it.readText().removePrefix("\uFEFF") })
        if (!archive.isFile || !sha256(archive).equals(manifest.getString("npmDigest"), true)) {
            archive.parentFile?.mkdirs()
            val temporary = File(archive.parentFile, "npm.zip.tmp")
            context.assets.open("npm.zip").use { input -> FileOutputStream(temporary).use { output ->
                input.copyTo(output)
                output.fd.sync()
            } }
            require(sha256(temporary).equals(manifest.getString("npmDigest"), true)) { "随包 npm 组件摘要不匹配" }
            require(temporary.renameTo(archive)) { "无法准备 npm 组件" }
        }
        require(manifest.optString("npm") == "11.6.2" && sha256(archive).equals(manifest.getString("npmDigest"), true)) {
            "依赖准备组件校验失败，请重新安装当前版本"
        }
        val npmRoot = File(context.filesDir, "npm/runtime")
        if (File(npmRoot, ".stsync-ready").takeIf { it.isFile }?.readText() != manifest.getString("npmDigest")) {
            npmRoot.deleteRecursively()
            npmRoot.mkdirs()
            ZipInputStream(archive.inputStream().buffered()).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    val raw = entry.name.replace('\\', '/')
                    require(!raw.startsWith('/') && raw.split('/').none { it == ".." }) { "依赖组件包路径无效" }
                    val target = File(npmRoot, raw)
                    require(target.canonicalPath.startsWith(npmRoot.canonicalPath + File.separator))
                    if (entry.isDirectory) target.mkdirs() else {
                        target.parentFile?.mkdirs()
                        target.outputStream().use { zip.copyTo(it) }
                    }
                }
            }
        }
        require(File(npmRoot, "bin/npm-cli.js").isFile) { "依赖准备组件不完整" }
        File(npmRoot, ".stsync-ready").writeText(manifest.getString("npmDigest"))
        val cpu = when (android.os.Build.SUPPORTED_ABIS.firstOrNull()?.lowercase()) {
            "arm64-v8a", "aarch64" -> "arm64"
            "armeabi-v7a", "armeabi" -> "arm"
            "x86_64", "amd64" -> "x64"
            "x86", "i686" -> "ia32"
            else -> error("当前设备架构暂不支持安装酒馆依赖")
        }
        val npmHome = File(context.cacheDir, "npm-home").apply { mkdirs() }
        val npmCache = File(context.cacheDir, "npm-cache").apply { mkdirs() }
        val npmTmp = File(context.cacheDir, "npm-tmp").apply { mkdirs() }
        // Enforce a 256 MiB cache quota so repeated npm installs cannot bloat app cache indefinitely.
        runCatching {
            val maxBytes = 256L * 1024L * 1024L
            val currentBytes = npmCache.walkTopDown().filter { it.isFile }.sumOf { it.length() }
            if (currentBytes > maxBytes) {
                AppLogStore.record(context, "setup:$id", AppLogLevel.INFO,
                    "[dependencies] npm-cache 超过配额（${currentBytes / (1024 * 1024)} MiB > 256 MiB），自动清理后重建")
                npmCache.listFiles()?.forEach { it.deleteRecursively() }
            }
            npmTmp.listFiles()?.forEach { it.deleteRecursively() }
        }.onFailure { err ->
            AppLogStore.record(context, "setup:$id", AppLogLevel.WARNING, "[dependencies] 清理 npm 缓存失败: ${err.message}")
        }
        val proxyConfig = detectSystemNpmProxy()
        val wrapper = File(setupRoot, "npm-runner.cjs")
        wrapper.writeText(
            buildNpmRunnerScript(
                npmHomePath = npmHome.absolutePath,
                npmTmpPath = npmTmp.absolutePath,
                npmCachePath = npmCache.absolutePath,
                npmCliPath = "$npmRoot/bin/npm-cli.js",
                npmArgsPath = "$setupRoot/npm-args.json",
                proxy = proxyConfig,
            ),
        )
        val resolvedRegistry = resolveNpmRegistry(registry, AppPreferences(context).npmRegistry)
        File(setupRoot, "npm-args.json").writeText(
            JSONArray(npmCiArguments(npmCache.absolutePath, cpu, resolvedRegistry, noBinLinks)).toString(),
        )
        val npmStart = System.currentTimeMillis()
        val proxySummary = proxyConfig.httpsProxy.ifBlank { proxyConfig.httpProxy }.ifBlank { "direct" }
        AppLogStore.record(
            context,
            "setup:$id",
            AppLogLevel.INFO,
            "[dependencies] 启动 npm ci：cpu=$cpu noBinLinks=$noBinLinks registry=$resolvedRegistry proxy=$proxySummary",
        )
        val registryHost = runCatching { java.net.URI(resolvedRegistry).host }.getOrNull().orEmpty().ifBlank { resolvedRegistry }
        val nodeModulesDir = File(source, "node_modules")
        val progressMonitor = kotlinx.coroutines.CoroutineScope(coroutineContext).launch(Dispatchers.IO) {
            while (true) {
                kotlinx.coroutines.delay(1_200L)
                val elapsedSec = ((System.currentTimeMillis() - npmStart) / 1000L).coerceAtLeast(1L)
                val pkgCount = runCatching {
                    if (!nodeModulesDir.isDirectory) 0
                    else nodeModulesDir.listFiles()?.sumOf { entry ->
                        if (entry.isDirectory && entry.name.startsWith("@")) {
                            entry.listFiles()?.count { it.isDirectory } ?: 0
                        } else if (entry.isDirectory && !entry.name.startsWith(".")) 1 else 0
                    } ?: 0
                }.getOrDefault(0)
                val liveMsg = if (pkgCount > 0) {
                    "正在解压并安装依赖（已安装 $pkgCount 个包，已用 ${elapsedSec} 秒）"
                } else {
                    "正在从 $registryHost 下载依赖包（已用 ${elapsedSec} 秒）"
                }
                store.update(id) { old ->
                    if (old.stage == "dependencies" && old.state == "dependencies" && !old.cancelRequested) {
                        old.copy(detail = liveMsg)
                    } else old
                }
            }
        }
        val outcome = try {
            EmbeddedHost.runTool(context, id, source, wrapper)
        } finally {
            progressMonitor.cancel()
        }
        val npmElapsed = System.currentTimeMillis() - npmStart
        val treeOk = hasDependencyTree(source)
        val npmFailureSummary = if (outcome != 0 || !treeOk) {
            val latestLog = File(npmCache, "_logs").listFiles()
                ?.filter { it.isFile && it.name.endsWith(".log") }
                ?.maxByOrNull { it.lastModified() }
            val tailLines = runCatching {
                latestLog?.readLines(Charsets.UTF_8)?.takeLast(40).orEmpty()
            }.getOrDefault(emptyList())
            val errorLines = tailLines.filter {
                it.contains(" error ") || it.contains(" failed with ") || it.contains("FetchError:")
            }.takeLast(12)
            if (errorLines.isNotEmpty()) {
                AppLogStore.record(
                    context,
                    "setup:$id",
                    AppLogLevel.ERROR,
                    "[dependencies] npm 关键错误日志（${latestLog?.name}）：\n${errorLines.joinToString("\n")}",
                )
            }
            val joined = errorLines.joinToString("\n")
            when {
                joined.contains("ETIMEDOUT") -> formatNpmTimeoutHint(resolvedRegistry)
                joined.contains("ENOTFOUND") || joined.contains("EAI_AGAIN") -> "无法解析 npm 源域名（$resolvedRegistry），请检查网络连接或 DNS 后重试。"
                joined.contains("ECONNREFUSED") || joined.contains("ECONNRESET") -> "连接 npm 源被中断（$resolvedRegistry），请检查网络/代理或切换镜像源后重试。"
                joined.contains("ENOSPC") -> "手机存储空间不足（ENOSPC），无法完成依赖安装。"
                else -> "依赖准备失败（退出码 $outcome）。可在安装记录中查看详细 npm 日志。"
            }
        } else ""
        AppLogStore.record(
            context,
            "setup:$id",
            if (outcome == 0 && treeOk) AppLogLevel.INFO else AppLogLevel.ERROR,
            "[dependencies] npm ci 结束：exitCode=$outcome hasDependencyTree=$treeOk 耗时 ${npmElapsed} ms",
        )
        coroutineContext.ensureActive()
        if (store.get(id)?.cancelRequested == true) throw CancellationException("依赖准备已取消")
        require(outcome == 0 && treeOk) { npmFailureSummary }
        File(source, ".stsync-dependencies-ready").writeText(sha256(File(source, "package-lock.json")))
    }

    private fun detectSystemNpmProxy(): NpmProxyConfig {
        runCatching {
            val cm = context.getSystemService(android.net.ConnectivityManager::class.java)
            val proxyInfo = cm?.defaultProxy
            val pacEmpty = proxyInfo?.pacFileUrl == null || proxyInfo.pacFileUrl == Uri.EMPTY
            if (proxyInfo != null && pacEmpty && !proxyInfo.host.isNullOrBlank() && proxyInfo.port > 0) {
                return buildProxyConfigFromHostPort(proxyInfo.host, proxyInfo.port, proxyInfo.exclusionList)
            }
        }
        val httpsHost = System.getProperty("https.proxyHost")?.trim().orEmpty()
        val httpsPort = System.getProperty("https.proxyPort")?.trim()?.toIntOrNull() ?: -1
        val httpHost = System.getProperty("http.proxyHost")?.trim().orEmpty()
        val httpPort = System.getProperty("http.proxyPort")?.trim()?.toIntOrNull() ?: -1
        val noProxy = System.getProperty("http.nonProxyHosts")?.trim().orEmpty().replace('|', ',')
        val resolvedHttp = buildProxyConfigFromHostPort(httpHost, httpPort).httpProxy
        val resolvedHttps = buildProxyConfigFromHostPort(httpsHost, httpsPort).httpsProxy.ifBlank { resolvedHttp }
        return NpmProxyConfig(
            httpProxy = resolvedHttp.ifBlank { resolvedHttps },
            httpsProxy = resolvedHttps,
            noProxy = noProxy,
        )
    }

    private suspend fun stopRuntime(id: String) {
        val status = EmbeddedHost.snapshot(context)
        if (status.processId != null || status.desiredState == "running" ||
            status.state in setOf("ready", "starting", "stopping", "waiting_recovery")) {
            update(id, "running", "stop", "正在停止酒馆以保护运行中的资料")
            EmbeddedHost.stop(context)
            repeat(80) {
                coroutineContext.ensureActive()
                checkCancelled(id)
                if (EmbeddedHost.snapshot(context).state == "stopped") return
                kotlinx.coroutines.delay(250)
            }
            error("酒馆尚未停止，未切换源码")
        }
    }

    private suspend fun switchSource(id: String, incoming: File, version: String, task: SetupTask) = RuntimeLease.exclusive(context) {
        checkCancelled(id)
        if (task.source == BOOTSTRAP_SOURCE) {
            checkBootstrapTarget(task)
            val observed = EmbeddedHost.snapshot(context)
            require(observed.processId == null && observed.desiredState != "running" &&
                observed.state !in setOf("starting", "ready", "running", "stopping", "waiting_recovery")) {
                "酒馆运行状态已变化，未切换初始化副本"
            }
        }
        require(incoming.isDirectory && incoming.canonicalPath.startsWith(root.canonicalPath + File.separator))
        val recovery = File(root, "recovery/$id")
        require(recovery.mkdirs() || recovery.isDirectory) { "无法创建恢复点" }
        val previous = runtime.instance()
        val journal = AtomicFile(File(recovery, "pending.json"))
        val info = JSONObject().put("stagingPath", incoming.absolutePath).put("hadOld", activeSource.exists())
            .put("keepRecoveryPoint", task.keepRecoveryPoint).put("cleanupPending", !task.keepRecoveryPoint)
            .put("managed", previous.managed).put("version", previous.version).put("source", previous.source)
            .put("commit", previous.commit).put("dataRoot", previous.dataRoot).put("accessUri", previous.accessUri)
            .put("installPath", previous.installPath).put("recoveryPath", previous.recoveryPath)
        var output: FileOutputStream? = null
        try {
            output = journal.startWrite()
            output.write(info.toString().toByteArray(Charsets.UTF_8))
            journal.finishWrite(output)
        } catch (error: Exception) {
            if (output != null) journal.failWrite(output)
            throw error
        }
        var movedOld = false
        if (activeSource.exists()) {
            val local = File(recovery, "tavern")
            val prevDataDir = previous.dataRoot.takeIf { it.isNotBlank() }?.let(::File)
            var savedDataRoot = previous.dataRoot
            var fullBackup = false
            if (task.keepRecoveryPoint && prevDataDir != null && prevDataDir.isDirectory) {
                val snapshotData = File(recovery, "data")
                val stagingData = File(recovery, "data.tmp")
                runCatching {
                    if (stagingData.exists()) stagingData.deleteRecursively()
                    val copied = prevDataDir.copyRecursively(stagingData, overwrite = true)
                    require(copied) { "资料目录未能完整复制" }
                    if (snapshotData.exists()) snapshotData.deleteRecursively()
                    require(stagingData.renameTo(snapshotData)) { "无法提交资料目录快照" }
                    savedDataRoot = snapshotData.absolutePath
                    fullBackup = true
                }.onFailure {
                    runCatching { if (stagingData.exists()) stagingData.deleteRecursively() }
                }
            }
            File(recovery, "runtime.json").writeText(JSONObject()
                .put("source", previous.source).put("commit", previous.commit).put("version", previous.version)
                .put("dataRoot", savedDataRoot).put("fullBackup", fullBackup)
                .put("accessUri", previous.accessUri)
                .put("installPath", previous.installPath).toString())
            require(activeSource.renameTo(local)) { "无法保存当前酒馆恢复点" }
            movedOld = true
            store.update(id) { it.copy(recoveryPath = if (task.keepRecoveryPoint) local.absolutePath else "") }
        }
        if (!incoming.renameTo(activeSource)) {
            if (movedOld) File(recovery, "tavern").renameTo(activeSource)
            error("无法启用新酒馆目录，已恢复原版本")
        }
        File(root, "instance.json").writeText(JSONObject()
            .put("source", task.source).put("commit", store.get(id)?.commit.orEmpty()).put("version", version)
            .put("installPath", activeSource.absolutePath).put("updatedAt", Instant.now().toString()).toString())
    }

    // A durable journal is written before either rename. Roll back unfinished
    // activation on error/retry, retaining the verified download for npm retries.
    private fun recoverPendingSwitches() {
        val pendingIds = pendingSetupTaskIds(root)
        val tasks = store.tasks().associateBy { it.id }
        val decisions = pendingIds.associateWith { id -> setupSwitchRecoveryDecision(tasks[id]?.state) }
        pendingIds.forEach { requireCommittedSetupSwitchJournal(File(root, "recovery/$it")) }
        pendingIds.forEach { id ->
            val directory = File(root, "recovery/$id")
            val pending = File(directory, "pending.json")
            val status = EmbeddedHost.snapshot(context)
            require(status.processId == null && status.desiredState != "running") { "请先停止酒馆再恢复未完成的切换" }
            if (decisions.getValue(id) == SetupSwitchRecoveryDecision.KEEP_COMPLETED) {
                finishCommittedSwitch(directory)
                return@forEach
            }
            val info = JSONObject(AtomicFile(pending).openRead().use { it.readBytes().toString(Charsets.UTF_8) })
            val staged = File(info.getString("stagingPath"))
            val old = File(directory, "tavern")
            rollbackExtrasSwitchJournal(directory)
            rollbackSourceSwitch(root, staged, old, info.getBoolean("hadOld"))
            runtime.update { it.copy(
                managed = info.optBoolean("managed"), state = if (info.optBoolean("managed")) "stopped" else "not_prepared",
                desiredState = "stopped", version = info.optString("version"), source = info.optString("source"),
                commit = info.optString("commit"), dataRoot = info.optString("dataRoot"), accessUri = info.optString("accessUri"),
                installPath = info.optString("installPath"), recoveryPath = info.optString("recoveryPath"),
                httpReady = false, processId = null, processStartTicks = "", detail = "未完成的版本切换已撤回，可继续准备",
            ) }
            if (info.optBoolean("managed")) EmbeddedHost.configure(context)
            requireNotNull(store.update(id) { task -> task.copy(
                state = "interrupted", stage = "recovery",
                detail = if (task.source == "folder" && setupSafStagingRequiresReimport(task.stagingPath, task.safEnumerationVersion))
                    "切换已撤回；旧暂存仍未核验，请重新选择来源并导入"
                    else "切换已撤回，原文件和暂存保留，可继续准备",
            ) }) { "恢复后无法更新关联任务，切换日志与文件已保留" }
            clearSetupSwitchJournal(directory)
        }
    }

    private fun finishCommittedSwitch(directory: File) {
        // A succeeded task is the commit marker; leave the journal on cleanup failure.
        runCatching {
            val info = JSONObject(AtomicFile(File(directory, "pending.json")).openRead().use {
                it.readBytes().toString(Charsets.UTF_8)
            })
            if (!setupKeepsRecoveryPoint(info)) {
                val references = mutableListOf<String>()
                for (host in listOf("embedded", "termux")) {
                    val instance = RuntimeStore(context, host).instance()
                    references.addAll(listOf(instance.dataRoot, instance.installPath, instance.accessUri))
                }
                // Every other recovery record protects its data, including pending switches.
                val recovery = File(root, "recovery")
                require(!java.nio.file.Files.isSymbolicLink(recovery.toPath()))
                requireNotNull(recovery.listFiles()).filter { it != directory }.forEach { point ->
                    require(!java.nio.file.Files.isSymbolicLink(point.toPath()))
                    if (point.isDirectory) {
                        requireNotNull(point.listFiles()).filter {
                            it.name == "runtime.json" || it.name.startsWith("pending.json")
                        }.forEach { record ->
                            require(!java.nio.file.Files.isSymbolicLink(record.toPath()))
                            val retained = JSONObject(record.readText())
                            references.addAll(listOf(retained.optString("dataRoot"), retained.optString("accessUri")))
                        }
                    }
                }
                cleanupCommittedSetupData(root, info, references)
                cleanupCommittedSetupSwitch(root, directory)
            }
            cleanupCommittedExtrasSwitchJournal(directory)
            clearSetupSwitchJournal(directory)
        }
    }

    private fun writeExtrasSwitchJournal(
        directory: File,
        extrasRoot: File,
        extrasBackupDir: File,
        extrasStageDir: File,
        replacedNames: List<String>,
        addedOnlyNames: List<String>,
        shellDir: File,
        shellOld: File,
        shellTmp: File,
        shellHadOld: Boolean,
        shellInstalling: Boolean,
        previousTavernSubpath: String,
    ) {
        directory.mkdirs()
        val payload = JSONObject()
            .put("extrasRoot", extrasRoot.absolutePath)
            .put("extrasBackupDir", extrasBackupDir.absolutePath)
            .put("extrasStageDir", extrasStageDir.absolutePath)
            .put("replacedNames", org.json.JSONArray(replacedNames))
            .put("addedOnlyNames", org.json.JSONArray(addedOnlyNames))
            .put("shellDir", shellDir.absolutePath)
            .put("shellOld", shellOld.absolutePath)
            .put("shellTmp", shellTmp.absolutePath)
            .put("shellHadOld", shellHadOld)
            .put("shellInstalling", shellInstalling)
            .put("previousTavernSubpath", previousTavernSubpath)
        val atomic = AtomicFile(File(directory, "extras-journal.json"))
        val out = atomic.startWrite()
        try {
            out.write(payload.toString().toByteArray(Charsets.UTF_8))
            atomic.finishWrite(out)
        } catch (err: Exception) {
            atomic.failWrite(out)
            throw err
        }
    }

    private fun rollbackExtrasSwitchJournal(directory: File) {
        val journalFile = File(directory, "extras-journal.json")
        if (!journalFile.isFile) return
        val info = JSONObject(
            AtomicFile(journalFile).openRead().use { it.readBytes().toString(Charsets.UTF_8) },
        )
        val extrasRoot = File(info.getString("extrasRoot"))
        val extrasBackupDir = File(info.getString("extrasBackupDir"))
        val extrasStageDir = File(info.getString("extrasStageDir"))
        val shellDir = File(info.getString("shellDir"))
        val shellOld = File(info.getString("shellOld"))
        val shellTmp = File(info.getString("shellTmp"))
        val shellHadOld = info.optBoolean("shellHadOld")
        val shellInstalling = info.optBoolean("shellInstalling")

        try {
            if (shellOld.exists()) {
                require(!shellDir.exists() || shellDir.deleteRecursively()) { "无法清理未完成的外壳目录" }
                require(shellOld.renameTo(shellDir)) { "无法恢复旧外壳目录" }
            } else if (!shellHadOld && shellInstalling && shellDir.exists()) {
                require(shellDir.deleteRecursively()) { "无法清理新增的外壳目录" }
            }

            val addedOnly = info.optJSONArray("addedOnlyNames")
            if (addedOnly != null) {
                for (i in 0 until addedOnly.length()) {
                    val name = addedOnly.getString(i)
                    val target = File(extrasRoot, name)
                    if (target.exists()) {
                        require(target.deleteRecursively()) { "无法清理新增附加项：$name" }
                    }
                }
            }
            val replaced = info.optJSONArray("replacedNames")
            if (replaced != null) {
                for (i in replaced.length() - 1 downTo 0) {
                    val name = replaced.getString(i)
                    val backup = File(extrasBackupDir, name)
                    if (backup.exists()) {
                        val target = File(extrasRoot, name)
                        require(!target.exists() || target.deleteRecursively()) { "无法清理未完成的附加项：$name" }
                        require(backup.renameTo(target)) { "无法恢复旧附加项：$name" }
                    }
                }
            }
            if (info.has("previousTavernSubpath")) {
                AttachedExtrasStore.saveTavernSubpath(context, info.optString("previousTavernSubpath"))
            }

            require(!shellOld.exists()) { "旧外壳备份尚未完全恢复" }
            if (extrasBackupDir.exists()) {
                require(extrasBackupDir.listFiles().isNullOrEmpty() && extrasBackupDir.deleteRecursively()) {
                    "旧附加项备份目录尚未完全恢复"
                }
            }
            require(journalFile.delete()) { "无法清理附加项切换日志" }
        } finally {
            runCatching { if (extrasStageDir.exists()) extrasStageDir.deleteRecursively() }
            runCatching { if (shellTmp.exists()) shellTmp.deleteRecursively() }
        }
    }

    private fun cleanupCommittedExtrasSwitchJournal(directory: File) {
        val journalFile = File(directory, "extras-journal.json")
        if (!journalFile.isFile) return
        val info = runCatching {
            JSONObject(AtomicFile(journalFile).openRead().use { it.readBytes().toString(Charsets.UTF_8) })
        }.getOrNull()
        if (info != null) {
            runCatching { File(info.getString("extrasStageDir")).deleteRecursively() }
            runCatching { File(info.getString("extrasBackupDir")).deleteRecursively() }
            runCatching { File(info.getString("shellTmp")).deleteRecursively() }
            runCatching { File(info.getString("shellOld")).deleteRecursively() }
        }
        runCatching { journalFile.delete() }
    }

    private suspend fun importDataIfPresent(id: String, source: File): File {
        val incoming = File(source, "data")
        val current = runtime.instance().dataRoot.takeIf { it.isNotBlank() }?.let(::File)
        // Official source may contain seed data; updates must keep the user's data root.
        if (store.get(id)?.source == "github" && current?.isDirectory == true) return current
        if (!incoming.isDirectory) return current?.takeIf { it.isDirectory } ?: File(root, "data")
        val destination = File(root, "data-imports/$id")
        val marker = File(destination, ".stsync-import-complete")
        if (!marker.isFile) {
            val temporary = File(root, "data-imports/$id.partial")
            require(!temporary.exists() || temporary.deleteRecursively()) { "无法清理未完成的资料副本" }
            require(temporary.mkdirs()) { "无法创建独立资料目录" }
            update(id, "importing", "data", "正在把原有酒馆资料放入独立用户目录")
            incoming.copyRecursively(temporary, overwrite = false)
            File(temporary, ".stsync-import-complete").writeText(id)
            require(!destination.exists() && temporary.renameTo(destination)) { "资料目标已存在，请保留并检查恢复点" }
        }
        return destination
    }

    private suspend fun restore(task: SetupTask) {
        stopRuntime(task.id)
        val backup = File(task.sourcePath)
        require(backup.isDirectory && File(backup, "server.js").isFile) { "恢复点不可用" }
        require(backup.canonicalPath.startsWith(File(root, "recovery").canonicalPath + File.separator)) {
            "恢复点不在应用恢复目录中"
        }
        val info = JSONObject(File(backup.parentFile, "runtime.json").takeIf { it.isFile }?.readText() ?: "{}")
        val version = info.optString("version", readVersion(backup))
        store.update(task.id) { it.copy(commit = info.optString("commit")) }
        val backupData = File(backup.parentFile, "data")
        val restoredDataRoot = if (backupData.isDirectory) {
            val dest = File(root, "data-imports/${task.id}")
            if (dest.exists()) dest.deleteRecursively()
            backupData.copyRecursively(dest, overwrite = true)
            dest.absolutePath
        } else {
            info.optString("dataRoot", File(root, "data").absolutePath)
        }
        switchSource(task.id, backup, version, task.copy(source = info.optString("source")))
        val displaced = File(root, "recovery/${task.id}/tavern")
        val port = EmbeddedHost.reserveFreshPort(context, runtime.instance().port)
        runtime.update { it.copy(
            managed = true, state = "stopped", desiredState = "stopped", version = info.optString("version", readVersion(activeSource)),
            installPath = activeSource.absolutePath, httpReady = false, processId = null, processStartTicks = "",
            detail = "已恢复保存的酒馆版本", source = info.optString("source"), commit = info.optString("commit"),
            dataRoot = restoredDataRoot,
            recoveryPath = displaced.absolutePath, accessUri = info.optString("accessUri"), port = port,
        ) }
        EmbeddedHost.configure(context)
    }

    private fun localChanges(source: File): Int {
        val baseline = File(setupRoot, CandidateRuntimeAssets.baselineName(source, runtime.instance().commit))
        if (!baseline.isFile) return 1
        val expected = runCatching {
            val json = JSONObject(baseline.readText())
            buildMap<String, String> {
                val keys = json.keys()
                while (keys.hasNext()) {
                    val key = keys.next()
                    put(key, json.optString(key))
                }
            }
        }.getOrElse { emptyMap() }
        val actual = hashTree(source)
        return (expected.keys + actual.keys).count { expected[it] != actual[it] }
    }

    private fun hashTree(source: File): Map<String, String> = source.walkTopDown()
        .filter { it.isFile && it.relativeTo(source).invariantSeparatorsPath.split('/').none { part -> part in SNAPSHOT_IGNORES } }
        .associate { file ->
            val relative = file.relativeTo(source).invariantSeparatorsPath
            relative to sha256(file)
        }

    private fun sha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(128 * 1024)
            while (true) { val count = input.read(buffer); if (count < 0) break; digest.update(buffer, 0, count) }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    private fun readVersion(source: File): String = runCatching {
        JSONObject(File(source, "package.json").readText()).optString("version", "unknown")
    }.getOrDefault("unknown")

    private fun dependenciesPrepared(source: File): Boolean = hasDependencyTree(source) &&
        File(source, ".stsync-dependencies-ready").takeIf { it.isFile }?.readText() == sha256(File(source, "package-lock.json"))

    private fun hasDependencyTree(source: File): Boolean = File(source, "node_modules").isDirectory &&
        File(source, "node_modules/.package-lock.json").isFile

    private fun update(
        id: String,
        state: String,
        stage: String,
        detail: String,
        changes: Int? = null,
    ) {
        store.update(id) { old -> old.copy(
            state = state, stage = stage, detail = detail,
            localChanges = changes ?: old.localChanges,
        ) }
        val level = when (state) {
            "failed" -> AppLogLevel.ERROR
            "interrupted", "cancelled", "needs_confirmation" -> AppLogLevel.WARNING
            else -> AppLogLevel.INFO
        }
        AppLogStore.record(context, "setup:$id", level, "[$stage] state=$state $detail")
    }

    private fun checkCancelled(id: String) {
        if (store.get(id)?.cancelRequested == true) throw CancellationException("任务已取消")
    }

    private fun findSourceRootAndBaseline(source: File, task: SetupTask) {
        val current = store.get(task.id) ?: task
        writeBaseline(source, current.commit)
    }

    private fun writeBaseline(source: File, commit: String) {
        val atomic = android.util.AtomicFile(File(setupRoot, CandidateRuntimeAssets.baselineName(source, commit)))
        var output: FileOutputStream? = null
        try {
            output = atomic.startWrite()
            output.write(JSONObject(hashTree(source)).toString().toByteArray(Charsets.UTF_8))
            atomic.finishWrite(output)
        } catch (error: Exception) {
            if (output != null) atomic.failWrite(output)
            throw error
        }
    }

    private fun File.renameToRequired(target: File, detail: String) {
        require(renameTo(target)) { detail }
    }

    companion object {
        internal const val BOOTSTRAP_SOURCE = "computer_bootstrap"
        private val setupMutex = Mutex()
        private const val MAX_IMPORT_FILES = 100_000
        private const val MAX_IMPORT_BYTES = 20L * 1024 * 1024 * 1024
        val MIGRATED_SOURCES = setOf("computer", BOOTSTRAP_SOURCE)
        val UPDATEABLE_SOURCES = setOf("github", "bundled", "folder", "archive") + MIGRATED_SOURCES
        private val SKIP_DIRECTORIES = setOf(".git", "node_modules", ".stsync", "logs", ".cache", "npm-cache")
        private val SNAPSHOT_IGNORES = SKIP_DIRECTORIES + setOf("data", "backups", "runtime.log", ".npm", ".stsync-dependencies-ready")
    }
}
