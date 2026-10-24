package stsync.android

import android.content.Context
import java.io.File
import org.json.JSONObject

// Disposable-device diagnostics use the same authorization and command path.
object HostCheck {
    suspend fun run(context: Context) {
        require(BuildConfig.APPLICATION_ID.endsWith(".layoutqa"))
        val status = TermuxHost.inspect(context)
        val result = JSONObject().put("visible", status.installed)
            .put("permission", status.commandPermissionGranted)
            .put("service", status.serviceAvailable)
        if (status.commandPermissionGranted) {
            runCatching { TermuxCommandClient.runProbe(context, TermuxHost.Probe.RECEIPT, onSubmitted = {}) }
                .onSuccess {
                    result.put("exit", it.exitCode).put("errorCode", it.errorCode)
                        .put("error", it.errorMessage).put("stdout", it.stdout).put("stderr", it.stderr)
                }.onFailure { result.put("failure", it.javaClass.simpleName) }
        }
        File(context.filesDir, "host-check.json").writeText(result.toString(2))
    }
}
