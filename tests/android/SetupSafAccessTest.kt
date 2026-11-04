package stsync.android

import android.database.MatrixCursor
import android.net.Uri
import android.os.Bundle
import android.provider.DocumentsContract
import java.io.File
import java.nio.file.Files
import java.util.concurrent.CancellationException

private val safTree = Uri.parse("content://stsync.test/tree/root")
private val safColumns = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID,
    DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
    DocumentsContract.Document.COLUMN_SIZE)
private const val fileType = "application/octet-stream"
private val directoryType = DocumentsContract.Document.MIME_TYPE_DIR
private var assertions = 0

private fun verify(value: Boolean) { check(value); assertions++ }

private fun rejected(text: String? = null, action: () -> Unit) {
    val error = runCatching(action).exceptionOrNull()
    verify(error != null && (text == null || error.message.orEmpty().contains(text)))
}

private fun listing(vararg rows: Array<out Any?>, extras: () -> Bundle = { Bundle.EMPTY }): MatrixCursor =
    object : MatrixCursor(safColumns) { override fun getExtras(): Bundle = extras() }.apply {
        rows.forEach { row -> addRow(Array(safColumns.size) { index -> row.getOrNull(index) }) }
    }

private fun read(cursor: MatrixCursor?, limit: Int = 100_000, check: () -> Unit = {}): List<SetupSafEntry> =
    readSetupSafChildren(safTree, safTree, check, limit) { uri, projection ->
        verify(uri.toString() == "content://stsync.test/tree/root/document/root/children")
        verify(projection.contentEquals(safColumns))
        cursor
    }

private fun entry(id: String, name: String = id, directory: Boolean = true) =
    SetupSafEntry(name, DocumentsContract.buildDocumentUriUsingTree(safTree, id), directory)

private fun markers(prefix: String) = listOf("server.js", "package-lock.json", "package.json")
    .map { entry("$prefix/$it", it, false) }

