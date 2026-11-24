package stsync.android

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.BufferedReader
import java.io.File
import java.io.FileOutputStream
import java.io.InputStreamReader
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.StandardCopyOption
import java.util.UUID

class CharacterDeployment(private val context: Context) {
    data class FieldConflict(val path: String, val resolution: String?)
    data class BundleItem(
        val taskId: String,
        val relativePath: String,
        val receivedDigest: String,
        val targetDigest: String?,
        val writeDigest: String,
        val kind: TavernMaterialKind,
    )

    data class Preview(
        val taskId: String,
        val name: String,
        val receivedDigest: String,
        val targetDigest: String?,
        val scope: String,
        val host: String = "embedded",
        val relativePath: String = name,
        val kind: TavernMaterialKind = TavernMaterial.kind(relativePath),
        val writeDigest: String = receivedDigest,
        val settingsResolutions: Map<String, String> = emptyMap(),
        val conflicts: List<FieldConflict> = emptyList(),
        val preservedTargetFields: List<String> = emptyList(),
        val bundleItems: List<BundleItem> = emptyList(),
        val unresolvedReferences: List<String> = emptyList(),
    ) {
        val ready: Boolean get() = conflicts.all { it.resolution != null } && unresolvedReferences.isEmpty()
        val requiresOverwrite: Boolean get() = bundleItems.any {
            it.targetDigest != null && it.targetDigest != it.writeDigest
        }.let { it || (bundleItems.isEmpty() && targetDigest != null && targetDigest != writeDigest) }
    }

    private val inbox = NativeInbox(context)
    private val runtime = File(context.filesDir, "embedded")
    private val journalRoot = File(runtime, "deployments")

    private fun userRoot(): File {
        val instance = RuntimeStore(context, "embedded").instance()
        val dataRoot = instance.dataRoot.takeIf { it.isNotBlank() }?.let(::File) ?: File(runtime, "data")
        val root = File(dataRoot, "default-user")
        val files = context.filesDir.canonicalFile.toPath()
        val canonical = root.canonicalFile.toPath()
        require(canonical.startsWith(files) && canonical != files)
        var part: File? = root
        while (part != null && part != context.filesDir) {
            require(!Files.isSymbolicLink(part.toPath()))
            part = part.parentFile
        }
        require(root.isDirectory && File(root, "settings.json").isFile)
        return root
    }

    private fun relativePath(recordPath: String, requestedName: String? = null): String {
        val source = requireNotNull(TavernMaterial.normalize(recordPath)).let {
            if (!it.contains('/') && it.endsWith(".png", true)) "characters/$it" else it
        }
        val requested = requestedName?.let { requireNotNull(TavernMaterial.normalize(it)) }
        val path = when {
            requested == null -> source
            requested == source -> source
            requested.contains('/') -> requested
            source.contains('/') -> source.substringBeforeLast('/') + "/" + requested
            else -> "characters/" + requested
        }
        val normalized = requireNotNull(TavernMaterial.normalize(path))
        TavernMaterial.deploymentBlockReason(normalized)?.let { error(it) }
        require(TavernMaterial.isShareable(normalized)) { "unsupported or protected material path" }
        return normalized
    }

    private fun target(relativePath: String, createParents: Boolean = false): File {
        val root = userRoot()
        val normalized = requireNotNull(TavernMaterial.normalize(relativePath))
        require(normalized == relativePath && TavernMaterial.deploymentBlockReason(normalized) == null)
        val parts = normalized.split('/')
        var parent = root
        for (part in parts.dropLast(1)) {
            parent = File(parent, part)
            require(!Files.isSymbolicLink(parent.toPath()))
            if (!parent.exists() && createParents) require(parent.mkdirs() || parent.isDirectory)
            if (parent.exists()) require(parent.isDirectory)
        }
        val file = File(parent, parts.last())
        require(!Files.isSymbolicLink(file.toPath()))
        val canonicalRoot = root.canonicalFile.toPath()
        val canonicalFile = file.canonicalFile.toPath()
        require(canonicalFile.startsWith(canonicalRoot) && canonicalFile != canonicalRoot)
        return file
    }

