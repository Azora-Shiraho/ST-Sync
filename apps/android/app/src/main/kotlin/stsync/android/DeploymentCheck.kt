package stsync.android

import android.content.Context
import android.content.ContextWrapper
import java.io.File
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket

object DeploymentCheck {
    fun run(context: Context) {
        require(BuildConfig.APPLICATION_ID.endsWith(".layoutqa"))
        stsync.bridge.StsyncBridge.load()
        val isolated = object : ContextWrapper(context) {
            private val testRoot = File(context.filesDir, "deployment-check-${java.util.UUID.randomUUID()}").apply { mkdirs() }
            override fun getFilesDir(): File = testRoot
            override fun getSharedPreferences(name: String, mode: Int) =
                context.getSharedPreferences("${testRoot.name}-$name", mode)
        }
        // Fix the root once: every adapter must use the same isolated identity.
        val root = isolated.filesDir
        val testContext = object : ContextWrapper(context) { override fun getFilesDir(): File = root }
        val lines = mutableListOf<String>()
        fun check(name: String, action: () -> Unit) {
            runCatching(action).onSuccess { lines += "PASS $name" }.onFailure {
                lines += "FAIL $name ${it.javaClass.simpleName}: ${it.message}\n${it.stackTraceToString()}"
            }
        }
        val runtime = File(root, "embedded")
        val userRoot = File(runtime, "data/default-user").apply { mkdirs() }
        val characters = File(userRoot, "characters").apply { mkdirs() }
        File(userRoot, "settings.json").writeText(
            "{\"device_pref\":true,\"theme\":\"dark\",\"api_key\":\"device-secret\",\"shared\":{\"mode\":\"desktop\"}}",
        )
        File(runtime, "desired-state").writeText("stopped")
        val source = File(runtime, "tavern").apply { mkdirs() }
        File(source, "server.js").writeText("server entry")
        File(source, "package-lock.json").writeText("{}")
        File(source, "default/config.yaml").apply {
            parentFile?.mkdirs()
            writeText("# shipped default configuration\n")
        }
        File(source, ".npmrc").writeText("ignore-scripts=true\nmin-release-age=7\n")
        File(source, "config.yaml").writeText("device-only: true")
        File(source, "secrets.json").writeText("{\"token\":\"private\"}")
        File(source, "public/characters/legacy.png").apply { parentFile?.mkdirs(); writeText("legacy user data") }
        File(source, "node_modules/example/index.js").apply { parentFile?.mkdirs(); writeText("private dependency") }
        File(source, "data/default-user/not-shared.json").apply { parentFile?.mkdirs(); writeText("ignored source data") }
        RuntimeStore(testContext, "embedded").update {
            it.copy(managed = true, state = "stopped", desiredState = "stopped",
                installPath = source.absolutePath, dataRoot = File(runtime, "data").absolutePath, port = 18884)
        }
        val card = context.assets.open("characters/termux-material-card.png").use { it.readBytes() }
        val inbox = NativeInbox(testContext)
        fun receive(bytes: ByteArray, path: String = "qa-card.png"): String {
            val digest = "sha256:" + NativeInbox.sha256Hex(bytes)
            val writer = inbox.begin("qa-peer", "qa-mapping", "qa-root", NativeInbox.Entry(path, bytes.size.toLong(), digest, 0), 1)
            writer.append(bytes)
            return writer.finish(digest).taskId
        }
        val task = receive(card)
        val deployment = CharacterDeployment(testContext)
        check("runtime instance transitions are atomic") {
            val store = RuntimeStore(testContext, "embedded")
            val workers = List(4) { Thread { repeat(20) { store.update { it.copy(generation = it.generation + 1) } } } }
            workers.forEach { it.start() }; workers.forEach { it.join() }
            require(RuntimeStore(testContext, "embedded").instance().generation == 80L)
        }
        check("runtime task history survives reload and host separation") {
            val store = RuntimeStore(testContext, "termux")
            val id = store.operation("runtime.inspect", "submitted")
            store.operation("runtime.inspect", "succeeded", id)
            require(RuntimeStore(testContext, "termux").tasks().single().state == "succeeded")
            require(RuntimeStore(testContext, "embedded").tasks().isEmpty())
        }
        check("retired port blocks stale browser reconnect") {
            val firstPort = EmbeddedHost.reserveFreshPort(testContext, 18884)
            val oldPageListener = ServerSocket(firstPort)
            val nextPort = try { EmbeddedHost.reserveFreshPort(testContext, firstPort) }
            finally { oldPageListener.close() }
            require(nextPort != firstPort && firstPort != 18884 && nextPort != 18884)
            require(runCatching { Socket().use { it.connect(InetSocketAddress("127.0.0.1", firstPort), 250) } }.isFailure)
        }
        check("valid card") { require(CharacterCard.validate(inbox.verifiedContent(task).second)) }
        check("material paths identify safe supported categories") {
            require(TavernMaterial.kind("chats/alice/session.jsonl") == TavernMaterialKind.CHAT)
            require(TavernMaterial.kind("group chats/session.jsonl") == TavernMaterialKind.CHAT)
            require(TavernMaterial.kind("default-user/worlds/lore.json") == TavernMaterialKind.WORLDBOOK)
            require(TavernMaterial.kind("context/default.json") == TavernMaterialKind.PRESET)
            require(TavernMaterial.isShareable("user/files/notes.txt"))
            require(TavernMaterial.isShareable("settings.json"))
            require(TavernMaterial.isShareable("groups/friends.json"))
            require(!TavernMaterial.isShareable("chats/.hidden.jsonl"))
        }
        check("save confirmation required") { require(runCatching { deployment.deploy(deployment.preview(task), false, false) }.isFailure) }
        check("new character and verified baseline") {
            val preview = deployment.preview(task)
            deployment.deploy(preview, true, false)
            require(File(characters, "qa-card.png").readBytes().contentEquals(card))
            val baseline = File(runtime, "deployments/baselines/${preview.scope}/" +
                NativeInbox.sha256Hex(preview.relativePath.toByteArray()) + ".json")
            require(org.json.JSONObject(baseline.readText()).getString("source_digest") == preview.receivedDigest)
            require(deployment.verified(task))
        }
        check("repeat preserves content") { deployment.deploy(deployment.preview(task), true, false); require(File(characters, "qa-card.png").readBytes().contentEquals(card)) }
        check("changed target rejects preview") {
            val preview = deployment.preview(task)
            File(characters, "qa-card.png").writeText("changed")
            require(runCatching { deployment.deploy(preview, true, true) }.isFailure)
        }
        check("unresolved conflict blocked") { require(runCatching { deployment.deploy(deployment.preview(task), true, false) }.isFailure) }
        check("backup and replace") {
            val attempt = deployment.deploy(deployment.preview(task), true, true)
            require(File(runtime, "deployments/$attempt/backup.bin").readText() == "changed")
        }
        check("keep both") { deployment.deploy(deployment.preview(task, "qa-card-copy.png"), true, false); require(File(characters, "qa-card.png").exists() && File(characters, "qa-card-copy.png").exists()) }
        check("path escape blocked") { require(runCatching { deployment.preview(task, "../escape.png") }.isFailure) }
        check("cancelled write preserves target and baseline") {
            val preview = deployment.preview(task, "cancelled.png")
            require(runCatching { deployment.deploy(preview, true, false) { true } }.isFailure)
            require(!File(characters, preview.name).exists())
            require(!File(runtime, "deployments/baselines/${preview.scope}/${preview.name}.json").exists())
        }
        check("write permission loss preserves baseline") {
            val preview = deployment.preview(task, "denied.png")
            require(characters.setWritable(false, false))
            try {
                require(runCatching { deployment.deploy(preview, true, false) }.isFailure)
                require(!File(characters, preview.name).exists())
                require(!File(runtime, "deployments/baselines/${preview.scope}/${preview.name}.json").exists())
            } finally { require(characters.setWritable(true, true)) }
            require(deployment.recover(task, true).startsWith("restored:"))
        }
        check("runtime lease blocks deployment") {
            RuntimeLease.exclusive(testContext) {
                require(runCatching { deployment.deploy(deployment.preview(task), true, false) }.isFailure)
            }
        }
        check("written transaction recovery") {
            val preview = deployment.preview(task, "recovered.png")
            val attempt = deployment.deploy(preview, true, false)
            val journal = File(runtime, "deployments/$attempt/transaction.json")
            val record = org.json.JSONObject(journal.readText()).put("state", "writing")
            journal.writeText(record.toString())
            require(deployment.recover(task, true) == attempt)
            require(deployment.verified(task))
        }
        check("chat JSONL preserves complete records") {
            val bytes = "{\"user_name\":\"QA\"}\n{\"mes\":\"continuation\",\"unknown\":{\"keep\":true}}\n".toByteArray()
            val chatTask = receive(bytes, "chats/alice/20261026.jsonl")
            val preview = deployment.preview(chatTask)
            deployment.deploy(preview, true, false)
            require(File(userRoot, preview.relativePath).readBytes().contentEquals(bytes))
        }
        check("diverged chat keeps both complete files") {
            val path = "chats/alice/20261026.jsonl"
            val remote = "{\"user_name\":\"QA\"}\n{\"mes\":\"phone continuation\",\"unknown\":7}\n".toByteArray()
            val chatTask = receive(remote, path)
            require(runCatching { deployment.deploy(deployment.preview(chatTask), true, false) }.isFailure)
            val occupiedPath = TavernMaterial.forkPath(path)
            File(userRoot, occupiedPath).apply { parentFile?.mkdirs(); writeText("{\"mes\":\"existing fork\"}\n") }
            val forkPreview = deployment.previewFork(chatTask, path)
            val forkPath = forkPreview.relativePath
            require(forkPath == TavernMaterial.forkPath(path, 3))
            deployment.deploy(forkPreview, true, false)
            require(File(userRoot, occupiedPath).readText() == "{\"mes\":\"existing fork\"}\n")
            require(File(userRoot, path).readBytes().contentEquals(
                "{\"user_name\":\"QA\"}\n{\"mes\":\"continuation\",\"unknown\":{\"keep\":true}}\n".toByteArray()))
            require(File(userRoot, forkPath).readBytes().contentEquals(remote))
        }
        check("worldbook and preset JSON deploy as complete files") {
            val worldbook = "{\"entries\":{\"lore\":{\"content\":\"world\",\"custom\":true}}}".toByteArray()
            val preset = "{\"temperature\":0.7,\"unknown\":[1,2,3]}".toByteArray()
            val worldTask = receive(worldbook, "worlds/lorebook.json")
            val presetTask = receive(preset, "context/creative.json")
            deployment.deploy(deployment.preview(worldTask), true, false)
            deployment.deploy(deployment.preview(presetTask), true, false)
            require(File(userRoot, "worlds/lorebook.json").readBytes().contentEquals(worldbook))
            require(File(userRoot, "context/creative.json").readBytes().contentEquals(preset))
        }
        check("settings merge preserves device fields and requires conflict choices") {
            val settingsTask = receive(
                "{\"theme\":\"light\",\"api_key\":\"incoming-secret\",\"shared\":{\"mode\":\"phone\",\"phone_only\":true},\"unknown\":{\"future\":[1,2]}}".toByteArray(),
                "settings.json",
            )
            val pending = deployment.preview(settingsTask)
            require(!pending.ready && pending.conflicts.any { it.path == "/shared/mode" })
            val selected = deployment.preview(settingsTask, settingsResolutions = mapOf("/shared/mode" to "incoming"))
            require(selected.ready && selected.writeDigest != selected.receivedDigest)
            require(selected.preservedTargetFields.contains("/api_key") && selected.preservedTargetFields.contains("/theme"))
            deployment.deploy(selected, true, true)
            val saved = org.json.JSONObject(File(userRoot, "settings.json").readText())
            require(saved.getString("api_key") == "device-secret" && saved.getString("theme") == "dark")
            require(saved.getJSONObject("shared").getString("mode") == "phone")
            require(saved.getJSONObject("shared").getBoolean("phone_only"))
            require(saved.getJSONObject("unknown").getJSONArray("future").length() == 2)
            require(File(runtime, "deployments/settings-baselines/${selected.scope}/" +
                NativeInbox.sha256Hex(selected.relativePath.toByteArray()) + ".json").isFile)
        }
        check("fixed plugin settings sample preserves target secrets") {
            val base = context.assets.open("materials/plugins/settings-baseline.json").bufferedReader().use { it.readText() }
            val target = context.assets.open("materials/plugins/settings-target.json").bufferedReader().use { it.readText() }
            val incoming = context.assets.open("materials/plugins/settings-incoming.json").bufferedReader().use { it.readText() }
            val pendingText = requireNotNull(stsync.bridge.StsyncBridge.mergeTavernSettings(base, target, incoming, "{}"))
            val pending = org.json.JSONObject(pendingText)
            require(!pending.getBoolean("ready"))
            require(pending.getJSONArray("conflicts").getJSONObject(0).getString("path") == "/extensions/sample-extension")
            val resolutions = "{\"/extensions/sample-extension\":\"incoming\"}"
            val resolved = org.json.JSONObject(requireNotNull(
                stsync.bridge.StsyncBridge.mergeTavernSettings(base, target, incoming, resolutions),
            ))
            require(resolved.getBoolean("ready"))
            val merged = resolved.getString("merged_json")
            require(merged.contains("device-secret") && !merged.contains("source-secret"))
            require(merged.contains("incoming_only") && merged.contains("\"theme\":\"dark\""))
            require(merged.contains("\"future\":[1,{\"keep\":true}]"))
        }
        check("fixed plugin chat sample survives a real isolated deployment") {
            val bytes = context.assets.open("materials/plugins/chat.jsonl").use { it.readBytes() }
            val chatTask = receive(bytes, "chats/alice/plugin-fixture.jsonl")
            val preview = deployment.preview(chatTask)
            deployment.deploy(preview, true, false)
            require(File(userRoot, preview.relativePath).readBytes().contentEquals(bytes))
        }
        check("fixed plugin card sample retains extension fields through deployment") {
            val bytes = context.assets.open("materials/plugins/card.png").use { it.readBytes() }
            val cardTask = receive(bytes, "characters/plugin-fixture.png")
            val preview = deployment.preview(cardTask)
            deployment.deploy(preview, true, false)
            val deployed = File(characters, "plugin-fixture.png")
            require(deployed.readBytes().contentEquals(bytes) && CharacterCard.validate(deployed))
        }
        check("fixed plugin user file survives Android isolated deployment") {
            val bytes = context.assets.open("materials/plugins/user-file.json").use { it.readBytes() }
            val fileTask = receive(bytes, "user/files/plugin-fixture.json")
            val preview = deployment.preview(fileTask)
            deployment.deploy(preview, true, false)
            require(File(userRoot, preview.relativePath).readBytes().contentEquals(bytes))
        }
        check("group deployment writes the definition, member, and referenced chats") {
            val groupBytes = "{\"id\":\"friends\",\"members\":[\"bob.png\"],\"chat_id\":\"g-chat-2\",\"chats\":[\"g-chat-1\",\"g-chat-2\"]}".toByteArray()
            val memberBytes = card
            val firstChat = "{\"mes\":\"first\"}\n".toByteArray()
            val secondChat = "{\"mes\":\"second\"}\n".toByteArray()
            val groupTask = receive(groupBytes, "groups/friends.json")
            receive(memberBytes, "characters/bob.png")
            receive(firstChat, "group chats/g-chat-1.jsonl")
            receive(secondChat, "group chats/g-chat-2.jsonl")
            val preview = deployment.preview(groupTask)
            require(preview.ready && preview.bundleItems.size == 4)
            deployment.deploy(preview, true, false)
            require(File(userRoot, "groups/friends.json").readBytes().contentEquals(groupBytes))
            require(File(userRoot, "characters/bob.png").readBytes().contentEquals(memberBytes))
            require(File(userRoot, "group chats/g-chat-1.jsonl").readBytes().contentEquals(firstChat))
            require(File(userRoot, "group chats/g-chat-2.jsonl").readBytes().contentEquals(secondChat))
            require(deployment.verified(groupTask))
        }
        check("group with missing references remains pending") {
            val groupTask = receive(
                "{\"id\":\"pending\",\"members\":[\"missing.png\"],\"chat_id\":\"missing-chat\",\"chats\":[\"missing-chat\"]}".toByteArray(),
                "groups/pending.json",
            )
            val preview = deployment.preview(groupTask)
            require(!preview.ready && preview.unresolvedReferences.isNotEmpty())
            require(runCatching { deployment.deploy(preview, true, true) }.isFailure)
            require(!File(userRoot, "groups/pending.json").exists())
        }
        check("initialization share contains source and safe user data") {
            val userChat = File(userRoot, "chats/alice/seed.jsonl").apply {
                parentFile?.mkdirs(); writeText("{\"mes\":\"seed\"}\n")
            }
            val shares = NativeShares(testContext)
            shares.allowEmbeddedSetup("qa-peer")
            val grant = requireNotNull(shares.grant("qa-peer"))
            val manifest = shares.manifest("qa-peer", grant).associateBy { it.getString("path") }
            require("server.js" in manifest && "package-lock.json" in manifest)
            require("default/config.yaml" in manifest)
            require(".npmrc" in manifest)
            require("data/default-user/chats/alice/seed.jsonl" in manifest)
            require("data/default-user/settings.json" in manifest)
            require(manifest.keys.none { it.startsWith("node_modules/") || it.startsWith("data/default-user/not-shared") })
            require("config.yaml" !in manifest && "secrets.json" !in manifest &&
                "public/characters/legacy.png" !in manifest)
            require(shares.open("qa-peer", grant, "server.js").bufferedReader().use { it.readText() } == "server entry")
            require(shares.open("qa-peer", grant, "default/config.yaml").bufferedReader().use { it.readText() }
                .contains("shipped default configuration"))
            require(shares.open("qa-peer", grant, "data/default-user/chats/alice/seed.jsonl").use { it.readBytes() }
                .contentEquals(userChat.readBytes()))
            File(source, ".npmrc").writeText("//registry.npmjs.org/:_authToken=private\n")
            val afterPrivateConfig = shares.manifest("qa-peer", grant).map { it.getString("path") }.toSet()
            require(".npmrc" !in afterPrivateConfig)
            require(runCatching { shares.open("qa-peer", grant, ".npmrc") }.isFailure)
            lines += "initialization-share-files=${manifest.size}"
            shares.allowEmbeddedData("qa-peer")
            val daily = requireNotNull(shares.grant("qa-peer"))
            val dailyManifest = shares.manifest("qa-peer", daily).map { it.getString("path") }.toSet()
            require("server.js" !in dailyManifest && "chats/alice/seed.jsonl" in dailyManifest)
            require("default/config.yaml" !in dailyManifest)
            require("settings.json" in dailyManifest)
            lines += "daily-share-files=${dailyManifest.size}"
        }
        check("CRC damage rejected") {
            val damaged = File(root, "damaged.png")
            damaged.writeBytes(card.copyOf().also { it[20] = (it[20].toInt() xor 1).toByte() })
            require(!CharacterCard.validate(damaged))
        }
        check("corrupt content blocked") { val invalid = receive("invalid".toByteArray()); require(runCatching { deployment.preview(invalid) }.isFailure) }
        File(context.filesDir, "deployment-check.txt").writeText(lines.joinToString("\n") + "\nroot=${root.absolutePath}\n")
    }
}
