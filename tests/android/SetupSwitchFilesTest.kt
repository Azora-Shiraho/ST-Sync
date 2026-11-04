package stsync.android

import java.nio.file.Files
import java.io.File

/** Host-JVM regression test; no Android SDK, native runtime or device needed. */
fun main() {
    fun scenario(oldMoved: Boolean, newMoved: Boolean, hadOld: Boolean, restoring: Boolean = false) {
        val root = Files.createTempDirectory("stsync-switch-test").toFile()
        try {
            val staged = File(root, if (restoring) "recovery/previous/tavern" else "prepare-test")
            staged.parentFile.mkdirs()
            val old = File(root, "recovery/test/tavern")
            val active = File(root, "tavern")
            val data = File(root, "data/profile.json").apply { parentFile.mkdirs(); writeText("private data") }
            if (hadOld) (if (oldMoved) old else active).apply { mkdirs(); File(this, "server.js").writeText("old") }
            (if (newMoved) active else staged).apply { mkdirs(); File(this, "server.js").writeText("new") }
            repeat(2) { rollbackSourceSwitch(root, staged, old, hadOld) }
            check(File(staged, "server.js").readText() == "new")
            check(if (hadOld) File(active, "server.js").readText() == "old" else !active.exists())
            check(data.readText() == "private data")
        } finally { root.deleteRecursively() }
    }
    scenario(false, false, true) // Journal committed, no rename yet.
    scenario(true, false, true) // Old moved, new not activated.
    scenario(true, true, true) // New active, metadata/config not committed.
    scenario(false, false, false) // First install, not yet activated.
    scenario(false, true, false) // First install interrupted after activation.
    scenario(false, false, true, true) // Restore journal, before either rename.
    scenario(true, false, true, true) // Restore interrupted after displacing current.
    scenario(true, true, true, true) // Restore interrupted after activating backup.
    val pinned = "06bde939fb1e9c4c8d8641d810f0a916b5bce127"
    requireVerifiedSourceCommit(pinned, pinned)
    requireVerifiedSourceCommit(pinned.uppercase(), pinned)
    check(runCatching { requireVerifiedSourceCommit("a".repeat(40), pinned) }.isFailure)
    check(runCatching { requireVerifiedSourceCommit("release", pinned) }.isFailure)
    val root = Files.createTempDirectory("stsync-switch-invalid").toFile()
    try {
        val rejected = runCatching { rollbackSourceSwitch(root, File(root, "../escape"), File(root, "old"), false) }.isFailure
        check(rejected)
        requireNoPendingSourceSwitch(root)
        val journal = File(root, "recovery/test/pending.json").apply { parentFile.mkdirs(); writeText("{}") }
        check(runCatching { requireNoPendingSourceSwitch(root) }.isFailure)
        check(journal.renameTo(File(journal.parentFile, "pending.json.bak")))
        check(runCatching { requireNoPendingSourceSwitch(root) }.isFailure)
    } finally { root.deleteRecursively() }
    println("PASS: eight install/restore interruption boundaries, idempotence, old data, path rejection, and pinned update trust")
}
