package stsync.android

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.AtomicFile
import android.widget.TextView
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

// Present only in the dedicated recoveryQa source set. No arbitrary paths,
// host operations, personal storage access, or automatic pairing approval.
class RecoveryQaActivity : Activity() {
    private lateinit var node: NativeNode
    private lateinit var label: TextView
    private val handler = Handler(Looper.getMainLooper())
    private var error = ""
    private val tick = object : Runnable {
        override fun run() {
            snapshot()
            handler.postDelayed(this, 400)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        check(BuildConfig.APPLICATION_ID == "stsync.android.recoveryqa20261102")
        label = TextView(this).apply { text = "ST-Sync 专用合成资料验证"; textSize = 18f }
        setContentView(label)
        node = NativeNode(applicationContext)
        command(intent)
        handler.post(tick)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        command(intent)
    }

    private fun command(intent: Intent) {
        try {
            when (intent.getStringExtra("qa.command") ?: "start") {
                "start" -> { seed(); node.start(); node.push.loadLocalTasks() }
                "approve" -> {
                    val peer = requireNotNull(intent.getStringExtra("qa.peer"))
                    val code = requireNotNull(intent.getStringExtra("qa.code"))
                    val pending = node.status.value
                    require(peer == pending.pendingPeer && code.isNotBlank() &&
                        code == pending.confirmationCode.filterNot { it.isWhitespace() })
                    node.confirm(true, peer, pending.confirmationCode)
                }
                "share" -> node.shareEmbeddedData(onlyPeer())
                "refresh" -> node.push.refresh()
                "receive" -> {
                    val paths = node.push.stateFlow.value.entries.map { it.path }
                    require(paths.sorted() == listOf("pc.bin", "pc.txt"))
                    node.push.receive(paths)
                }
                "revoke" -> node.revoke(onlyPeer())
                "stop" -> node.close()
                else -> error("Unknown QA command")
            }
            error = ""
        } catch (failure: Exception) {
            error = failure.javaClass.simpleName + ": " + failure.message
        }
        snapshot()
    }

    private fun onlyPeer(): String {
        val peers = node.status.value.peers
        require(peers.size == 1)
        return peers.single()
    }

    private fun seed() {
        val marker = File(filesDir, "recoveryqa/fixture.marker")
        val root = File(filesDir, "embedded/data/default-user/user/files")
        if (marker.exists()) { require(marker.readText() == "synthetic-v1"); return }
        require(!root.exists())
        require(root.mkdirs())
        File(root, "phone.txt").writeText("Synthetic Redmi sample\n")
        File(root, "phone.bin").writeBytes(ByteArray(4096) { (it % 251).toByte() })
        // Receiving is staging only; this locally modified destination must stay.
        File(root, "pc.txt").writeText("Synthetic local modification: preserve\n")
        marker.parentFile!!.mkdirs()
        marker.writeText("synthetic-v1")
    }

    private fun snapshot() {
        val status = node.status.value
        val push = node.push.stateFlow.value
        val json = JSONObject().put("package", packageName).put("root", filesDir.absolutePath)
            .put("detail", status.detail).put("fingerprint", status.fingerprint).put("port", status.port)
            .put("pendingPeer", status.pendingPeer).put("confirmationCode", status.confirmationCode)
            .put("connectedPeer", status.connectedPeer).put("peers", JSONArray(status.peers))
            .put("error", error).put("pushError", push.lastError).put("manifest", push.manifestState)
            .put("entries", JSONArray(push.entries.map { it.path })).put("tasks", JSONArray(push.localTasks.map {
                JSONObject().put("path", it.path).put("state", it.state).put("taskId", it.taskId)
            }))
        val file = AtomicFile(File(filesDir, "recoveryqa/status.json"))
        file.baseFile.parentFile!!.mkdirs()
        val stream = file.startWrite()
        try { stream.write(json.toString(2).toByteArray()); file.finishWrite(stream) }
        catch (failure: Exception) { file.failWrite(stream); throw failure }
        label.text = "ST-Sync 专用合成资料验证\n${status.detail}\n${push.manifestState}\n$error"
    }

    override fun onDestroy() {
        handler.removeCallbacks(tick)
        node.release()
        super.onDestroy()
    }
}
