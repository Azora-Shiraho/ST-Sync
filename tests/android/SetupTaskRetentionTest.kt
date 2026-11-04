package stsync.android

import java.io.File
import java.nio.file.Files
import java.time.Instant

private var historyChecks = 0
private fun checkHistory(value: Boolean) { check(value); historyChecks++ }
private fun rejectHistory(action: () -> Unit) = checkHistory(runCatching(action).isFailure)

private fun checkInterruptedJournalCleanup() {
    val cleanupOrder = listOf("pending.json.new", "pending.json.bak", "pending.json")
    val layouts = listOf(
        cleanupOrder, cleanupOrder.drop(1), listOf("pending.json.new", "pending.json"),
        cleanupOrder.take(2), listOf("pending.json"), listOf("pending.json.bak"),
    )
    for (layout in layouts) for (state in listOf("succeeded", "interrupted")) {
        for (failure in listOf("crash_after_delete", "delete_refused")) for (boundary in 1..layout.size) {
            val root = Files.createTempDirectory("stsync-journal-cleanup-").toFile()
            try {
                val directory = File(root, "recovery/task").apply { mkdirs() }
                layout.forEach { File(directory, it).writeText("journal-$it") }
                val active = File(root, "tavern/server.js").apply { parentFile.mkdirs(); writeText("new source") }
                val old = File(directory, "tavern/server.js").apply { parentFile.mkdirs(); writeText("old source") }
                val staged = File(root, "prepare-task")
                val original = File(root, "source/server.js").apply { parentFile.mkdirs(); writeText("original source") }
                val data = File(root, "data/card.json").apply { parentFile.mkdirs(); writeText("user data") }
                val runtime = File(directory, "runtime.json").apply { writeText("runtime recovery metadata") }
                val decision = setupSwitchRecoveryDecision(state)
                fun recoverFiles() {
                    if (decision == SetupSwitchRecoveryDecision.ROLLBACK) {
                        rollbackSourceSwitch(root, staged, old.parentFile, true)
                    }
                }
                fun checkFiles() {
                    checkHistory(active.readText() == if (state == "succeeded") "new source" else "old source")
                    checkHistory(if (state == "succeeded") old.readText() == "old source" && !staged.exists()
                        else !old.exists() && File(staged, "server.js").readText() == "new source")
                    checkHistory(original.readText() == "original source" && data.readText() == "user data" &&
                        runtime.readText() == "runtime recovery metadata")
                }
                requireCommittedSetupSwitchJournal(directory)
                recoverFiles()
                val attempted = mutableListOf<String>()
                rejectHistory {
                    clearSetupSwitchJournal(directory) { file ->
                        attempted += file.name
                        if (attempted.size == boundary && failure == "delete_refused") false else {
                            check(file.delete())
                            if (attempted.size == boundary) error("simulated process termination after journal deletion")
                            true
                        }
                    }
                }
                checkHistory(attempted == layout.take(boundary))
                val deleted = boundary - if (failure == "delete_refused") 1 else 0
                val remaining = layout.drop(deleted)
                checkHistory(cleanupOrder.filter { File(directory, it).exists() } == remaining)
                checkHistory(remaining.all { File(directory, it).readText() == "journal-$it" })
                checkFiles()
                checkHistory(pendingSetupTaskIds(root) == if (remaining.isEmpty()) emptySet() else setOf("task"))
                if (remaining.isNotEmpty()) {
                    // A partial cleanup must never strand only an uncommitted .new file.
                    requireCommittedSetupSwitchJournal(directory)
                    checkHistory(setupSwitchRecoveryDecision(state) == decision)
                    recoverFiles()
                }
                clearSetupSwitchJournal(directory)
                clearSetupSwitchJournal(directory)
                checkHistory(!hasPendingSourceSwitch(root))
                checkFiles()
            } finally { root.deleteRecursively() }
        }
    }
}

