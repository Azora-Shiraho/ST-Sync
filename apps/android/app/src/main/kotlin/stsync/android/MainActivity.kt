package stsync.android

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import stsync.bridge.StsyncBridge

// P0 shell: it proves the native side is reachable from the application layer by
// reading the shared protocol version through the JNI bridge. The interface
// stage replaces this screen.
class MainActivity : ComponentActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            MaterialTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    BridgeStatusScreen()
                }
            }
        }
    }
}

// Result of one attempt to reach the shared core through the JNI bridge.
private data class BridgeStatus(
    val connected: Boolean,
    val protocol: String,
    val build: String,
    val capabilities: Int,
    val detail: String?,
)

@Composable
private fun BridgeStatusScreen() {
    val status = remember { readBridgeStatus() }
    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(
            text = stringResource(R.string.app_name),
            style = MaterialTheme.typography.headlineSmall,
        )
        Text(text = if (status.connected) "native bridge: connected" else "native bridge: unavailable")
        Text(text = "protocol: ${status.protocol}")
        Text(text = "known capabilities: ${status.capabilities}")
        Text(text = status.build, style = MaterialTheme.typography.bodySmall)
        status.detail?.let { detail ->
            Text(text = detail, style = MaterialTheme.typography.bodySmall)
        }
    }
}

private fun readBridgeStatus(): BridgeStatus = try {
    StsyncBridge.load()
    BridgeStatus(
        connected = true,
        protocol = StsyncBridge.protocolVersion(),
        build = StsyncBridge.nativeBuildInfo(),
        capabilities = StsyncBridge.knownCapabilities().size,
        detail = null,
    )
} catch (error: Throwable) {
    BridgeStatus(
        connected = false,
        protocol = "-",
        build = "-",
        capabilities = 0,
        detail = error.message ?: error.javaClass.simpleName,
    )
}