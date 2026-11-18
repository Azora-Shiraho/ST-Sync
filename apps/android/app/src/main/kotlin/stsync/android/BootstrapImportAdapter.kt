package stsync.android

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.nio.file.Files
import java.nio.file.StandardOpenOption
import java.util.UUID

/** Transfer integrity is separate from source consistency and runtime compatibility. */
data class BootstrapCategorySummary(val category: String, val files: Long, val bytes: Long)
data class BootstrapVerifiedJob(val jobId: String, val peerId: String, val mappingId: String, val rootId: String,
    val snapshotId: String, val scopeDigest: String, val indexDigest: String, val files: Long, val bytes: Long,
    val categories: List<BootstrapCategorySummary>, val version: Int = 1, val treePolicy: String = "",
    val entries: Long = files, val directories: Long = 0, val browserStateJson: String = "",
    val reserveBytes: Long = 0)

internal interface BootstrapImportSource {
    fun describe(jobId: String, check: () -> Unit): BootstrapVerifiedJob
    fun copy(jobId: String, destination: File, check: () -> Unit): File
    fun verify(jobId: String, destination: File, generatedDependencies: Boolean, check: () -> Unit)
    fun verifyData(jobId: String, destination: File, check: () -> Unit)
    fun copyData(jobId: String, destination: File, check: () -> Unit): File
}

/** Creates fresh, independently verifiable copies. Never activates or overwrites an instance. */
class BootstrapImportAdapter internal constructor(private val root: File, private val source: BootstrapImportSource) {
    constructor(context: Context) : this(File(context.filesDir, "embedded/bootstrap-imports"), object : BootstrapImportSource {
        override fun describe(jobId: String, check: () -> Unit) = InstanceBootstrapStore(context).use { it.verifiedDescriptor(jobId, check) }
        override fun copy(jobId: String, destination: File, check: () -> Unit) = InstanceBootstrapStore(context).use { it.materializeVerified(jobId, destination, check) }
        override fun verify(jobId: String, destination: File, generatedDependencies: Boolean, check: () -> Unit) =
            InstanceBootstrapStore(context).use { it.verifyMaterialized(jobId, destination, generatedDependencies, check) }
        override fun verifyData(jobId: String, destination: File, check: () -> Unit) = InstanceBootstrapStore(context).use { it.verifyData(jobId, destination, check) }
        override fun copyData(jobId: String, destination: File, check: () -> Unit) = InstanceBootstrapStore(context).use { it.materializeData(jobId, destination, check) }
    })
    class Prepared internal constructor(val attemptId: String, val job: BootstrapVerifiedJob, val sourceDirectory: File, val dataDirectory: File)

    fun prepare(jobId: String, checkCancelled: () -> Unit = {}): Prepared {
        val job = source.describe(jobId, checkCancelled)
        BootstrapProtocol.validateVersion(job.version, job.treePolicy)
        require(job.entries >= job.files && job.entries - job.files == job.directories &&
            (job.version == 2 || job.directories == 0L))
        checkCancelled()
        require(root.mkdirs() || root.isDirectory)
        val id = UUID.randomUUID().toString()
        val attempt = BootstrapFiles.child(root, id)
        require(attempt.mkdir()) { "无法创建独立导入目录" }
        val tree = source.copy(jobId, File(attempt, "source"), checkCancelled)
        require(listOf("server.js", "package.json", "package-lock.json").all { File(tree, it).isFile }) { "初始化快照缺少酒馆根入口" }
        require(!File(tree, "data").exists() || File(tree, "data").isDirectory) { "初始化资料根不是目录" }
        source.verify(jobId, tree, false, checkCancelled)
        val data = source.copyData(jobId, File(attempt, "data"), checkCancelled)
        checkCancelled()
        val proof = JSONObject().put("job_id", job.jobId).put("snapshot_id", job.snapshotId)
            .put("scope_digest", job.scopeDigest).put("index_digest", job.indexDigest)
            .put("peer_id", job.peerId).put("mapping_id", job.mappingId).put("root_id", job.rootId)
            .put("total_files", job.files.toString()).put("total_bytes", job.bytes.toString())
        if (job.version == 2) proof.put("version", 2).put("tree_policy", job.treePolicy)
            .put("total_entries", job.entries.toString()).put("total_directories", job.directories.toString())
        val marker = File(attempt, "prepared.json")
        Files.newOutputStream(marker.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE).use {
            it.write(proof.toString().toByteArray(Charsets.UTF_8))
        }
        java.io.FileOutputStream(marker, true).use { it.fd.sync() }
        checkCancelled()
        return Prepared(id, job, tree, data)
    }

    internal fun stageBrowserState(jobId: String, attemptId: String, checkCancelled: () -> Unit = {}): File {
        val descriptor = source.describe(jobId, checkCancelled)
        val metadata = requireNotNull(BootstrapProtocol.browserState(JSONObject().put("browser_state", JSONObject(descriptor.browserStateJson)), descriptor.version, jobId))
        val b = metadata.binding
        return stageBrowserState(jobId, attemptId, BootstrapBrowserState.Binding(b.getValue("bootId"), b.getValue("job"),
            b.getValue("user"), b.getValue("chatId"), b.getValue("instance"), b.getValue("document"), b.getValue("nonce")), checkCancelled)
    }

