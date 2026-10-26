package stsync.android

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.InetSocketAddress
import java.net.Socket
import java.net.URL
import java.security.MessageDigest
import java.time.Instant
import kotlinx.coroutines.delay
import stsync.bridge.StsyncBridge

/** Runs the production phone-to-Termux character writer in the QA app's fixed test instance. */
object TermuxCharacterCheck {
    suspend fun readOnlyCharacterList(context: Context) {
        require(BuildConfig.APPLICATION_ID.endsWith(".layoutqa"))
        val app = context.applicationContext
        val result = JSONObject().put("passed", false).put("environment", "Termux isolated QA root")
        var restoreRunning: Boolean? = null
        try {
            StsyncBridge.load()
            val installation = TermuxHost.inspect(app)
            check(installation.installed && installation.serviceAvailable && installation.commandPermissionGranted) {
                "Termux 命令服务或授权不可用。"
            }
            val proxy = TermuxProxyClient.ensure(app)
            check(proxy.ready) { proxy.message }
            val before = TermuxProxyClient.tavernStatus(app)
            check(before.managed) { "Termux 专用酒馆实例尚未准备。" }
            restoreRunning = before.desiredState == "running"
            result.put("initialDesiredState", before.desiredState).put("initialHttpReady", before.httpReady)
            if (!before.httpReady) {
                awaitOperation(app, "tavern.start")
            }
            val running = awaitRuntime(app, true)
            val (status, cards, response) = fetchCharacters(running.port)
            result.put("httpStatus", status)
            if (status == 200 && cards != null) {
                val candidates = JSONArray()
                val expected = "Termux QA "
                var found = false
                for (index in 0 until cards.length()) {
                    val card = cards.optJSONObject(index) ?: continue
                    val name = card.optString("name")
                    val avatar = card.optString("avatar")
                    if (avatar.startsWith(expected) || name.startsWith(expected)) found = true
                    if (candidates.length() < 40) candidates.put(JSONObject().put("name", name).put("avatar", avatar))
                }
                result.put("cardCount", cards.length()).put("qaCardFound", found).put("cards", candidates)
                result.put("passed", found)
            } else {
                result.put("response", response.take(1000))
            }
        } catch (error: Exception) {
            result.put("failure", "${error.javaClass.simpleName}: ${error.message.orEmpty()}")
        } finally {
            runCatching {
                val current = TermuxProxyClient.tavernStatus(app)
                if (restoreRunning == true) {
                    if (!current.httpReady) awaitOperation(app, "tavern.start")
                    awaitRuntime(app, true)
                } else if (current.httpReady || current.processId != null || current.desiredState != "stopped") {
                    awaitOperation(app, "tavern.stop")
                    awaitRuntime(app, false)
                }
            }.onFailure { result.put("restoreFailure", it.message.orEmpty()).put("passed", false) }
            File(app.filesDir, "termux-character-list-check.json").writeText(result.toString(2))
        }
    }

    suspend fun run(context: Context) {
        require(BuildConfig.APPLICATION_ID.endsWith(".layoutqa"))
        val app = context.applicationContext
        val result = JSONObject().put("passed", false).put("environment", "Termux isolated QA root")
        var restoreRunning: Boolean? = null
        try {
            StsyncBridge.load()
            val installation = TermuxHost.inspect(app)
            result.put("installed", installation.installed).put("serviceAvailable", installation.serviceAvailable)
                .put("commandPermissionGranted", installation.commandPermissionGranted)
            check(installation.installed && installation.serviceAvailable && installation.commandPermissionGranted) {
                "Termux 命令服务或授权不可用。"
            }
            val proxy = TermuxProxyClient.ensure(app)
            check(proxy.ready) { proxy.message }
            result.put("proxyReady", proxy.ready).put("proxyRuntime", proxy.runtime)

            val before = TermuxProxyClient.tavernStatus(app)
            check(before.managed) { "Termux 专用酒馆实例尚未准备。" }
            restoreRunning = before.desiredState == "running"
            result.put("initialDesiredState", before.desiredState).put("initialHttpReady", before.httpReady)
                .put("initialGeneration", before.generation)
            if (before.httpReady || before.processId != null || before.desiredState != "stopped") {
                awaitOperation(app, "tavern.stop")
            }
            val stopped = awaitRuntime(app, false)
            check(stopped.desiredState == "stopped" && stopped.processId == null)
            result.put("stoppedBeforeWrite", true)

            val stamp = Instant.now().toString().replace(":", "").replace("-", "").replace(".", "").take(15)
            val filename = "Termux QA $stamp.png"
            val bytes = app.assets.open("characters/termux-material-card.png").use { it.readBytes() }
            val digest = digest(bytes)
            val peerId = "qa-termux-peer"
            val mappingId = "qa-termux-mapping-$stamp"
            val rootId = "qa-termux-root-$stamp"
            val inbox = NativeInbox(app)
            val writer = inbox.begin(peerId, mappingId, rootId,
                NativeInbox.Entry(filename, bytes.size.toLong(), digest, System.currentTimeMillis() * 1_000_000L),
                9000 + (stamp.takeLast(3).toIntOrNull() ?: 0))
            writer.append(bytes)
            val received = writer.finish(digest)
            check(received.received && received.digest == digest)
            val preview = TermuxProxyClient.previewCharacter(app, received.taskId, filename)
            check(preview.host == "termux" && preview.targetDigest == null && preview.receivedDigest == digest)
            result.put("receiveTask", received.taskId).put("filename", filename).put("sha256", digest)
                .put("previewScope", preview.scope).put("targetWasAbsent", true)

            val repeatedPreview = TermuxProxyClient.previewCharacter(app, received.taskId, filename)
            result.put("repeatPreview", JSONObject()
                .put("same", repeatedPreview == preview)
                .put("taskIdSame", repeatedPreview.taskId == preview.taskId)
                .put("nameSame", repeatedPreview.name == preview.name)
                .put("receivedDigestSame", repeatedPreview.receivedDigest == preview.receivedDigest)
                .put("targetDigestSame", repeatedPreview.targetDigest == preview.targetDigest)
                .put("scopeSame", repeatedPreview.scope == preview.scope)
                .put("hostSame", repeatedPreview.host == preview.host))

            val oldPort = stopped.port
            awaitOperation(app, "tavern.start")
            val runningBeforeWrite = awaitRuntime(app, true)
            check(runningBeforeWrite.port == oldPort)
            val deployment = CharacterDeploymentCoordinator(app, "termux").deploy(preview, true, false) { false }
            check(deployment.reloaded) { "资料已写入，但酒馆没有重新加载。" }
            check(TermuxProxyClient.characterVerified(app, received.taskId))
            result.put("transaction", deployment.attempt).put("writeVerified", true)
                .put("pausedAndReloaded", deployment.reloaded).put("previousPort", oldPort)

            val running = awaitRuntime(app, true)
            check(running.port != oldPort) { "旧页面端口被重复使用。" }
            check(runCatching { Socket().use { it.connect(InetSocketAddress("127.0.0.1", oldPort), 500) } }.isFailure) {
                "旧页面仍能连接到酒馆。"
            }
            val loaded = awaitCharacter(running.port, filename)
            check(loaded.first) { "SillyTavern 未在角色列表中加载验收卡。" }
            result.put("loadedByOfficialApi", true).put("loadedName", loaded.second)
                .put("runningGeneration", running.generation).put("newPort", running.port)
            result.put("passed", true)
        } catch (error: Exception) {
            result.put("failure", "${error.javaClass.simpleName}: ${error.message.orEmpty()}")
        } finally {
            runCatching {
                val current = TermuxProxyClient.tavernStatus(app)
                if (restoreRunning == true) {
                    if (!current.httpReady) awaitOperation(app, "tavern.start")
                    awaitRuntime(app, true)
                } else if (current.httpReady || current.processId != null || current.desiredState != "stopped") {
                    awaitOperation(app, "tavern.stop")
                    awaitRuntime(app, false)
                }
            }.onFailure { result.put("restoreFailure", it.message.orEmpty()).put("passed", false) }
            File(app.filesDir, "termux-character-check.json").writeText(result.toString(2))
        }
    }

