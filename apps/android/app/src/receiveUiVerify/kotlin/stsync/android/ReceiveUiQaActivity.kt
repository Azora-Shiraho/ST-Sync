package stsync.android

import android.content.Context
import android.content.ContextWrapper
import android.content.res.Configuration
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.widthIn
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import stsync.android.ui.AppBottomNavigation
import stsync.android.ui.AuroraBackground
import stsync.android.ui.GlassPrimaryButton
import stsync.android.ui.GlassScaffold
import stsync.android.ui.GlassTheme
import stsync.android.ui.ReceivePage
import stsync.android.ui.UiMaterial
import stsync.bridge.StsyncBridge

private class NoNetworkServicesContext(base: Context) : ContextWrapper(base) {
    override fun getSystemService(name: String): Any? = when (name) {
        Context.NSD_SERVICE, Context.CONNECTIVITY_SERVICE -> null
        else -> super.getSystemService(name)
    }
}

// Dedicated source set: real ReceivePage, synthetic in-memory transport, no
// INTERNET permission, no NativeNode.start(), no production initialization.
open class ReceiveUiQaActivity : ComponentActivity() {
    private lateinit var node: NativeNode
    protected open fun qaFontScale() = 1f
    protected open fun qaWidthDp() = 1000

    override fun attachBaseContext(base: Context) {
        val configuration = Configuration(base.resources.configuration)
        configuration.fontScale = qaFontScale()
        super.attachBaseContext(base.createConfigurationContext(configuration))
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        check(BuildConfig.APPLICATION_ID == "stsync.android.receiveui20261106")
        enableEdgeToEdge()
        StsyncBridge.load()
        node = NativeNode(NoNetworkServicesContext(applicationContext))
        // The real TLS/session status has no public injection API. This is only
        // a QA presentation fixture; no production class or trust rule changes.
        val field = NativeNode::class.java.getDeclaredField("state").apply { isAccessible = true }
        @Suppress("UNCHECKED_CAST")
        val status = field.get(node) as MutableStateFlow<NativeNode.Status>
        status.value = NativeNode.Status(connectedPeer = PEER, connectedName = "离线合成布局对端")
        node.push.attach(object : NativePush.Transport {
            override val peerId = PEER
            override fun sendControl(type: Int, taskId: String, extra: JSONObject) {
                val record = JSONObject().put("type", type).put("task", taskId)
                    .put("path", extra.optString("path"))
                File(filesDir, "ui-events.jsonl").appendText(record.toString() + "\n")
                if (type == 6) {
                    repeat(4) { batch ->
                        val entries = JSONArray()
                        repeat(32) { offset ->
                            val index = batch * 32 + offset
                            val path = "characters/合成角色卡-长中文与emoji-🌙-" + index.toString().padStart(4, '0') + ".png"
                            entries.put(JSONObject().put("path", path).put("size_bytes", "1")
                                .put("digest", DIGEST).put("mtime_ns", "0"))
                        }
                        node.push.onManifestResponse(JSONObject().put("mapping_id", "qa-layout")
                            .put("root_id", "qa-layout-root").put("sequence", batch.toString())
                            .put("entries", entries).put("more", batch < 3))
                    }
                }
                // File requests deliberately receive no bytes. The UI can
                // cancel the first synthetic staging operation; no real peer.
            }
        }, "离线合成布局对端（128个虚构文件）", setOf(
            NativePush.CAPABILITY_READ_MANIFEST, NativePush.CAPABILITY_READ_CONTENT,
        ))
        setContent {
            GlassTheme(material = UiMaterial.Classic) {
                var receive by rememberSaveable { mutableStateOf(true) }
                BackHandler(enabled = receive) { receive = false }
                AuroraBackground {
                    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.TopCenter) {
                        Column(Modifier.widthIn(max = qaWidthDp().dp).fillMaxHeight()) {
                            Box(Modifier.weight(1f).fillMaxWidth()) {
                                if (receive) ReceivePage(node, PEER, onBack = { receive = false }, onOpenTask = {})
                                else GlassScaffold(title = "接收页面已返回") {
                                    GlassPrimaryButton(text = "重新打开接收页", onClick = { receive = true })
                                }
                            }
                            AppBottomNavigation(selected = "devices", attentionCount = 0, onSelect = { receive = false })
                        }
                    }
                }
            }
        }
        File(filesDir, "ui-configuration.json").writeText(JSONObject()
            .put("fontScale", resources.configuration.fontScale).put("maxWidthDp", qaWidthDp())
            .put("fixtureEntries", 128).put("network", "manifest-permission-removed")
            .put("scope", "production ReceivePage and navigation; QA route host, not MainActivity navigation").toString())
    }

    override fun onDestroy() {
        if (::node.isInitialized) { node.push.cancel(); node.release() }
        super.onDestroy()
    }

    companion object {
        private const val PEER = "qa-layout-only-peer"
        private const val DIGEST = "sha256:6e340b9cffb37a989ca544e6bb780a2c78901d3fb33738768511a30617afa01d"
    }
}

class ReceiveUiQaNarrowActivity : ReceiveUiQaActivity() {
    override fun qaFontScale() = 2f
    override fun qaWidthDp() = 320
}
