package stsync.android.ui

import android.content.Context
import android.content.Intent
import android.net.Uri
import androidx.compose.runtime.staticCompositionLocalOf
import stsync.android.AndroidSetupManager
import stsync.android.EmbeddedHost
import stsync.android.RuntimeStore
import stsync.android.RuntimeInstance
import stsync.android.RuntimeTask

/** Platform reads remain injectable so failure paths exercise the real outer page. */
internal open class EmbeddedSetupAccess(private val context: Context, private val manager: AndroidSetupManager) {
    open fun recoverInterrupted() = manager.store.recoverInterrupted()
    open fun readInstance() = EmbeddedHost.snapshot(context)
    open fun readRuntimeTasks() = RuntimeStore(context, "embedded").tasks()
    fun observe(): EmbeddedSetupObservation {
        val instance = readInstance()
        val permission = instance.accessUri.takeIf { it.isNotBlank() }?.let { uri ->
            runCatching { hasPersistedReadPermission(Uri.parse(uri)) }.getOrNull()
        }
        return EmbeddedSetupObservation(instance, readRuntimeTasks(), permission)
    }
    open fun readHistory() = manager.store.tasks() to manager.needsSourceSwitchRecovery()
    open suspend fun scanSaf(uri: Uri) = manager.scanSaf(uri)
    open fun hasPersistedReadPermission(uri: Uri): Boolean =
        context.contentResolver.persistedUriPermissions.any { it.uri == uri && it.isReadPermission }
    protected open fun acquireReadPermission(uri: Uri) {
        context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
    }
    fun persistReadPermission(uri: Uri) {
        acquireReadPermission(uri)
        check(hasPersistedReadPermission(uri)) { "系统未保存来源文件夹的持久读取授权" }
    }
}

internal data class EmbeddedSetupObservation(
    val instance: RuntimeInstance,
    val runtimeTasks: List<RuntimeTask>,
    val sourceReadPermission: Boolean?,
)

internal val LocalEmbeddedSetupAccess = staticCompositionLocalOf<EmbeddedSetupAccess?> { null }
