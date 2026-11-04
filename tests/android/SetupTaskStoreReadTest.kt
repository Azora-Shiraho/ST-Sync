package stsync.android

import android.content.ContextWrapper
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.file.Files

fun main() {
    val root = Files.createTempDirectory("stsync-task-read-").toFile()
    try {
        val context = object : ContextWrapper(null) { override fun getFilesDir(): File = root }
        val store = SetupTaskStore(context)
        val file = File(root, "setup/tasks.json")
        check(store.tasks().isEmpty())
        val task = SetupTask("task-0", "folder", "install", "succeeded", "complete", "completed")
        val record = store.encode(task)
        val valid = JSONObject().put("schema", 1).put("tasks", JSONArray().put(record)).toString()
        for (invalid in listOf("{broken", "{}", JSONObject().put("schema", 1).put("tasks", JSONArray().put(record).put(record)).toString())) {
            file.writeText(invalid)
            check(runCatching { store.tasks() }.isFailure)
            check(runCatching { store.create(task.copy(id = "new-recovery", source = "recovery", operation = "recover_pending")) }.isFailure)
            check(file.readText() == invalid)
        }
        file.writeText(valid)
        check(store.tasks().single().state == "succeeded")
        val completed = File(root, "embedded/recovery/task-0/pending.json").apply { parentFile.mkdirs(); writeText("{}") }
        check(runCatching { store.create(task.copy(state = "queued")) }.isFailure)
        check(file.readText() == valid && completed.readText() == "{}")
        val pending = File(root, "embedded/recovery/missing-owner/pending.json").apply { parentFile.mkdirs(); writeText("{}") }
        check(runCatching { store.create(task.copy(id = "new-recovery", source = "recovery", operation = "recover_pending")) }.isFailure)
        check(file.readText() == valid && pending.readText() == "{}")
        println("Real SetupTaskStore rejects corrupt/duplicate history and missing pending owners before atomic writes")
    } finally { root.deleteRecursively() }
}
