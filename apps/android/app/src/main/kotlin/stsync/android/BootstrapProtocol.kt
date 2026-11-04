package stsync.android

import org.json.JSONArray
import org.json.JSONObject
import java.security.MessageDigest

internal object BootstrapProtocol {
    const val CAPABILITY = "instance.bootstrap.v1"
    // Enable only after the documented cross-device acceptance gate.
    const val RELEASE_ENABLED = false
    val categories = setOf("source", "user_data", "plugins", "other")
    private val excluded = setOf(".stsync", "_sync-report", ".git", "__pycache__", ".cache", "node_modules")
    private val reserved = Regex("(?i)^(CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])$")
    data class Entry(val id: Long, val path: String, val category: String, val objectId: String, val size: Long, val digest: String) {
        fun json(): JSONObject = JSONObject().put("entry_id", id.toString()).put("path", path)
            .put("category", category).put("object_id", objectId).put("size_bytes", size.toString()).put("digest", digest)
        fun canonical(): String = canonical(json())
    }
    data class Scope(val peer: String, val job: String, val mapping: String, val root: String,
        val sourceRelative: String, val categories: Set<String>, val maxBytes: Long, val maxFileBytes: Long, val reserveBytes: Long = 0) {
        fun digest(): String = BootstrapFiles.digest(canonical(JSONObject().put("source_relative", sourceRelative)
            .put("categories", JSONArray(categories.sorted())).put("mapping_id", mapping).put("root_id", root)).toByteArray(Charsets.UTF_8))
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
    fun entry(value: JSONObject): Entry {
        require(value.length() == 6)
        return Entry(decimal(value, "entry_id"), path(string(value, "path")), string(value, "category").also {
            require(it in categories)
        }, id(string(value, "object_id")), decimal(value, "size_bytes"), digest(string(value, "digest")))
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
