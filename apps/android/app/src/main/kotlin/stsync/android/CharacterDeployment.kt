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
    data class Preview(
        val taskId: String,
        val name: String,
        val receivedDigest: String,
        val targetDigest: String?,
        val scope: String,
        val host: String = "embedded",
        val relativePath: String = name,
        val kind: TavernMaterialKind = TavernMaterial.kind(relativePath),
    )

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

    private fun validateContent(relativePath: String, file: File) {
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
            TavernMaterialKind.GROUP, TavernMaterialKind.SETTINGS, TavernMaterialKind.EXTENSION,
            TavernMaterialKind.OTHER -> error(TavernMaterial.deploymentBlockReason(relativePath) ?: "material needs review")
            TavernMaterialKind.USER_FILE, TavernMaterialKind.MEDIA -> Unit
        }
    }

    fun preview(taskId: String, name: String? = null): Preview {
        val (record, content) = inbox.verifiedContent(taskId)
        val path = relativePath(record.path, name)
        validateContent(path, content)
        val destination = target(path)
        val scope = NativeInbox.sha256Hex(
            listOf("embedded", userRoot().canonicalPath, record.peerId, record.mappingId, record.rootId)
                .joinToString("\u0000").toByteArray(),
        )
        return Preview(taskId, path.substringAfterLast('/'), record.digest, digest(destination), scope,
            relativePath = path, kind = TavernMaterial.kind(path))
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

    private fun save(file: File, json: JSONObject) {
        file.parentFile?.mkdirs()
        val temporary = File(file.parentFile, file.name + ".tmp")
        FileOutputStream(temporary).use { it.write(json.toString().toByteArray()); it.fd.sync() }
        Files.move(temporary.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
    }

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
        require(preview == preview(preview.taskId, preview.relativePath)) { "preview changed" }
        require(unfinished().none { it.second.optString("relative_path", it.second.optString("name")) == preview.relativePath }) {
            "recover the unfinished material transaction first"
        }
        require(preview.targetDigest == null || preview.targetDigest == preview.receivedDigest || overwrite) {
            "resolve the existing material first"
        }
        val (_, content) = inbox.verifiedContent(preview.taskId)
        val destination = target(preview.relativePath, createParents = true)
        val before = digest(destination)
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
            .put("target_digest", before ?: JSONObject.NULL).put("state", "prepared")
        save(journal, record)

        if (before != null) {
            val backup = File(directory, "backup.bin")
            contentCopy(destination, backup)
            require(digest(backup) == before)
        }
        val pending = File(directory, "pending.bin")
        contentCopy(content, pending)
        require(digest(pending) == preview.receivedDigest)
        validateContent(preview.relativePath, pending)
        if (cancelled()) {
            save(journal, record.put("state", "aborted"))
            error("deployment cancelled")
        }
        stopped()
        require(digest(destination) == before)
        save(journal, record.put("state", "writing"))
        Files.move(pending.toPath(), destination.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
        require(digest(destination) == preview.receivedDigest)
        validateContent(preview.relativePath, destination)
        save(baselineFile(preview.scope, preview.relativePath), JSONObject(record.toString()).put("state", "verified"))
        save(journal, record.put("state", "verified"))
        attempt
    }

    private fun baselineFile(scope: String, relativePath: String): File {
        val key = NativeInbox.sha256Hex(relativePath.toByteArray())
        return File(File(journalRoot, "baselines/$scope"), "$key.json")
    }

    private fun contentCopy(source: File, target: File) {
        FileOutputStream(target).use { output -> source.inputStream().use { it.copyTo(output) }; output.fd.sync() }
    }

    fun verified(taskId: String): Boolean = journalRoot.listFiles().orEmpty().any { directory ->
        runCatching {
            val record = JSONObject(File(directory, "transaction.json").readText())
            val path = record.optString("relative_path", "characters/${record.optString("name")}")
            record.optString("source_task_id") == taskId && record.optString("state") == "verified" &&
                digest(target(path)) == record.getString("source_digest")
        }.getOrDefault(false)
    }

    private fun unfinished(): List<Pair<File, JSONObject>> = journalRoot.listFiles().orEmpty()
        .filter { it.isDirectory && it.name != "baselines" }.map { directory ->
            val file = File(directory, "transaction.json")
            file to JSONObject(file.readText())
        }.filter { it.second.optString("state") !in listOf("verified", "aborted") }

    @Synchronized
    fun recover(taskId: String, savedAndClosed: Boolean): String = RuntimeLease.exclusive(context) {
        require(savedAndClosed)
        stopped()
        val attempts = unfinished().filter { it.second.optString("source_task_id") == taskId }
        require(attempts.size == 1) { "select a single unfinished deployment" }
        val (file, record) = attempts.single()
        val path = record.optString("relative_path", "characters/${record.getString("name")}")
        val current = preview(taskId, path)
        require(current.scope == record.getString("scope_id") && current.receivedDigest == record.getString("source_digest"))
        val originalDigest = if (record.isNull("target_digest")) null else record.getString("target_digest")
        if (current.targetDigest == originalDigest && current.targetDigest != current.receivedDigest) {
            save(file, record.put("state", "aborted"))
            return@exclusive "restored:${record.getString("attempt")}"
        }
        require(current.targetDigest == current.receivedDigest) { "target needs a fresh preview and conflict decision" }
        validateContent(path, target(path))
        save(baselineFile(current.scope, path), JSONObject(record.toString()).put("state", "verified"))
        save(file, record.put("state", "verified"))
        record.getString("attempt")
    }
}
