package stsync.android

import android.database.Cursor
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.util.UUID

data class SafTavernCandidate(val relativePath: String, val uri: Uri)

internal data class SetupSafEntry(val name: String, val uri: Uri, val isDirectory: Boolean, val declaredSize: Long? = null)

/** One generation binds the picker source, scan result, and explicit confirmation. */
internal data class SetupSafSelection(
    val generation: Long = 0,
    val tree: Uri? = null,
    val candidates: List<SafTavernCandidate> = emptyList(),
    val scanning: Boolean = false,
) {
    fun begin(tree: Uri?) = SetupSafSelection(generation + 1, tree, scanning = tree != null)
    fun complete(request: Long, found: List<SafTavernCandidate>): SetupSafSelection =
        if (generation == request && scanning) copy(candidates = found.toList(), scanning = false) else this
    fun fail(request: Long): SetupSafSelection =
        if (generation == request) copy(tree = null, candidates = emptyList(), scanning = false) else this
    fun clear(request: Long = generation): SetupSafSelection = if (generation == request) begin(null) else this
    fun confirmedTree(request: Long, candidate: SafTavernCandidate): Uri? =
        tree.takeIf { generation == request && !scanning && candidate in candidates }
}

// Version 2 includes declared-size checks where available, not a content snapshot guarantee.
internal const val SETUP_SAF_ENUMERATION_VERSION = 2

internal fun setupSafStagingRequiresReimport(stagingPath: String, version: Int): Boolean =
    stagingPath.isNotBlank() && version != SETUP_SAF_ENUMERATION_VERSION

internal fun requireVerifiedSetupSafStaging(stagingPath: String, version: Int) {
    require(!setupSafStagingRequiresReimport(stagingPath, version)) {
        "旧导入暂存未经过完整目录核验，请重新选择文件夹并创建导入任务；原文件和旧暂存保持保留"
    }
}

internal fun createSetupSafStaging(root: File, taskId: String): File =
    File(root, "prepare-$taskId-${UUID.randomUUID()}").apply {
        require(!exists() && mkdirs()) { "无法创建独立导入暂存目录" }
    }

internal fun setupSafDocumentId(tree: Uri, document: Uri): String =
    if (document == tree) DocumentsContract.getTreeDocumentId(tree) else DocumentsContract.getDocumentId(document)

private fun requireCompleteSetupSafCursor(cursor: Cursor) {
    val extras = cursor.extras
    require(extras?.getBoolean(DocumentsContract.EXTRA_LOADING, false) != true) {
        "文件夹仍在加载，尚未取得完整清单，请等待后重试"
    }
    require(extras?.containsKey(DocumentsContract.EXTRA_ERROR) != true) {
        "文件夹提供者报告读取失败，请检查来源后重试"
    }
}

private fun setupSafDeclaredSize(cursor: Cursor, column: Int): Long? {
    if (column < 0 || cursor.isNull(column)) return null
    require(cursor.getType(column) == Cursor.FIELD_TYPE_INTEGER) { "文件夹提供者返回无效文件长度" }
    return cursor.getLong(column).also { require(it >= 0) { "文件夹提供者返回无效文件长度" } }
}

internal fun readSetupSafSize(
    tree: Uri,
    document: Uri,
    check: () -> Unit = {},
    query: (Uri, Array<String>) -> Cursor?,
): Long? {
    check()
    val projection = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_SIZE)
    val cursor = query(document, projection) ?: error("无法复查来源文件长度，请重新选择来源")
    return cursor.use {
        requireCompleteSetupSafCursor(cursor)
        require(cursor.count == 1 && cursor.moveToFirst()) { "来源文件信息不完整，无法继续导入" }
        val idColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
        require(cursor.getString(idColumn) == setupSafDocumentId(tree, document)) { "来源文件身份已变化" }
        val size = setupSafDeclaredSize(cursor, cursor.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE))
        check()
        requireCompleteSetupSafCursor(cursor)
        size
    }
}

internal fun requireUnchangedSetupSafSize(previous: Long?, current: Long?): Long? {
    require(previous == null || previous == current) { "来源文件长度已变化或无法复查，请重新导入" }
    return current
}

internal fun requireSetupSafCopiedSize(actual: Long, declared: Long?) {
    require(declared == null || actual == declared) { "来源文件实际内容与声明长度不符，导入未完成" }
}

