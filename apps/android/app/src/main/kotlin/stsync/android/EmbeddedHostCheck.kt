package stsync.android

import android.content.Context
import java.io.File
import org.json.JSONArray
import org.json.JSONObject

// Exercises the production adapter in the dedicated QA application's data root.
object EmbeddedHostCheck {
    fun run(context: Context) {
        require(BuildConfig.APPLICATION_ID.endsWith(".layoutqa"))
        val result = JSONObject().put("passed", false)
        val observations = JSONArray()
        fun observe(label: String): RuntimeInstance {
            val value = EmbeddedHost.snapshot(context)
            observations.put(JSONObject().put("step", label).put("state", value.state)
                .put("desired", value.desiredState).put("pid", value.processId ?: JSONObject.NULL)
                .put("startTicks", value.processStartTicks).put("generation", value.generation).put("httpReady", value.httpReady))
            return value
        }
        fun waitFor(ready: Boolean): RuntimeInstance {
            repeat(if (ready) 180 else 60) {
                val value = EmbeddedHost.snapshot(context)
                if (if (ready) value.httpReady else value.state == "stopped" || value.state == "not_prepared") return value
                Thread.sleep(500)
            }
            error("runtime state deadline exceeded")
        }
        val characters = File(context.filesDir, "embedded/data/default-user/characters")
        fun hashes() = characters.listFiles().orEmpty().filter { it.isFile }.associate { it.name to NativeInbox.sha256File(it) }
        var before = emptyMap<String, String>()
        try {
            observe("initial")
            EmbeddedHost.stop(context); waitFor(false); observe("stopped")
            if (!File(context.filesDir, "embedded/host.js").isFile) {
                EmbeddedHost.prepare(context)
                observe("prepared")
            }
            EmbeddedHost.start(context); val first = waitFor(true); observe("started")
            before = hashes()
            EmbeddedHost.stop(context); waitFor(false); observe("stopped_again")
            EmbeddedHost.start(context); val second = waitFor(true); observe("restarted")
            require(first.processId != second.processId && second.generation > first.generation)
            require(before == hashes()) { "character data changed during lifecycle" }
            EmbeddedHost.stop(context); waitFor(false); observe("final_stopped")
            result.put("passed", true).put("charactersPreserved", true)
        } catch (error: Exception) {
            runCatching { EmbeddedHost.stop(context); waitFor(false) }
            result.put("failure", "${error.javaClass.simpleName}: ${error.message}")
        }
        result.put("observations", observations).put("tasks", RuntimeStore(context, "embedded").tasks().size)
        File(context.filesDir, "embedded-lifecycle-check.json").writeText(result.toString(2))
    }
}
