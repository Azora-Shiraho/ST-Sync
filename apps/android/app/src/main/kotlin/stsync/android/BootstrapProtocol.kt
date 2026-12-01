package stsync.android

import org.json.JSONArray
import org.json.JSONObject
import java.security.MessageDigest

internal object BootstrapProtocol {
    const val CAPABILITY = "instance.bootstrap.v1"
    const val CAPABILITY_V2 = "instance.bootstrap.v2"
    const val SCOPE_CAPABILITY = "instance.bootstrap.scope.v1"
    // One declaration is shared by handshake and the production receiver.
    val SUPPORTED_CAPABILITIES = setOf(CAPABILITY, CAPABILITY_V2)
    const val TREE_POLICY_V2 = "preserve-dependencies-v1"
    fun validateVersion(version: Int, treePolicy: String = "") {
        require((version == 1 && treePolicy.isEmpty()) || (version == 2 && treePolicy == TREE_POLICY_V2)) {
            "Unsupported bootstrap version or tree policy"
        }
    }
    // Codec support is not negotiation: callers must check BOTH capability sets
    // and retain the selected version/policy in the job/recovery binding.
    fun negotiated(local: Set<String>, peer: Set<String>, version: Int = 1): Boolean {
        val capability = when (version) { 1 -> CAPABILITY; 2 -> CAPABILITY_V2; else -> return false }
        return capability in local && capability in peer
    }
    fun wireVersion(value: JSONObject): Int {
        val version = value.get("version")
        require(version is Int)
        val policy = if (value.has("tree_policy")) string(value, "tree_policy") else ""
        validateVersion(version, policy)
        require(version != 1 || !value.has("tree_policy"))
        return version
    }
    // This metadata comes from the authenticated ready frame, not sidecar contents.
    data class BrowserState(val binding: Map<String, String>, val sha256: String) {
        fun json(): JSONObject = JSONObject().put("binding", JSONObject(binding)).put("sha256", sha256)
    }
    fun browserState(value: JSONObject, version: Int, job: String): BrowserState? {
        if (!value.has("browser_state")) return null
        require(version == 2)
        val state = value.getJSONObject("browser_state")
        require(state.keys().asSequence().toSet() == setOf("binding", "sha256"))
        val binding = state.getJSONObject("binding")
        val names = setOf("bootId", "job", "user", "chatId", "instance", "document", "nonce")
        require(binding.keys().asSequence().toSet() == names)
        val fields = names.associateWith { key -> string(binding, key).also { text ->
            require(Charsets.UTF_8.newEncoder().canEncode(text))
            require(text.toByteArray(Charsets.UTF_8).size in 1..4096 && text.none { it.code < 32 || it.code == 127 })
        } }
        require(fields.getValue("job") == job)
        return BrowserState(fields, digest(string(state, "sha256")))
    }
    data class Totals(val entries: Long, val files: Long, val directories: Long, val bytes: Long)
    fun totals(value: JSONObject, version: Int = 1): Totals {
        require(version == 1 || version == 2)
        val files = decimal(value, "total_files"); val bytes = decimal(value, "total_bytes")
        if (version == 1) {
            require(!value.has("total_entries") && !value.has("total_directories"))
            return Totals(files, files, 0, bytes)
        }
        val entries = decimal(value, "total_entries"); val directories = decimal(value, "total_directories")
        require(entries >= files && entries - files == directories)
        return Totals(entries, files, directories, bytes)
    }
    // Enable only after the documented cross-device acceptance gate.
    const val RELEASE_ENABLED = false
    // Only the separate acceptance package enables this before joint release.
    val ENABLED = BuildConfig.BOOTSTRAP_V2_ENABLED || BuildConfig.ISOLATED_CONTINUITY_CANDIDATE
    val categories = setOf("source", "user_data", "plugins", "other")
    private val excluded = setOf(".stsync", "_sync-report", ".git", "__pycache__", ".cache", "node_modules")
    private val reserved = Regex("(?i)^(CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])$")
    data class Entry(val id: Long, val path: String, val category: String, val objectId: String,
        val size: Long, val digest: String, val kind: String = "file") {
        fun json(version: Int = 1): JSONObject {
            require(version == 1 || version == 2)
            if (version == 1) {
                require(kind == "file")
                // Preserve the v1 serializer; its existing decoder validates.
                return JSONObject().put("entry_id", id.toString()).put("path", path).put("category", category)
                    .put("object_id", objectId).put("size_bytes", size.toString()).put("digest", digest)
            }
            require(id >= 0 && size >= 0 && category in BootstrapProtocol.categories)
            pathV2(path)
            val value = JSONObject().put("entry_id", id.toString()).put("path", path).put("category", category)
            if (version == 2) value.put("kind", kind)
            if (kind == "directory") {
                require(version == 2 && objectId.isEmpty() && size == 0L && digest.isEmpty())
                return value
            }
            require(kind == "file")
            BootstrapProtocol.id(objectId); BootstrapProtocol.digest(digest)
            return value.put("object_id", objectId).put("size_bytes", size.toString()).put("digest", digest)
        }
        fun canonical(version: Int = 1): String = canonical(json(version))
    }
    data class Scope(val peer: String, val job: String, val mapping: String, val root: String,
        val sourceRelative: String, val categories: Set<String>, val maxBytes: Long, val maxFileBytes: Long,
        val reserveBytes: Long = 0, val version: Int = 1, val treePolicy: String = "") {
        fun digest(): String {
            validateVersion(version, treePolicy)
            val value = JSONObject().put("source_relative", sourceRelative)
                .put("categories", JSONArray(categories.sorted())).put("mapping_id", mapping).put("root_id", root)
            if (version == 2) value.put("version", 2).put("tree_policy", treePolicy)
            return BootstrapFiles.digest(canonical(value).toByteArray(Charsets.UTF_8))
        }
    }
    fun string(value: JSONObject, key: String): String = (value.get(key) as? String) ?: error("初始化字符串字段无效: $key")
    fun decimal(value: JSONObject, key: String): Long {
        val text = value.get(key)
        require(text is String && Regex("0|[1-9][0-9]*").matches(text)) { "初始化数值字段无效: $key" }
        return requireNotNull(text.toLongOrNull()) { "初始化数值超出范围: $key" }
    }
    fun id(value: String): String {
        require(Charsets.UTF_8.newEncoder().canEncode(value))
        require(value.toByteArray(Charsets.UTF_8).size in 1..128 && value.none { it.code < 32 || it.code == 127 })
        return value
    }
    fun digest(value: String): String { require(Regex("sha256:[0-9a-f]{64}").matches(value)); return value }
    fun path(value: String): String {
        BootstrapFiles.path(value)
        require(value.none { it in "<>\"|?*" }) { "初始化路径与 Windows 不兼容" }
        require(value.split('/').none { reserved.matches(it.substringBefore('.')) || it.lowercase(java.util.Locale.ROOT) in excluded }) {
            "初始化路径包含保留或默认排除内容"
        }
        return value
    }
    fun pathV2(value: String): String {
        BootstrapFiles.path(value)
        require(value.none { it in "<>\"|?*" }) { "初始化路径与 Windows 不兼容" }
        require(value.split('/').none { reserved.matches(it.substringBefore('.')) ||
            it.lowercase(java.util.Locale.ROOT) in setOf(".stsync", "_sync-report") }) {
            "初始化路径包含保留内容"
        }
        return value
    }
    fun entry(value: JSONObject, version: Int = 1): Entry {
        require(version == 1 || version == 2)
        val kind = if (version == 1) "file" else string(value, "kind")
        require(kind == "file" || (version == 2 && kind == "directory"))
        require(value.length() == if (kind == "directory") 4 else if (version == 2) 7 else 6)
        val entryId = decimal(value, "entry_id")
        val path = if (version == 1) path(string(value, "path")) else pathV2(string(value, "path"))
        val category = string(value, "category").also { require(it in categories) }
        return if (kind == "directory") Entry(entryId, path, category, "", 0, "", kind)
        else Entry(entryId, path, category, id(string(value, "object_id")),
            decimal(value, "size_bytes"), digest(string(value, "digest")), kind)
    }
    fun key(path: String): String = path.map { if (it in 'A'..'Z') it.lowercaseChar() else it }.joinToString("")
    fun compare(a: String, b: String): Int {
        val x = a.toByteArray(Charsets.UTF_8); val y = b.toByteArray(Charsets.UTF_8)
        for (i in 0 until minOf(x.size, y.size)) {
            val d = (x[i].toInt() and 255) - (y[i].toInt() and 255)
            if (d != 0) return d
        }
        return x.size.compareTo(y.size)
    }
    fun canonical(value: JSONObject): String = value.keys().asSequence().toList().sortedWith(::compare)
        .joinToString(",", "{", "}") { quote(it) + ":" + encode(value.get(it)) }
    private fun encode(value: Any): String = when (value) {
        is String -> quote(value)
        is JSONObject -> canonical(value)
        is JSONArray -> (0 until value.length()).joinToString(",", "[", "]") { encode(value.get(it)) }
        is Boolean, is Int, is Long -> value.toString()
        else -> error("unsupported canonical value")
    }
    private fun quote(value: String): String = buildString {
        append('"')
        for (c in value) when(c) {
            '"' -> append("\\\""); '\\' -> append("\\\\"); '\b' -> append("\\b"); '\u000c' -> append("\\f")
            '\n' -> append("\\n"); '\r' -> append("\\r"); '\t' -> append("\\t")
            else -> if (c.code < 32) append("\\u%04x".format(c.code)) else append(c)
        }
        append('"')
    }
    fun hex(digest: MessageDigest): String = "sha256:" + digest.digest().joinToString("") { "%02x".format(it) }
}
