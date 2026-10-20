package stsync.android

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager

/** Read-only discovery for the optional Termux command host. */
object TermuxHost {
    const val PACKAGE_NAME = "com.termux"
    const val RUN_COMMAND_PERMISSION = "com.termux.permission.RUN_COMMAND"
    const val RUN_COMMAND_ACTION = "com.termux.RUN_COMMAND"
    private const val RUN_COMMAND_SERVICE = "com.termux.app.RunCommandService"

    data class Status(
        val installed: Boolean,
        val serviceAvailable: Boolean,
        val commandPermissionGranted: Boolean,
        val versionName: String?,
        val title: String,
        val description: String,
    ) {
        val canRequestAuthorization: Boolean
            get() = installed && serviceAvailable && !commandPermissionGranted
    }

    @Suppress("DEPRECATION")
    fun inspect(context: Context): Status {
        val packageManager = context.packageManager
        val packageInfo = try {
            packageManager.getPackageInfo(PACKAGE_NAME, 0)
        } catch (_: PackageManager.NameNotFoundException) {
            return Status(
                installed = false,
                serviceAvailable = false,
                commandPermissionGranted = false,
                versionName = null,
                title = "未安装 Termux",
                description = "安装 Termux 后可再次检查本机运行环境。",
            )
        }

        val serviceIntent = Intent(RUN_COMMAND_ACTION).setComponent(
            ComponentName(PACKAGE_NAME, RUN_COMMAND_SERVICE),
        )
        val serviceAvailable = packageManager.resolveService(
            serviceIntent,
            PackageManager.MATCH_DEFAULT_ONLY,
        ) != null
        val permissionGranted = context.checkSelfPermission(RUN_COMMAND_PERMISSION) ==
            PackageManager.PERMISSION_GRANTED
        val version = packageInfo.versionName

        return when {
            !serviceAvailable -> Status(
                installed = true,
                serviceAvailable = false,
                commandPermissionGranted = permissionGranted,
                versionName = version,
                title = "未发现受支持的命令入口",
                description = "Termux 已安装；当前版本没有可用的外部命令服务。",
            )
            !permissionGranted -> Status(
                installed = true,
                serviceAvailable = true,
                commandPermissionGranted = false,
                versionName = version,
                title = "需要命令授权",
                description = "已发现 Termux 命令服务。请在系统应用信息中允许 ST-Sync 调用 Termux。",
            )
            else -> Status(
                installed = true,
                serviceAvailable = true,
                commandPermissionGranted = true,
                versionName = version,
                title = "命令入口已授权",
                description = "外部调用设置、命令回执与酒馆启停尚未验证。",
            )
        }
    }
}