fun main() {
    rejected("完整读取") { read(null) }
    val empty = listing()
    verify(read(empty).isEmpty())
    verify(empty.isClosed)
    val valid = listing(arrayOf("root/file", "中文.json", fileType), arrayOf("root/data", "data", directoryType))
    val entries = read(valid, 2)
    verify(entries.size == 2 && entries[0].name == "中文.json" && !entries[0].isDirectory && entries[1].isDirectory)
    verify(valid.isClosed)

    val invalidRows = listOf(
        arrayOf(null, "ok", fileType), arrayOf("", "ok", fileType), arrayOf(" ", "ok", fileType),
        arrayOf("bad\u0000id", "ok", fileType), arrayOf("id", null, fileType), arrayOf("id", "", fileType),
        arrayOf("id", ".", fileType), arrayOf("id", "..", fileType), arrayOf("id", "a/b", fileType),
        arrayOf("id", "a\\b", fileType), arrayOf("id", "bad\u0000name", fileType),
        arrayOf("id", "ok", null), arrayOf("id", "ok", ""), arrayOf("id", "ok", " "),
    )
    invalidRows.forEach { invalid ->
        val cursor = listing(arrayOf("good", "good", fileType), invalid)
        rejected { read(cursor) }
        verify(cursor.isClosed)
    }
    listOf(
        arrayOf("other", "same", fileType),
        arrayOf("same-id", "other", fileType),
    ).forEach { duplicate ->
        val cursor = listing(arrayOf("same-id", "same", fileType), duplicate)
        rejected("重复") { read(cursor) }
        verify(cursor.isClosed)
    }
    val overLimit = listing(arrayOf("1", "1", fileType), arrayOf("2", "2", fileType), arrayOf("3", "3", fileType))
    rejected("条目数量") { read(overLimit, 2) }
    verify(overLimit.isClosed)

    for (field in listOf(DocumentsContract.EXTRA_LOADING, DocumentsContract.EXTRA_ERROR)) {
        val extras = Bundle().apply {
            if (field == DocumentsContract.EXTRA_LOADING) putBoolean(field, true) else putString(field, "provider error")
        }
        val cursor = listing(arrayOf("cached", "cached", fileType), extras = { extras })
        rejected { read(cursor) }
        verify(cursor.isClosed)
    }
    var extraReads = 0
    val lateError = listing(arrayOf("cached", "cached", fileType), extras = {
        Bundle().apply { if (++extraReads > 1) putString(DocumentsContract.EXTRA_ERROR, "late error") }
    })
    rejected { read(lateError) }
    verify(lateError.isClosed && extraReads == 2)
    val missingColumns = MatrixCursor(arrayOf("missing"))
    rejected { read(missingColumns) }
    verify(missingColumns.isClosed)
    val brokenCursor = object : MatrixCursor(safColumns) {
        override fun onMove(oldPosition: Int, newPosition: Int): Boolean = error("cursor failed")
    }.apply { addRow(arrayOf("id", "name", fileType, null)) }
    rejected("cursor failed") { read(brokenCursor) }
    verify(brokenCursor.isClosed)
    val truncatedCursor = object : MatrixCursor(safColumns) {
        override fun onMove(oldPosition: Int, newPosition: Int): Boolean = false
    }.apply { addRow(arrayOf("id", "name", fileType, null)) }
    rejected("未读取完整") { read(truncatedCursor) }
    verify(truncatedCursor.isClosed)
    val cancelled = listing(arrayOf("1", "1", fileType))
    var checks = 0
    rejected("cancelled") { read(cancelled, check = { if (++checks == 2) throw CancellationException("cancelled") }) }
    verify(cancelled.isClosed)

    val tree = mutableMapOf("root" to listOf(entry("first"), entry("second")),
        "first" to markers("first"), "second" to markers("second"))
    fun scan(maxDepth: Int = 8, maxDirectories: Int = 20_000, check: () -> Unit = {}) =
        scanSetupSafCandidates(safTree, setOf("node_modules"), check, maxDepth, maxDirectories) {
            tree[setupSafDocumentId(safTree, it)] ?: error("listing unavailable")
        }
    verify(scan(maxDepth = 1, maxDirectories = 3).map { it.relativePath } == listOf("first", "second"))
    rejected("层级") { scan(maxDepth = 0) }
    rejected("目录数量") { scan(maxDirectories = 2) }
    tree.remove("second")
    rejected("listing unavailable") { scan() }
    tree["second"] = listOf(entry("nested"))
    tree["nested"] = markers("nested")
    rejected("层级") { scan(maxDepth = 1) }
    tree["second"] = listOf(entry("root", "cycle"))
    rejected("循环") { scan() }
    tree["second"] = listOf(entry("first", "alias"))
    rejected("重复") { scan() }
    tree["root"] = listOf(entry("excluded", "node_modules"))
    verify(scan(maxDepth = 0, maxDirectories = 1).isEmpty())
    tree["root"] = markers("root").map { it.copy(isDirectory = true) }
    rejected("listing unavailable") { scan() }
    tree["root"] = markers("root")
    verify(scan(maxDepth = 0, maxDirectories = 1).single().relativePath.isEmpty())
    rejected("scan cancelled") { scan(check = { throw CancellationException("scan cancelled") }) }

    val candidate = SafTavernCandidate("first", entry("first").uri)
    val initial = SetupSafSelection().begin(safTree)
    verify(initial.scanning && initial.candidates.isEmpty() && initial.confirmedTree(initial.generation, candidate) == null)
    val ready = initial.complete(initial.generation, listOf(candidate))
    verify(ready.confirmedTree(initial.generation, candidate) == safTree)
    val otherTree = Uri.parse("content://stsync.test/tree/other")
    val newer = ready.begin(otherTree)
    verify(newer.scanning && newer.candidates.isEmpty() && newer.tree == otherTree)
    verify(newer.complete(initial.generation, listOf(candidate)) == newer)
    verify(newer.fail(initial.generation) == newer && newer.clear(initial.generation) == newer)
    verify(newer.confirmedTree(initial.generation, candidate) == null)
    val failed = newer.fail(newer.generation)
    verify(!failed.scanning && failed.tree == null && failed.candidates.isEmpty())
    val sameTreeRetry = newer.begin(otherTree)
    verify(sameTreeRetry.complete(newer.generation, listOf(candidate)) == sameTreeRetry)
    val closed = ready.clear(ready.generation)
    verify(closed.tree == null && closed.candidates.isEmpty() && !closed.scanning)
    verify(closed.confirmedTree(ready.generation, candidate) == null)
    verify(closed.complete(ready.generation, listOf(candidate)) == closed)
    val cancelledSelection = newer.begin(null)
    verify(!cancelledSelection.scanning && cancelledSelection.tree == null && cancelledSelection.candidates.isEmpty())
    verify(cancelledSelection.complete(newer.generation, listOf(candidate)) == cancelledSelection)

    // Defaults must exercise the production boundaries, not just small injected limits.
    tree.clear()
    for (depth in 0..8) tree[if (depth == 0) "root" else "d$depth"] =
        if (depth == 8) markers("d8") else listOf(entry("d${depth + 1}"))
    verify(scan().single().relativePath.split('/').size == 8)
    tree["d8"] = listOf(entry("d9"))
    tree["d9"] = markers("d9")
    rejected("层级") { scan() }
    tree.clear()
    tree["root"] = (1..19_999).map { entry("d$it") }
    for (index in 1..20_000) tree["d$index"] = emptyList()
    verify(scan().isEmpty())
    tree["root"] = tree.getValue("root") + entry("d20000")
    rejected("目录数量") { scan() }

    requireVerifiedSetupSafStaging("", 0)
    requireVerifiedSetupSafStaging("/isolated/verified", SETUP_SAF_ENUMERATION_VERSION)
    rejected("旧暂存保持保留") { requireVerifiedSetupSafStaging("/isolated/legacy", 0) }
    verify(setupSafStagingRequiresReimport("/isolated/enumeration-only", 1))
    rejected("重新选择") { requireVerifiedSetupSafStaging("/isolated/enumeration-only", 1) }
    rejected("重新选择") { requireVerifiedSetupSafStaging("/isolated/future", SETUP_SAF_ENUMERATION_VERSION + 1) }
    val isolated = Files.createTempDirectory("stsync-saf-staging-").toFile()
    try {
        val original = File(isolated, "source/data/card.json").apply { parentFile.mkdirs(); writeText("source user data") }
        val oldStage = File(isolated, "embedded/prepare-task/data/card.json").apply { parentFile.mkdirs(); writeText("old staged user data") }
        val first = createSetupSafStaging(File(isolated, "embedded"), "task")
        val partial = File(first, "partial.json").apply { writeText("partial data") }
        val second = createSetupSafStaging(File(isolated, "embedded"), "task")
        verify(first != second && first.isDirectory && second.isDirectory)
        rejected("重新选择") { requireVerifiedSetupSafStaging(oldStage.parent, 0) }
        verify(original.readText() == "source user data" && oldStage.readText() == "old staged user data")
        verify(partial.readText() == "partial data")
    } finally { isolated.deleteRecursively() }
    println("SAF fail-closed listing, complete-scan limits, selection generations, legacy-staging gate, and no-delete staging passed ($assertions checks)")
}