    /** Admit only a trusted source binding into a new, app-private deployment attempt.
     * This is not permission to write the browser: that requires the matching live user/origin bridge.
     */
    internal fun stageBrowserState(jobId: String, attemptId: String, expected: BootstrapBrowserState.Binding,
        checkCancelled: () -> Unit = {}): File {
        require(expected.job == jobId) { "Browser state job differs from import" }
        val prepared = reopen(jobId, attemptId, false, checkCancelled)
        require(prepared.job.version == 2) { "Browser sidecar requires the complete-tree protocol" }
        val input = BootstrapFiles.child(prepared.sourceDirectory, BootstrapBrowserState.PATH)
        require(input.isFile && input.length() in 1..BootstrapBrowserState.MAX_ENVELOPE.toLong())
        val bytes = Files.newInputStream(input.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS).use { stream ->
            val output = java.io.ByteArrayOutputStream(); val buffer = ByteArray(65536)
            while (true) {
                checkCancelled()
                val count = stream.read(buffer); if (count < 0) break
                require(output.size().toLong() + count <= BootstrapBrowserState.MAX_ENVELOPE) { "Browser sidecar exceeds limit" }
                output.write(buffer, 0, count)
            }
            output.toByteArray()
        }
        require(prepared.job.browserStateJson.isNotEmpty()) { "Browser state has no authenticated ready metadata" }
        val metadata = requireNotNull(BootstrapProtocol.browserState(JSONObject().put("browser_state", JSONObject(prepared.job.browserStateJson)), 2, jobId))
        require(metadata.binding == expected.fields() && metadata.sha256 == BootstrapFiles.digest(bytes)) { "Browser state differs from authenticated metadata" }
        val validated = BootstrapBrowserState.validate(bytes, expected)
        // Revalidate the immutable index after reading so a raced sidecar cannot be admitted.
        source.verify(jobId, prepared.sourceDirectory, false, checkCancelled)
        require(BootstrapFiles.hash(input) == BootstrapFiles.digest(bytes)) { "Browser sidecar changed" }
        checkCancelled()
        val attempt = BootstrapFiles.child(root, attemptId)
        val destination = BootstrapFiles.child(attempt, "browser-state-stage")
        require(destination.mkdir()) { "Browser state was already staged; do not replay" }
        val receipt = JSONObject().put("job_id", prepared.job.jobId).put("snapshot_id", prepared.job.snapshotId)
            .put("scope_digest", prepared.job.scopeDigest).put("index_digest", prepared.job.indexDigest)
            .put("payload_sha256", validated.sha256).put("sidecar_sha256", BootstrapFiles.digest(bytes).removePrefix("sha256:"))
            .put("binding", JSONObject(expected.fields()))
        for ((name, content) in listOf("sidecar.json" to validated.bytes,
            "receipt.json" to receipt.toString().toByteArray(Charsets.UTF_8))) {
            val file = BootstrapFiles.child(destination, name)
            Files.newOutputStream(file.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE).use { it.write(content) }
            java.io.FileOutputStream(file, true).use { it.fd.sync() }
        }
        checkCancelled()
        return destination
    }

    // A directory's existence is never a resume proof. The receipt and all indexed
    // source bytes are checked again, including after dependency preparation.
    fun reopen(jobId: String, attemptId: String, generatedDependencies: Boolean = false, checkCancelled: () -> Unit = {}): Prepared {
        require(runCatching { UUID.fromString(attemptId).toString() == attemptId }.getOrDefault(false))
        val attempt = BootstrapFiles.child(root, attemptId)
        val marker = BootstrapFiles.child(attempt, "prepared.json")
        require(marker.isFile && marker.length() <= 16384) { "独立导入尚未完整准备" }
        val proof = JSONObject(marker.readText(Charsets.UTF_8))
        val job = source.describe(jobId, checkCancelled)
        require(proof.getString("job_id") == job.jobId && proof.getString("snapshot_id") == job.snapshotId &&
            proof.getString("scope_digest") == job.scopeDigest && proof.getString("index_digest") == job.indexDigest &&
            proof.getString("peer_id") == job.peerId && proof.getString("mapping_id") == job.mappingId && proof.getString("root_id") == job.rootId &&
            BootstrapProtocol.decimal(proof, "total_files") == job.files && BootstrapProtocol.decimal(proof, "total_bytes") == job.bytes) { "独立导入凭据与原作业不符" }
        BootstrapProtocol.validateVersion(job.version, job.treePolicy)
        if (job.version == 2) require(BootstrapProtocol.wireVersion(proof) == 2 && proof.getString("tree_policy") == job.treePolicy &&
            BootstrapProtocol.decimal(proof, "total_entries") == job.entries && BootstrapProtocol.decimal(proof, "total_directories") == job.directories)
        else require(!proof.has("version") && !proof.has("tree_policy") && !proof.has("total_entries") && !proof.has("total_directories"))
        val tree = BootstrapFiles.child(attempt, "source")
        source.verify(jobId, tree, generatedDependencies, checkCancelled)
        // The data copy is independently verified by a source-relative projection.
        val data = BootstrapFiles.child(attempt, "data")
        require(data.isDirectory)
        source.verifyData(jobId, data, checkCancelled)
        return Prepared(attemptId, job, tree, data)
    }
}
