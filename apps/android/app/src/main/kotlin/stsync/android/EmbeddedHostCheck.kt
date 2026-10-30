package stsync.android

import android.content.Context
import java.io.File
import java.net.HttpURLConnection
import java.net.InetSocketAddress
import java.net.Socket
import java.net.URL
import org.json.JSONArray
import org.json.JSONObject

// Exercises the production adapter in the dedicated QA application's data root.
object EmbeddedHostCheck {
    fun run(context: Context) {
        require(BuildConfig.APPLICATION_ID.endsWith(".layoutqa"))
        val result = JSONObject().put("passed", false)
        val observations = JSONArray()
        fun observe(label: String): RuntimeInstance {
            val value = EmbeddedHost.snapshot(context)
            observations.put(JSONObject().put("step", label).put("state", value.state)
                .put("desired", value.desiredState).put("pid", value.processId ?: JSONObject.NULL)
                .put("startTicks", value.processStartTicks).put("generation", value.generation).put("httpReady", value.httpReady))
            return value
        }
        fun waitFor(ready: Boolean): RuntimeInstance {
            repeat(if (ready) 180 else 60) {
                val value = EmbeddedHost.snapshot(context)
                if (if (ready) value.httpReady else value.state == "stopped" || value.state == "not_prepared") return value
                Thread.sleep(500)
            }
            error("runtime state deadline exceeded")
        }
        val dataDirectory = File(context.filesDir,
            "embedded-check-${java.util.UUID.randomUUID()}/data")
        val dataRoot = File(dataDirectory, "default-user")
        val characters = File(dataRoot, "characters")
        fun hashes() = characters.listFiles().orEmpty().filter { it.isFile }.associate { it.name to NativeInbox.sha256File(it) }
        var before = emptyMap<String, String>()
        try {
            observe("initial")
            EmbeddedHost.stop(context); waitFor(false); observe("stopped")
            if (!File(context.filesDir, "embedded/host.js").isFile) {
                EmbeddedHost.prepare(context)
                observe("prepared")
            }
            RuntimeStore(context, "embedded").update { it.copy(dataRoot = dataDirectory.absolutePath) }
            EmbeddedHost.configure(context)
            require(!File(dataRoot, "settings.json").exists())
            EmbeddedHost.start(context); val first = waitFor(true); observe("started")
            require(File(dataRoot, "settings.json").readText() == "{}") {
                "first start did not create isolated default settings"
            }
            before = hashes()
            EmbeddedHost.stop(context); waitFor(false); observe("stopped_again")
            File(dataRoot, "settings.json").writeText(
                "{\"api_key\":\"device-secret\",\"theme\":\"dark\",\"shared\":{\"device_only\":true}}",
            )
            EmbeddedHost.start(context); val second = waitFor(true); observe("restarted")
            require(first.processId != second.processId && second.generation > first.generation)
            require(before == hashes()) { "character data changed during lifecycle" }

            val stamp = System.currentTimeMillis().toString()
            val filename = "STSync QA $stamp.png"
            val card = context.assets.open("characters/termux-material-card.png").use { it.readBytes() }
            val pluginCardName = "STSync Plugin QA $stamp.png"
            val pluginCard = context.assets.open("materials/plugins/card.png").use { it.readBytes() }
            val chatPath = "chats/${filename.removeSuffix(".png")}/接续验收.jsonl"
            val chat = "{\"user_name\":\"STSync QA\",\"character_name\":\"STSync QA\",\"chat_metadata\":{}}\n" +
                "{\"name\":\"STSync QA\",\"is_user\":false,\"mes\":\"QA continuation\",\"extra\":{\"qa\":true}}\n"
            val inbox = NativeInbox(context)
            fun receive(path: String, bytes: ByteArray): String {
                val digest = "sha256:" + NativeInbox.sha256Hex(bytes)
                val writer = inbox.begin("qa-embedded-peer", "qa-embedded-map-$stamp", "qa-embedded-root-$stamp",
                    NativeInbox.Entry(path, bytes.size.toLong(), digest, System.currentTimeMillis() * 1_000_000L), 1)
                writer.append(bytes)
                return writer.finish(digest).taskId
            }
            val cardTask = receive("characters/$filename", card)
            val pluginCardTask = receive("characters/$pluginCardName", pluginCard)
            val chatTask = receive(chatPath, chat.toByteArray(Charsets.UTF_8))
            val oldPort = second.port
            EmbeddedHost.pauseForDeployment(context)
            val deployment = CharacterDeployment(context)
            val cardPreview = deployment.preview(cardTask)
            val pluginCardPreview = deployment.preview(pluginCardTask)
            val chatPreview = deployment.preview(chatTask)
            deployment.deploy(cardPreview, true, false)
            deployment.deploy(pluginCardPreview, true, false)
            deployment.deploy(chatPreview, true, false)
            require(File(dataRoot, "characters/$filename").readBytes().contentEquals(card))
            require(File(dataRoot, "characters/$pluginCardName").readBytes().contentEquals(pluginCard))
            require(File(dataRoot, chatPath).readText(Charsets.UTF_8) == chat)

            val groupId = "stsync-qa-$stamp"
            val firstGroupChat = "stsync-qa-chat-$stamp"
            val pluginGroupChat = "stsync-qa-plugin-chat-$stamp"
            val pluginChat = context.assets.open("materials/plugins/chat.jsonl").use { it.readBytes() }
            val groupDefinition = JSONObject()
                .put("id", groupId)
                .put("name", "ST-Sync QA group")
                .put("members", JSONArray().put(filename))
                .put("chat_id", firstGroupChat)
                .put("chats", JSONArray().put(firstGroupChat).put(pluginGroupChat))
                .toString(2).toByteArray(Charsets.UTF_8)
            val firstGroupChatBytes = (
                "{\"user_name\":\"ST-Sync QA\",\"character_name\":\"ST-Sync QA\",\"chat_metadata\":{}}\n" +
                    "{\"name\":\"ST-Sync QA\",\"is_user\":false,\"mes\":\"group continuation\"}\n"
                ).toByteArray(Charsets.UTF_8)
            val groupTask = receive("groups/$groupId.json", groupDefinition)
            receive("group chats/$firstGroupChat.jsonl", firstGroupChatBytes)
            receive("group chats/$pluginGroupChat.jsonl", pluginChat)
            val groupPreview = deployment.preview(groupTask)
            require(groupPreview.ready && groupPreview.bundleItems.size == 4) {
                "group definition, member, and both referenced chats were not resolved together"
            }
            deployment.deploy(groupPreview, true, false)
            require(deployment.verified(groupTask)) { "group transaction verification did not cover its bundle" }
            require(File(dataRoot, "group chats/$pluginGroupChat.jsonl").readBytes().contentEquals(pluginChat))

            val settingsBytes = context.assets.open("materials/plugins/settings-incoming.json").use { it.readBytes() }
            val settingsTask = receive("settings.json", settingsBytes)
            val settingsPreview = deployment.preview(settingsTask)
            require(settingsPreview.ready && settingsPreview.conflicts.isEmpty()) {
                "device preferences or target credentials were not resolved safely"
            }
            deployment.deploy(settingsPreview, true, true)
            require(deployment.verified(settingsTask)) { "settings transaction verification failed" }
            val newPort = EmbeddedHost.reloadAfterDeployment(context, openBrowser = false)
            require(newPort != oldPort && !EmbeddedHost.ready(oldPort)) { "旧页面地址仍可连接。" }
            require(runCatching { Socket().use { it.connect(InetSocketAddress("127.0.0.1", oldPort), 500) } }.isFailure)
            val loaded = awaitCharacter(newPort, filename)
            require(loaded.first) { "SillyTavern 未在角色列表中加载新角色：${loaded.second}" }
            val loadedPluginCard = awaitCharacter(newPort, pluginCardName)
            require(loadedPluginCard.first) { "SillyTavern 未在角色列表中加载附带插件字段的角色卡：${loadedPluginCard.second}" }
            val settingsApi = apiPost(newPort, "/api/settings/get", JSONObject())
            require(settingsApi.first == 200)
            val loadedSettings = JSONObject(JSONObject(settingsApi.second).getString("settings"))
            require(loadedSettings.optString("api_key") == "device-secret" &&
                loadedSettings.optString("theme") == "dark" &&
                loadedSettings.optJSONObject("extensions")?.optJSONObject("sample-extension")
                    ?.optBoolean("enabled") == true) { "SillyTavern settings API did not load the merged file" }

            val groupsApi = apiPost(newPort, "/api/groups/all", JSONObject())
            require(groupsApi.first == 200)
            val groups = JSONArray(groupsApi.second)
            val loadedGroup = List(groups.length()) { groups.optJSONObject(it) }
                .firstOrNull { it?.optString("id") == groupId }
                ?: error("SillyTavern group API did not load the deployed group")
            require(loadedGroup.getJSONArray("members").optString(0) == filename)
            require(loadedGroup.getJSONArray("chats").toString().contains(firstGroupChat) &&
                loadedGroup.getJSONArray("chats").toString().contains(pluginGroupChat))
            require(loadedGroup.optLong("chat_size") > 0)

            val groupChatApi = apiPost(newPort, "/api/chats/group/get", JSONObject().put("id", pluginGroupChat))
            require(groupChatApi.first == 200)
            val loadedPluginChat = JSONArray(groupChatApi.second)
            require(loadedPluginChat.length() == 2 &&
                loadedPluginChat.getJSONObject(1).optJSONObject("extra")
                    ?.optJSONObject("sample-extension")?.optJSONArray("memory")?.length() == 2 &&
                loadedPluginChat.getJSONObject(1).optJSONObject("unknown_message_field")
                    ?.optBoolean("keep") == true) { "SillyTavern group chat API did not load attached fields" }
            result.put("materialWriteVerified", true).put("chatPath", chatPath)
                .put("oldPort", oldPort).put("newPort", newPort)
                .put("oldPageRejected", true).put("characterLoadedByOfficialApi", true)
                .put("pluginCardLoadedByOfficialApi", true).put("pluginCardBytesPreserved", true)
                .put("loadedCharacterName", loaded.second)
                .put("settingsLoadedByOfficialApi", true)
                .put("groupLoadedByOfficialApi", true)
                .put("groupChatLoadedByOfficialApi", true)
                .put("pluginAttachmentPreserved", true)
            require(NativeInbox.sha256File(File(dataRoot, chatPath)) ==
                "sha256:" + NativeInbox.sha256Hex(chat.toByteArray(Charsets.UTF_8)))

            EmbeddedHost.stop(context); waitFor(false); observe("final_stopped")
            result.put("passed", true).put("charactersPreserved", true)
        } catch (error: Exception) {
            runCatching { EmbeddedHost.stop(context); waitFor(false) }
            result.put("failure", "${error.javaClass.simpleName}: ${error.message}")
        }
        result.put("observations", observations).put("tasks", RuntimeStore(context, "embedded").tasks().size)
        File(context.filesDir, "embedded-lifecycle-check.json").writeText(result.toString(2))
    }

