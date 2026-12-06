package stsync.android

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.file.Files
import java.nio.file.StandardCopyOption

data class RuntimeTask(
    val id: String, val operation: String, val state: String, val detail: String,
    val submittedAt: String, val updatedAt: String, val nodeVersion: String = "", val resultText: String = "",
)

data class RuntimeInstance(
    val managed: Boolean = false, val state: String = "not_prepared", val desiredState: String = "stopped",
    val version: String = "", val installPath: String = "", val dataRoot: String = "", val logPath: String = "",
    val port: Int = 18882, val processId: Long? = null, val processStartTicks: String = "",
    val httpReady: Boolean = false, val detail: String = "尚未准备专用酒馆。",
    val host: String = "termux", val generation: Long = 0, val intentVersion: Long = 0,
    val source: String = "", val commit: String = "", val recoveryPath: String = "", val accessUri: String = "",
)

// Both host adapters keep durable observations; unavailable hosts retain their
// last instance references and task history without claiming a live process.
class RuntimeStore(context: Context, private val host: String) {
    private val appContext = context.applicationContext
    private val root = File(context.filesDir, "runtimes")
    private val file = File(root, "$host.json")
    init { require(host == "embedded" || host == "termux") }
    private fun <T> access(write: Boolean = false, action: (JSONObject) -> T): T = synchronized(monitor) {
        root.mkdirs()
        RandomAccessFile(File(root, "$host.lock"), "rw").use { lockFile ->
            lockFile.channel.lock().use {
                val json = if (file.exists()) JSONObject(file.readText()) else JSONObject().put("schema", 1)
                val result = action(json)
                if (write) {
                    val temporary = File(root, "$host.tmp")
                    FileOutputStream(temporary).use { output -> output.write(json.toString().toByteArray()); output.fd.sync() }
                    Files.move(temporary.toPath(), file.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
                }
                result
            }
        }
    }
    private fun decodeInstance(value: JSONObject): RuntimeInstance {
        val j = value.optJSONObject("instance") ?: JSONObject()
        return RuntimeInstance(j.optBoolean("managed"), j.optString("state", "not_prepared"), j.optString("desiredState", "stopped"),
            j.optString("version"), j.optString("installPath"), j.optString("dataRoot"), j.optString("logPath"),
            j.optInt("port", if (host == "embedded") 18884 else 18882), j.optLong("pid").takeIf { it > 0 },
            j.optString("startTicks"), j.optBoolean("httpReady"), j.optString("detail"), host,
            j.optLong("generation"), j.optLong("intentVersion"), j.optString("source"), j.optString("commit"),
            j.optString("recoveryPath"), j.optString("accessUri"))
    }
    fun instance(): RuntimeInstance = access { decodeInstance(it) }
    fun update(transform: (RuntimeInstance) -> RuntimeInstance) = access(true) { value ->
        val next = transform(decodeInstance(value))
        value.put("instance", JSONObject()
            .put("managed", next.managed).put("state", next.state).put("desiredState", next.desiredState)
            .put("version", next.version).put("installPath", next.installPath).put("dataRoot", next.dataRoot)
            .put("logPath", next.logPath).put("port", next.port).put("pid", next.processId ?: JSONObject.NULL)
            .put("startTicks", next.processStartTicks).put("httpReady", next.httpReady).put("detail", next.detail)
            .put("generation", next.generation).put("intentVersion", next.intentVersion)
            .put("source", next.source).put("commit", next.commit).put("recoveryPath", next.recoveryPath)
            .put("accessUri", next.accessUri))
        Unit
    }
    private fun decodeTasks(value: JSONObject): List<RuntimeTask> {
        val array = value.optJSONArray("tasks") ?: JSONArray()
        return List(array.length()) { index -> array.getJSONObject(index).let { j ->
            RuntimeTask(j.getString("id"), j.getString("operation"), j.getString("state"), j.optString("detail"),
                j.optString("submittedAt"), j.optString("updatedAt"), j.optString("nodeVersion"), j.optString("resultText"))
        } }
    }
    fun tasks(): List<RuntimeTask> = access { decodeTasks(it) }
    fun deleteTask(id: String): Boolean = access(true) { value ->
        val previous = decodeTasks(value)
        val filtered = previous.filterNot { it.id == id }
        if (filtered.size == previous.size) return@access false
        encodeTasks(value, filtered)
        true
    }
    fun clearTasks(): Int = access(true) { value ->
        val previous = decodeTasks(value)
        encodeTasks(value, emptyList())
        previous.size
    }
    private fun encodeTasks(value: JSONObject, tasks: List<RuntimeTask>) {
        value.put("tasks", JSONArray().apply { tasks.takeLast(128).forEach { task -> put(JSONObject()
            .put("id", task.id).put("operation", task.operation).put("state", task.state).put("detail", task.detail)
            .put("submittedAt", task.submittedAt).put("updatedAt", task.updatedAt).put("nodeVersion", task.nodeVersion).put("resultText", task.resultText)) } })
    }
    fun saveTasks(tasks: List<RuntimeTask>) = access(true) { value ->
        val remoteIds = tasks.mapTo(mutableSetOf()) { it.id }
        val local = decodeTasks(value).filter {
            (it.operation.startsWith("character.") || it.operation.startsWith("material.")) && it.id !in remoteIds
        }
        encodeTasks(value, tasks + local)
    }
    fun operation(
        operation: String,
        state: String,
        id: String = java.util.UUID.randomUUID().toString(),
        detail: String = "",
    ): String = access(true) { value ->
        val now = java.time.Instant.now().toString()
        val previous = decodeTasks(value)
        val old = previous.find { it.id == id }
        val logScope = "runtime:$id"
        if (old == null) {
            AppLogStore.begin(appContext, logScope)
        }
        val level = when (state) {
            "failed", "waiting_recovery" -> AppLogLevel.ERROR
            "interrupted", "cancelled", "needs_confirmation" -> AppLogLevel.WARNING
            else -> AppLogLevel.INFO
        }
        AppLogStore.record(appContext, logScope, level, "[$operation] state=$state ${detail.ifBlank { "" }}".trim())
        if (state in setOf("failed", "waiting_recovery")) {
            val runtimeLog = File(appContext.filesDir, "embedded/runtime.log")
            val tail = runCatching {
                if (runtimeLog.isFile) runtimeLog.readLines(Charsets.UTF_8).takeLast(25).joinToString("\n").trim() else ""
            }.getOrDefault("")
            if (tail.isNotEmpty()) {
                AppLogStore.record(appContext, logScope, AppLogLevel.ERROR, "embedded/runtime.log 末尾输出：\n$tail")
            }
        }
        encodeTasks(value, previous.filterNot { it.id == id } + RuntimeTask(id, operation, state, detail, old?.submittedAt ?: now, now))
        id
    }
    companion object { private val monitor = Any() }
}
