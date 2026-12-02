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

    private fun dir(context: Context): File = File(context.applicationContext.filesDir, "task-logs").apply { mkdirs() }

    private fun safeId(scopeId: String): String =
        scopeId.replace(Regex("[^a-zA-Z0-9._-]"), "_").take(96).ifBlank { "default" }

    private fun logFile(context: Context, scopeId: String): File = File(dir(context), "${safeId(scopeId)}.log")

    private fun metaFile(context: Context, scopeId: String): File = File(dir(context), "${safeId(scopeId)}.meta.json")

    fun begin(context: Context, scopeId: String) = synchronized(lock) {
        val prefs = AppPreferences(context.applicationContext)
        val enabled = prefs.loggingEnabled
        val level = prefs.logLevel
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
                logFile(context, scopeId).writeText("", Charsets.UTF_8)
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
        val enabled = runCatching { JSONObject(meta.readText(Charsets.UTF_8)).optBoolean("enabled", prefs.loggingEnabled) }
            .getOrDefault(prefs.loggingEnabled)
        if (!enabled) return@synchronized
        val threshold = AppLogLevel.parse(
            runCatching { JSONObject(meta.readText(Charsets.UTF_8)).optString("level", prefs.logLevel) }
                .getOrDefault(prefs.logLevel),
        )
        if (level.rank < threshold.rank) return@synchronized
        val line = "[${Instant.now()}] [${level.tag}] $message\n"
        runCatching { logFile(context, scopeId).appendText(line, Charsets.UTF_8) }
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
