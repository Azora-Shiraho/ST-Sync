package stsync.android

import android.database.Cursor
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File
import java.util.UUID

data class SafTavernCandidate(val relativePath: String, val uri: Uri)

internal data class SetupSafEntry(val name: String, val uri: Uri, val isDirectory: Boolean)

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

internal const val SETUP_SAF_ENUMERATION_VERSION = 1

internal fun requireVerifiedSetupSafStaging(stagingPath: String, version: Int) {
    require(stagingPath.isBlank() || version == SETUP_SAF_ENUMERATION_VERSION) {
        "旧导入暂存未经过完整目录核验，请重新选择文件夹并创建导入任务；原文件和旧暂存保持保留"
    }
}

internal fun createSetupSafStaging(root: File, taskId: String): File =
    File(root, "prepare-$taskId-${UUID.randomUUID()}").apply {
        require(!exists() && mkdirs()) { "无法创建独立导入暂存目录" }
    }

internal fun setupSafDocumentId(tree: Uri, document: Uri): String =
    if (document == tree) DocumentsContract.getTreeDocumentId(tree) else DocumentsContract.getDocumentId(document)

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
        DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE)
    val cursor = query(uri, projection) ?: error("无法完整读取所选目录，请检查文件夹授权后重试")
    return cursor.use {
        fun requireComplete() {
            val extras = cursor.extras
            require(extras?.getBoolean(DocumentsContract.EXTRA_LOADING, false) != true) {
                "文件夹仍在加载，尚未取得完整清单，请等待后重试"
            }
            require(extras?.containsKey(DocumentsContract.EXTRA_ERROR) != true) {
                "文件夹提供者报告读取失败，请检查来源后重试"
            }
        }
        requireComplete()
        val idColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
        val nameColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
        val typeColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_MIME_TYPE)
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
            result += SetupSafEntry(name, DocumentsContract.buildDocumentUriUsingTree(tree, id),
                type == DocumentsContract.Document.MIME_TYPE_DIR)
        }
        check()
        require(result.size == cursor.count) { "目录清单未读取完整，请重新选择文件夹后重试" }
        requireComplete()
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