    private fun digest(file: File): String? = if (Files.exists(file.toPath(), LinkOption.NOFOLLOW_LINKS)) {
        require(file.isFile && !Files.isSymbolicLink(file.toPath()))
        NativeInbox.sha256File(file)
    } else null

    internal fun validateContent(relativePath: String, file: File) {
        require(file.isFile && file.length() <= NativeInbox.MAX_FILE_BYTES)
        when (TavernMaterial.kind(relativePath)) {
            TavernMaterialKind.CHARACTER -> {
                val parts = requireNotNull(TavernMaterial.normalize(relativePath)).split('/')
                if (parts.size == 2 && parts.last().endsWith(".png", true)) {
                    require(CharacterCard.validate(file)) { "invalid character card" }
                }
            }
            TavernMaterialKind.CHAT -> {
                require(relativePath.endsWith(".jsonl", true)) { "unsupported chat format" }
                var lines = 0
                BufferedReader(InputStreamReader(file.inputStream(), Charsets.UTF_8)).use { reader ->
                    val line = StringBuilder()
                    val buffer = CharArray(32 * 1024)
                    fun validateLine() {
                        val value = line.toString()
                        line.setLength(0)
                        if (value.isBlank()) return
                        JSONObject(value)
                        lines += 1
                        require(lines <= 1_000_000) { "chat contains too many records" }
                    }
                    while (true) {
                        val count = reader.read(buffer)
                        if (count < 0) break
                        for (index in 0 until count) {
                            val character = buffer[index]
                            if (character == '\n') {
                                if (line.isNotEmpty() && line[line.length - 1] == '\r') line.setLength(line.length - 1)
                                validateLine()
                            } else {
                                require(line.length < 16 * 1024 * 1024) { "chat line exceeds the supported size" }
                                line.append(character)
                            }
                        }
                    }
                    if (line.isNotEmpty()) validateLine()
                }
                require(lines > 0) { "empty chat file" }
            }
            TavernMaterialKind.WORLDBOOK, TavernMaterialKind.PRESET -> {
                require(relativePath.endsWith(".json", true)) { "unsupported structured material format" }
                require(file.length() <= 64L * 1024 * 1024) { "structured material exceeds the validation limit" }
                val text = file.readText(Charsets.UTF_8)
                val valid = runCatching { JSONObject(text); true }.getOrElse {
                    runCatching { JSONArray(text); true }.getOrDefault(false)
                }
                require(valid) { "invalid structured material" }
            }
            TavernMaterialKind.GROUP -> {
                require(relativePath.endsWith(".json", true)) { "unsupported group definition format" }
                require(file.length() <= 64L * 1024 * 1024) { "group definition exceeds the validation limit" }
                JSONObject(file.readText(Charsets.UTF_8))
            }
            TavernMaterialKind.SETTINGS -> {
                require(relativePath.substringAfterLast('/') == "settings.json") { "unsupported settings path" }
                require(file.length() <= 64L * 1024 * 1024) { "settings exceed the validation limit" }
                JSONObject(file.readText(Charsets.UTF_8))
            }
            TavernMaterialKind.EXTENSION, TavernMaterialKind.OTHER ->
                error(TavernMaterial.deploymentBlockReason(relativePath) ?: "material needs review")
            TavernMaterialKind.USER_FILE, TavernMaterialKind.MEDIA -> Unit
        }
    }

    fun preview(
        taskId: String,
        name: String? = null,
        settingsResolutions: Map<String, String> = emptyMap(),
    ): Preview {
        val (record, content) = inbox.verifiedContent(taskId)
        val path = relativePath(record.path, name)
        validateContent(path, content)
        if (TavernMaterial.kind(path) == TavernMaterialKind.GROUP) {
            return previewGroup(record, path, content)
        }
        return previewSingle(record, path, content, settingsResolutions)
    }

