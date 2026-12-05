package stsync.android.ui

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.provider.Settings
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.unit.dp
import androidx.core.app.NotificationManagerCompat
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver

/**
 * Declarative registry of system permissions used by ST-Sync.
 * To document and expose a new permission in Settings -> About -> App Permissions,
 * add one [AppPermissionSpec] entry to [AppPermissionRegistry].
 */
data class AppPermissionSpec(
    val id: String,
    val title: String,
    val purpose: String,
    val optional: Boolean = false,
    val isGranted: (Context) -> Boolean,
    val openSystemSettings: (Context) -> Unit,
)

private fun openAppDetailsSettings(context: Context) {
    val intent = Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS).apply {
        data = Uri.fromParts("package", context.packageName, null)
        addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    }
    context.startActivity(intent)
}

private fun openAppNotificationSettings(context: Context) {
    val intent = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
        Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).apply {
            putExtra(Settings.EXTRA_APP_PACKAGE, context.packageName)
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
    } else {
        Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS).apply {
            data = Uri.fromParts("package", context.packageName, null)
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
    }
    context.startActivity(intent)
}

private fun isNotificationPermissionGranted(context: Context): Boolean {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
        val granted = ContextCompat.checkSelfPermission(
            context,
            Manifest.permission.POST_NOTIFICATIONS,
        ) == PackageManager.PERMISSION_GRANTED
        if (!granted) return false
    }
    return NotificationManagerCompat.from(context).areNotificationsEnabled()
}

val AppPermissionRegistry: List<AppPermissionSpec> = listOf(
    AppPermissionSpec(
        id = "notifications",
        title = "通知",
        purpose = "在酒馆后台运行、下载安装或与电脑传输文件时，在状态栏显示当前进度与运行状态。",
        optional = true,
        isGranted = ::isNotificationPermissionGranted,
        openSystemSettings = ::openAppNotificationSettings,
    ),
    AppPermissionSpec(
        id = "network",
        title = "网络与局域网",
        purpose = "在同一 Wi-Fi 下发现你的电脑、同步酒馆资料，以及下载酒馆程序与更新。",
        optional = false,
        isGranted = { true },
        openSystemSettings = ::openAppDetailsSettings,
    ),
    AppPermissionSpec(
        id = "folder_access",
        title = "文件夹访问",
        purpose = "在你选择本地文件夹导入酒馆时，读取所选目录中的文件。",
        optional = true,
        isGranted = { ctx -> ctx.contentResolver.persistedUriPermissions.isNotEmpty() },
        openSystemSettings = ::openAppDetailsSettings,
    ),
)

@Composable
fun AppPermissionsPage(onBack: () -> Unit) {
    val context = LocalContext.current
    val lifecycleOwner = LocalLifecycleOwner.current
    val palette = LocalGlassPalette.current
    var refreshTick by remember { mutableIntStateOf(0) }

    DisposableEffect(lifecycleOwner) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_RESUME) {
                refreshTick++
            }
        }
        lifecycleOwner.lifecycle.addObserver(observer)
        onDispose { lifecycleOwner.lifecycle.removeObserver(observer) }
    }

    val states = remember(refreshTick) {
        AppPermissionRegistry.map { spec -> spec to runCatching { spec.isGranted(context) }.getOrDefault(false) }
    }

    GlassScaffold(title = "应用权限", onBack = onBack) {
        SectionHeader("权限列表")
        ListGroup {
            states.forEachIndexed { index, (spec, granted) ->
                if (index > 0) RowDivider()
                val statusText = when {
                    granted -> "已开启"
                    spec.optional -> "未开启（可选）"
                    else -> "未开启"
                }
                ListRow(
                    title = spec.title,
                    subtitle = spec.purpose,
                    onClick = { runCatching { spec.openSystemSettings(context) } },
                    trailing = {
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            Text(
                                text = statusText,
                                style = MaterialTheme.typography.bodySmall,
                                color = if (granted) palette.textSecondary else palette.warning,
                            )
                            TrailingChevron()
                        }
                    },
                )
            }
        }
    }
}