    private suspend fun awaitOperation(context: Context, operation: String): RuntimeTask {
        val submitted = requireNotNull(TermuxProxyClient.submitOperation(context, operation)) { "Termux 酒馆任务未能提交。" }
        repeat(180) {
            val current = TermuxProxyClient.queryTasks(context).firstOrNull { it.id == submitted.id }
            if (current?.state == "succeeded") return current
            if (current?.state in setOf("failed", "cancelled")) error(current?.detail.orEmpty())
            delay(500)
        }
        error("Termux 酒馆任务等待超时。")
    }

    private suspend fun awaitRuntime(context: Context, ready: Boolean): RuntimeInstance {
        repeat(120) {
            val value = TermuxProxyClient.tavernStatus(context)
            if (if (ready) value.httpReady else value.state == "stopped") return value
            delay(500)
        }
        error("Termux 酒馆状态核验超时。")
    }

    private suspend fun awaitCharacter(port: Int, filename: String): Pair<Boolean, String> {
        var lastName = ""
        repeat(30) {
            val (status, list) = fetchCharacters(port)
            if (status == 200 && list != null) {
                val values = List(list.length()) { index -> list.optJSONObject(index) }
                val match = values.firstOrNull { it?.optString("avatar") == filename }
                if (match != null) return true to match.optString("name")
                lastName = values.mapNotNull { it?.optString("name")?.takeIf(String::isNotBlank) }.joinToString(", ")
            }
            delay(500)
        }
        return false to lastName
    }

    private fun fetchCharacters(port: Int): Triple<Int, JSONArray?, String> {
        val base = "http://127.0.0.1:$port"
        val csrf = (URL("$base/csrf-token").openConnection() as HttpURLConnection).apply {
            connectTimeout = 3000
            readTimeout = 5000
        }
        val token: String
        val cookie: String
        try {
            val status = csrf.responseCode
            val body = (if (status == 200) csrf.inputStream else csrf.errorStream)?.bufferedReader()?.use { it.readText() }.orEmpty()
            if (status != 200) return Triple(status, null, body)
            token = JSONObject(body).getString("token")
            cookie = csrf.getHeaderFields()["Set-Cookie"].orEmpty().joinToString("; ") { it.substringBefore(';') }
        } finally { csrf.disconnect() }

        val connection = (URL("$base/api/characters/all").openConnection() as HttpURLConnection).apply {
            requestMethod = "POST"
            connectTimeout = 3000
            readTimeout = 5000
            doOutput = true
            setRequestProperty("Content-Type", "application/json; charset=utf-8")
            setRequestProperty("X-CSRF-Token", token)
            if (cookie.isNotBlank()) setRequestProperty("Cookie", cookie)
        }
        try {
            connection.outputStream.use { it.write("{}".toByteArray(Charsets.UTF_8)) }
            val status = connection.responseCode
            val body = (if (status == 200) connection.inputStream else connection.errorStream)?.bufferedReader()?.use { it.readText() }.orEmpty()
            return if (status == 200) Triple(status, JSONArray(body), body) else Triple(status, null, body)
        } finally { connection.disconnect() }
    }

    private fun digest(bytes: ByteArray): String = "sha256:" + MessageDigest.getInstance("SHA-256")
        .digest(bytes).joinToString("") { "%02x".format(it) }
}
