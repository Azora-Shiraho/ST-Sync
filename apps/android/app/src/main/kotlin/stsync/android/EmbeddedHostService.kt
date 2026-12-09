package stsync.android

import android.app.Service
import android.content.Intent
import android.os.Handler
import android.os.Looper
import android.os.Messenger
import android.os.IBinder
import java.io.File
import java.io.RandomAccessFile
import java.util.concurrent.atomic.AtomicBoolean

// One runtime per process. Restarting creates a fresh V8 lifecycle.
class EmbeddedHostService : Service() {
    private val started = AtomicBoolean(false)
    private var activeToolToken: String? = null
    // The OS releases the lock on process death, including forced termination.
    private var toolExitLock: RandomAccessFile? = null
    private var toolStopping = false
    private var diagnosticMode = false
    private val diagnostic by lazy { PrivateDiagnosticController(this) {
        Handler(Looper.getMainLooper()).post {
            stopSelf()
            android.os.Process.killProcess(android.os.Process.myPid())
        }
    } }
    private val control = Messenger(Handler(Looper.getMainLooper()) {
        if (!PrivateDiagnosticController.trustedUid(it.sendingUid)) return@Handler true
        if (diagnosticMode) {
            if (!diagnostic.handle(it) && it.what in 1..2) diagnostic.cancel()
            return@Handler true
        }
        if (it.what in PrivateDiagnosticController.PREPARE..PrivateDiagnosticController.CANCEL) {
            runCatching { it.replyTo?.send(android.os.Message.obtain().apply {
                what = PrivateDiagnosticController.EVENT
                data = android.os.Bundle().apply { putString("event", org.json.JSONObject()
                    .put("kind", "diagnostic-failed").put("reason", "service-busy")
                    .put("productionEligible", false).put("fullStateComplete", false).put("exportReady", false).toString()) }
            }) }
            return@Handler true
        }
        if (it.what == 1 && activeToolToken == null) {
            File(filesDir, "embedded/desired-state").apply { parentFile?.mkdirs(); writeText("stopped") }
            runCatching { EmbeddedNode.requestStop() }
            Handler(Looper.getMainLooper()).postDelayed({
                stopSelf()
                android.os.Process.killProcess(android.os.Process.myPid())
            }, 8000)
        } else if (it.what == EmbeddedHost.CANCEL_TOOL && activeToolToken != null &&
            it.data.getString("toolAttempt") == activeToolToken && !toolStopping) {
            toolStopping = true
            Handler(Looper.getMainLooper()).postDelayed({
                stopSelf()
                android.os.Process.killProcess(android.os.Process.myPid())
            }, EmbeddedHost.TOOL_STOP_GRACE_MS)
            runCatching { EmbeddedNode.requestStop() }
        }
        true
    })
    override fun onBind(intent: Intent): IBinder = control.binder
    override fun onDestroy() {
        if (diagnosticMode) diagnostic.close()
        super.onDestroy()
    }
    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val notifications = getSystemService(android.app.NotificationManager::class.java)
        notifications.createNotificationChannel(android.app.NotificationChannel("tavern", "酒馆运行", android.app.NotificationManager.IMPORTANCE_LOW))
        notifications.createNotificationChannel(android.app.NotificationChannel("setup", "酒馆安装与更新", android.app.NotificationManager.IMPORTANCE_LOW))
        val open = android.app.PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), android.app.PendingIntent.FLAG_IMMUTABLE)
        if (intent?.action == PrivateDiagnosticController.ACTION) {
            if (!started.compareAndSet(false, true)) return START_NOT_STICKY
            diagnosticMode = true
            startForeground(18886, android.app.Notification.Builder(this, "tavern")
                .setSmallIcon(android.R.drawable.ic_media_play).setContentTitle("隔离诊断 · 非生产运行")
                .setContentIntent(open).setOngoing(true).build())
            return START_NOT_STICKY
        }
        if (diagnosticMode || activeToolToken != null) return START_NOT_STICKY
        if (intent?.action == EmbeddedHost.ACTION_TOOL) {
            val token = intent.getStringExtra("toolAttempt")
            if (token == null || runCatching { java.util.UUID.fromString(token).toString() }.getOrNull() != token) {
                if (!started.get()) stopSelf(startId)
                return START_NOT_STICKY
            }
            if (started.get()) return START_NOT_STICKY
            val attempt = EmbeddedHost.ToolAttempt(this, token)
            startForeground(18885, android.app.Notification.Builder(this, "setup")
                .setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle("正在准备酒馆依赖")
                .setContentText("可以留在 ST-Sync 查看任务进度")
                .setContentIntent(open).setOngoing(true).build())
            // Claim the ticket under the exit lock before starting the worker.
            // Cancellation can now either withdraw the ticket or observe this lock.
            val lifetime = runCatching { attempt.openExitLock() }.getOrElse {
                stopSelf(startId)
                return START_NOT_STICKY
            }
            val pid = android.os.Process.myPid()
            val admitted = runCatching {
                lifetime.channel.tryLock() != null && attempt.admission.isFile && run {
                    val ticks = EmbeddedHost.processTicks(pid.toLong())
                    check(ticks.isNotEmpty())
                    attempt.publish(attempt.started, "$pid:$ticks")
                    attempt.admission.delete()
                }
            }.getOrDefault(false)
            if (!admitted) {
                lifetime.close()
                stopSelf(startId)
                return START_NOT_STICKY
            }
            toolExitLock = lifetime
            started.set(true)
            activeToolToken = token
            val working = intent.getStringExtra("working").orEmpty()
            val script = intent.getStringExtra("script").orEmpty()
            Thread({
                try {
                    val result = runCatching { RuntimeLease.exclusive(this) {
                        EmbeddedNode.run(working, script)
                    } }
                    attempt.publish(attempt.result, org.json.JSONObject()
                        .put("exitCode", result.getOrElse { -1 })
                        .put("failure", result.exceptionOrNull()?.message.orEmpty())
                        .toString())
                } finally {
                    stopSelf()
                    android.os.Process.killProcess(android.os.Process.myPid())
                }
            }, "embedded-npm").start()
            return START_NOT_STICKY
        }
        val notificationBuilder = android.app.Notification.Builder(this, "tavern")
            .setSmallIcon(android.R.drawable.ic_media_play)
            .setContentTitle("SillyTavern 运行中")
            .setContentText("本机酒馆服务运行中，点击打开管理")
            .setContentIntent(open)
            .setOnlyAlertOnce(true)
            .setOngoing(true)
        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.S) {
            notificationBuilder.setForegroundServiceBehavior(android.app.Notification.FOREGROUND_SERVICE_IMMEDIATE)
        }
        startForeground(18884, notificationBuilder.build())
        if (!started.compareAndSet(false, true)) return START_NOT_STICKY
        val root = File(filesDir, "embedded").apply { mkdirs() }
        val entry = File(root, "host.js")
        if (!entry.isFile || File(root, "desired-state").takeIf { it.isFile }?.readText() != "running") { stopSelf(); return START_NOT_STICKY }
        val store = RuntimeStore(this, "embedded")
        val task = intent?.getStringExtra("task") ?: store.operation("tavern.start", "submitted")
        store.update { it.copy(generation = it.generation + 1, state = "starting", processId = android.os.Process.myPid().toLong(),
            processStartTicks = EmbeddedHost.processTicks(android.os.Process.myPid().toLong())) }
        store.operation("tavern.start", "running", task)
        Thread({
            val result = runCatching { RuntimeLease.exclusive(this) {
                requireNoPendingSourceSwitch(root)
                CandidateRuntimeAssets.verifyRuntime(this)
                EmbeddedHost.configure(this)
                EmbeddedNode.run(root.absolutePath, entry.absolutePath)
            } }
            File(root, "exit-state").writeText(result.fold({ "exit:$it" }, { "failed:${it.javaClass.simpleName}" }))
            store.operation("tavern.start", "failed", task)
            stopSelf()
            android.os.Process.killProcess(android.os.Process.myPid())
        }, "embedded-node").start()
        return START_NOT_STICKY
    }
}
