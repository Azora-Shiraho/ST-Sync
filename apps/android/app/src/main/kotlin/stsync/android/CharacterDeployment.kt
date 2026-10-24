package stsync.android

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.StandardCopyOption
import java.util.UUID

class CharacterDeployment(private val context: Context) {
    data class Preview(val taskId: String, val name: String, val receivedDigest: String, val targetDigest: String?, val scope: String, val host: String = "embedded")
    private val inbox = NativeInbox(context)
    private val runtime = File(context.filesDir, "embedded")
    private val targetRoot = File(runtime, "data/default-user/characters")
    private val journalRoot = File(runtime, "deployments")

    private fun target(name: String): File {
        require(name.isNotEmpty() && name.length <= 200 && name.endsWith(".png", true))
        require(name != "." && name != ".." && !name.any { it == '/' || it == '\\' || it.code < 32 })
        var parent: File? = targetRoot
        while (parent != null && parent != context.filesDir) {
            require(!Files.isSymbolicLink(parent.toPath()))
            parent = parent.parentFile
        }
        require(targetRoot.isDirectory && File(runtime, "data/default-user/settings.json").isFile)
        return File(targetRoot, name).also { require(!Files.isSymbolicLink(it.toPath())) }
    }
    private fun digest(file: File): String? = if (Files.exists(file.toPath(), LinkOption.NOFOLLOW_LINKS)) {
        require(file.isFile && !Files.isSymbolicLink(file.toPath()))
        NativeInbox.sha256File(file)
    } else null

    fun preview(taskId: String, name: String? = null): Preview {
        val (record, content) = inbox.verifiedContent(taskId)
        require(CharacterCard.validate(content)) { "unsupported character card" }
        val filename = name ?: record.path.substringAfterLast('/')
        val destination = target(filename)
        val scope = NativeInbox.sha256Hex(listOf("embedded", runtime.canonicalPath, "default-user", record.peerId, record.mappingId, record.rootId).joinToString("\u0000").toByteArray())
        return Preview(taskId, filename, record.digest, digest(destination), scope)
    }

    private fun stopped() {
        require(File(runtime, "desired-state").let { it.isFile && it.readText() == "stopped" }) { "stop the Tavern first" }
        require(!EmbeddedHost.ready()) { "Tavern is still running" }
    }
    private fun save(file: File, json: JSONObject) {
        file.parentFile?.mkdirs()
        val temporary = File(file.parentFile, file.name + ".tmp")
        FileOutputStream(temporary).use { it.write(json.toString().toByteArray()); it.fd.sync() }
        Files.move(temporary.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
    }
    @Synchronized
    fun deploy(preview: Preview, savedAndClosed: Boolean, overwrite: Boolean, cancelled: () -> Boolean = { false }): String = RuntimeLease.exclusive(context) {
        require(!cancelled()) { "deployment cancelled" }
        require(savedAndClosed) { "save and close Tavern pages before deployment" }
        stopped()
        require(preview == preview(preview.taskId, preview.name)) { "preview changed" }
        require(unfinished().none { it.second.optString("name") == preview.name }) { "recover the unfinished target transaction first" }
        require(preview.targetDigest == null || preview.targetDigest == preview.receivedDigest || overwrite) { "resolve the existing character first" }
        val (_, content) = inbox.verifiedContent(preview.taskId)
        val destination = target(preview.name)
        val before = digest(destination)
        Thread.sleep(900)
        stopped()
        require(digest(destination) == before)
        require(!cancelled()) { "deployment cancelled" }
        val attempt = UUID.randomUUID().toString()
        val directory = File(journalRoot, attempt).apply { mkdirs() }
        val journal = File(directory, "transaction.json")
        val record = JSONObject().put("attempt", attempt).put("source_task_id", preview.taskId)
            .put("scope_id", preview.scope).put("name", preview.name).put("source_digest", preview.receivedDigest)
            .put("target_digest", before ?: JSONObject.NULL).put("state", "prepared")
        save(journal, record)
        if (before != null) {
            val backup = File(directory, "backup.png")
            contentCopy(destination, backup)
            require(digest(backup) == before)
        }
        val pending = File(directory, "pending.png")
        contentCopy(content, pending)
        require(digest(pending) == preview.receivedDigest && CharacterCard.validate(pending))
        if (cancelled()) {
            save(journal, record.put("state", "aborted"))
            error("deployment cancelled")
        }
        stopped()
        require(digest(destination) == before)
        save(journal, record.put("state", "writing"))
        Files.move(pending.toPath(), destination.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
        require(digest(destination) == preview.receivedDigest && CharacterCard.validate(destination))
        save(File(journalRoot, "baselines/${preview.scope}/${preview.name}.json"), JSONObject(record.toString()).put("state", "verified"))
        save(journal, record.put("state", "verified"))
        attempt
    }
    private fun contentCopy(source: File, target: File) {
        FileOutputStream(target).use { output -> source.inputStream().use { it.copyTo(output) }; output.fd.sync() }
    }

    fun verified(taskId: String): Boolean = journalRoot.listFiles().orEmpty().any { directory ->
        runCatching {
            val record = JSONObject(File(directory, "transaction.json").readText())
            record.optString("source_task_id") == taskId && record.optString("state") == "verified" &&
                digest(target(record.getString("name"))) == record.getString("source_digest")
        }.getOrDefault(false)
    }

    private fun unfinished(): List<Pair<File, JSONObject>> = journalRoot.listFiles().orEmpty()
        .filter { it.isDirectory && it.name != "baselines" }.map { directory ->
            val file = File(directory, "transaction.json")
            // A corrupt journal blocks a new write until diagnostics resolves it.
            file to JSONObject(file.readText())
        }.filter { it.second.optString("state") !in listOf("verified", "aborted") }

    @Synchronized
    fun recover(taskId: String, savedAndClosed: Boolean): String = RuntimeLease.exclusive(context) {
        require(savedAndClosed)
        stopped()
        val attempts = unfinished().filter { it.second.optString("source_task_id") == taskId }
        require(attempts.size == 1) { "select a single unfinished deployment" }
        val (file, record) = attempts.single()
        val current = preview(taskId, record.getString("name"))
        require(current.scope == record.getString("scope_id") && current.receivedDigest == record.getString("source_digest"))
        val originalDigest = if (record.isNull("target_digest")) null else record.getString("target_digest")
        if (current.targetDigest == originalDigest && current.targetDigest != current.receivedDigest) {
            save(file, record.put("state", "aborted"))
            return@exclusive "restored:${record.getString("attempt")}"
        }
        require(current.targetDigest == current.receivedDigest) { "target needs a fresh preview and conflict decision" }
        val destination = target(current.name)
        require(CharacterCard.validate(destination))
        save(File(journalRoot, "baselines/${current.scope}/${current.name}.json"), JSONObject(record.toString()).put("state", "verified"))
        save(file, record.put("state", "verified"))
        record.getString("attempt")
    }
}