    private fun awaitCharacter(port: Int, filename: String): Pair<Boolean, String> {
        var lastName = ""
        repeat(30) {
            val base = "http://127.0.0.1:$port"
            val csrf = (URL("$base/csrf-token").openConnection() as HttpURLConnection).apply {
                connectTimeout = 3000
                readTimeout = 5000
            }
            val token: String
            val cookie: String
            try {
                val status = csrf.responseCode
                val body = (if (status == 200) csrf.inputStream else csrf.errorStream)?.bufferedReader()
                    ?.use { it.readText() }.orEmpty()
                if (status != 200) {
                    lastName = "csrf-token HTTP $status: ${body.take(240)}"
                    return@repeat
                }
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
                val body = (if (status == 200) connection.inputStream else connection.errorStream)?.bufferedReader()
                    ?.use { it.readText() }.orEmpty()
                if (status != 200) {
                    lastName = "characters/all HTTP $status: ${body.take(240)}"
                    return@repeat
                }
                val values = JSONArray(body)
                val match = List(values.length()) { values.optJSONObject(it) }
                    .firstOrNull { it?.optString("avatar") == filename }
                if (match != null) return true to match.optString("name")
                lastName = List(values.length()) { values.optJSONObject(it)?.optString("name") }
                    .filterNotNull().filter(String::isNotBlank).joinToString(", ")
            } finally { connection.disconnect() }
            Thread.sleep(500)
        }
        return false to lastName
    }

