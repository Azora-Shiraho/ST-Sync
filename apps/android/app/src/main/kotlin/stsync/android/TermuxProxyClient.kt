package stsync.android

import android.content.Intent
import android.net.Uri
import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import android.util.Log
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.delay
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeout
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.ServerSocket
import java.net.URL
import java.io.File
import java.io.IOException
import java.security.KeyStore
import java.io.BufferedReader
import java.io.InputStreamReader
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

data class TermuxProxyStatus(
    val ready: Boolean,
    val reused: Boolean,
    val message: String,
    val pid: Long? = null,
    val operations: List<String> = emptyList(),
    val runtime: String = "",
)

typealias TermuxBusinessTask = RuntimeTask
typealias TermuxTavernStatus = RuntimeInstance

object TermuxProxyClient {
    private const val KEY_ALIAS = "stsync.termux.proxy.token.v4"
    private const val PREFS = "termux_proxy_v4"
    private val gate = Mutex()

    suspend fun ensure(context: Context): TermuxProxyStatus = gate.withLock {
        val app = context.applicationContext
        if (!TermuxHost.inspect(app).commandPermissionGranted) {
            return@withLock TermuxProxyStatus(false, false, "Termux 命令权限尚未授予。")
        }
        withContext(Dispatchers.IO) {
            savedToken(app)?.let { existing ->
                handshake(existing)?.let { return@withContext it.copy(reused = true, message = "本机代理已复用并通过认证握手。") }
            }
            val source = app.assets.open("termux-proxy.js").bufferedReader().use { it.readText() }
            ServerSocket(0, 1, InetAddress.getByName("127.0.0.1")).use { receiver ->
                receiver.soTimeout = 12_000
                val credential = async(Dispatchers.IO) {
                    receiver.accept().use { socket ->
                        socket.soTimeout = 10_000
                        BufferedReader(InputStreamReader(socket.getInputStream(), Charsets.UTF_8)).readLine()
                    }
                }
                val result = TermuxCommandClient.runProxyBootstrap(app, source, TermuxHost.PROXY_PORT, receiver.localPort)
                if ((result.errorCode != null && result.errorCode != -1) || result.errorMessage.isNotEmpty() || result.exitCode != 0) {
                    return@withContext TermuxProxyStatus(false, false, "Termux 未能启动代理（${result.errorMessage.ifBlank { "退出状态 ${result.exitCode}" }}）。")
                }
                val token = withTimeout(12_000) { credential.await() }
                    ?.takeIf { it.length in 40..80 }
                    ?: return@withContext TermuxProxyStatus(false, false, "代理凭据交付失败。")
                saveToken(app, token)
                repeat(40) {
                    delay(250)
                    handshake(token)?.let { return@withContext it.copy(reused = false, message = "本机代理启动并通过认证握手。") }
                }
                TermuxProxyStatus(false, false, "启动命令已完成，代理尚未就绪。可检查 Termux 服务状态。")
            }
        }
    }

    suspend fun stop(context: Context): TermuxProxyStatus = gate.withLock {
        val app = context.applicationContext
        withContext(Dispatchers.IO) {
            val token = savedToken(app)
                ?: return@withContext TermuxProxyStatus(false, false, "本机代理尚未建立认证凭据。")
            val reply = request(token, "POST", "/v1/shutdown")
                ?: return@withContext TermuxProxyStatus(false, false, "本机代理当前不可达。")
            repeat(20) {
                delay(150)
                if (request(token, "GET", "/v1/health") == null) {
                    return@withContext TermuxProxyStatus(false, false, if (reply.optBoolean("accepted")) "本机代理已停止。" else "本机代理连接已关闭。")
                }
            }
            TermuxProxyStatus(true, true, "已发送停止请求，代理仍在响应。")
        }
    }

    suspend fun submitRuntimeInspection(context: Context): TermuxBusinessTask? = withContext(Dispatchers.IO) {
        submitOperationInternal(context, "runtime.inspect")
    }

    suspend fun submitOperation(context: Context, operation: String): TermuxBusinessTask? = withContext(Dispatchers.IO) {
        submitOperationInternal(context, operation)
    }

    private fun submitOperationInternal(context: Context, operation: String): TermuxBusinessTask? {
        val token = savedToken(context.applicationContext) ?: return null
        val result = request(token, "POST", "/v1/tasks", JSONObject().put("operation", operation)) ?: return null
        return result.takeIf { it.has("id") }?.let(::parseTask)
    }

