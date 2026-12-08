package stsync.android

import android.content.Context
import android.content.Intent
import android.database.Cursor
import android.database.MatrixCursor
import android.net.Uri
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.provider.DocumentsProvider
import android.webkit.MimeTypeMap
import java.io.File
import java.io.FileNotFoundException

data class AttachedExtraEntry(
    val name: String,
    val file: File,
    val isDirectory: Boolean,
    val fileCount: Int,
    val sizeBytes: Long,
    val modifiedAt: Long,
)

object AttachedExtrasStore {
    private const val DIR_NAME = "attached-extras"
    private const val LAUNCHER_SHELL_DIR = "launcher-shell"
    private const val META_FILE = ".stsync-tavern-subpath"

    fun rootDir(context: Context): File = File(context.filesDir, DIR_NAME).apply { mkdirs() }

    fun launcherShellDir(context: Context): File = File(context.filesDir, LAUNCHER_SHELL_DIR)

    fun hasLauncherShell(context: Context): Boolean {
        val dir = launcherShellDir(context)
        return dir.isDirectory && (dir.listFiles()?.isNotEmpty() == true)
    }

    fun clearLauncherShell(context: Context) {
        val dir = launcherShellDir(context)
        if (dir.exists()) runCatching { dir.deleteRecursively() }
    }

    fun providerAuthority(context: Context): String = "${context.packageName}.documents"

    fun hasExtras(context: Context): Boolean = listEntries(context).isNotEmpty()

    fun savedTavernSubpath(context: Context): String = runCatching {
        val file = File(rootDir(context), META_FILE)
        if (file.isFile) file.readText(Charsets.UTF_8).trim() else ""
    }.getOrDefault("")

    fun saveTavernSubpath(context: Context, subpath: String) {
        val file = File(rootDir(context), META_FILE)
        val clean = subpath.trim().trim('/')
        if (clean.isEmpty()) {
            require(!file.exists() || file.delete()) { "无法清理酒馆相对路径记录" }
            return
        }
        val atomic = androidx.core.util.AtomicFile(file)
        val out = atomic.startWrite()
        try {
            out.write(clean.toByteArray(Charsets.UTF_8))
            atomic.finishWrite(out)
        } catch (err: Exception) {
            atomic.failWrite(out)
            throw err
        }
    }

    fun listEntries(context: Context): List<AttachedExtraEntry> {
        val root = rootDir(context)
        return root.listFiles()
            ?.filter { it.name != ".nomedia" && it.name != META_FILE }
            ?.map { child ->
                val (count, bytes) = stats(child)
                AttachedExtraEntry(
                    name = child.name,
                    file = child,
                    isDirectory = child.isDirectory,
                    fileCount = count,
                    sizeBytes = bytes,
                    modifiedAt = child.lastModified(),
                )
            }
            ?.sortedWith(compareByDescending<AttachedExtraEntry> { it.isDirectory }.thenBy { it.name.lowercase() })
            .orEmpty()
    }

    fun clearAll(context: Context): Int {
        val root = rootDir(context)
        var removed = 0
        root.listFiles()
            ?.filter { it.name != ".nomedia" && it.name != META_FILE }
            ?.forEach { child ->
                if (runCatching { child.deleteRecursively() }.getOrDefault(false)) removed++
            }
        saveTavernSubpath(context, "")
        return removed
    }

    fun openInFileManager(context: Context): Boolean {
        rootDir(context)
        val authority = providerAuthority(context)
        val rootUri = DocumentsContract.buildRootUri(authority, AttachedExtrasProvider.ROOT_ID)
        val docUri = DocumentsContract.buildDocumentUri(authority, AttachedExtrasProvider.ROOT_DOC_ID)

        val candidates = listOf(
            Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(rootUri, DocumentsContract.Root.MIME_TYPE_ITEM)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            },
            Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(docUri, DocumentsContract.Document.MIME_TYPE_DIR)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            },
            Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "*/*"
                putExtra(DocumentsContract.EXTRA_INITIAL_URI, docUri)
            },
        )
        for (intent in candidates) {
            if (runCatching { context.startActivity(intent) }.isSuccess) return true
        }
        return false
    }

    private fun stats(file: File): Pair<Int, Long> {
        if (!file.exists()) return 0 to 0L
        if (file.isFile) return 1 to file.length()
        var count = 0
        var total = 0L
        val stack = ArrayDeque<File>()
        stack.add(file)
        while (stack.isNotEmpty()) {
            val current = stack.removeLast()
            current.listFiles()?.forEach { child ->
                if (child.isFile) {
                    count++
                    total += child.length()
                } else if (child.isDirectory) {
                    stack.add(child)
                }
            }
        }
        return count to total
    }
}

