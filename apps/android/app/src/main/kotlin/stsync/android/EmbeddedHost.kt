package stsync.android

import android.content.Context
import android.content.Intent
import android.content.ComponentName
import android.content.ServiceConnection
import android.net.Uri
import android.os.IBinder
import android.os.SystemClock
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.withContext
import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.channels.OverlappingFileLockException
import java.net.ServerSocket
import java.nio.file.Files
import java.nio.file.FileAlreadyExistsException
import java.nio.file.StandardCopyOption
import org.json.JSONArray
import java.util.zip.ZipInputStream

object EmbeddedHost {
    const val ACTION_TOOL = "stsync.android.action.RUN_TOOL"

    fun hasBundledTavern(context: Context): Boolean =
        context.assets.list("")?.contains("embedded-tavern.zip") == true

    fun prepare(context: Context) {
        require(hasBundledTavern(context)) { "此安装包不包含酒馆源码，请使用在线安装或导入已有目录" }
        val store = RuntimeStore(context, "embedded")
        val task = store.operation("tavern.prepare", "running")
        try {
            prepareComponents(context)
            val root = File(context.filesDir, "embedded")
            val desiredState = File(root, "desired-state")
            if (!desiredState.isFile) desiredState.writeText("stopped")
            val port = reserveFreshPort(context, store.instance().port)
            val manifest = org.json.JSONObject(context.assets.open("embedded-components.json").bufferedReader().use { it.readText().removePrefix("\uFEFF") })
            store.update { it.copy(managed = true, state = "stopped", version = org.json.JSONObject(File(root, "tavern/package.json").readText()).getString("version"), installPath = File(root, "tavern").path,
                dataRoot = File(root, "data").path, logPath = File(root, "runtime.log").path, port = port,
                source = "bundled", commit = manifest.getString("sourceCommit"), detail = "随包酒馆组件已准备") }
            configure(context)
            writeBaseline(context, File(root, "tavern"), manifest.getString("sourceCommit"))
            store.operation("tavern.prepare", "succeeded", task)
        } catch (error: Exception) { store.operation("tavern.prepare", "failed", task); throw error }
    }
    private fun prepareComponents(context: Context) = RuntimeLease.exclusive(context) {
        val root = File(context.filesDir, "embedded").apply { mkdirs() }
            require(!ready(RuntimeStore(context, "embedded").instance().port)) { "runtime must be stopped before preparing components" }
        require(File(root, "desired-state").takeIf { it.isFile }?.readText() != "running") { "runtime intent must be stopped" }
        val manifest = org.json.JSONObject(context.assets.open("embedded-components.json").bufferedReader().use { it.readText().removePrefix("\uFEFF") })
        require(manifest.getString("node") == "24.22.1" && manifest.getString("mobile") == "24.22.1-0")
        require(manifest.getString("sourceCommit") == CandidateRuntimeAssets.UPSTREAM)
        val hasher = java.security.MessageDigest.getInstance("SHA-256")
        context.assets.open("embedded-tavern.zip").use { input ->
            val buffer = ByteArray(1024 * 1024)
            while (true) { val count = input.read(buffer); if (count < 0) break; hasher.update(buffer, 0, count) }
        }
        require(hasher.digest().joinToString("") { "%02x".format(it) }.equals(manifest.getString("bundleDigest"), true)) { "component checksum mismatch" }
        val source = File(root, "prepare-${java.util.UUID.randomUUID()}").apply { mkdirs() }
        try {
            ZipInputStream(context.assets.open("embedded-tavern.zip")).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    if (entry.name == "./" || entry.name == ".") continue
                    val target = File(source, entry.name)
                    require(target.canonicalPath.startsWith(source.canonicalPath + File.separator))
                    if (entry.isDirectory) target.mkdirs() else {
                        target.parentFile?.mkdirs()
                        target.outputStream().use { zip.copyTo(it) }
                    }
                }
            }
            require(File(source, "server.js").isFile && File(source, "package-lock.json").isFile) { "incomplete runtime components" }
            CandidateRuntimeAssets.load(context).applyToStaging(source)
            val active = File(root, "tavern")
            val prevInstance = RuntimeStore(context, "embedded").instance()
            val recoveryId = java.util.UUID.randomUUID().toString()
            val recoveryDir = File(root, "recovery/$recoveryId")
            val previousTavern = File(recoveryDir, "tavern")
            var savedRecovery = false
            if (active.exists()) {
                require(recoveryDir.mkdirs() || recoveryDir.isDirectory) { "cannot create recovery directory" }
                val prevData = prevInstance.dataRoot.takeIf { it.isNotBlank() }?.let(::File)
                val recoveryData = File(recoveryDir, "data")
                if (prevData != null && prevData.isDirectory) {
                    runCatching { prevData.copyRecursively(recoveryData, overwrite = true) }
                }
                File(recoveryDir, "runtime.json").writeText(
                    org.json.JSONObject()
                        .put("source", prevInstance.source)
                        .put("commit", prevInstance.commit)
                        .put("version", prevInstance.version)
                        .put("dataRoot", recoveryData.absolutePath)
                        .put("fullBackup", true)
                        .put("accessUri", prevInstance.accessUri)
                        .put("installPath", prevInstance.installPath)
                        .toString(),
                )
                require(active.renameTo(previousTavern)) { "cannot preserve existing components" }
                savedRecovery = true
            }
            if (!source.renameTo(active)) {
                if (savedRecovery && previousTavern.exists()) {
                    previousTavern.renameTo(active)
                    runCatching { recoveryDir.deleteRecursively() }
                }
                error("cannot activate prepared components")
            }
        } catch (error: Throwable) {
            runCatching { if (source.exists()) source.deleteRecursively() }
            throw error
        }
    }

    fun configure(context: Context, browserStateStage: File? = null) {
        val root = File(context.filesDir, "embedded").apply { mkdirs() }
        val instance = RuntimeStore(context, "embedded").instance()
        val tavern = instance.installPath.takeIf { it.isNotBlank() }?.let(::File) ?: File(root, "tavern")
        val data = instance.dataRoot.takeIf { it.isNotBlank() }?.let(::File) ?: File(root, "data")
        val config = File(root, "config.yaml")
        val browserRestore = BootstrapBrowserStateHost.resolve(context, instance.source, data, browserStateStage)
        val runtimePort = instance.port.takeIf { it > 0 } ?: 18884
        require(runtimePort in 1..65535) { "Invalid embedded runtime port" }
        File(root, "instance-config.json").writeText(org.json.JSONObject()
            .put("installPath", tavern.absolutePath).put("dataRoot", data.absolutePath)
            .put("configPath", config.absolutePath).put("port", runtimePort)
            .put("browserStateRestore", browserRestore ?: org.json.JSONObject.NULL)
            .toString())
        File(root, "host.js").writeText("""
            const fs=require('node:fs'),path=require('node:path');
            const root=__dirname,log=fs.openSync(path.join(root,'runtime.log'),'a');
            const instance=JSON.parse(fs.readFileSync(path.join(root,'instance-config.json'),'utf8'));
            for(const name of ['log','warn','error']){const original=console[name];console[name]=(...args)=>{fs.writeSync(log,args.map(String).join(' ')+'\n');original(...args)}}
            process.env.NODE_ENV='production';
            delete process.env.STSYNC_BROWSER_STATE_RESTORE;
            delete process.env.STSYNC_BROWSER_STATE_SHA256;
            delete process.env.STSYNC_BROWSER_STATE_USER;
            delete process.env.STSYNC_BROWSER_STATE_ORIGIN;
            if(!Number.isInteger(instance.port)||instance.port<1||instance.port>65535)throw Error('invalid-runtime-port');
            if(instance.browserStateRestore){
                process.env.STSYNC_BROWSER_STATE_RESTORE=instance.browserStateRestore.path;
                process.env.STSYNC_BROWSER_STATE_SHA256=instance.browserStateRestore.sha256;
                process.env.STSYNC_BROWSER_STATE_USER=instance.browserStateRestore.user;
                process.env.STSYNC_BROWSER_STATE_ORIGIN='http://127.0.0.1:'+String(instance.port);
            }
            const originalFetch=globalThis.fetch;
            globalThis.fetch=async function(resource,options){
                const address=typeof resource==='string'?resource:resource instanceof URL?resource.href:resource.url;
                if(address&&address.startsWith('file:')){
                    const file=fs.realpathSync(require('node:url').fileURLToPath(address));
                    const allowed=fs.realpathSync(path.join(instance.installPath,'node_modules'))+path.sep;
                    if(!file.startsWith(allowed)||!file.endsWith('.wasm'))throw new Error('local resource rejected');
                    return new Response(fs.readFileSync(file),{headers:{'Content-Type':'application/wasm'}});
                }
                return originalFetch(resource,options);
            };
            process.env.SILLYTAVERN_PRIVATEADDRESSWHITELIST_ENABLED='true';
            process.env.SILLYTAVERN_PRIVATEADDRESSWHITELIST_WHITELIST='127.0.0.0/8,::1/128';
            process.argv=['node',path.join(instance.installPath,'server.js'),'--port',String(instance.port),'--dataRoot',instance.dataRoot,'--configPath',instance.configPath,'--browserLaunchEnabled','false'];
            (async()=>{
                const result={node:process.version,mobile:process.versions.mobile,platform:process.platform,arch:process.arch};
                try {
                    const probe=path.join(root,'file-check.tmp');fs.writeFileSync(probe,'ST-Sync');
                    result.file=fs.readFileSync(probe,'utf8')==='ST-Sync';fs.unlinkSync(probe);
                    const {default:Jimp}=await import(require('node:url').pathToFileURL(path.join(instance.installPath,'src/jimp.js')).href);
                    const image=new Jimp({width:2,height:2,color:0xff0000ff});
                    const png=await image.getBuffer('image/png');const decoded=await Jimp.read(png);
                    result.image=decoded.bitmap.width===2&&decoded.bitmap.height===2;
                } catch(e) {result.localError=String(e.stack)}
                try {
                    result.https=await new Promise((resolve,reject)=>{const req=require('node:https').get('https://nodejs.org/',res=>{res.resume();resolve(res.statusCode)});req.setTimeout(10000,()=>req.destroy(new Error('timeout')));req.on('error',reject)});
                } catch(e) {result.httpsError=String(e.message)}
                fs.writeFileSync(path.join(root,'runtime-check.json'),JSON.stringify(result,null,2));
            })();
            import(require('node:url').pathToFileURL(process.argv[1]).href).catch(e=>{console.error(e.stack);process.exitCode=1});
        """.trimIndent())
    }

    private fun retiredPortFile(context: Context) = File(context.filesDir, "embedded/retired-ports.json")

    internal fun reserveFreshPort(context: Context, currentPort: Int): Int {
        val retiredFile = retiredPortFile(context)
        val retired: MutableSet<Int> = if (retiredFile.isFile) {
            val values = JSONArray(retiredFile.readText())
            MutableList(values.length()) { values.getInt(it) }.toMutableSet()
        } else mutableSetOf()
        if (currentPort in 1..65535) retired += currentPort
        repeat(128) {
            val candidate = ServerSocket(0).use { it.localPort }
            if (candidate !in retired) {
                retired += candidate
                val temporary = File(retiredFile.parentFile, retiredFile.name + ".tmp")
                FileOutputStream(temporary).use { output ->
                    output.write(JSONArray(retired.sorted()).toString().toByteArray())
                    output.fd.sync()
                }
                Files.move(temporary.toPath(), retiredFile.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
                RuntimeStore(context, "embedded").update { it.copy(port = candidate, httpReady = false) }
                return candidate
            }
        }
        error("无法为酒馆分配新的本机端口")
    }

    fun rotatePort(context: Context): Int = RuntimeLease.exclusive(context) {
        val instance = snapshot(context)
        require(instance.desiredState == "stopped" && instance.state == "stopped" && instance.processId == null) {
            "酒馆仍在停止，请稍后重试"
        }
        val port = reserveFreshPort(context, instance.port)
        configure(context)
        port
    }

    fun reloadAfterDeployment(context: Context, openBrowser: Boolean = true): Int {
        val port = rotatePort(context)
        start(context)
        repeat(240) {
            if (snapshot(context).httpReady) {
                if (openBrowser) {
                    context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:$port/"))
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                }
                return port
            }
            Thread.sleep(250)
        }
        error("资料已写入，酒馆仍在启动；可在设置中再次打开酒馆")
    }

    suspend fun runTool(context: Context, taskId: String, working: File, script: File): Int {
        check(toolMutex.tryLock()) { "上一次依赖工具仍在运行或退出，暂不能重试" }
        try {
            currentCoroutineContext().ensureActive()
            activeTool?.let { previous ->
                if (!settleTool(context, previous, requestCancel = true)) throw ToolExitUnconfirmed()
                clearTool(previous)
            }
            require(working.isDirectory && script.isFile)
            check(tavernProcess(context) == null) { "酒馆进程仍在运行或退出，请稍后重试" }
            val tasks = SetupTaskStore(context)
            if (tasks.get(taskId)?.cancelRequested == true) throw CancellationException("依赖准备已取消")
            val attempt = ToolAttempt(context, java.util.UUID.randomUUID().toString(), taskId)
            attempt.admission.parentFile?.mkdirs()
            check(attempt.admission.createNewFile())
            activeTool = attempt
            var resultReceived = false
            try {
                context.startForegroundService(Intent(context, EmbeddedHostService::class.java)
                    .setAction(ACTION_TOOL).putExtra("toolAttempt", attempt.token)
                    .putExtra("working", working.absolutePath).putExtra("script", script.absolutePath))
                val startedAt = SystemClock.elapsedRealtime()
                while (true) {
                    currentCoroutineContext().ensureActive()
                    if (attempt.cancelled || tasks.get(taskId)?.cancelRequested == true) {
                        throw CancellationException("依赖准备已取消")
                    }
                    if (attempt.result.isFile) {
                        val result = org.json.JSONObject(attempt.result.readText())
                        resultReceived = true
                        require(result.optString("failure").isEmpty()) { result.getString("failure") }
                        return result.optInt("exitCode", -1)
                    }
                    val elapsed = SystemClock.elapsedRealtime() - startedAt
                    if (elapsed >= 3_600_000L) error("依赖准备超时")
                    if (elapsed >= 15_000L && (attempt.admission.exists() || toolExited(attempt))) {
                        if (attempt.result.isFile) continue
                        error("依赖准备工具未生成完成回执")
                    }
                    delay(250L)
                }
            } finally {
                withContext(NonCancellable) {
                    if (!settleTool(context, attempt, requestCancel = !resultReceived)) throw ToolExitUnconfirmed()
                    clearTool(attempt)
                }
            }
        } finally {
            toolMutex.unlock()
        }
    }

    private val toolMutex = Mutex()
    @Volatile private var activeTool: ToolAttempt? = null
    internal class ToolExitUnconfirmed(cause: Throwable? = null) :
        IllegalStateException("无法确认依赖工具已退出，请稍后重试；现有文件已保留", cause)
    internal const val TOOL_STOP_GRACE_MS = 3_000L
    internal const val CANCEL_TOOL = 2

    internal class ToolAttempt(context: Context, val token: String, val taskId: String? = null) {
        private val directory = File(context.filesDir, "setup/tool-results")
        val admission = File(directory, "$token.launch")
        val started = File(directory, "$token.started")
        val result = File(directory, "$token.json")
        @Volatile var cancelled = false

        fun openExitLock(): RandomAccessFile = openToolExitLock(directory)

        fun publish(file: File, content: String) {
            val pending = File(directory, "${file.name}.tmp")
            pending.writeText(content)
            check(pending.renameTo(file)) { "无法保存依赖工具回执" }
        }
    }

    private fun openToolExitLock(directory: File): RandomAccessFile {
        directory.mkdirs()
        return RandomAccessFile(File(directory, "process.lock"), "rw")
    }

    internal fun requireToolExited(context: Context) {
        if (!toolMutex.tryLock()) throw ToolExitUnconfirmed()
        try {
            // Withdraw any queued starts left behind by a previous app process.
            val lock = ToolAttempt(context, "").openExitLock()
            lock.use { file ->
                val claim = file.channel.tryLock() ?: throw ToolExitUnconfirmed()
                claim.use {
                    val directory = File(context.filesDir, "setup/tool-results")
                    val tickets = directory.listFiles { item -> item.extension == "launch" }
                        ?: throw ToolExitUnconfirmed()
                    tickets.forEach {
                        if (!it.delete() && it.exists()) throw ToolExitUnconfirmed()
                    }
                    activeTool?.let(::clearTool)
                }
            }
        } catch (error: java.io.IOException) {
            throw ToolExitUnconfirmed(error)
        } catch (error: OverlappingFileLockException) {
            throw ToolExitUnconfirmed(error)
        } finally {
            toolMutex.unlock()
        }
    }

    private fun toolExited(attempt: ToolAttempt): Boolean = try {
        attempt.openExitLock().use { file -> file.channel.tryLock()?.use { true } ?: false }
    } catch (_: OverlappingFileLockException) {
        false
    } catch (_: java.io.IOException) {
        false
    }

    private fun tavernProcess(context: Context) =
        context.getSystemService(android.app.ActivityManager::class.java).runningAppProcesses.orEmpty().firstOrNull {
            it.uid == android.os.Process.myUid() && it.processName == "${context.packageName}:tavern"
        }

    private suspend fun settleTool(context: Context, attempt: ToolAttempt, requestCancel: Boolean): Boolean {
        val withdrawn = attempt.admission.delete() || !attempt.admission.exists()
        if (requestCancel || !withdrawn) sendControlMessage(context, CANCEL_TOOL, attempt.token)
        if (!withdrawn && attempt.admission.exists()) return false
        if (waitForToolExit(attempt, TOOL_STOP_GRACE_MS + 1_000L)) return true
        val identity = runCatching { attempt.started.readText().split(':', limit = 2) }.getOrNull().orEmpty()
        val pid = identity.firstOrNull()?.toIntOrNull()
        val ticks = identity.getOrNull(1).orEmpty()
        if (pid != null && tavernProcess(context)?.pid == pid &&
            ticks.isNotEmpty() && processTicks(pid.toLong()) == ticks) {
            android.os.Process.killProcess(pid)
        } else {
            sendControlMessage(context, CANCEL_TOOL, attempt.token)
        }
        return waitForToolExit(attempt, 5_000L)
    }

    private suspend fun waitForToolExit(attempt: ToolAttempt, timeoutMs: Long): Boolean {
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        do {
            if (toolExited(attempt)) return true
            delay(100L)
        } while (SystemClock.elapsedRealtime() < deadline)
        return false
    }

    private fun clearTool(attempt: ToolAttempt) {
        activeTool = null
        attempt.started.delete()
        attempt.result.delete()
    }

    private fun sendControlMessage(context: Context, what: Int, toolAttempt: String? = null): Boolean {
        val appContext = context.applicationContext
        val unbound = java.util.concurrent.atomic.AtomicBoolean(false)
        val mainHandler = android.os.Handler(android.os.Looper.getMainLooper())
        lateinit var connection: ServiceConnection
        val timeout = Runnable {
            if (unbound.compareAndSet(false, true)) {
                runCatching { appContext.unbindService(connection) }
            }
        }
        connection = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName, binder: IBinder) {
                mainHandler.removeCallbacks(timeout)
                try {
                    val message = android.os.Message.obtain(null, what)
                    if (toolAttempt != null) message.data.putString("toolAttempt", toolAttempt)
                    android.os.Messenger(binder).send(message)
                } catch (_: Exception) {
                } finally {
                    if (unbound.compareAndSet(false, true)) {
                        runCatching { appContext.unbindService(this) }
                    }
                }
            }
            override fun onServiceDisconnected(name: ComponentName) {
                mainHandler.removeCallbacks(timeout)
                if (unbound.compareAndSet(false, true)) {
                    runCatching { appContext.unbindService(this) }
                }
            }
            override fun onNullBinding(name: ComponentName) {
                mainHandler.removeCallbacks(timeout)
                if (unbound.compareAndSet(false, true)) {
                    runCatching { appContext.unbindService(this) }
                }
            }
            override fun onBindingDied(name: ComponentName) {
                mainHandler.removeCallbacks(timeout)
                if (unbound.compareAndSet(false, true)) {
                    runCatching { appContext.unbindService(this) }
                }
            }
        }
        val bound = runCatching {
            appContext.bindService(Intent(appContext, EmbeddedHostService::class.java), connection, 0)
        }.getOrDefault(false)
        if (!bound) {
            if (unbound.compareAndSet(false, true)) {
                runCatching { appContext.unbindService(connection) }
            }
            return false
        }
        mainHandler.postDelayed(timeout, 3_000L)
        return true
    }

    fun cancelTool(context: Context) {
        val attempt = activeTool ?: return
        val taskId = attempt.taskId ?: return
        if (SetupTaskStore(context).get(taskId)?.cancelRequested != true) return
        attempt.cancelled = true
        sendControlMessage(context, CANCEL_TOOL, attempt.token)
    }

    private fun writeBaseline(context: Context, source: File, commit: String) {
        val ignored = setOf(".git", "node_modules", ".stsync", "logs", ".cache", "npm-cache", "data", "backups", "runtime.log", ".npm")
        val values = org.json.JSONObject()
        source.walkTopDown().filter { file -> file.isFile &&
            file.relativeTo(source).invariantSeparatorsPath.split('/').none { it in ignored } }
            .forEach { file ->
                val digest = java.security.MessageDigest.getInstance("SHA-256")
                file.inputStream().use { input ->
                    val buffer = ByteArray(128 * 1024)
                    while (true) { val count = input.read(buffer); if (count < 0) break; digest.update(buffer, 0, count) }
                }
                values.put(file.relativeTo(source).invariantSeparatorsPath,
                    digest.digest().joinToString("") { "%02x".format(it) })
            }
        val directory = File(context.filesDir, "setup").apply { mkdirs() }
        val file = File(directory, CandidateRuntimeAssets.baselineName(source, commit))
        val temporary = File(directory, file.name + ".tmp")
        temporary.writeText(values.toString())
        require(temporary.renameTo(file) || file.exists()) { "无法保存版本基准" }
    }
    fun start(context: Context) {
        CandidateRuntimeAssets.verifyRuntime(context)
        requireNoPendingSourceSwitch(File(context.filesDir, "embedded"))
        if (snapshot(context).httpReady) return
        requireToolExited(context)
        RuntimeLease.exclusive(context) {
            requireNoPendingSourceSwitch(File(context.filesDir, "embedded"))
            ensureInitialUserSettings(context)
            requestStart(context)
        }
    }
    private fun ensureInitialUserSettings(context: Context) {
        val instance = RuntimeStore(context, "embedded").instance()
        val dataRoot = instance.dataRoot.takeIf { it.isNotBlank() }?.let(::File)
            ?: File(context.filesDir, "embedded/data")
        require(!Files.isSymbolicLink(dataRoot.toPath())) { "资料目录无法安全使用" }
        require(dataRoot.isDirectory || dataRoot.mkdirs()) { "无法准备酒馆资料目录" }
        NoMediaGuard.ensureInDirectory(dataRoot.parentFile)
        val privateRoot = context.filesDir.canonicalFile.toPath()
        val canonicalDataRoot = dataRoot.canonicalFile.toPath()
        require(canonicalDataRoot.startsWith(privateRoot) && canonicalDataRoot != privateRoot) {
            "酒馆资料目录超出应用存储范围"
        }
        val userRoot = File(dataRoot, "default-user")
        require(!Files.isSymbolicLink(userRoot.toPath())) { "用户资料目录无法安全使用" }
        require(userRoot.isDirectory || userRoot.mkdirs()) { "无法准备用户资料目录" }
        val settings = File(userRoot, "settings.json")
        if (settings.exists()) {
            require(settings.isFile && !Files.isSymbolicLink(settings.toPath())) {
                "用户设置无法安全使用"
            }
            return
        }
        val temporary = File(userRoot, ".settings-${java.util.UUID.randomUUID()}.tmp")
        try {
            FileOutputStream(temporary).use { output ->
                output.write("{}".toByteArray(Charsets.UTF_8))
                output.fd.sync()
            }
            try {
                Files.move(temporary.toPath(), settings.toPath(), StandardCopyOption.ATOMIC_MOVE)
            } catch (_: FileAlreadyExistsException) {
                require(settings.isFile && !Files.isSymbolicLink(settings.toPath())) {
                    "用户设置无法安全使用"
                }
            }
        } finally {
            if (temporary.exists()) require(temporary.delete()) { "无法清理临时设置文件" }
        }
    }
    private fun requestStart(context: Context) {
        val root = File(context.filesDir, "embedded")
        require(File(root, "host.js").isFile) { "prepare components first" }
        val store = RuntimeStore(context, "embedded")
        val current = snapshot(context)
        if (current.httpReady) return
        require(current.state != "starting") { "a start task is already pending" }
        require(current.processId == null) { "wait for the previous instance to stop" }
        File(root, "desired-state").writeText("running")
        store.update { it.copy(desiredState = "running", state = "starting", intentVersion = it.intentVersion + 1) }
        val task = store.operation("tavern.start", "submitted")
        try { context.startForegroundService(Intent(context, EmbeddedHostService::class.java).putExtra("task", task)) }
        catch (error: Exception) { store.operation("tavern.start", "failed", task); throw error }
    }
    internal fun processTicks(pid: Long): String = runCatching {
        File("/proc/$pid/stat").readText().substringAfterLast(") ").split(' ')[19]
    }.getOrDefault("")
    fun snapshot(context: Context): RuntimeInstance {
        val store = RuntimeStore(context, "embedded")
        val previous = store.instance()
        val expectedIntent = previous.intentVersion
        val expectedGeneration = previous.generation
        val root = File(context.filesDir, "embedded")
        val desired = File(root, "desired-state").let { if (it.isFile) it.readText() else "stopped" }
        val process = context.getSystemService(android.app.ActivityManager::class.java).runningAppProcesses.orEmpty()
            .firstOrNull { it.uid == android.os.Process.myUid() && it.processName == "${context.packageName}:tavern" }
        val pid = process?.pid?.toLong()
        val ticks = pid?.let(::processTicks).orEmpty()
        // Android can hide /proc/<pid>/stat from the main app process even when
        // ActivityManager reports our same-UID :tavern service process. The
        // process list already supplies the live process name and UID; requiring
        // cross-process start ticks would misclassify a healthy server as lost.
        val identity = pid != null
        val verifiedTicks = if (ticks.isNotEmpty()) ticks else if (pid == previous.processId) {
            previous.processStartTicks
        } else ""
        val port = previous.port.takeIf { it in 1..65535 } ?: 18884
        val http = identity && ready(port)
        val tasks = store.tasks()
        fun recent(task: RuntimeTask): Boolean = runCatching {
            java.time.Duration.between(java.time.Instant.parse(task.updatedAt), java.time.Instant.now()).seconds < 60
        }.getOrDefault(false)
        val startPending = tasks.any { it.operation == "tavern.start" && it.state in listOf("submitted", "running") && recent(it) }
        val phase = when {
            !File(root, "host.js").isFile -> "not_prepared"
            desired == "stopped" && process == null -> "stopped"
            desired == "stopped" -> "stopping"
            http -> "ready"
            identity -> "starting"
            startPending -> "starting"
            else -> "waiting_recovery"
        }
        if (phase == "waiting_recovery") tasks.filter { it.operation == "tavern.start" && it.state in listOf("submitted", "running") }
            .forEach { store.operation(it.operation, "waiting_recovery", it.id) }
        if (!identity) runCatching { RuntimeLease.exclusive(context) {
            tasks.filter { it.operation == "tavern.prepare" && it.state == "running" && !recent(it) }
                .forEach { store.operation(it.operation, "waiting_recovery", it.id) }
        } }
        if (http || phase == "stopped") {
            store.tasks().filter { it.operation == (if (http) "tavern.start" else "tavern.stop") && it.state in listOf("submitted", "running") }
                .forEach { store.operation(it.operation, "succeeded", it.id) }
        }
        // Optimistic lock: skip writeback if a newer start/stop intent advanced intentVersion or generation
        // while this observation was probing HTTP/process state.
        var committed = false
        store.update { current ->
            if (current.intentVersion != expectedIntent || current.generation != expectedGeneration) {
                current
            } else {
                committed = true
                current.copy(
                    state = phase,
                    httpReady = http,
                    processId = if (identity) pid else null,
                    processStartTicks = if (identity) verifiedTicks else "",
                )
            }
        }
        if (!committed) {
            return store.instance()
        }
        return previous.copy(managed = File(root, "host.js").isFile, state = phase, desiredState = desired,
            processId = if (identity) pid else null, processStartTicks = if (identity) verifiedTicks else "", httpReady = http, host = "embedded", port = port)
    }
    fun ready(port: Int = 18884): Boolean = runCatching {
        val connection = java.net.URL("http://127.0.0.1:$port/").openConnection() as java.net.HttpURLConnection
        try {
            connection.connectTimeout = 700
            connection.readTimeout = 700
            connection.responseCode == 200
        } finally { connection.disconnect() }
    }.getOrDefault(false)
    fun ready(context: Context): Boolean = ready(RuntimeStore(context, "embedded").instance().port)
    fun stop(context: Context) {
        val root = File(context.filesDir, "embedded").apply { mkdirs() }
        snapshot(context)
        val store = RuntimeStore(context, "embedded")
        val task = store.operation("tavern.stop", "submitted")
        File(root, "desired-state").writeText("stopped")
        store.update { it.copy(desiredState = "stopped", state = "stopping", intentVersion = it.intentVersion + 1) }
        val process = context.getSystemService(android.app.ActivityManager::class.java).runningAppProcesses.orEmpty()
            .firstOrNull { it.uid == android.os.Process.myUid() && it.processName == "${context.packageName}:tavern" }
        if (process == null) {
            store.operation("tavern.stop", "succeeded", task)
            store.update { it.copy(state = "stopped", processId = null, processStartTicks = "", httpReady = false) }
            return
        }
        sendControlMessage(context, 1)
    }

    fun pauseForDeployment(context: Context) {
        val initial = snapshot(context)
        if (initial.state == "stopped" && initial.desiredState == "stopped" &&
            initial.processId == null && !ready(initial.port)) {
            File(context.filesDir, "embedded/desired-state").apply {
                parentFile?.mkdirs()
                writeText("stopped")
            }
            return
        }
        stop(context)
        repeat(120) {
            val current = snapshot(context)
            if (current.state == "stopped" && current.desiredState == "stopped" &&
                current.processId == null && !ready(current.port)) return
            Thread.sleep(250)
        }
        error("酒馆仍在停止，暂存资料已保留。")
    }
}
