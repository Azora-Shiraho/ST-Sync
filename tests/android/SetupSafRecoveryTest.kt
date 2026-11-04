package stsync.android

import android.database.MatrixCursor
import android.net.Uri
import android.os.Bundle
import android.provider.DocumentsContract
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.nio.file.Files
import java.util.concurrent.CancellationException

private var checks = 0
private fun verifyRecovery(value: Boolean) { check(value); checks++ }
private fun rejectRecovery(action: () -> Unit) = verifyRecovery(runCatching(action).isFailure)

fun main() {
    val tree = Uri.parse("content://stsync.test/tree/root")
    val document = DocumentsContract.buildDocumentUriUsingTree(tree, "root/file")
    val columns = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_SIZE)
    fun metadata(size: Any?, id: String = "root/file") = MatrixCursor(columns).apply { addRow(arrayOf(id, size)) }
    fun readSize(cursor: MatrixCursor?): Long? = readSetupSafSize(tree, document) { uri, projection ->
        verifyRecovery(uri == document && projection.contentEquals(columns))
        cursor
    }
    for (size in listOf(null, 0L, 17L, Long.MAX_VALUE)) {
        val cursor = metadata(size)
        verifyRecovery(readSize(cursor) == size)
        verifyRecovery(cursor.isClosed)
    }
    val absent = MatrixCursor(arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID)).apply { addRow(arrayOf("root/file")) }
    verifyRecovery(readSize(absent) == null && absent.isClosed)
    for (size in listOf(-1L, "17", "not-a-size")) {
        val cursor = metadata(size)
        rejectRecovery { readSize(cursor) }
        verifyRecovery(cursor.isClosed)
    }
    rejectRecovery { readSize(null) }
    val wrongIdentity = metadata(1L, "other")
    rejectRecovery { readSize(wrongIdentity) }
    verifyRecovery(wrongIdentity.isClosed)
    val empty = MatrixCursor(columns)
    rejectRecovery { readSize(empty) }
    verifyRecovery(empty.isClosed)
    val duplicate = metadata(1L).apply { addRow(arrayOf("root/file", 1L)) }
    rejectRecovery { readSize(duplicate) }
    verifyRecovery(duplicate.isClosed)
    val loading = object : MatrixCursor(columns) {
        override fun getExtras() = Bundle().apply { putBoolean(DocumentsContract.EXTRA_LOADING, true) }
    }.apply { addRow(arrayOf("root/file", 1L)) }
    rejectRecovery { readSize(loading) }
    verifyRecovery(loading.isClosed)

    verifyRecovery(requireUnchangedSetupSafSize(null, null) == null)
    verifyRecovery(requireUnchangedSetupSafSize(null, 3L) == 3L)
    verifyRecovery(requireUnchangedSetupSafSize(3L, 3L) == 3L)
    rejectRecovery { requireUnchangedSetupSafSize(3L, 4L) }
    rejectRecovery { requireUnchangedSetupSafSize(3L, null) }
    rejectRecovery { requireSetupSafCopiedSize(3L, 4L) }
    requireSetupSafCopiedSize(3L, null)
    requireSetupSafCopiedSize(3L, 3L)

    val bytes = "source bytes".toByteArray()
    for (size in listOf(null, bytes.size.toLong())) {
        val output = ByteArrayOutputStream()
        verifyRecovery(copySetupSafContent(ByteArrayInputStream(bytes), output, size, bytes.size.toLong()) == bytes.size.toLong())
        verifyRecovery(output.toByteArray().contentEquals(bytes))
    }
    verifyRecovery(copySetupSafContent(ByteArrayInputStream(byteArrayOf()), ByteArrayOutputStream(), 0, 0) == 0L)
    rejectRecovery { copySetupSafContent(ByteArrayInputStream(bytes), ByteArrayOutputStream(), bytes.size + 1L, 100) }
    val overDeclared = ByteArrayOutputStream()
    rejectRecovery { copySetupSafContent(ByteArrayInputStream(bytes), overDeclared, bytes.size - 1L, 100) }
    verifyRecovery(overDeclared.size() == 0)
    val overBudget = ByteArrayOutputStream()
    rejectRecovery { copySetupSafContent(ByteArrayInputStream(bytes), overBudget, null, bytes.size - 1L) }
    verifyRecovery(overBudget.size() == 0)
    rejectRecovery { copySetupSafContent(ByteArrayInputStream(bytes), ByteArrayOutputStream(), bytes.size.toLong(), bytes.size - 1L) }
    val noProgress = object : InputStream() {
        override fun read(): Int = 0
        override fun read(buffer: ByteArray, offset: Int, length: Int): Int = 0
    }
    rejectRecovery { copySetupSafContent(noProgress, ByteArrayOutputStream(), null, 100) }
    val broken = object : InputStream() { override fun read(): Int = error("read failed") }
    rejectRecovery { copySetupSafContent(broken, ByteArrayOutputStream(), null, 100) }
    rejectRecovery {
        copySetupSafContent(ByteArrayInputStream(bytes), ByteArrayOutputStream(), null, 100) {
            throw CancellationException("cancelled")
        }
    }

    // Explicit filesystem rollback remains possible without authorizing reuse of legacy staging.
    for (legacyVersion in listOf(0, 1)) for ((oldMoved, newMoved, hadOld) in listOf(
        Triple(false, false, true), Triple(true, false, true), Triple(true, true, true),
        Triple(false, false, false), Triple(false, true, false),
    )) {
        val root = Files.createTempDirectory("stsync-saf-recovery-").toFile()
        try {
            val staged = File(root, "prepare-legacy")
            val old = File(root, "recovery/legacy/tavern")
            val active = File(root, "tavern")
            val data = File(root, "data/profile.json").apply { parentFile.mkdirs(); writeText("old user data") }
            if (hadOld) (if (oldMoved) old else active).apply { mkdirs(); File(this, "server.js").writeText("old source") }
            (if (newMoved) active else staged).apply { mkdirs(); File(this, "server.js").writeText("unverified source") }
            verifyRecovery(setupSafStagingRequiresReimport(staged.path, legacyVersion))
            rejectRecovery { requireVerifiedSetupSafStaging(staged.path, legacyVersion) }
            repeat(2) { rollbackSourceSwitch(root, staged, old, hadOld) }
            verifyRecovery(File(staged, "server.js").readText() == "unverified source")
            verifyRecovery(if (hadOld) File(active, "server.js").readText() == "old source" else !active.exists())
            rejectRecovery { requireVerifiedSetupSafStaging(staged.path, legacyVersion) }
            val partial = File(createSetupSafStaging(root, "new-attempt"), "partial.bin")
            partial.outputStream().use { output ->
                rejectRecovery { copySetupSafContent(ByteArrayInputStream(bytes), output, bytes.size + 1L, 100) }
            }
            verifyRecovery(partial.readBytes().contentEquals(bytes))
            verifyRecovery(data.readText() == "old user data")
            verifyRecovery(File(staged, "server.js").readText() == "unverified source")
        } finally { root.deleteRecursively() }
    }
    println("SAF declared-length checks and explicit legacy-staging rollback preservation passed ($checks checks)")
}
