package stsync.android

import android.content.Context
import java.io.File
import org.json.JSONObject

/** Reconstructs restore authority from the current target and immutable import proof. */
internal object BootstrapBrowserStateHost {
    fun resolve(context: Context, sourceKind: String, data: File, browserStateStage: File? = null): JSONObject? {
        // The active data root selects its own isolated import attempt. Never recover a
        // pending browser restore from a stale host config or caller-selected path.
        val imports = File(context.filesDir, "embedded/bootstrap-imports").canonicalFile
        val activeAttempt = if (sourceKind == "computer_bootstrap" && data.name == "data" &&
            data.parentFile?.parentFile?.canonicalFile == imports) data.parentFile!!.canonicalFile else null
        require(browserStateStage == null || (activeAttempt != null &&
            browserStateStage.canonicalFile == File(activeAttempt, "browser-state-stage").canonicalFile)) {
            "Browser restore does not belong to the active isolated target"
        }
        val stage = activeAttempt?.let {
            require(BootstrapFiles.child(it, "data").canonicalFile == data.canonicalFile)
            BootstrapFiles.child(it, "browser-state-stage")
        }
        return stage?.let {
            val proofFile = BootstrapFiles.child(requireNotNull(activeAttempt), "prepared.json")
            require(proofFile.length() in 1..16384)
            val proof = org.json.JSONObject(proofFile.readText(Charsets.UTF_8))
            val descriptor = InstanceBootstrapStore(context).use { store -> store.verifiedDescriptor(proof.getString("job_id")) }
            require(descriptor.snapshotId == proof.getString("snapshot_id") &&
                descriptor.scopeDigest == proof.getString("scope_digest") && descriptor.indexDigest == proof.getString("index_digest"))
            if (descriptor.browserStateJson.isEmpty()) {
                require(!stage.exists()) { "Unbound browser state stage" }
                return@let null
            }
            require(descriptor.version == 2 && stage.isDirectory) { "Pending browser state stage is missing" }
            val metadata = requireNotNull(BootstrapProtocol.browserState(org.json.JSONObject()
                .put("browser_state", org.json.JSONObject(descriptor.browserStateJson)), 2, descriptor.jobId))
            val file = BootstrapFiles.child(stage, "sidecar.json")
            val receiptFile = BootstrapFiles.child(stage, "receipt.json")
            require(receiptFile.length() in 1..65536)
            val receipt = org.json.JSONObject(receiptFile.readText(Charsets.UTF_8))
            require(receipt.getString("job_id") == descriptor.jobId && receipt.getString("snapshot_id") == descriptor.snapshotId &&
                receipt.getString("scope_digest") == descriptor.scopeDigest && receipt.getString("index_digest") == descriptor.indexDigest)
            require(file.length() in 1..BootstrapBrowserState.MAX_ENVELOPE.toLong() &&
                BootstrapFiles.hash(file) == metadata.sha256 && metadata.sha256 == "sha256:" + receipt.getString("sidecar_sha256"))
            org.json.JSONObject().put("path", file.absolutePath).put("sha256", metadata.sha256.removePrefix("sha256:"))
                .put("user", metadata.binding.getValue("user"))
        }
    }
}