    suspend fun pauseForDeployment(context: Context) = withContext(Dispatchers.IO) {
        val app = context.applicationContext
        val token = savedToken(app) ?: error("Termux 运行服务暂不可用。")
        val initial = tavernStatus(app)
        check(initial.managed) { "Termux 酒馆尚未准备。" }
        if (initial.state == "stopped" && initial.desiredState == "stopped" &&
            initial.processId == null && !initial.httpReady) return@withContext
        val task = submitOperationInternal(app, "tavern.stop") ?: error("未能提交酒馆暂停任务。")
        repeat(120) {
            val current = tavernStatus(app)
            if (current.state == "stopped" && current.desiredState == "stopped" &&
                current.processId == null && !current.httpReady) return@withContext
            val latest = request(token, "GET", "/v1/tasks/${task.id}")
            if (latest != null && latest.optString("state") in setOf("failed", "cancelled", "waiting_recovery")) {
                error(latest.optString("detail").ifBlank { "酒馆暂停未完成。" })
            }
            kotlinx.coroutines.delay(250)
        }
        error("酒馆仍在停止，暂存资料已保留。")
    }

    suspend fun queryTasks(context: Context): List<TermuxBusinessTask> = withContext(Dispatchers.IO) {
        val store = RuntimeStore(context, "termux")
        val token = savedToken(context.applicationContext) ?: return@withContext store.tasks()
        val result = request(token, "GET", "/v1/tasks") ?: return@withContext store.tasks()
        val items = result.optJSONArray("tasks") ?: return@withContext store.tasks()
        List(items.length()) { index -> parseTask(items.getJSONObject(index)) }.also { store.saveTasks(it) }
    }

    suspend fun tavernStatus(context: Context): TermuxTavernStatus = withContext(Dispatchers.IO) {
        val store = RuntimeStore(context, "termux")
        fun unavailable(): RuntimeInstance = store.instance().copy(state = "environment_unavailable", httpReady = false,
            processId = null, processStartTicks = "", detail = "运行环境暂不可用，实例与任务记录已保留。")
        val token = savedToken(context.applicationContext) ?: return@withContext unavailable()
        if (!TermuxHost.inspect(context).commandPermissionGranted) return@withContext unavailable()
        val value = request(token, "GET", "/v1/tavern/status") ?: return@withContext unavailable()
        TermuxTavernStatus(
            managed = value.optBoolean("managed"),
            state = value.optString("state", "not_prepared"),
            desiredState = value.optString("desiredState", "stopped"),
            version = value.optString("version"),
            installPath = value.optString("installPath"),
            dataRoot = value.optString("dataRoot"),
            logPath = value.optString("logPath"),
            port = value.optInt("port", 18882),
            processId = value.optJSONObject("process")?.optLong("pid")?.takeIf { it > 0 },
            processStartTicks = value.optJSONObject("process")?.optString("startTicks").orEmpty(),
            httpReady = value.optBoolean("httpReady"),
            detail = value.optString("detail"),
        ).also { observed -> store.update { observed.copy(
            generation = it.generation + if (observed.processId != null && observed.processStartTicks != it.processStartTicks) 1 else 0,
            intentVersion = it.intentVersion + if (observed.desiredState != it.desiredState) 1 else 0) } }
    }

    suspend fun tavernLogs(context: Context): List<String> = withContext(Dispatchers.IO) {
        val token = savedToken(context.applicationContext) ?: return@withContext emptyList()
        val response = request(token, "GET", "/v1/tavern/logs") ?: return@withContext emptyList()
        val lines = response.optJSONArray("lines") ?: return@withContext emptyList()
        List(lines.length()) { lines.optString(it) }.filter { it.isNotBlank() }
    }

    suspend fun cancelTask(context: Context, taskId: String): Boolean = withContext(Dispatchers.IO) {
        val token = savedToken(context.applicationContext) ?: return@withContext false
        request(token, "DELETE", "/v1/tasks/$taskId")?.optString("state") == "cancelled"
    }

