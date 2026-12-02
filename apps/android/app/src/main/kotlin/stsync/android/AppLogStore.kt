package stsync.android

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.time.Instant

enum class AppLogLevel(val rank: Int, val tag: String) {
    INFO(1, "INFO"),
    WARNING(2, "WARNING"),
    ERROR(3, "ERROR");

    companion object {
        fun parse(value: String): AppLogLevel = when (value.uppercase()) {
            "INFO" -> INFO
            "WARNING" -> WARNING
            else -> ERROR
        }
    }
}

data class TaskLogSnapshot(
    val loggingEnabled: Boolean,
    val configuredLevel: String,
    val content: String,
)

object AppLogStore {
    private val lock = Any()
    private const val MAX_BREADCRUMBS = 40
    private val breadcrumbs = HashMap<String, ArrayDeque<String>>()

    private fun dir(context: Context): File = File(context.applicationContext.filesDir, "task-logs").apply { mkdirs() }

    private fun safeId(scopeId: String): String =
        scopeId.replace(Regex("[^a-zA-Z0-9._-]"), "_").take(96).ifBlank { "default" }

    private fun logFile(context: Context, scopeId: String): File = File(dir(context), "${safeId(scopeId)}.log")

    private fun metaFile(context: Context, scopeId: String): File = File(dir(context), "${safeId(scopeId)}.meta.json")

    private fun environmentSummary(context: Context): String {
        val app = context.applicationContext
        val version = runCatching {
            app.packageManager.getPackageInfo(app.packageName, 0).versionName ?: "unknown"
        }.getOrDefault("unknown")
        val freeBytes = runCatching {
            android.os.StatFs(app.filesDir.absolutePath).availableBytes
        }.getOrDefault(-1L)
        val freeText = if (freeBytes >= 0L) NativeInbox.formatBytes(freeBytes) else "unknown"
        val abi = android.os.Build.SUPPORTED_ABIS.firstOrNull().orEmpty().ifBlank { "unknown" }
        return "env app=$version android=${android.os.Build.VERSION.RELEASE}(API ${android.os.Build.VERSION.SDK_INT}) abi=$abi free=$freeText"
    }

    fun begin(context: Context, scopeId: String) = synchronized(lock) {
        val prefs = AppPreferences(context.applicationContext)
        val enabled = prefs.loggingEnabled
        val level = prefs.logLevel
        val key = safeId(scopeId)
        breadcrumbs.remove(key)
        runCatching {
            metaFile(context, scopeId).writeText(
                JSONObject()
                    .put("enabled", enabled)
                    .put("level", level)
                    .put("startedAt", Instant.now().toString())
                    .toString(),
                Charsets.UTF_8,
            )
            if (enabled) {
                val header = "[${Instant.now()}] [INFO] ${environmentSummary(context)}\n"
                if (AppLogLevel.parse(level) == AppLogLevel.INFO) {
                    logFile(context, scopeId).writeText(header, Charsets.UTF_8)
                } else {
                    logFile(context, scopeId).writeText("", Charsets.UTF_8)
                    val ring = breadcrumbs.getOrPut(key) { ArrayDeque() }
                    ring.addLast(header)
                }
            }
        }
    }

    fun record(context: Context, scopeId: String, level: AppLogLevel, message: String) = synchronized(lock) {
        if (scopeId.isBlank() || message.isBlank()) return@synchronized
        val prefs = AppPreferences(context.applicationContext)
        val meta = metaFile(context, scopeId)
        if (!meta.exists()) {
            begin(context, scopeId)
        }
        val obj = runCatching { JSONObject(meta.readText(Charsets.UTF_8)) }.getOrNull()
        val enabled = obj?.optBoolean("enabled", prefs.loggingEnabled) ?: prefs.loggingEnabled
        if (!enabled) return@synchronized
        val threshold = AppLogLevel.parse(obj?.optString("level", prefs.logLevel) ?: prefs.logLevel)
        val line = "[${Instant.now()}] [${level.tag}] $message\n"
        val key = safeId(scopeId)
        if (level.rank < threshold.rank) {
            // Keep recent lower-level breadcrumbs in memory so ERROR logs always carry context.
            val ring = breadcrumbs.getOrPut(key) { ArrayDeque() }
            if (ring.size >= MAX_BREADCRUMBS) ring.removeFirst()
            ring.addLast(line)
            return@synchronized
        }
        runCatching {
            val file = logFile(context, scopeId)
            val pending = breadcrumbs.remove(key)
            if (pending != null && pending.isNotEmpty() && level == AppLogLevel.ERROR) {
                val sb = StringBuilder()
                sb.append("--- 错误前最近 ${pending.size} 条上下文轨迹 ---\n")
                for (entry in pending) sb.append(entry)
                sb.append("--- 发生错误 ---\n")
                sb.append(line)
                file.appendText(sb.toString(), Charsets.UTF_8)
            } else {
                file.appendText(line, Charsets.UTF_8)
            }
        }
    }

    fun read(context: Context, scopeId: String): TaskLogSnapshot = synchronized(lock) {
        val meta = metaFile(context, scopeId)
        val file = logFile(context, scopeId)
        if (!meta.exists()) {
            val text = if (file.isFile) runCatching { file.readText(Charsets.UTF_8) }.getOrDefault("") else ""
            return@synchronized TaskLogSnapshot(
                loggingEnabled = text.isNotEmpty(),
                configuredLevel = AppPreferences(context.applicationContext).logLevel,
                content = text,
            )
        }
        val obj = runCatching { JSONObject(meta.readText(Charsets.UTF_8)) }.getOrNull()
        val enabled = obj?.optBoolean("enabled", true) ?: true
        val level = obj?.optString("level", AppPreferences.LOG_LEVEL_ERROR) ?: AppPreferences.LOG_LEVEL_ERROR
        val text = if (enabled && file.isFile) runCatching { file.readText(Charsets.UTF_8) }.getOrDefault("") else ""
        TaskLogSnapshot(loggingEnabled = enabled, configuredLevel = level, content = text)
    }

    fun clearAll(context: Context) = synchronized(lock) {
        runCatching { dir(context).deleteRecursively() }
    }
}