/**
 * Exposes ST-Sync's attached extra folders (e.g. character cards, presets, worldbooks)
 * to Android's system file manager and document pickers without needing root.
 */
class AttachedExtrasProvider : DocumentsProvider() {
    companion object {
        const val ROOT_ID = "stsync_attached_extras"
        const val ROOT_DOC_ID = "root"

        private val DEFAULT_ROOT_PROJECTION = arrayOf(
            DocumentsContract.Root.COLUMN_ROOT_ID,
            DocumentsContract.Root.COLUMN_MIME_TYPES,
            DocumentsContract.Root.COLUMN_FLAGS,
            DocumentsContract.Root.COLUMN_ICON,
            DocumentsContract.Root.COLUMN_TITLE,
            DocumentsContract.Root.COLUMN_SUMMARY,
            DocumentsContract.Root.COLUMN_DOCUMENT_ID,
            DocumentsContract.Root.COLUMN_AVAILABLE_BYTES,
        )

        private val DEFAULT_DOCUMENT_PROJECTION = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_MIME_TYPE,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_LAST_MODIFIED,
            DocumentsContract.Document.COLUMN_FLAGS,
            DocumentsContract.Document.COLUMN_SIZE,
        )
    }

    private lateinit var baseDir: File

    override fun onCreate(): Boolean {
        val ctx = context ?: return false
        baseDir = AttachedExtrasStore.rootDir(ctx)
        return true
    }

    override fun queryRoots(projection: Array<out String>?): Cursor {
        val cols = projection ?: DEFAULT_ROOT_PROJECTION
        val cursor = MatrixCursor(cols)
        val row = cursor.newRow()
        row.add(DocumentsContract.Root.COLUMN_ROOT_ID, ROOT_ID)
        row.add(DocumentsContract.Root.COLUMN_DOCUMENT_ID, ROOT_DOC_ID)
        row.add(DocumentsContract.Root.COLUMN_TITLE, "ST-Sync 附加目录")
        row.add(DocumentsContract.Root.COLUMN_SUMMARY, "角色卡、预设、世界书等外围资料")
        row.add(
            DocumentsContract.Root.COLUMN_FLAGS,
            DocumentsContract.Root.FLAG_SUPPORTS_CREATE or
                DocumentsContract.Root.FLAG_LOCAL_ONLY or
                DocumentsContract.Root.FLAG_SUPPORTS_IS_CHILD,
        )
        row.add(DocumentsContract.Root.COLUMN_MIME_TYPES, "*/*")
        row.add(DocumentsContract.Root.COLUMN_ICON, R.mipmap.ic_launcher)
        row.add(DocumentsContract.Root.COLUMN_AVAILABLE_BYTES, baseDir.usableSpace)
        return cursor
    }

    override fun queryDocument(documentId: String, projection: Array<out String>?): Cursor {
        val cols = projection ?: DEFAULT_DOCUMENT_PROJECTION
        val cursor = MatrixCursor(cols)
        includeFile(cursor, documentId, getFileForDocId(documentId))
        return cursor
    }

    override fun queryChildDocuments(
        parentDocumentId: String,
        projection: Array<out String>?,
        sortOrder: String?,
    ): Cursor {
        val cols = projection ?: DEFAULT_DOCUMENT_PROJECTION
        val cursor = MatrixCursor(cols)
        val parent = getFileForDocId(parentDocumentId)
        parent.listFiles()
            ?.filter { !it.name.startsWith(".stsync") && it.name != ".nomedia" }
            ?.sortedWith(compareByDescending<File> { it.isDirectory }.thenBy { it.name.lowercase() })
            ?.forEach { child ->
                includeFile(cursor, getDocIdForFile(child), child)
            }
        return cursor
    }

    override fun openDocument(
        documentId: String,
        mode: String,
        signal: CancellationSignal?,
    ): ParcelFileDescriptor {
        val file = getFileForDocId(documentId)
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.parseMode(mode))
    }

    override fun isChildDocument(parentDocumentId: String, documentId: String): Boolean {
        val parent = runCatching { getFileForDocId(parentDocumentId).canonicalPath }.getOrNull() ?: return false
        val child = runCatching { getFileForDocId(documentId).canonicalPath }.getOrNull() ?: return false
        return child == parent || child.startsWith("$parent${File.separator}")
    }

    override fun createDocument(parentDocumentId: String, mimeType: String, displayName: String): String {
        val parent = getFileForDocId(parentDocumentId)
        val safeName = displayName.replace('/', '_').replace('\\', '_').ifBlank { "新建文件" }
        val target = File(parent, safeName)
        if (mimeType == DocumentsContract.Document.MIME_TYPE_DIR) {
            if (!target.mkdirs() && !target.isDirectory) throw FileNotFoundException("无法创建目录")
        } else {
            if (!target.createNewFile() && !target.isFile) throw FileNotFoundException("无法创建文件")
        }
        return getDocIdForFile(target)
    }

    override fun deleteDocument(documentId: String) {
        if (documentId == ROOT_DOC_ID) throw FileNotFoundException("不能删除根目录")
        val file = getFileForDocId(documentId)
        if (!file.deleteRecursively()) throw FileNotFoundException("无法删除：${file.name}")
    }

    private fun getDocIdForFile(file: File): String {
        val baseCanonical = baseDir.canonicalPath
        val fileCanonical = file.canonicalPath
        if (fileCanonical == baseCanonical) return ROOT_DOC_ID
        val rel = fileCanonical.removePrefix(baseCanonical + File.separator).replace(File.separatorChar, '/')
        return "$ROOT_DOC_ID/$rel"
    }

    private fun getFileForDocId(docId: String): File {
        if (docId == ROOT_DOC_ID) return baseDir
        val rel = docId.removePrefix("$ROOT_DOC_ID/").trimStart('/')
        val candidate = File(baseDir, rel)
        val baseCanonical = baseDir.canonicalPath
        val candCanonical = candidate.canonicalPath
        if (candCanonical != baseCanonical && !candCanonical.startsWith(baseCanonical + File.separator)) {
            throw FileNotFoundException("非法路径")
        }
        if (!candidate.exists()) throw FileNotFoundException("文件不存在：$docId")
        return candidate
    }

    private fun includeFile(cursor: MatrixCursor, docId: String, file: File) {
        val row = cursor.newRow()
        val isDir = file.isDirectory
        val mime = if (isDir) {
            DocumentsContract.Document.MIME_TYPE_DIR
        } else {
            MimeTypeMap.getSingleton().getMimeTypeFromExtension(file.extension.lowercase())
                ?: "application/octet-stream"
        }
        var flags = 0
        if (isDir) {
            flags = flags or DocumentsContract.Document.FLAG_DIR_SUPPORTS_CREATE
        } else {
            flags = flags or DocumentsContract.Document.FLAG_SUPPORTS_WRITE
        }
        if (docId != ROOT_DOC_ID) {
            flags = flags or DocumentsContract.Document.FLAG_SUPPORTS_DELETE
        }
        row.add(DocumentsContract.Document.COLUMN_DOCUMENT_ID, docId)
        row.add(DocumentsContract.Document.COLUMN_DISPLAY_NAME, if (docId == ROOT_DOC_ID) "ST-Sync 附加目录" else file.name)
        row.add(DocumentsContract.Document.COLUMN_SIZE, if (isDir) 0L else file.length())
        row.add(DocumentsContract.Document.COLUMN_MIME_TYPE, mime)
        row.add(DocumentsContract.Document.COLUMN_LAST_MODIFIED, file.lastModified())
        row.add(DocumentsContract.Document.COLUMN_FLAGS, flags)
    }
}