    private fun previewSingle(
        record: NativeInbox.Record,
        path: String,
        content: File,
        settingsResolutions: Map<String, String> = emptyMap(),
    ): Preview {
        val destination = target(path)
        val scope = NativeInbox.sha256Hex(
            listOf("embedded", userRoot().canonicalPath, record.peerId, record.mappingId, record.rootId)
                .joinToString("\u0000").toByteArray(),
        )
        val targetDigest = digest(destination)
        val kind = TavernMaterial.kind(path)
        if (kind != TavernMaterialKind.SETTINGS) {
            return Preview(record.taskId, path.substringAfterLast('/'), record.digest, targetDigest, scope,
                relativePath = path, kind = kind)
        }

        require(settingsResolutions.values.all { it == "target" || it == "incoming" })
        val baselineFile = settingsCommonBaselineFile(scope, path)
        val baseline = if (baselineFile.isFile) baselineFile.readText(Charsets.UTF_8) else "{}"
        val current = destination.readText(Charsets.UTF_8)
        val incoming = content.readText(Charsets.UTF_8)
        val resolutions = JSONObject().apply {
            settingsResolutions.toSortedMap().forEach { (field, side) -> put(field, side) }
        }
        val resultText = requireNotNull(stsync.bridge.StsyncBridge.mergeTavernSettings(
            baseline, current, incoming, resolutions.toString(),
        )) { "设置合并暂不可用" }
        val result = JSONObject(resultText)
        require(result.optBoolean("valid")) { result.optString("error", "设置内容无法合并") }
        val merged = result.getString("merged_json").toByteArray(Charsets.UTF_8)
        val keyText = listOf(scope, path, record.digest, targetDigest.orEmpty(),
            settingsResolutions.toSortedMap().entries.joinToString("\u0000") { "${it.key}=${it.value}" })
            .joinToString("\u0000")
        val prepared = File(File(journalRoot, "prepared"), NativeInbox.sha256Hex(keyText.toByteArray()) + ".json")
        writeAtomic(prepared, merged)
        val conflicts = result.getJSONArray("conflicts").let { array ->
            List(array.length()) { index -> array.getJSONObject(index).let { item ->
                FieldConflict(item.getString("path"), item.optString("resolution").takeIf(String::isNotEmpty))
            } }
        }
        val preserved = result.getJSONArray("preserved_target_fields").let { array ->
            List(array.length()) { index -> array.getString(index) }
        }
        return Preview(record.taskId, path.substringAfterLast('/'), record.digest, targetDigest, scope,
            relativePath = path, kind = kind, writeDigest = NativeInbox.sha256File(prepared),
            settingsResolutions = settingsResolutions.toSortedMap(), conflicts = conflicts,
            preservedTargetFields = preserved)
    }

    private fun previewGroup(record: NativeInbox.Record, path: String, content: File): Preview {
        val allRecords = inbox.records().filter {
            it.received && it.peerId == record.peerId && it.mappingId == record.mappingId && it.rootId == record.rootId
        }
        val stagedPaths = allRecords.mapNotNull { stagedPath(it.path) }.distinct().sorted()
        val targetPaths = userRoot().walkTopDown().maxDepth(32).filter { it.isFile && !Files.isSymbolicLink(it.toPath()) }
            .mapNotNull { file -> runCatching {
                userRoot().toPath().relativize(file.toPath()).toString().replace('\\', '/')
            }.getOrNull() }.take(100_001).toList()
        require(targetPaths.size <= 100_000) { "酒馆资料目录过大，群组关联暂不可完整核对" }
        val planText = requireNotNull(stsync.bridge.StsyncBridge.planGroupBundle(
            path, content.readText(Charsets.UTF_8), JSONArray(targetPaths).toString(), JSONArray(stagedPaths).toString(),
        )) { "群组关联暂不可用" }
        val plan = JSONObject(planText)
        require(plan.optBoolean("valid")) { plan.optString("error", "群组定义无法校验") }
        val bundlePaths = plan.getJSONArray("staged_paths").let { array ->
            List(array.length()) { index -> array.getString(index) }
        }
        val items = bundlePaths.map { bundlePath ->
            val candidates = allRecords.filter { stagedPath(it.path) == bundlePath }
            require(candidates.size == 1) { "群组关联的暂存资料不唯一：$bundlePath" }
            val staged = candidates.single()
            val stagedContent = inbox.verifiedContent(staged).second
            previewSingle(staged, bundlePath, stagedContent)
        }
        val unresolved = plan.getJSONArray("unresolved_references").let { array ->
            List(array.length()) { index -> array.getString(index) }
        }
        val root = items.firstOrNull { it.taskId == record.taskId }
            ?: previewSingle(record, path, content)
        return root.copy(bundleItems = items.map { BundleItem(
            it.taskId, it.relativePath, it.receivedDigest, it.targetDigest, it.writeDigest, it.kind,
        ) }, unresolvedReferences = unresolved)
    }

