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
    val entries: Long = files, val directories: Long = 0)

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