fun main() {
    val rows = (0..128).map { SetupTaskHistoryStamp("task-$it", Instant.EPOCH.plusSeconds(it.toLong()).toString()) }
    val retained = retainedSetupTaskIds(rows.take(128).reversed() + rows.last(), emptySet(), setOf("task-128"))
    checkHistory(retained.size == 128 && "task-128" in retained && "task-127" in retained && "task-0" !in retained)
    val pinned = retainedSetupTaskIds(rows, setOf("task-0"), setOf("task-128"))
    checkHistory(pinned.size == 128 && "task-0" in pinned && "task-128" in pinned && "task-1" !in pinned)
    val allPending = rows.take(128).mapTo(mutableSetOf()) { it.id }
    checkHistory(retainedSetupTaskIds(rows, allPending, setOf("task-128")).size == 129)
    checkHistory(retainedSetupTaskIds(rows, rows.mapTo(mutableSetOf()) { it.id }).size == 129)
    val recovered = rows.map { if (it.id == "task-0") it.copy(updatedAt = Instant.EPOCH.plusSeconds(130).toString()) else it }
    checkHistory("task-0" in retainedSetupTaskIds(recovered, emptySet(), setOf("task-128")))
    rejectHistory { retainedSetupTaskIds(rows, setOf("missing")) }
    rejectHistory { retainedSetupTaskIds(rows + rows.first(), emptySet()) }
    rejectHistory { retainedSetupTaskIds(listOf(SetupTaskHistoryStamp("", "")), emptySet()) }
    rejectHistory { retainedSetupTaskIds(listOf(SetupTaskHistoryStamp("bad", "invalid time")), emptySet()) }
    val fractional = listOf(SetupTaskHistoryStamp("whole", "2026-01-01T00:00:00Z"),
        SetupTaskHistoryStamp("fraction", "2026-01-01T00:00:00.100Z"))
    checkHistory(retainedSetupTaskIds(fractional, emptySet(), limit = 1) == setOf("fraction"))
    checkHistory(retainedSetupTaskIds(listOf(SetupTaskHistoryStamp("legacy", "")), setOf("legacy")) == setOf("legacy"))

    val root = Files.createTempDirectory("stsync-task-retention-").toFile()
    try {
        val history = File(root, "tasks.json")
        checkHistory(readCommittedSetupTaskHistory(history) == null)
        val newHistory = File(root, "tasks.json.new").apply { writeText("uncommitted") }
        rejectHistory { readCommittedSetupTaskHistory(history) }
        checkHistory(newHistory.readText() == "uncommitted")
        history.writeText("committed")
        checkHistory(readCommittedSetupTaskHistory(history)!!.decodeToString() == "committed")
        checkHistory(newHistory.readText() == "uncommitted")
        val backup = File(root, "tasks.json.bak").apply { writeText("backup committed") }
        checkHistory(readCommittedSetupTaskHistory(history)!!.decodeToString() == "backup committed")
        checkHistory(history.readText() == "committed" && backup.readText() == "backup committed")
        val brokenHistory = File(root, "broken-history.json")
        Files.createSymbolicLink(brokenHistory.toPath(), File(root, "missing-history").toPath())
        rejectHistory { readCommittedSetupTaskHistory(brokenHistory) }
        val brokenRoot = File(root, "broken-root").apply { mkdirs() }
        Files.createSymbolicLink(File(brokenRoot, "recovery").toPath(), File(root, "missing-recovery").toPath())
        rejectHistory { pendingSetupTaskIds(brokenRoot) }
        val brokenJournalRoot = File(root, "broken-journal-root")
        val brokenJournal = File(brokenJournalRoot, "recovery/task/pending.json").apply { parentFile.mkdirs() }
        Files.createSymbolicLink(brokenJournal.toPath(), File(root, "missing-journal").toPath())
        rejectHistory { pendingSetupTaskIds(brokenJournalRoot) }

        checkHistory(pendingSetupTaskIds(root).isEmpty())
        val completedJournal = File(root, "recovery/task-0/pending.json").apply { parentFile.mkdirs(); writeText("committed journal") }
        val backupJournal = File(root, "recovery/task-1/pending.json.bak").apply { parentFile.mkdirs(); writeText("backup journal") }
        val newJournal = File(root, "recovery/task-2/pending.json.new").apply { parentFile.mkdirs(); writeText("uncommitted journal") }
        checkHistory(pendingSetupTaskIds(root) == setOf("task-0", "task-1", "task-2"))
        checkHistory(retainedSetupTaskIds(rows, pendingSetupTaskIds(root)).containsAll(listOf("task-0", "task-1", "task-2")))
        requireCommittedSetupSwitchJournal(completedJournal.parentFile)
        requireCommittedSetupSwitchJournal(backupJournal.parentFile)
        rejectHistory { requireCommittedSetupSwitchJournal(newJournal.parentFile) }
        checkHistory(newJournal.readText() == "uncommitted journal")

        val active = File(root, "tavern/server.js").apply { parentFile.mkdirs(); writeText("completed new source") }
        val old = File(root, "recovery/task-0/tavern/server.js").apply { parentFile.mkdirs(); writeText("old source") }
        val data = File(root, "data/card.json").apply { parentFile.mkdirs(); writeText("old user data") }
        val staged = File(root, "prepare-task-0")
        // Creating the 129th task must not lose the authoritative success of a pending owner.
        val saved = retainedSetupTaskIds(rows, setOf("task-0"), setOf("task-128"))
        val states = mapOf("task-0" to "succeeded")
        val state = states["task-0".takeIf { it in saved }]
        checkHistory(setupSwitchRecoveryDecision(state) == SetupSwitchRecoveryDecision.KEEP_COMPLETED)
        clearSetupSwitchJournal(completedJournal.parentFile)
        checkHistory(active.readText() == "completed new source" && old.readText() == "old source" && !staged.exists())
        for (unknown in listOf(null, "", "unknown")) {
            rejectHistory {
                if (setupSwitchRecoveryDecision(unknown) == SetupSwitchRecoveryDecision.ROLLBACK) {
                    rollbackSourceSwitch(root, staged, old.parentFile, true)
                }
            }
            checkHistory(active.readText() == "completed new source" && old.readText() == "old source")
        }
        checkHistory(setupSwitchRecoveryDecision("interrupted") == SetupSwitchRecoveryDecision.ROLLBACK)
        rollbackSourceSwitch(root, staged, old.parentFile, true)
        checkHistory(active.readText() == "old source" && File(staged, "server.js").readText() == "completed new source")
        checkHistory(data.readText() == "old user data")
    } finally { root.deleteRecursively() }
    checkInterruptedJournalCleanup()
    println("Setup task history retention, pending pins, uncertain-state refusal, and crash-layout checks passed ($historyChecks checks)")
}