    private fun stagedPath(recordPath: String): String? = TavernMaterial.normalize(recordPath)?.let { path ->
        if (!path.contains('/') && path.endsWith(".png", true)) "characters/$path" else path
    }

    fun previewFork(taskId: String, relativePath: String): Preview {
        require(TavernMaterial.canFork(relativePath)) { "此资料类型暂不支持保留副本。" }
        for (index in 2..4097) {
            val candidate = TavernMaterial.forkPath(relativePath, index)
            val candidatePreview = preview(taskId, candidate)
            if (candidatePreview.targetDigest == null) return candidatePreview
        }
        error("资料目录已存在过多副本，请先整理目录后重试。")
    }

    private fun stopped() {
        require(File(runtime, "desired-state").let { it.isFile && it.readText() == "stopped" }) {
            "stop the Tavern first"
        }
        if (context.filesDir.canonicalFile != context.applicationContext.filesDir.canonicalFile) return
        repeat(120) {
            val snapshot = EmbeddedHost.snapshot(context)
            if (snapshot.state == "stopped" && snapshot.processId == null && !EmbeddedHost.ready(snapshot.port)) return
            Thread.sleep(250)
        }
        error("酒馆仍在停止，请稍后重试；暂存资料已保留。")
    }

    private fun writeAtomic(file: File, bytes: ByteArray) {
        file.parentFile?.mkdirs()
        val temporary = File(file.parentFile, file.name + ".tmp")
        FileOutputStream(temporary).use { it.write(bytes); it.fd.sync() }
        Files.move(temporary.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
    }

    private fun save(file: File, json: JSONObject) = writeAtomic(file, json.toString().toByteArray(Charsets.UTF_8))

    @Synchronized
    fun deploy(
        preview: Preview,
        savedAndClosed: Boolean,
        overwrite: Boolean,
        cancelled: () -> Boolean = { false },
    ): String = RuntimeLease.exclusive(context) {
        require(!cancelled()) { "deployment cancelled" }
        require(savedAndClosed) { "save and close Tavern pages before deployment" }
        stopped()
        val current = preview(preview.taskId, preview.relativePath, preview.settingsResolutions)
        require(preview == current) { "preview changed" }
        require(preview.ready) { "群组引用或设置字段仍需处理" }
        val items = if (preview.bundleItems.isEmpty()) listOf(BundleItem(
            preview.taskId, preview.relativePath, preview.receivedDigest, preview.targetDigest,
            preview.writeDigest, preview.kind,
        )) else preview.bundleItems
        require(items.isNotEmpty()) { "群组关联资料为空" }
        require(!preview.requiresOverwrite || overwrite) { "resolve existing material before deployment" }
        require(items.all { item -> unfinished().none {
            it.second.optString("relative_path", it.second.optString("name")) == item.relativePath
        } }) { "recover the unfinished material transaction first" }

        val bundleId = UUID.randomUUID().toString()
        val attemptIds = mutableListOf<String>()
        items.forEach { item ->
            require(!cancelled()) { "deployment cancelled" }
            val staged = requireNotNull(inbox.record(item.taskId))
            val content = inbox.verifiedContent(staged).second
            val itemPreview = if (item.kind == TavernMaterialKind.SETTINGS) {
                previewSingle(staged, item.relativePath, content, preview.settingsResolutions)
            } else previewSingle(staged, item.relativePath, content)
            require(itemPreview.receivedDigest == item.receivedDigest && itemPreview.writeDigest == item.writeDigest &&
                itemPreview.targetDigest == item.targetDigest) { "group material changed; preview again" }
            attemptIds += deployOneLocked(itemPreview, overwrite, cancelled, bundleId, items.size)
        }
        attemptIds.joinToString(",")
    }

    private fun deployOneLocked(
        preview: Preview,
        overwrite: Boolean,
        cancelled: () -> Boolean,
        bundleId: String,
        bundleSize: Int,
    ): String {
        require(preview.ready) { "settings conflict needs a decision" }
        val (_, receivedContent) = inbox.verifiedContent(preview.taskId)
        val content = if (preview.kind == TavernMaterialKind.SETTINGS) {
            val resolutions = JSONObject().apply {
                preview.settingsResolutions.toSortedMap().forEach { (field, side) -> put(field, side) }
            }
            val baselineFile = settingsCommonBaselineFile(preview.scope, preview.relativePath)
            val targetFile = target(preview.relativePath)
            val mergedText = requireNotNull(stsync.bridge.StsyncBridge.mergeTavernSettings(
                if (baselineFile.isFile) baselineFile.readText(Charsets.UTF_8) else "{}",
                targetFile.readText(Charsets.UTF_8), receivedContent.readText(Charsets.UTF_8), resolutions.toString(),
            ))
            val merged = JSONObject(mergedText)
            require(merged.optBoolean("ready")) { "settings conflict needs a decision" }
            val prepared = File(File(journalRoot, "prepared"), preparedName(preview) + ".json")
            writeAtomic(prepared, merged.getString("merged_json").toByteArray(Charsets.UTF_8))
            val preparedDigest = NativeInbox.sha256File(prepared)
            require(preparedDigest == preview.writeDigest) {
                "settings preview changed: expected ${preview.writeDigest}, actual $preparedDigest"
            }
            prepared
        } else receivedContent

        val destination = target(preview.relativePath, createParents = true)
        val before = digest(destination)
        require(before == preview.targetDigest) { "target changed; preview again" }
        require(before == null || before == preview.writeDigest || overwrite) { "resolve existing material first" }
        Thread.sleep(900)
        stopped()
        require(digest(destination) == before)
        require(!cancelled()) { "deployment cancelled" }

        val attempt = UUID.randomUUID().toString()
        val directory = File(journalRoot, attempt).apply { mkdirs() }
        val journal = File(directory, "transaction.json")
        val record = JSONObject().put("attempt", attempt).put("source_task_id", preview.taskId)
            .put("scope_id", preview.scope).put("name", preview.name).put("relative_path", preview.relativePath)
            .put("kind", preview.kind.name).put("source_digest", preview.receivedDigest)
            .put("target_digest", before ?: JSONObject.NULL).put("target_digest_after", preview.writeDigest)
            .put("bundle_id", bundleId).put("bundle_size", bundleSize).put("state", "prepared")
        save(journal, record)

        if (before != null) {
            val backup = File(directory, "backup.bin")
            contentCopy(destination, backup)
            require(digest(backup) == before)
        }
        val pending = File(directory, "pending.bin")
        contentCopy(content, pending)
        require(digest(pending) == preview.writeDigest)
        validateContent(preview.relativePath, pending)
        if (cancelled()) {
            save(journal, record.put("state", "aborted"))
            error("deployment cancelled")
        }
        stopped()
        require(digest(destination) == before)
        save(journal, record.put("state", "writing"))
        Files.move(pending.toPath(), destination.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
        require(digest(destination) == preview.writeDigest)
        validateContent(preview.relativePath, destination)
        if (preview.kind == TavernMaterialKind.SETTINGS) {
            writeAtomic(settingsCommonBaselineFile(preview.scope, preview.relativePath), destination.readBytes())
        }
        save(baselineFile(preview.scope, preview.relativePath), JSONObject(record.toString()).put("state", "verified"))
        save(journal, record.put("state", "verified"))
        return attempt
    }

    private fun preparedName(preview: Preview): String = NativeInbox.sha256Hex(listOf(
        preview.scope, preview.relativePath, preview.receivedDigest, preview.targetDigest.orEmpty(),
        preview.settingsResolutions.toSortedMap().entries.joinToString("\u0000") { "${it.key}=${it.value}" },
    ).joinToString("\u0000").toByteArray())

    private fun baselineFile(scope: String, relativePath: String): File {
        val key = NativeInbox.sha256Hex(relativePath.toByteArray())
        return File(File(journalRoot, "baselines/$scope"), "$key.json")
    }

    private fun settingsCommonBaselineFile(scope: String, relativePath: String): File {
        val key = NativeInbox.sha256Hex(relativePath.toByteArray())
        return File(File(journalRoot, "settings-baselines/$scope"), "$key.json")
    }

    private fun contentCopy(source: File, target: File) {
        FileOutputStream(target).use { output -> source.inputStream().use { it.copyTo(output) }; output.fd.sync() }
    }

    fun verified(taskId: String): Boolean {
        val rows = journalRows()
        val related = rows.filter {
            it.second.optString("source_task_id") == taskId || it.second.optString("bundle_id") == taskId
        }
        val latest = related.maxByOrNull { it.first.lastModified() } ?: return false
        val bundleId = latest.second.optString("bundle_id")
        val selected = if (bundleId.isNotEmpty()) rows.filter { it.second.optString("bundle_id") == bundleId }
            else related
        if (selected.isEmpty()) return false
        val expectedCount = selected.first().second.optInt("bundle_size", 1)
        if (selected.size != expectedCount) return false
        return selected.all { (_, record) ->
            runCatching {
                val path = record.optString("relative_path", "characters/${record.optString("name")}")
                record.optString("state") == "verified" &&
                    digest(target(path)) == record.optString("target_digest_after", record.getString("source_digest"))
            }.getOrDefault(false)
        }
    }

    private fun journalRows(): List<Pair<File, JSONObject>> = journalRoot.listFiles().orEmpty()
        .filter { it.isDirectory && it.name !in setOf("baselines", "settings-baselines", "prepared") }
        .mapNotNull { directory -> runCatching {
            val file = File(directory, "transaction.json")
            file to JSONObject(file.readText())
        }.getOrNull() }

    private fun unfinished(): List<Pair<File, JSONObject>> = journalRows()
        .filter { it.second.optString("state") !in listOf("verified", "aborted") }

    @Synchronized
    fun recover(taskId: String, savedAndClosed: Boolean): String = RuntimeLease.exclusive(context) {
        require(savedAndClosed)
        stopped()
        val related = journalRows().filter {
            it.second.optString("source_task_id") == taskId || it.second.optString("bundle_id") == taskId
        }
        val bundleIds = related.map { it.second.optString("bundle_id") }.filter(String::isNotEmpty).toSet()
        val attempts = unfinished().filter {
            it.second.optString("source_task_id") == taskId || it.second.optString("bundle_id") in bundleIds
        }
        require(attempts.isNotEmpty()) { "no unfinished transaction for this material" }
        val results = attempts.map { (file, record) ->
            val sourceTask = record.getString("source_task_id")
            val (staged, _) = inbox.verifiedContent(sourceTask)
            val path = record.optString("relative_path", "characters/${record.getString("name")}")
            val root = userRoot()
            val expectedScope = NativeInbox.sha256Hex(listOf("embedded", root.canonicalPath, staged.peerId,
                staged.mappingId, staged.rootId).joinToString("\u0000").toByteArray())
            require(expectedScope == record.getString("scope_id") && staged.digest == record.getString("source_digest"))
            val destination = target(path)
            val currentDigest = digest(destination)
            val originalDigest = if (record.isNull("target_digest")) null else record.getString("target_digest")
            val expectedDigest = record.optString("target_digest_after", record.getString("source_digest"))
            if (currentDigest == originalDigest && currentDigest != expectedDigest) {
                save(file, record.put("state", "aborted"))
                return@map "restored:${record.getString("attempt")}"
            }
            require(currentDigest == expectedDigest) { "target needs a fresh preview and conflict decision" }
            validateContent(path, destination)
            if (TavernMaterial.kind(path) == TavernMaterialKind.SETTINGS) {
                writeAtomic(settingsCommonBaselineFile(expectedScope, path), destination.readBytes())
            }
            save(baselineFile(expectedScope, path), JSONObject(record.toString()).put("state", "verified"))
            save(file, record.put("state", "verified"))
            record.getString("attempt")
        }
        results.joinToString(",")
    }
}
