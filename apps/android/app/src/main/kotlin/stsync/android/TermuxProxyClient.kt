package stsync.android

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

data class TermuxBusinessTask(
    val id: String,
    val operation: String,
    val state: String,
    val detail: String,
    val submittedAt: String,
    val updatedAt: String,
    val nodeVersion: String = "",
    val resultText: String = "",
)

data class TermuxTavernStatus(
    val managed: Boolean = false,
    val state: String = "not_prepared",
    val desiredState: String = "stopped",
    val version: String = "",
    val installPath: String = "",
    val dataRoot: String = "",
    val logPath: String = "",
    val port: Int = 18882,
    val processId: Long? = null,
    val processStartTicks: String = "",
    val httpReady: Boolean = false,
    val detail: String = "尚未准备专用酒馆。",
)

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

    suspend fun queryTasks(context: Context): List<TermuxBusinessTask> = withContext(Dispatchers.IO) {
        val token = savedToken(context.applicationContext) ?: return@withContext emptyList()
        val result = request(token, "GET", "/v1/tasks") ?: return@withContext emptyList()
        val items = result.optJSONArray("tasks") ?: return@withContext emptyList()
        List(items.length()) { index -> parseTask(items.getJSONObject(index)) }
    }

    suspend fun tavernStatus(context: Context): TermuxTavernStatus = withContext(Dispatchers.IO) {
        val token = savedToken(context.applicationContext) ?: return@withContext TermuxTavernStatus(detail = "需要先连接本机运行环境。")
        val value = request(token, "GET", "/v1/tavern/status") ?: return@withContext TermuxTavernStatus(detail = "无法读取酒馆状态；请检查 Termux 与本机服务。")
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
        )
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
        if (capabilities.optInt("protocol") != 2 || !operations.toString().contains("tavern.prepare") || !operations.toString().contains("tavern.start")) return null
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