/**
 * Handles bidirectional LAN sync messages ("attached_extras") for sibling extra folders
 * stored under AttachedExtrasStore.rootDir(context).
 */
object AttachedExtrasSyncHandler {
    private const val CHUNK_BYTES = 96 * 1024

    private fun safeTarget(context: Context, rawPath: String): File {
        val norm = rawPath.replace('\\', '/').trimStart('/')
        require(norm.isNotEmpty() && !norm.contains("..") && !norm.startsWith("/")) {
            "非法附加目录路径：$rawPath"
        }
        val root = AttachedExtrasStore.rootDir(context)
        val rootCanonical = root.canonicalPath
        val target = File(root, norm)
        val targetCanonical = target.canonicalPath
        require(targetCanonical.startsWith(rootCanonical + File.separator)) {
            "附加目录路径越界：$rawPath"
        }
        return target
    }

    private fun sha256Hex(file: File): String {
        val digest = java.security.MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buf = ByteArray(64 * 1024)
            while (true) {
                val n = input.read(buf)
                if (n <= 0) break
                digest.update(buf, 0, n)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    fun handle(context: Context, request: org.json.JSONObject): org.json.JSONObject {
        val op = request.optString("op")
        return when (op) {
            "manifest" -> {
                val root = AttachedExtrasStore.rootDir(context)
                val baseCanonical = root.canonicalPath
                val filesArr = org.json.JSONArray()
                val stack = ArrayDeque<File>()
                stack.add(root)
                while (stack.isNotEmpty()) {
                    val dir = stack.removeLast()
                    dir.listFiles()?.sortedBy { it.name }?.forEach { child ->
                        if (java.nio.file.Files.isSymbolicLink(child.toPath())) return@forEach
                        if (child.name.startsWith(".stsync") || child.name == ".nomedia" || child.name.endsWith(".stsync-part")) {
                            return@forEach
                        }
                        if (child.isDirectory) {
                            stack.add(child)
                        } else if (child.isFile) {
                            val rel = child.canonicalPath
                                .removePrefix(baseCanonical + File.separator)
                                .replace(File.separatorChar, '/')
                            filesArr.put(
                                org.json.JSONObject()
                                    .put("path", rel)
                                    .put("size", child.length())
                                    .put("mtime", child.lastModified())
                                    .put("sha256", sha256Hex(child)),
                            )
                        }
                    }
                }
                org.json.JSONObject()
                    .put("op", "manifest_ack")
                    .put("files", filesArr)
            }

            "put" -> {
                val relPath = request.getString("path")
                val offset = request.optLong("offset", 0L)
                val eof = request.optBoolean("eof", true)
                val mtime = request.optLong("mtime", System.currentTimeMillis())
                val dataB64 = request.optString("data_b64")
                val bytes = if (dataB64.isEmpty()) ByteArray(0)
                else android.util.Base64.decode(dataB64, android.util.Base64.DEFAULT)

                val target = safeTarget(context, relPath)
                target.parentFile?.mkdirs()
                val part = File(target.parentFile, "${target.name}.stsync-part")
                if (offset == 0L && part.exists()) part.delete()
                java.io.FileOutputStream(part, offset > 0L).use { fos ->
                    if (bytes.isNotEmpty()) fos.write(bytes)
                }
                if (eof) {
                    if (target.exists()) target.delete()
                    if (!part.renameTo(target)) {
                        part.copyTo(target, overwrite = true)
                        part.delete()
                    }
                    if (mtime > 0L) target.setLastModified(mtime)
                }
                org.json.JSONObject()
                    .put("op", "put_ack")
                    .put("path", relPath)
                    .put("offset", offset + bytes.size)
                    .put("eof", eof)
                    .put("ok", true)
            }

            "get" -> {
                val relPath = request.getString("path")
                val offset = request.optLong("offset", 0L)
                val target = safeTarget(context, relPath)
                if (!target.isFile) {
                    return org.json.JSONObject()
                        .put("op", "get_ack")
                        .put("path", relPath)
                        .put("ok", false)
                        .put("error", "not_found")
                }
                val totalLen = target.length()
                val toRead = (totalLen - offset).coerceIn(0L, CHUNK_BYTES.toLong()).toInt()
                val buf = ByteArray(toRead)
                if (toRead > 0) {
                    java.io.RandomAccessFile(target, "r").use { raf ->
                        raf.seek(offset)
                        raf.readFully(buf)
                    }
                }
                val nextOffset = offset + toRead
                val eof = nextOffset >= totalLen
                org.json.JSONObject()
                    .put("op", "get_ack")
                    .put("path", relPath)
                    .put("offset", offset)
                    .put("next_offset", nextOffset)
                    .put("eof", eof)
                    .put("mtime", target.lastModified())
                    .put("data_b64", android.util.Base64.encodeToString(buf, android.util.Base64.NO_WRAP))
                    .put("ok", true)
            }

            else -> org.json.JSONObject()
                .put("op", "error")
                .put("ok", false)
                .put("error", "unsupported_op")
        }
    }
}
