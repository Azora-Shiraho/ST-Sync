package stsync.android

import android.content.Context
import android.content.ContextWrapper
import java.io.File

object DeploymentCheck {
    fun run(context: Context) {
        require(BuildConfig.APPLICATION_ID.endsWith(".layoutqa"))
        stsync.bridge.StsyncBridge.load()
        val isolated = object : ContextWrapper(context) {
            override fun getFilesDir(): File = File(context.filesDir, "deployment-check-${java.util.UUID.randomUUID()}").apply { mkdirs() }
        }
        // Fix the root once: every adapter must use the same isolated identity.
        val root = isolated.filesDir
        val testContext = object : ContextWrapper(context) { override fun getFilesDir(): File = root }
        val lines = mutableListOf<String>()
        fun check(name: String, action: () -> Unit) {
            runCatching(action).onSuccess { lines += "PASS $name" }.onFailure { lines += "FAIL $name ${it.javaClass.simpleName}: ${it.message}" }
        }
        val runtime = File(root, "embedded")
        val characters = File(runtime, "data/default-user/characters").apply { mkdirs() }
        File(runtime, "data/default-user/settings.json").writeText("{}")
        File(runtime, "desired-state").writeText("stopped")
        val card = File(context.filesDir, "embedded/tavern/default/content/default_Seraphina.png").readBytes()
        val inbox = NativeInbox(testContext)
        fun receive(bytes: ByteArray): String {
            val digest = "sha256:" + NativeInbox.sha256Hex(bytes)
            val writer = inbox.begin("qa-peer", "qa-mapping", "qa-root", NativeInbox.Entry("qa-card.png", bytes.size.toLong(), digest, 0), 1)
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
        check("valid card") { require(CharacterCard.validate(inbox.verifiedContent(task).second)) }
        check("save confirmation required") { require(runCatching { deployment.deploy(deployment.preview(task), false, false) }.isFailure) }
        check("new character and verified baseline") {
            val preview = deployment.preview(task)
            deployment.deploy(preview, true, false)
            require(File(characters, "qa-card.png").readBytes().contentEquals(card))
            require(org.json.JSONObject(File(runtime, "deployments/baselines/${preview.scope}/${preview.name}.json").readText()).getString("source_digest") == preview.receivedDigest)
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
            require(File(runtime, "deployments/$attempt/backup.png").readText() == "changed")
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
        check("CRC damage rejected") {
            val damaged = File(root, "damaged.png")
            damaged.writeBytes(card.copyOf().also { it[20] = (it[20].toInt() xor 1).toByte() })
            require(!CharacterCard.validate(damaged))
        }
        check("corrupt content blocked") { val invalid = receive("invalid".toByteArray()); require(runCatching { deployment.preview(invalid) }.isFailure) }
        File(context.filesDir, "deployment-check.txt").writeText(lines.joinToString("\n") + "\nroot=${root.absolutePath}\n")
    }
}