/** A provider's size can detect truncation, but is not a digest or snapshot guarantee. */
internal fun copySetupSafContent(
    input: InputStream,
    output: OutputStream,
    declaredSize: Long?,
    remainingBytes: Long,
    check: () -> Unit = {},
): Long {
    require(remainingBytes >= 0 && (declaredSize == null || declaredSize >= 0))
    require(declaredSize == null || declaredSize <= remainingBytes) { "导入内容超过 20 GiB 限制" }
    val buffer = ByteArray(128 * 1024)
    var copied = 0L
    while (true) {
        check()
        val count = input.read(buffer)
        if (count < 0) break
        require(count > 0) { "来源文件读取未取得进展，导入未完成" }
        require(count <= remainingBytes - copied) { "导入内容超过 20 GiB 限制" }
        require(declaredSize == null || count <= declaredSize - copied) { "来源文件实际内容超过声明长度" }
        output.write(buffer, 0, count)
        copied += count
    }
    requireSetupSafCopiedSize(copied, declaredSize)
    return copied
}

/** A failed or partial provider listing must never be interpreted as an empty directory. */
internal fun readSetupSafChildren(
    tree: Uri,
    directory: Uri,
    check: () -> Unit = {},
    maxEntries: Int = 100_000,
    query: (Uri, Array<String>) -> Cursor?,
): List<SetupSafEntry> {
    require(maxEntries > 0)
    check()
    val uri = DocumentsContract.buildChildDocumentsUriUsingTree(tree, setupSafDocumentId(tree, directory))
    val projection = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID,
        DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
        DocumentsContract.Document.COLUMN_SIZE)
    val cursor = query(uri, projection) ?: error("无法完整读取所选目录，请检查文件夹授权后重试")
    return cursor.use {
        requireCompleteSetupSafCursor(cursor)
        val idColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
        val nameColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
        val typeColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_MIME_TYPE)
        val sizeColumn = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE)
        val result = mutableListOf<SetupSafEntry>()
        val names = hashSetOf<String>()
        val ids = hashSetOf<String>()
        while (cursor.moveToNext()) {
            check()
            require(result.size < maxEntries) { "单个目录条目数量超过限制，无法完整导入" }
            val name = cursor.getString(nameColumn)
            val id = cursor.getString(idColumn)
            val type = cursor.getString(typeColumn)
            require(!name.isNullOrEmpty() && name != "." && name != ".." &&
                name.none { it == '/' || it == '\\' || it == '\u0000' }) {
                "文件夹提供者返回无效名称，无法完整导入"
            }
            require(!id.isNullOrBlank() && '\u0000' !in id) { "文件夹提供者返回无效文档标识，无法完整导入" }
            require(!type.isNullOrBlank()) { "文件夹提供者未提供文件类型，无法完整导入" }
            require(names.add(name) && ids.add(id)) { "文件夹提供者返回重复名称或文档，无法安全导入" }
            val isDirectory = type == DocumentsContract.Document.MIME_TYPE_DIR
            result += SetupSafEntry(name, DocumentsContract.buildDocumentUriUsingTree(tree, id),
                isDirectory, if (isDirectory) null else setupSafDeclaredSize(cursor, sizeColumn))
        }
        check()
        require(result.size == cursor.count) { "目录清单未读取完整，请重新选择文件夹后重试" }
        requireCompleteSetupSafCursor(cursor)
        result
    }
}

/** Return candidates only after the whole supported search scope has been checked. */
internal fun scanSetupSafCandidates(
    tree: Uri,
    skipDirectories: Set<String>,
    check: () -> Unit = {},
    maxDepth: Int = 8,
    maxDirectories: Int = 20_000,
    children: (Uri) -> List<SetupSafEntry>,
): List<SafTavernCandidate> {
    require(maxDepth >= 0 && maxDirectories > 0)
    val found = mutableListOf<SafTavernCandidate>()
    val visited = hashSetOf<String>()
    fun scan(directory: Uri, relative: String, depth: Int) {
        check()
        require(depth <= maxDepth) { "文件夹扫描层级超过限制，请直接选择酒馆目录后重试" }
        require(visited.size < maxDirectories) { "文件夹扫描目录数量超过限制，请缩小选择范围后重试" }
        require(visited.add(setupSafDocumentId(tree, directory))) { "文件夹包含重复或循环目录，无法完整扫描" }
        val rows = children(directory)
        val files = rows.filterNot { it.isDirectory }.mapTo(hashSetOf()) { it.name }
        if ("server.js" in files && "package-lock.json" in files && "package.json" in files) {
            found += SafTavernCandidate(relative, directory)
            return
        }
        rows.filter { it.isDirectory && it.name !in skipDirectories }.forEach { child ->
            scan(child.uri, if (relative.isEmpty()) child.name else "$relative/${child.name}", depth + 1)
        }
    }
    scan(tree, "", 0)
    return found
}
