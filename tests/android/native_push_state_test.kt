package stsync.android

import android.content.ContextWrapper
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONObject
import java.io.File
import java.nio.file.Files

// JVM state-transition checks using the real engine and inbox. No network,
// Android device, native bridge call, or user directory is involved.
fun main() {
    val root = Files.createTempDirectory("stsync-push-state-").toFile()
    val context = object : ContextWrapper(null) {
        override fun getFilesDir(): File = root
    }
    val inbox = NativeInbox(context)
    val engine = NativePush(inbox) { it }
    val sent = mutableListOf<Int>()
    val link = object : NativePush.Transport {
        override val peerId = "test-peer"
        override fun sendControl(type: Int, taskId: String, extra: JSONObject) { sent += type }
    }
    fun field(name: String) = NativePush::class.java.getDeclaredField(name).apply { isAccessible = true }
    fun invoke(name: String) = NativePush::class.java.getDeclaredMethod(name).apply { isAccessible = true }.invoke(engine)
    val modeField = field("mode")
    fun mode(name: String) { modeField.set(engine, modeField.type.enumConstants.first { it.toString() == name }) }
    @Suppress("UNCHECKED_CAST")
    fun state(value: NativePush.State) { (field("state").get(engine) as MutableStateFlow<NativePush.State>).value = value }
    try {
        field("transport").set(engine, link)
        field("capabilities").set(engine, setOf(NativePush.CAPABILITY_READ_MANIFEST, NativePush.CAPABILITY_READ_CONTENT, NativePush.CAPABILITY_TASK_QUERY))
        mode("MANIFEST")
        invoke("beginTaskQuery")
        check(modeField.get(engine).toString() == "MANIFEST" && sent.isEmpty())
        check("等待" in engine.stateFlow.value.taskQuery)

        mode("QUERY")
        invoke("beginManifest")
        check(modeField.get(engine).toString() == "QUERY" && sent.isEmpty())
        invoke("resumeReceive")
        check(modeField.get(engine).toString() == "QUERY" && sent.isEmpty())

        mode("IDLE")
        state(NativePush.State(scopeReady = true, entries = listOf(
            NativePush.FileView("never-selected.txt", 1, "", "none", 0, ""))))
        invoke("resumeReceive")
        check(sent.isEmpty() && !engine.stateFlow.value.receiving)
        check("没有需要继续" in engine.stateFlow.value.message)

        @Suppress("UNCHECKED_CAST")
        val selected = field("selectedPaths").get(engine) as MutableSet<String>
        selected.add("chosen-but-not-started.txt")
        invoke("pauseReceive")
        check("chosen-but-not-started.txt" in selected)
        state(NativePush.State())
        invoke("beginManifest")
        check(selected.isEmpty() && modeField.get(engine).toString() == "MANIFEST")
        check(sent == listOf(6))
        sent.clear()
        mode("IDLE")

        state(NativePush.State(receiving = true))
        invoke("beginTaskQuery")
        check(modeField.get(engine).toString() == "IDLE" && sent.isEmpty())

        state(NativePush.State())
        invoke("beginTaskQuery")
        check(modeField.get(engine).toString() == "QUERY" && sent == listOf(12))
        val queryId = field("queryId").get(engine) as String
        mode("MANIFEST")
        NativePush::class.java.getDeclaredMethod("handleTaskResult", JSONObject::class.java)
            .apply { isAccessible = true }.invoke(engine, JSONObject().put("query_id", queryId))
        check(modeField.get(engine).toString() == "MANIFEST")
        println("NativePush selection and operation-state regressions passed")
    } finally {
        engine.shutdown()
        (field("worker").get(engine) as Thread).join(5000)
        root.deleteRecursively()
    }
}