    suspend fun previewCharacter(
        context: Context,
        taskId: String,
        name: String? = null,
        cancelled: () -> Boolean = { false },
    ): CharacterDeployment.Preview {
        val app = context.applicationContext
        val proxy = ensure(app)
        check(proxy.ready) { proxy.message }
        return withContext(Dispatchers.IO) {
            check(!cancelled()) { "写入已取消。" }
            val token = savedToken(app) ?: error("Termux 运行服务暂不可用。")
            val (record, content) = NativeInbox(app).verifiedContent(taskId)
            val filename = name ?: record.path.substringAfterLast('/')
            uploadCharacter(token, taskId, record.digest, content, cancelled)
            check(!cancelled()) { "写入已取消。" }
            val request = JSONObject()
                .put("taskId", taskId).put("name", filename).put("digest", record.digest)
                .put("size", record.sizeBytes).put("peerId", record.peerId)
                .put("mappingId", record.mappingId).put("rootId", record.rootId)
            val value = requestStrict(token, "POST", "/v1/characters/preview", request)
            check(value.optString("digest") == record.digest && value.optLong("size") == record.sizeBytes)
            CharacterDeployment.Preview(
                taskId = taskId,
                name = value.getString("name"),
                receivedDigest = value.getString("digest"),
                targetDigest = if (value.isNull("targetDigest")) null else value.getString("targetDigest"),
                scope = value.getString("scope"),
                host = "termux",
            )
        }
    }

    suspend fun deployCharacter(
        context: Context,
        preview: CharacterDeployment.Preview,
        savedAndClosed: Boolean,
        overwrite: Boolean,
        cancelled: () -> Boolean,
    ): String {
        require(preview.host == "termux" && savedAndClosed)
        check(!cancelled()) { "写入已取消。" }
        val refreshed = previewCharacter(context, preview.taskId, preview.name, cancelled)
        check(refreshed == preview) { "预览内容或酒馆目标已变化，请重新预览。" }
        check(!cancelled()) { "写入已取消。" }
        return withContext(Dispatchers.IO) {
            val app = context.applicationContext
            val token = savedToken(app) ?: error("Termux 运行服务暂不可用。")
            val record = requireNotNull(NativeInbox(app).record(preview.taskId))
            val request = JSONObject()
                .put("taskId", preview.taskId).put("name", preview.name)
                .put("digest", preview.receivedDigest).put("size", record.sizeBytes)
                .put("targetDigest", preview.targetDigest ?: JSONObject.NULL)
                .put("scope", preview.scope).put("peerId", record.peerId)
                .put("mappingId", record.mappingId).put("rootId", record.rootId)
                .put("savedAndClosed", savedAndClosed).put("overwrite", overwrite)
            val result = requestStrict(token, "POST", "/v1/characters/deploy", request)
            check(result.optString("state") == "verified" && result.optString("digest") == preview.receivedDigest)
            result.getString("attempt")
        }
    }

    suspend fun reloadAfterDeployment(context: Context): Boolean = withContext(Dispatchers.IO) {
        val app = context.applicationContext
        val token = savedToken(app) ?: error("Termux 运行服务暂不可用。")
        val rotated = requestStrict(token, "POST", "/v1/tavern/rotate-port")
        val expectedPort = rotated.getInt("port")
        require(expectedPort in 1..65535 && expectedPort != rotated.getInt("previousPort"))
        val task = submitOperationInternal(app, "tavern.start") ?: error("未能重新启动酒馆。")
        repeat(120) {
            val status = tavernStatus(app)
            if (status.httpReady && status.port == expectedPort) {
                app.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:$expectedPort/"))
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                return@withContext true
            }
            val current = request(token, "GET", "/v1/tasks/${task.id}")
            if (current != null && current.optString("state") in setOf("failed", "cancelled", "waiting_recovery")) {
                error(current.optString("detail").ifBlank { "酒馆启动未完成。" })
            }
            kotlinx.coroutines.delay(500)
        }
        false
    }

    suspend fun characterVerified(context: Context, taskId: String): Boolean = withContext(Dispatchers.IO) {
        val token = savedToken(context.applicationContext) ?: return@withContext false
        val result = request(token, "GET", "/v1/characters/state/$taskId") ?: return@withContext false
        val transactions = result.optJSONArray("transactions") ?: return@withContext false
        (0 until transactions.length()).any { index ->
            transactions.optJSONObject(index)?.let { it.optString("state") == "verified" && it.optBoolean("verified") } == true
        }
    }

