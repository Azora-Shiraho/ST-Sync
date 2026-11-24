package stsync.android

import org.json.JSONObject

/** Optional authenticated task-status extension; never activates the old deployment UI. */
internal object PairedSyncWire {
    const val CAPABILITY = "sync.paired.apply.v1"
    // Turn on only after the complete two-direction route and matching scope
    // predicate are wired on both ends. Not a user or environment setting.
    const val ENABLED = false

    data class Request(
        val op: String, val operationId: String, val jobId: String, val generation: Long,
        val mapping: String?, val sourceRoot: String?, val targetMapping: String?,
        val targetRoot: String?, val binding: PairedSyncDestination.Binding?,
    )

    private val decimal = Regex("^(0|[1-9][0-9]{0,18})$")
    private fun JSONObject.text(key: String): String = requireNotNull(opt(key) as? String)
    private fun JSONObject.identifier(key: String): String = text(key).also { require(PairedSyncDestination.validId(it)) }
    private fun JSONObject.number(key: String): Long = text(key).let {
        require(decimal.matches(it)); requireNotNull(it.toLongOrNull())
    }

    fun parse(json: JSONObject): Request {
        val op = json.text("op").also { require(it in setOf("describe", "stage", "apply", "query")) }
        require(listOf("request_op", "status", "reason").none(json::has))
        val operation = json.text("operation_id").also { require(PairedSyncDestination.validUuid(it)) }
        val job = json.text("job_id").also { require(PairedSyncDestination.validUuid(it)) }
        val generation = json.number("generation").also { require(it > 0) }
        val mapping = if (json.has("mapping_id")) json.identifier("mapping_id") else null
        val sourceRoot = if (json.has("source_root_id")) json.identifier("source_root_id") else null
        require((mapping == null) == (sourceRoot == null))
        val targetMapping = if (json.has("target_mapping_id")) json.identifier("target_mapping_id") else null
        val targetRoot = if (json.has("target_root_id")) json.identifier("target_root_id") else null
        require((targetMapping == null) == (targetRoot == null))
        require(targetMapping == null || mapping != null)
        val binding = if (op == "describe") {
            require(listOf("path", "size", "digest", "expected_size", "expected_digest").none(json::has))
            null
        } else {
            require(json.has("expected_size") == json.has("expected_digest"))
            PairedSyncDestination.Binding(operation, job, generation, requireNotNull(mapping), requireNotNull(sourceRoot),
                requireNotNull(targetMapping), requireNotNull(targetRoot), json.text("path"),
                if (json.has("expected_size")) PairedSyncDestination.Content(
                    json.number("expected_size"), json.text("expected_digest")) else null,
                PairedSyncDestination.Content(json.number("size"), json.text("digest")))
        }
        return Request(op, operation, job, generation, mapping, sourceRoot, targetMapping, targetRoot, binding)
    }

    fun receipt(request: Request, result: PairedSyncDestination.Result,
                target: NativeShares.DailyRoot?, source: NativePush.PairedSource?): JSONObject = JSONObject().apply {
        put("op", "receipt")
        put("request_op", request.op)
        put("operation_id", request.operationId)
        put("job_id", request.jobId)
        put("generation", request.generation.toString())
        val sourceMapping = request.mapping ?: source?.mapping
        val sourceRoot = request.sourceRoot ?: source?.root
        val targetMapping = request.targetMapping ?: target?.mapping
        val targetRoot = request.targetRoot ?: target?.root
        if (sourceMapping != null && sourceRoot != null) {
            put("mapping_id", sourceMapping)
            put("source_root_id", sourceRoot)
            if (targetMapping != null && targetRoot != null) {
                put("target_mapping_id", targetMapping)
                put("target_root_id", targetRoot)
            }
        }
        request.binding?.let { b ->
            put("path", b.path)
            put("size", b.desired.size.toString())
            put("digest", b.desired.digest)
            b.expected?.let { put("expected_size", it.size.toString()); put("expected_digest", it.digest) }
        }
        put("status", result.status)
        result.reason?.let { put("reason", it) }
    }
}
