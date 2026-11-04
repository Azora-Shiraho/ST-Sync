package stsync.android

import android.content.ContextWrapper
import org.json.JSONObject
import java.io.File
import java.nio.file.Files

fun main() {
    val root = Files.createTempDirectory("stsync-bootstrap-import-").toFile()
    try {
        val context = object : ContextWrapper(null) { override fun getFilesDir(): File = root }
        val taskStore = SetupTaskStore(context)
        val legacy = JSONObject().put("id", "old").put("source", "github").put("operation", "install")
            .put("state", "queued").put("stage", "queued").put("detail", "old task")
        val old = taskStore.decode(legacy)
        check(old.bootstrapJobId.isEmpty() && old.bootstrapAttemptId.isEmpty() && old.bootstrapTargetToken.isEmpty())
        check(old.source == "github" && old.operation == "install")
        check(old.safEnumerationVersion == 0)
        val folder = old.copy(source = "folder", stagingPath = "/isolated/staging",
            safEnumerationVersion = SETUP_SAF_ENUMERATION_VERSION)
        check(taskStore.decode(taskStore.encode(folder)) == folder)
        check(runCatching { requireVerifiedSetupSafStaging(folder.stagingPath, old.safEnumerationVersion) }.isFailure)
        val enumerationOnly = taskStore.decode(taskStore.encode(folder.copy(safEnumerationVersion = 1)))
        check(enumerationOnly.safEnumerationVersion == 1)
        check(runCatching { requireVerifiedSetupSafStaging(enumerationOnly.stagingPath, enumerationOnly.safEnumerationVersion) }.isFailure)
        val new = old.copy(source = AndroidSetupManager.BOOTSTRAP_SOURCE, bootstrapJobId = "job",
            bootstrapAttemptId = "attempt", bootstrapTargetToken = "token")
        check(taskStore.decode(taskStore.encode(new)) == new)
        val original = File(root, "embedded/tavern/server.js").apply { parentFile.mkdirs(); writeText("old source") }
        val oldData = File(root, "old-data/card.json").apply { parentFile.mkdirs(); writeText("old user data") }
        val originals = mapOf("server.js" to "new source", "package.json" to "{}", "package-lock.json" to "{}", "data/card.json" to "incoming data")
        val descriptor = BootstrapVerifiedJob("job", "peer", "mapping", "root", "snapshot", "scope", "index", 4, 27,
            listOf(BootstrapCategorySummary("source", 3, 14), BootstrapCategorySummary("user_data", 1, 13)))
        val source = object : BootstrapImportSource {
            override fun describe(jobId: String, check: () -> Unit): BootstrapVerifiedJob { check(); require(jobId == "job"); return descriptor }
            override fun copy(jobId: String, destination: File, check: () -> Unit): File {
                require(!destination.exists() && destination.mkdirs())
                originals.forEach { (path, text) -> check(); val file = BootstrapFiles.child(destination, path); file.parentFile.mkdirs(); file.writeText(text) }
                return destination
            }
            override fun verify(jobId: String, destination: File, generatedDependencies: Boolean, check: () -> Unit) {
                originals.forEach { (path, text) -> check(); require(BootstrapFiles.child(destination, path).readText() == text) }
            }
            override fun copyData(jobId: String, destination: File, check: () -> Unit): File {
                check(); require(!destination.exists() && destination.mkdir()); File(destination, "card.json").writeText("incoming data"); return destination
            }
            override fun verifyData(jobId: String, destination: File, check: () -> Unit) {
                check(); require(File(destination, "card.json").readText() == "incoming data")
            }
        }
        val adapterRoot = File(root, "embedded/bootstrap-imports")
        val adapter = BootstrapImportAdapter(adapterRoot, source)
        val prepared = adapter.prepare("job")
        check(adapter.reopen("job", prepared.attemptId).sourceDirectory == prepared.sourceDirectory)
        check(original.readText() == "old source" && oldData.readText() == "old user data")
        val second = adapter.prepare("job")
        check(second.attemptId != prepared.attemptId && second.sourceDirectory != prepared.sourceDirectory)
        File(second.dataDirectory, "card.json").writeText("corrupt")
        check(runCatching { adapter.reopen("job", second.attemptId) }.isFailure)
        File(prepared.sourceDirectory, "server.js").writeText("corrupt")
        check(runCatching { adapter.reopen("job", prepared.attemptId) }.isFailure)
        check(runCatching { adapter.reopen("job", "../outside") }.isFailure)
        check(runCatching { adapter.prepare("unverified-job") }.isFailure)
        var calls = 0
        check(runCatching { adapter.prepare("job") { if (++calls == 5) error("cancelled") } }.isFailure)
        check(adapterRoot.listFiles()!!.any { it.isDirectory && !File(it, "prepared.json").exists() })
        check(original.readText() == "old source" && oldData.readText() == "old user data")
        println("Bootstrap adapter identity, fresh copies, tamper, cancellation, old-data protection, and SetupTask migration passed")
    } finally { root.deleteRecursively() }
}