    suspend fun recoverCharacter(context: Context, taskId: String, savedAndClosed: Boolean): String = withContext(Dispatchers.IO) {
        require(savedAndClosed)
        val proxy = ensure(context.applicationContext)
        check(proxy.ready) { proxy.message }
        val token = savedToken(context.applicationContext) ?: error("Termux 运行服务暂不可用。")
        val state = requestStrict(token, "GET", "/v1/characters/state/$taskId")
        val transactions = state.optJSONArray("transactions") ?: error("没有可恢复的角色写入。")
        val pending = (0 until transactions.length()).mapNotNull { transactions.optJSONObject(it) }
            .filter { it.optString("state") !in setOf("verified", "aborted") }
        check(pending.size == 1) { "需要唯一的未完成事务才能恢复。" }
        val result = requestStrict(token, "POST", "/v1/characters/recover", JSONObject()
            .put("taskId", taskId).put("attempt", pending.single().getString("attempt"))
            .put("savedAndClosed", true))
        if (result.optBoolean("restored")) "restored:${result.optString("attempt")}" else result.optString("attempt")
    }

    suspend fun cancelCharacter(context: Context, taskId: String): Boolean = withContext(Dispatchers.IO) {
        val token = savedToken(context.applicationContext) ?: return@withContext false
        request(token, "DELETE", "/v1/characters/deployments/$taskId")?.optBoolean("accepted") == true
    }

    private fun uploadCharacter(token: String, taskId: String, digest: String, file: File, cancelled: () -> Boolean) {
        check(file.length() in 45..(32L * 1024 * 1024)) { "角色卡大小超出允许范围。" }
        val connection = (URL("http://127.0.0.1:${TermuxHost.PROXY_PORT}/v1/characters/staging/$taskId").openConnection() as HttpURLConnection).apply {
            requestMethod = "PUT"
            connectTimeout = 10_000
            readTimeout = 30_000
            doOutput = true
            setRequestProperty("Authorization", "Bearer $token")
            setRequestProperty("Content-Type", "application/octet-stream")
            setRequestProperty("X-Content-SHA256", digest)
            setFixedLengthStreamingMode(file.length())
        }
        try {
            connection.outputStream.use { output -> file.inputStream().use { input ->
                val buffer = ByteArray(128 * 1024)
                while (true) {
                    check(!cancelled()) { "写入已取消。" }
                    val count = input.read(buffer)
                    if (count < 0) break
                    output.write(buffer, 0, count)
                }
            } }
            val code = connection.responseCode
            val body = (if (code in 200..299) connection.inputStream else connection.errorStream)
                ?.bufferedReader()?.use { it.readText() }.orEmpty()
            if (code !in 200..299) throw IOException(runCatching { JSONObject(body).optString("error") }.getOrNull().orEmpty().ifBlank { "Termux 暂存角色卡失败。" })
            val result = JSONObject(body)
            check(result.optString("digest") == digest && result.optLong("size") == file.length()) { "Termux 暂存角色卡校验失败。" }
        } finally { connection.disconnect() }
    }

    private fun requestStrict(token: String, method: String, route: String, body: JSONObject? = null): JSONObject {
        val connection = (URL("http://127.0.0.1:${TermuxHost.PROXY_PORT}$route").openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 10_000
            readTimeout = 30_000
            setRequestProperty("Authorization", "Bearer $token")
            if (body != null) {
                doOutput = true
                setRequestProperty("Content-Type", "application/json; charset=utf-8")
            }
        }
        try {
            if (body != null) connection.outputStream.use { it.write(body.toString().toByteArray(Charsets.UTF_8)) }
            val code = connection.responseCode
            val text = (if (code in 200..299) connection.inputStream else connection.errorStream)
                ?.bufferedReader()?.use { it.readText() }.orEmpty()
            if (code !in 200..299) throw IOException(runCatching { JSONObject(text).optString("error") }.getOrNull().orEmpty().ifBlank { "Termux 角色写入服务暂不可用。" })
            return JSONObject(text)
        } finally { connection.disconnect() }
    }

    suspend fun stopAfterAuthorizationRevoked(context: Context): TermuxProxyStatus = gate.withLock {
        val app = context.applicationContext
        val savedToken = savedToken(app)
            ?: return@withLock TermuxProxyStatus(false, false, "Termux 命令权限尚未授予，本机代理未启动。")
        withContext(Dispatchers.IO) {
            val reply = request(savedToken, "POST", "/v1/shutdown")
                ?: return@withContext TermuxProxyStatus(false, false, "命令权限已撤销，本机代理当前不可达。")
            repeat(20) {
                delay(150)
                if (request(savedToken, "GET", "/v1/health") == null) {
                    return@withContext TermuxProxyStatus(false, false, if (reply.optBoolean("accepted")) "命令权限已撤销，本机代理已停止。" else "本机代理连接已关闭。")
                }
            }
            TermuxProxyStatus(false, false, "命令权限已撤销，停止请求尚未完成。")
        }
    }