    private fun apiPost(port: Int, path: String, body: JSONObject): Pair<Int, String> {
        val csrf = (URL("http://127.0.0.1:$port/csrf-token").openConnection() as HttpURLConnection).apply {
            connectTimeout = 3000
            readTimeout = 5000
        }
        val token: String
        val cookie: String
        try {
            val status = csrf.responseCode
            val response = (if (status == 200) csrf.inputStream else csrf.errorStream)?.bufferedReader()
                ?.use { it.readText() }.orEmpty()
            require(status == 200) { "SillyTavern CSRF endpoint returned $status" }
            token = JSONObject(response).getString("token")
            cookie = csrf.getHeaderFields()["Set-Cookie"].orEmpty().joinToString("; ") {
                it.substringBefore(';')
            }
        } finally { csrf.disconnect() }

        val connection = (URL("http://127.0.0.1:$port$path").openConnection() as HttpURLConnection).apply {
            requestMethod = "POST"
            connectTimeout = 3000
            readTimeout = 5000
            doOutput = true
            setRequestProperty("Content-Type", "application/json; charset=utf-8")
            setRequestProperty("X-CSRF-Token", token)
            if (cookie.isNotBlank()) setRequestProperty("Cookie", cookie)
        }
        return try {
            connection.outputStream.use { it.write(body.toString().toByteArray(Charsets.UTF_8)) }
            val status = connection.responseCode
            status to (if (status in 200..299) connection.inputStream else connection.errorStream)
                ?.bufferedReader()?.use { it.readText() }.orEmpty()
        } finally { connection.disconnect() }
    }
}