    private fun handshake(token: String): TermuxProxyStatus? {
        val health = request(token, "GET", "/v1/health") ?: return null
        if (health.optString("service") != "stsync-termux-proxy" || health.optInt("protocol") != 2 || !health.optBoolean("ready")) return null
        val capabilities = request(token, "GET", "/v1/capabilities") ?: return null
        val runtime = request(token, "GET", "/v1/runtime") ?: return null
        val operations = capabilities.optJSONArray("operations") ?: return null
        if (capabilities.optInt("protocol") != 2 || !operations.toString().contains("tavern.prepare") || !operations.toString().contains("tavern.start") ||
            !operations.toString().contains("characters.preview") || !operations.toString().contains("characters.deploy") ||
            !operations.toString().contains("characters.recover") ||
            !operations.toString().contains("tavern.rotate-port")) return null
        return TermuxProxyStatus(
            ready = true,
            reused = true,
            message = "本机代理握手完成。",
            pid = health.optLong("pid").takeIf { it > 0 },
            operations = List(operations.length()) { operations.optString(it) },
            runtime = runtime.optString("node"),
        )
    }

    private fun request(token: String, method: String, route: String, body: JSONObject? = null): JSONObject? = try {
        val connection = (URL("http://127.0.0.1:${TermuxHost.PROXY_PORT}$route").openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 700
            readTimeout = 700
            setRequestProperty("Authorization", "Bearer $token")
            if (method == "POST") {
                doOutput = true
                setRequestProperty("Content-Type", "application/json; charset=utf-8")
            }
        }
        try {
            if (body != null) connection.outputStream.use { it.write(body.toString().toByteArray(Charsets.UTF_8)) }
            val stream = if (connection.responseCode in 200..299) connection.inputStream else connection.errorStream
            val text = stream?.bufferedReader()?.use { it.readText() }.orEmpty()
            if (connection.responseCode in 200..299) JSONObject(text) else null
        } finally {
            connection.disconnect()
        }
    } catch (error: Exception) {
        if (BuildConfig.DEBUG) Log.w("TermuxProxy", "Local proxy request failed: ${error.javaClass.simpleName}: ${error.message}")
        null
    }

    private fun parseTask(value: JSONObject): TermuxBusinessTask = TermuxBusinessTask(
        id = value.optString("id"),
        operation = value.optString("operation"),
        state = value.optString("state"),
        detail = value.optString("detail"),
        submittedAt = value.optString("submittedAt"),
        updatedAt = value.optString("updatedAt"),
        nodeVersion = value.optJSONObject("result")?.optString("node").orEmpty(),
        resultText = value.optJSONObject("result")?.let { result ->
            listOf("version", "commit", "installPath", "dataRoot", "configPath", "logPath", "port", "state", "detail")
                .mapNotNull { key -> result.optString(key).takeIf { it.isNotBlank() && it != "null" }?.let { "$key=$it" } }
                .joinToString("\n")
        }.orEmpty(),
    )

    private fun saveToken(context: Context, value: String) {
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key())
        val iv = cipher.iv
        val encrypted = byteArrayOf(iv.size.toByte()) + iv + cipher.doFinal(value.toByteArray(Charsets.UTF_8))
        check(prefs.edit().putString("encrypted_token", Base64.encodeToString(encrypted, Base64.NO_WRAP)).commit())
    }

    private fun savedToken(context: Context): String? {
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val existing = prefs.getString("encrypted_token", null) ?: return null
        return runCatching {
            val parts = Base64.decode(existing, Base64.NO_WRAP)
            val ivLength = parts[0].toInt() and 0xff
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(128, parts.copyOfRange(1, 1 + ivLength)))
            String(cipher.doFinal(parts.copyOfRange(1 + ivLength, parts.size)), Charsets.UTF_8)
        }.getOrNull()
    }

    private fun key(): SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (store.getKey(KEY_ALIAS, null) as? SecretKey)?.let { return it }
        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
        generator.init(KeyGenParameterSpec.Builder(KEY_ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setRandomizedEncryptionRequired(true)
            .build())
        return generator.generateKey()
    }
}
